// Scores both synthesis engines through the editor's own path (analysis, note edit, render, splice) on recordings and on synthetic voices.
//
//   pitchnet_takes [--engines psola,neural] [--shifts -12,-5,5,12] [--seconds 12] [--roundtrip] [--phrase | --few] [--synthetic] [--keep <folder>] <recording> ...
//
// Every note of a take is moved by the shift. Without a perfect version to compare with, a recording is scored by
//   loud    loudness against the source over the sung parts (K-weighted, dB); level: the median note-frame error (dB)
//   peak    the take's highest peak against the source's (dB); pk95: the 95th percentile of the same per 93 ms
//   cents   the median pitch error against the moved source; gross: frames more than a semitone off or unreadable (%)
//   rough   aperiodicity added to the source's own (dB; higher is rougher)
//   env     the change of the long-term band levels, 300 Hz to 10 kHz, after matching loudness (dB rms); air: the same for 10-16 kHz, signed
//   cons    the change of the consonants between the notes (ERB bands, dB)
//   clicks  1 ms bursts above 6 kHz that stand 12 dB clear of the source's around them, per second of singing
//   rt      with --roundtrip: moved, analysed again and moved back, against the original (ERB-band spectrogram, dB)
// and a synthetic voice also by   ideal   the same voice sung at the new pitch (ERB-band spectrogram, dB).
// With --phrase, single notes of the take are moved instead, one edit after another as by hand, by different amounts, with their
// neighbours left alone (kPhrase below), and the table says
//   moved, kept   each note's median pitch against what was asked, in its middle (cents: median, worst); miss: notes more than 50 cents off
//   interval      the step from each note to the next against the original's plus what was asked (cents: median, worst)
//   reach         how far an edit's sound runs into a neighbour that was not moved (ms: median, worst), until 40 dB under it
//   dip, bump     the level within 120 ms of a join against the original's there (dB: worst fall, worst rise); clicks: bursts at joins (all)
//   holes         joins where it falls by more than 6 dB; same: untouched notes that are still the recording itself (within a few ms), of all untouched notes
// With --classify: which engine the app picks for each recording by itself (voice or instrument), and why.
// Recordings are only read. Needs Resources/models in the working folder or beside the program.
#include "../../Source/Audio/EditorController.h"
#include "../../Source/Utils/OnnxRuntime.h"
#include "../../Source/Utils/PitchCurveProcessor.h"
#include <cmath>
#include <complex>
#include <cstdio>
#include <functional>
#include <mutex>
#include <map>

namespace
{
constexpr int kRate = 44100, kHop = 512;   // (the analysis grid)
constexpr double kPi = 3.14159265358979323846;
using Buffer = std::vector<float>;

double db(double power) { return 10.0 * std::log10(power + 1e-14); }
double median(std::vector<double> v) { if (v.empty()) return NAN; std::sort(v.begin(), v.end()); return v[v.size() / 2]; }
double percentile(std::vector<double> v, double p) { if (v.empty()) return NAN; std::sort(v.begin(), v.end()); return v[(size_t)(p * (double)(v.size() - 1))]; }

bool waitFor(const std::function<bool()>& done, int seconds)
{
    const auto end = juce::Time::getMillisecondCounter() + (juce::uint32)seconds * 1000u;
    while (!done())
    {
        if (juce::Time::getMillisecondCounter() > end) return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    }
    return true;
}

void write(const juce::File& file, const Buffer& x)
{
    file.deleteFile();
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto writer = format.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(kRate).withNumChannels(1).withBitsPerSample(24));
    const float* p = x.data();
    if (writer) writer->writeFromFloatArrays(&p, 1, (int)x.size());
}

// The loudest stretch of a recording: first channel, 44.1 kHz
Buffer readTake(const juce::File& file, double seconds)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader) return {};
    juce::AudioBuffer<float> all(1, (int)reader->lengthInSamples);
    reader->read(&all, 0, all.getNumSamples(), 0, true, false);
    const double rate = reader->sampleRate;
    const int n = std::min(all.getNumSamples(), (int)std::min(seconds * rate, 2.0e9));
    int best = 0; float loud = -1;
    for (int a = 0; a + n <= all.getNumSamples(); a += (int)rate)
        if (const float l = all.getRMSLevel(0, a, n); l > loud) { loud = l; best = a; }
    const int out = (int)((double)n * kRate / rate);
    Buffer y((size_t)out);
    if (std::abs(rate - kRate) < 0.5) std::copy_n(all.getReadPointer(0, best), out, y.data());
    else
    {
        juce::WindowedSincInterpolator sinc;
        sinc.process(rate / kRate, all.getReadPointer(0, best), y.data(), out, all.getNumSamples() - best, 0);
    }
    return y;
}

// ---------- the synthetic singer: jittered glottal pulses with breath noise, vibrato, through moving formants ----------
struct Singer { const char* name; double f0; double breath; };
const Singer kSingers[] = { { "synthetic low", 110.0, 0.02 }, { "synthetic mid", 196.0, 0.04 }, { "synthetic high", 330.0, 0.05 } };

Buffer sing(const Singer& s, double ratio, double gain)
{
    const int n = 6 * kRate;
    std::vector<double> y((size_t)n, 0.0);
    const double steps[] = { 0, 2, 4, 5, 4, 0, -1, 0 };
    juce::Random random(7);
    double phase = 0, saw = 0, jitter = 0, noiseLp = 0;
    for (int i = 0; i < n; ++i)
    {
        const double t = i / (double)kRate, inNote = std::fmod(t, 0.75);
        const int note = std::min(7, (int)(t / 0.75));
        const double f = s.f0 * ratio * std::pow(2.0, (steps[note] + 0.35 * std::sin(2 * kPi * 5.3 * t) * std::min(1.0, inNote / 0.3) + 0.03 * jitter) / 12.0);
        phase += f / kRate;
        if (phase >= 1.0) { phase -= 1.0; jitter = 2.0 * random.nextDouble() - 1.0; }
        // a source whose spectrum does not move with the pitch (a softened sawtooth), so the ideal is the same voice, not another one
        saw += 0.35 * (2.0 * phase - 1.0 - saw);
        const double flow = phase;
        const double env = std::clamp(std::min(inNote / 0.03, (0.70 - inNote) / 0.04), 0.0, 1.0);
        const double white = 2.0 * random.nextDouble() - 1.0;
        noiseLp += 0.5 * (white - noiseLp);
        y[(size_t)i] = env * (saw * 3.0 + s.breath * noiseLp * (0.3 + 0.7 * flow));
    }
    const double vowels[3][4] = { { 700, 1220, 2600, 3300 }, { 530, 1840, 2480, 3400 }, { 400, 800, 2600, 3300 } };
    const double bw[] = { 80, 90, 120, 130 };
    for (int k = 0; k < 4; ++k)
    {
        double y1 = 0, y2 = 0;
        for (int i = 0; i < n; ++i)
        {
            const double t = i / (double)kRate / 1.5; const int a = (int)t % 3, b = (a + 1) % 3; const double mix = t - std::floor(t);
            const double fr = vowels[a][k] + (vowels[b][k] - vowels[a][k]) * mix;
            const double r = std::exp(-kPi * bw[k] / kRate), a1 = 2 * r * std::cos(2 * kPi * fr / kRate), a2 = -r * r;
            const double o = (1 - r) * y[(size_t)i] + a1 * y1 + a2 * y2; y2 = y1; y1 = o; y[(size_t)i] = o;
        }
    }
    // breath above the formants (3 kHz and up), as every real voice has
    {
        double hp1 = 0, hp2 = 0, lastIn = 0, last1 = 0; const double k = std::exp(-2 * kPi * 3000.0 / kRate);
        for (int i = 0; i < n; ++i)
        {
            const double t = i / (double)kRate, inNote = std::fmod(t, 0.75), env = std::clamp(std::min(inNote / 0.03, (0.70 - inNote) / 0.04), 0.0, 1.0);
            const double white = 2.0 * random.nextDouble() - 1.0;
            hp1 = k * (hp1 + white - lastIn); lastIn = white; hp2 = k * (hp2 + hp1 - last1); last1 = hp1;
            y[(size_t)i] += env * 0.012 * s.breath * hp2;
        }
    }
    if (gain <= 0) { double pk = 1e-9; for (double v : y) pk = std::max(pk, std::abs(v)); gain = 0.5 / pk; }
    Buffer out((size_t)n + 1);
    for (int i = 0; i < n; ++i) out[(size_t)i] = (float)(gain * y[(size_t)i]);
    out[(size_t)n] = (float)gain;                      // (carried to the ideal, so both share one scale)
    return out;
}

// ---------- measurement ----------
struct Reading { double hz = 0, aperiodic = 1; };
Reading yin(const float* x)                          // 4096 samples
{
    constexpr int len = 4096, tMin = kRate / 1200, tMax = 1250;
    static thread_local std::vector<float> cm((size_t)tMax + 1);
    double run = 0; Reading r;
    for (int tau = 1; tau <= tMax; ++tau)
    {
        float s = 0; const float* y = x + tau;
        for (int i = 0; i < len - tMax; ++i) { const float e = x[i] - y[i]; s += e * e; }
        run += s; cm[(size_t)tau] = run > 0 ? (float)(s * tau / run) : 1.0f;
    }
    int at = -1;
    for (int tau = tMin; tau < tMax; ++tau)
        if (cm[(size_t)tau] < 0.25f) { while (tau + 1 < tMax && cm[(size_t)tau + 1] < cm[(size_t)tau]) ++tau; at = tau; break; }
    if (at < 0) return r;
    const double a = cm[(size_t)at - 1], b = cm[(size_t)at], c = cm[(size_t)at + 1], den = a - 2 * b + c, d = std::abs(den) > 1e-12 ? 0.5 * (a - c) / den : 0.0;
    r.hz = kRate / (at + d); r.aperiodic = std::max(1e-5, b - 0.25 * (a - c) * d);
    return r;
}

// 40 ERB-spaced band powers, 80 Hz to 18 kHz, of 2048 Hann-windowed samples every `hop`
struct Bands { int frames = 0; std::vector<double> power; double at(int f, int b) const { return power[(size_t)(f * 40 + b)]; } };
double bandHz(double b) { const double lo = 21.4 * std::log10(1 + 0.00437 * 80), hi = 21.4 * std::log10(1 + 0.00437 * 18000); return (std::pow(10.0, (lo + (hi - lo) * b / 40.0) / 21.4) - 1) / 0.00437; }
Bands bands(const Buffer& x, int size, int hop = 512)
{
    static juce::dsp::FFT fft(11);
    static std::vector<float> window = [] { std::vector<float> w(2048); for (int i = 0; i < 2048; ++i) w[(size_t)i] = (float)(0.5 - 0.5 * std::cos(2 * kPi * i / 2048)); return w; }();
    Bands r; std::vector<float> d(4096);
    for (int a = 0; a + 2048 <= size; a += hop, ++r.frames)
    {
        std::fill(d.begin(), d.end(), 0.0f);
        for (int i = 0; i < 2048; ++i) d[(size_t)i] = x[(size_t)(a + i)] * window[(size_t)i];
        fft.performFrequencyOnlyForwardTransform(d.data());
        for (int b = 0; b < 40; ++b)
        {
            const int k0 = (int)std::lround(bandHz(b) * 2048 / kRate), k1 = std::max(k0 + 1, (int)std::lround(bandHz(b + 1) * 2048 / kRate));
            double p = 0; for (int k = k0; k < k1; ++k) p += (double)d[(size_t)k] * d[(size_t)k];
            r.power.push_back(p);
        }
    }
    return r;
}

// Mean absolute band-level difference (dB) where either is within 50 dB of the louder's peak
double distance(const Buffer& a, const Buffer& b)
{
    const int n = (int)std::min(a.size(), b.size());
    const auto x = bands(a, n), y = bands(b, n);
    double top = 0; for (double p : y.power) top = std::max(top, p);
    const double floor = top * 1e-5; double sum = 0; long count = 0;
    for (size_t i = 0; i < x.power.size(); ++i)
        if (std::max(x.power[i], y.power[i]) > floor) { sum += std::abs(db(std::max(x.power[i], floor)) - db(std::max(y.power[i], floor))); ++count; }
    return count ? sum / (double)count : 0;
}

Buffer kWeighted(const Buffer& x)                    // BS.1770 at 44.1 kHz
{
    Buffer y = x;
    const double c[2][5] = { { 1.5308412300503478, -2.6509799951547297, 1.1690790799215869, -1.6636551132560204, 0.7125954280732254 },
                             { 0.9995600645425144, -1.999120129085029, 0.9995600645425144, -1.989169673629796, 0.9891990357870394 } };
    for (auto& k : c) { double x1 = 0, x2 = 0, y1 = 0, y2 = 0; for (auto& v : y) { const double in = v, o = k[0] * in + k[1] * x1 + k[2] * x2 - k[3] * y1 - k[4] * y2; x2 = x1; x1 = in; y2 = y1; y1 = o; v = (float)o; } }
    return y;
}

Buffer above6k(const Buffer& x)
{
    juce::IIRFilter f; Buffer y = x;
    for (int pass = 0; pass < 2; ++pass) { f.setCoefficients(juce::IIRCoefficients::makeHighPass(kRate, 6000.0)); f.reset(); f.processSamples(y.data(), (int)y.size()); }
    return y;
}

struct Score { double loud = 0, level = 0, peak = 0, pk95 = 0, cents = 0, gross = 0, octave = 0, rough = 0, env = 0, air = 0, clicks = 0, cons = NAN, rt = NAN, ideal = NAN, ms = 0; };

Score score(const Buffer& src, const Buffer& out, const std::vector<bool>& voiced, double st)
{
    Score r; const int n = (int)std::min(src.size(), out.size());
    // a window counts when every frame it touches is voiced
    auto sung = [&](int a, int len) { for (int f = a / kHop; f <= (a + len - 1) / kHop; ++f) if (f < 0 || f >= (int)voiced.size() || !voiced[(size_t)f]) return false; return true; };
    const auto ks = kWeighted(src), ko = kWeighted(out);
    double es = 0, eo = 0; std::vector<double> level, pk;
    for (int a = 0; a + 2048 <= n; a += 1024)
    {
        if (!sung(a, 2048)) continue;
        double s = 0, o = 0, rs = 0, ro = 0;
        for (int i = a; i < a + 2048; ++i) { s += ks[(size_t)i] * (double)ks[(size_t)i]; o += ko[(size_t)i] * (double)ko[(size_t)i]; rs += src[(size_t)i] * (double)src[(size_t)i]; ro += out[(size_t)i] * (double)out[(size_t)i]; }
        es += s; eo += o; if (rs > 1e-5) level.push_back(std::abs(db(ro) - db(rs)));
    }
    r.loud = db(eo) - db(es); r.level = median(level);
    auto top = [](const Buffer& x, int a, int b) { float p = 0; for (int i = a; i < b; ++i) p = std::max(p, std::abs(x[(size_t)i])); return (double)p; };
    r.peak = 2.0 * (db(top(out, 0, n)) - db(top(src, 0, n)));
    std::vector<double> cents, rough; int frames = 0, bad = 0, octave = 0;
    for (int a = 0; a + 4096 <= n; a += 1024)
    {
        if (!sung(a, 4096)) continue;
        const double ps = top(src, a, a + 4096);
        if (ps < 0.003) continue;
        pk.push_back(2.0 * (db(top(out, a, a + 4096)) - db(ps)));
        const auto s = yin(src.data() + a);
        if (s.hz <= 0 || s.aperiodic > 0.1) continue;
        ++frames; const auto o = yin(out.data() + a);
        const double e = o.hz > 0 ? 1200.0 * std::log2(o.hz / s.hz) - 100.0 * st : 9999.0;
        if (std::abs(e) > 100.0) { ++bad; if (o.hz > 0 && std::abs(e - 1200.0) < 150.0) ++octave; continue; }
        cents.push_back(std::abs(e)); rough.push_back(db(o.aperiodic) - db(s.aperiodic));
    }
    r.pk95 = percentile(pk, 0.95); r.cents = median(cents); r.gross = frames ? 100.0 * bad / frames : NAN; r.rough = median(rough); r.octave = frames ? 100.0 * octave / frames : NAN;
    const auto bs = bands(src, n), bo = bands(out, n); std::vector<double> ls(40), lo(40);
    for (int f = 0; f < bs.frames; ++f) if (sung(f * 512, 2048)) for (int b = 0; b < 40; ++b) { ls[(size_t)b] += bs.at(f, b); lo[(size_t)b] += bo.at(f, b); }
    double e = 0, air = 0; int ne = 0, na = 0;
    for (int b = 0; b < 40; ++b) { const double d = db(lo[(size_t)b]) - db(ls[(size_t)b]) - r.loud, hz = bandHz(b + 0.5); if (hz > 300 && hz < 10000) { e += d * d; ++ne; } else if (hz >= 10000 && hz < 16000) { air += d; ++na; } }
    r.env = std::sqrt(e / std::max(1, ne)); r.air = air / std::max(1, na);
    const auto hs = above6k(src), ho = above6k(out); constexpr int ms = 44; std::vector<double> qs, qo;
    for (int a = 0; a + ms <= n; a += ms) { double s = 0, o = 0; for (int i = a; i < a + ms; ++i) { s += hs[(size_t)i] * (double)hs[(size_t)i]; o += ho[(size_t)i] * (double)ho[(size_t)i]; } qs.push_back(s); qo.push_back(o); }
    int clicks = 0, windows = 0;
    for (int k = 20; k + 20 < (int)qs.size(); ++k)
    {
        if (!sung(k * ms, ms)) continue;
        ++windows; double local = 1e-7; for (int j = k - 20; j <= k + 20; ++j) local = std::max(local, qs[(size_t)j]);
        if (qo[(size_t)k] > 16.0 * local) ++clicks;
    }
    r.clicks = windows ? clicks * 1000.0 / windows : 0;
    // consonants: frames with sound but no pitch, against the source's (they should not change)
    double top2 = 0; for (double p : bs.power) top2 = std::max(top2, p);
    double sum = 0; long count = 0;
    for (int f = 2; f + 2 < bs.frames; ++f)
    {
        bool quiet = true; for (int g = f; g < f + 4; ++g) quiet &= g < (int)voiced.size() && !voiced[(size_t)g];
        if (!quiet) continue;
        for (int b = 12; b < 40; ++b) if (bs.at(f, b) > top2 * 1e-5) { sum += std::abs(db(bo.at(f, b)) - db(bs.at(f, b))); ++count; }
    }
    if (count > 50) r.cons = sum / (double)count;
    return r;
}

// ---------- the editor's path ----------
bool editor_times = false;   // --times: how long each step of the analysis takes
struct Editor
{
    EditorController controller{false};
    Editor() { controller.reloadInferenceModels(false); }

    std::unique_ptr<Project> analyse(const Buffer& x)
    {
        const auto file = juce::File::createTempFile(".wav");
        write(file, x);
        bool done = false;
        const auto t0 = juce::Time::getMillisecondCounterHiRes(); double before = t0; juce::String stage = "read"; std::mutex m;
        const auto mark = [&](const juce::String& next) { const std::lock_guard<std::mutex> l(m); if (!editor_times || next == stage) return; const auto now = juce::Time::getMillisecondCounterHiRes(); std::printf("  %7.0f ms  %s\n", now - before, stage.toRawUTF8()); before = now; stage = next; };
        controller.loadAudioFileAsync(file, [&](double, const juce::String& msg) { mark(msg); }, [&](const juce::AudioBuffer<float>&) { done = true; }, [&] { done = true; });
        const bool ok = waitFor([&] { return done; }, 300); mark("end"); if (editor_times) std::printf("  %7.0f ms  all, for %.0f s of sound\n", juce::Time::getMillisecondCounterHiRes() - t0, x.size() / (double)kRate);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
        file.deleteFile();
        auto* p = controller.getProject();
        return ok && p != nullptr && (!p->getNotes().empty() || p->isPolyphonic()) ? std::make_unique<Project>(*p) : nullptr;
    }

    std::vector<double> editMs, callMs;   // each edit until it is in the waveform; of that, the call itself (the window stands still)

    // One edit after another, each rendered before the next, as when notes are dragged.
    Buffer moveNotes(const Project& analysed, const std::vector<double>& moves, SynthesisEngineType engine)
    {
        auto& p = *controller.getProject();
        p = analysed;
        controller.setSynthesisEngineType(engine);
        size_t index = 0;
        for (size_t i = 0; i < p.getNotes().size(); ++i)
        {
            auto& note = p.getNotes()[i];
            if (note.isRest()) continue;
            const double st = moves[index++]; if (st == 0) continue;
            note.setMidiNote(note.getMidiNote() + (float)st); note.markDirty(); note.markSynthDirty();
            const int first = note.getStartFrame(), last = note.getEndFrame();
            PitchCurveProcessor::rebuildBaseFromNotes(p);
            p.markNoteEditDirtyRange(first, last);
            std::atomic<bool> rerun{false}; bool done = false, ok = false; double t1 = 0;
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            controller.resynthesizeIncrementalAsync(p, nullptr, [&](bool good) { ok = good; done = true; t1 = juce::Time::getMillisecondCounterHiRes(); }, rerun, true);
            const double t2 = juce::Time::getMillisecondCounterHiRes(); waitFor([&] { return done; }, 300);
            editMs.push_back(t1 - t0); callMs.push_back(t2 - t0);
            if (!ok || controller.getSynthesisEngineType() != engine) return {};
        }
        const auto& w = p.getAudioData().waveform;
        return Buffer(w.getReadPointer(0), w.getReadPointer(0) + w.getNumSamples());
    }

    Buffer move(const Project& analysed, double st, SynthesisEngineType engine, double& ms)
    {
        auto& p = *controller.getProject();
        p = analysed;
        int first = 1 << 30, last = 0;
        for (auto& note : p.getNotes())
        {
            if (note.isRest()) continue;
            note.setMidiNote(note.getMidiNote() + (float)st); note.markDirty(); note.markSynthDirty();
            first = std::min(first, note.getStartFrame()); last = std::max(last, note.getEndFrame());
        }
        PitchCurveProcessor::rebuildBaseFromNotes(p);
        p.markNoteEditDirtyRange(first, last);
        controller.setSynthesisEngineType(engine);
        std::atomic<bool> rerun{false}; bool done = false, ok = false;
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        controller.resynthesizeIncrementalAsync(p, nullptr, [&](bool good) { ok = good; done = true; }, rerun, true);
        waitFor([&] { return done; }, 300);
        ms = juce::Time::getMillisecondCounterHiRes() - t0;
        if (!ok || controller.getSynthesisEngineType() != engine) return {};
        const auto& w = p.getAudioData().waveform;
        return Buffer(w.getReadPointer(0), w.getReadPointer(0) + w.getNumSamples());
    }
};

// ---------- single notes of a phrase ----------
constexpr double kPhrase[] = { 0, 4, 0, 0, -3, 0, 7, -2, 0, 0, -5, 0, 2, 0, 0, 12, 0, -7 };
constexpr double kFew[] = { 0, 0, 3, 0, 0, 0, 0, -2, 0, 0 };   // --few: mostly untouched, as when a take is corrected

struct Phrase { std::vector<double> moved, kept, interval, reach; double dip = 0, bump = 0; int clicks = 0, joins = 0, miss = 0, unread = 0, whole = 0, holes = 0, own = 0; };

void scorePhrase(Phrase& r, const Project& analysed, const std::vector<double>& moves, const Buffer& src, const Buffer& out, const char* name, bool list)
{
    struct Span { int a, b; double st; };
    std::vector<Span> notes; const int n = (int)std::min(src.size(), out.size()); size_t index = 0;
    for (auto& note : analysed.getNotes()) { if (note.isRest()) continue; notes.push_back({ note.getStartFrame() * kHop, std::min(n, note.getEndFrame() * kHop), moves[index++] }); }
    const auto hs = above6k(src), ho = above6k(out);
    auto power = [](const Buffer& x, int a, int len) { double p = 0; for (int i = a; i < a + len; ++i) p += x[(size_t)i] * (double)x[(size_t)i]; return p / len; };
    double lastError = NAN; int lastEnd = -1;
    for (auto& note : notes)
    {
        std::vector<double> e; // the middle: windows wholly inside the note
        for (int a = note.a + 1024; a + 4096 <= std::min(n, note.b - 1024); a += 256)
        {
            const auto x = yin(src.data() + a), y = yin(out.data() + a);
            if (x.hz > 0 && x.aperiodic < 0.1) e.push_back(y.hz > 0 ? 1200.0 * std::log2(y.hz / x.hz) - 100.0 * note.st : 9999.0);
        }
        if (e.size() < 4) { lastError = NAN; ++r.unread; continue; }
        if (note.st == 0)
        {
            // the untouched note against the recording, allowing it a few ms of delay: is it the recording, or a copy?
            const int a = note.a + (note.b - note.a) * 2 / 5, len = std::min(4096, (note.b - note.a) / 5); double best = 1e300, ref = 1e-12;
            for (int i = a; i < a + len; ++i) ref += src[(size_t)i] * (double)src[(size_t)i];
            for (int lag = -400; lag <= 400; ++lag) { double d = 0; for (int i = a; i < a + len; ++i) if (i + lag >= 0 && i + lag < n) { const double v = out[(size_t)(i + lag)] - (double)src[(size_t)i]; d += v * v; } best = std::min(best, d); }
            if (best < ref * 0.003) ++r.own; // 25 dB under it
            else if (list) { double before = NAN, after = NAN; for (auto& m : notes) if (m.st != 0) { if (m.a < note.a) before = (note.a - m.b) * 1000.0 / kRate; else if (std::isnan(after)) after = (m.a - note.b) * 1000.0 / kRate; } std::printf("   untouched note at %.2f s, %d ms long, is a copy: residual %.0f dB, last edit %.0f ms before, next %.0f ms after\n", note.a / (double)kRate, (note.b - note.a) * 1000 / kRate, db(best / ref), before, after); }
            ++r.whole;
        }
        std::sort(e.begin(), e.end()); const double error = e[e.size() / 2];
        if (std::abs(error) > 50.0) { ++r.miss; if (list) std::printf("   %s: note at %.2f s moved %+.0f reads %+.0f cents off\n", name, note.a / (double)kRate, note.st, error); }
        else (note.st != 0 ? r.moved : r.kept).push_back(std::abs(error));
        if (std::isfinite(lastError) && note.a - lastEnd < kRate / 2) { const double step = std::abs(error - lastError); if (step < 100.0) r.interval.push_back(step); }
        lastError = error; lastEnd = note.b;
    }
    for (size_t i = 0; i + 1 < notes.size(); ++i)
    {
        const auto &l = notes[i], &h = notes[i + 1];
        if (l.st == h.st || h.a - l.b > kRate / 10) continue;
        ++r.joins;
        // into the untouched side: the last 5 ms that differ from the original
        for (int side = 0; side < 2; ++side)
        {
            const auto& k = side ? h : l; if (k.st != 0) continue;
            double last = 0;
            for (int d = 0; d + 220 < k.b - k.a; d += 220)
            {
                const int a = side ? k.a + d : k.b - d - 220; if (a < 0 || a + 220 > n) break;
                double diff = 0, ref = 1e-9; for (int j = a; j < a + 220; ++j) { const double v = out[(size_t)j] - (double)src[(size_t)j]; diff += v * v; ref += src[(size_t)j] * (double)src[(size_t)j]; }
                if (diff > ref * 1e-4) last = (d + 220) * 1000.0 / kRate;
            }
            r.reach.push_back(last);
        }
        double joinDip = 0; int dipAt = 0;
        const int mid = (l.b + h.a) / 2, w = kRate * 120 / 1000, len = 882; // 20 ms levels
        double top = 1e-9; for (int a = std::max(0, mid - 4 * w); a + len < std::min(n, mid + 4 * w); a += len) top = std::max(top, power(src, a, len));
        for (int a = std::max(0, mid - w); a + len < std::min(n, mid + w); a += len / 4)
        {
            const double x = power(src, a, len), y = power(out, a, len); if (std::max(x, y) < top * 1e-3) continue;
            const double d = db(y + top * 1e-4) - db(x + top * 1e-4); if (d < joinDip) { joinDip = d; dipAt = a; } r.dip = std::min(r.dip, d); r.bump = std::max(r.bump, d);
        }
        if (joinDip < -6.0)
        {
            ++r.holes;
            if (list)
            {
                std::printf("   %s: join at %.3f s (%+.0f to %+.0f), gap %d ms, level falls %.1f dB at %.3f s; 10 ms levels, original / result:", name, mid / (double)kRate, l.st, h.st, (h.a - l.b) * 1000 / kRate, joinDip, dipAt / (double)kRate);
                for (int a = dipAt - 2205; a <= dipAt + 2205; a += 441) if (a >= 0 && a + 441 < n) std::printf(" %.0f/%.0f", db(power(src, a, 441) + 1e-12), db(power(out, a, 441) + 1e-12));
                std::printf("\n");
            }
        }
        for (int a = std::max(882, mid - w); a + 44 < std::min(n - 882, mid + w); a += 44)
        {
            double local = 1e-9; for (int b = a - 880; b <= a + 836; b += 44) local = std::max(local, power(hs, b, 44));
            if (power(ho, a, 44) > 16.0 * local) { ++r.clicks; if (list) std::printf("   %s: burst at %.3f s\n", name, a / (double)kRate); }
        }
    }
}

int phraseMode(Editor& editor, const std::vector<std::pair<juce::String, Buffer>>& takes, const juce::StringArray& engines, const juce::File& keep, bool few)
{
    std::printf("%-26s %-6s %5s | %5s %5s | %5s %5s | %4s %6s | %5s %5s | %5s %5s | %5s %6s %6s %6s %5s %5s\n", "take", "engine", "notes", "moved", "worst", "kept", "worst", "miss", "unread", "intv", "worst", "reach", "worst", "joins", "dip", "bump", "clicks", "holes", "same");
    auto worst = [](const std::vector<double>& v) { double m = 0; for (double x : v) m = std::max(m, x); return m; };
    auto print = [&](const juce::String& name, const juce::String& engine, const Phrase& p) {
        std::printf("%-26s %-6s %5d | %5.1f %5.1f | %5.1f %5.1f | %4d %6d | %5.1f %5.1f | %5.0f %5.0f | %5d %+6.1f %+6.1f %6d %5d %3d/%d\n", name.substring(0, 26).toRawUTF8(), engine.toRawUTF8(), (int)(p.moved.size() + p.kept.size()) + p.miss, median(p.moved), worst(p.moved), median(p.kept), worst(p.kept), p.miss, p.unread, median(p.interval), worst(p.interval), median(p.reach), worst(p.reach), p.joins, p.dip, p.bump, p.clicks, p.holes, p.own, p.whole); std::fflush(stdout); };
    std::map<juce::String, Phrase> all;
    for (auto& [name, x] : takes)
    {
        const auto analysed = editor.analyse(x);
        if (!analysed) { std::printf("%-26s no notes found\n", name.toRawUTF8()); continue; }
        std::vector<double> moves; for (auto& note : analysed->getNotes()) if (!note.isRest()) moves.push_back(few ? kFew[moves.size() % std::size(kFew)] : kPhrase[moves.size() % std::size(kPhrase)]);
        for (auto& engine : engines)
        {
            const auto out = editor.moveNotes(*analysed, moves, engine == "psola" ? SynthesisEngineType::Psola : SynthesisEngineType::Vocoder);
            if (out.empty()) { std::printf("%-26s %-6s no render\n", name.toRawUTF8(), engine.toRawUTF8()); continue; }
            if (keep != juce::File()) write(keep.getChildFile(name.replaceCharacter('/', '_') + "_" + engine + "_phrase.wav"), out);
            if (editor_times) { auto a = editor.editMs, b = editor.callMs; std::sort(a.begin(), a.end()); std::sort(b.begin(), b.end()); if (!a.empty()) std::printf("  %s: %d edits, ms until heard: median %.0f, 90 %% %.0f, worst %.0f; window held: median %.1f, worst %.1f\n", engine.toRawUTF8(), (int)a.size(), a[a.size() / 2], a[a.size() * 9 / 10], a.back(), b[b.size() / 2], b.back()); editor.editMs.clear(); editor.callMs.clear(); }
            Phrase p; scorePhrase(p, *analysed, moves, x, out, engine.toRawUTF8(), true); print(name, engine, p);
            auto& t = all[engine]; auto add = [](auto& to, auto& from) { to.insert(to.end(), from.begin(), from.end()); };
            add(t.moved, p.moved); add(t.kept, p.kept); add(t.interval, p.interval); add(t.reach, p.reach); t.miss += p.miss; t.unread += p.unread; t.joins += p.joins; t.clicks += p.clicks; t.holes += p.holes; t.whole += p.whole; t.own += p.own; t.dip = std::min(t.dip, p.dip); t.bump = std::max(t.bump, p.bump);
        }
    }
    std::printf("\nall notes together\n"); for (auto& [engine, p] : all) print(juce::String((int)takes.size()) + " takes", engine, p);
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::StringArray files, engines{"psola", "neural"}, shifts{"-12", "-5", "5", "12"}; double seconds = 12; bool roundTrip = false, synthetic = false, phrase = false, few = false, classify = false, notes = false, swift = false, poly = false, room = false, noise = false, curve = false; juce::File keep;
    for (int i = 1; i < argc; ++i)
    {
        const juce::String a(argv[i]); const auto next = [&] { return juce::String(i + 1 < argc ? argv[++i] : ""); };
        if (a == "--engines") engines = juce::StringArray::fromTokens(next(), ",", ""); else if (a == "--shifts") shifts = juce::StringArray::fromTokens(next(), ",", "");
        else if (a == "--seconds") seconds = next().getDoubleValue(); else if (a == "--roundtrip") roundTrip = true; else if (a == "--synthetic") synthetic = true; else if (a == "--phrase") phrase = true; else if (a == "--classify") classify = true; else if (a == "--notes") { notes = true; seconds = 1.0e6; } else if (a == "--f0") { notes = curve = true; seconds = 1.0e6; } else if (a == "--swift") swift = true; else if (a == "--rmvpe") swift = false; else if (a == "--times") editor_times = true; else if (a == "--poly") poly = true; else if (a == "--room") room = true; else if (a == "--noise") noise = true; else if (a == "--few") phrase = few = true;
        else if (a == "--keep") { keep = juce::File(next()); keep.createDirectory(); } else files.add(a);
    }
    juce::String error;
    if (!OnnxRuntime::initialise(&error)) std::printf("no ONNX Runtime: %s\n", error.toRawUTF8());
    EditorController::errorDisplay = [](const juce::String& title, const juce::String& text) { std::fprintf(stderr, "%s: %s\n", title.toRawUTF8(), text.toRawUTF8()); };
    Editor editor;
    if (poly) editor.controller.setPolyphonicAnalysisEnabled(true);   // (chords as chords, as in the app)
    if (swift) editor.controller.setPitchDetectorType(PitchDetectorType::SwiftF0);   // (without RMVPE)
    struct Take { juce::String name; Buffer x; const Singer* singer = nullptr; double gain = 0; };
    std::vector<Take> takes;
    if (synthetic) for (auto& s : kSingers) { auto x = sing(s, 1.0, 0); Take t; t.name = s.name; t.gain = x.back(); x.pop_back(); t.x = std::move(x); t.singer = &s; takes.push_back(std::move(t)); }
    for (auto& f : files) { Take t; const juce::File file(f); t.name = file.getParentDirectory().getFileName().substring(0, 12) + "/" + file.getFileNameWithoutExtension(); t.x = readTake(file, seconds); if (t.x.empty()) std::printf("can't read %s\n", f.toRawUTF8()); else takes.push_back(std::move(t)); }
    if (notes)
    {
        // the notes of each whole file, for tools/quality/note_splits.py: name|start s|end s|MIDI note
        for (auto& t : takes)
        {
            if (room)                                            // a big hall
            {
                juce::Reverb hall; juce::Reverb::Parameters q; q.roomSize = 0.85f; q.damping = 0.3f; q.wetLevel = 0.33f; q.dryLevel = 0.4f; q.width = 0.0f;
                hall.setParameters(q); hall.setSampleRate(kRate);
                hall.processMono(t.x.data(), (int)t.x.size());
            }
            if (noise)                                           // steady hiss 10 dB under the voice
            {
                double e = 0; for (float v : t.x) e += (double)v * v;
                const float g = (float)std::sqrt(3.0 * e / (double)std::max<size_t>(1, t.x.size()) * 0.1); juce::Random rnd(5);
                for (float& v : t.x) v += g * (2.0f * rnd.nextFloat() - 1.0f);
            }
            const auto p = editor.analyse(t.x); std::printf("%s|take\n", t.name.toRawUTF8());
            if (p && curve)                                      // the pitch curve: name|s|Hz (0: unvoiced)
            {
                const auto& d = p->getAudioData();
                for (size_t f = 0; f < d.f0.size(); ++f)
                    std::printf("%s|%.4f|%.3f\n", t.name.toRawUTF8(), (double)f * kHop / kRate, f < d.voicedMask.size() && d.voicedMask[f] ? d.f0[f] : 0.0f);
                continue;
            }
            if (p && p->isPolyphonic()) { if (const auto take = p->getPolyphonicTake(); take && take->hasAnalysis()) for (auto& note : take->analysis->notes) std::printf("%s|%d|%d|%.3f\n", t.name.toRawUTF8(), note.startFrame, note.endFrame, note.active ? (double)note.medianMidi() : -1.0); continue; }
            if (p) for (auto& note : p->getNotes()) if (!note.isRest())
                std::printf("%s|%.4f|%.4f|%.3f\n", t.name.toRawUTF8(), note.getStartFrame() * kHop / (double)kRate, note.getEndFrame() * kHop / (double)kRate, note.getMidiNote());
        }
        return 0;
    }
    if (classify)
    {
        // which engine the app picks for a track by itself; with --keep the excerpt is written for tools/polyphonic/research/evaluate_tracks.py
        int index = 0;
        for (auto& t : takes)
        {
            const auto p = editor.analyse(t.x); const auto state = editor.controller.getProject()->getAnalysisMode();
            std::printf("%03d|%s|%s|%s|%.3f|%.3f|%d\n", index, state.mode == AnalysisMode::Vocal ? "voice" : "instrument", state.classified ? inputtype::toString(state.reason) : "not classified", t.name.toRawUTF8(), state.voiceScore, state.poly2, p ? (int)p->getNotes().size() : 0); std::fflush(stdout);
            if (keep != juce::File()) write(keep.getChildFile(juce::String(index).paddedLeft('0', 3) + ".wav"), t.x);
            ++index;
        }
        return 0;
    }
    if (phrase) { std::vector<std::pair<juce::String, Buffer>> list; for (auto& t : takes) list.push_back({ t.name, t.x }); return phraseMode(editor, list, engines, keep, few); }
    std::printf("%-26s %-6s %4s | %6s %5s | %5s %5s | %5s %5s %5s %6s | %5s %6s %6s %5s | %5s %5s | %6s\n", "take", "engine", "st", "loud", "level", "peak", "pk95", "cents", "gross", "oct", "rough", "env", "air", "clicks", "cons", "rt", "ideal", "ms");
    struct Total { std::vector<Score> all; }; std::map<std::pair<juce::String, int>, Total> totals;
    auto print = [](const juce::String& name, const juce::String& engine, double st, const Score& s) {
        std::printf("%-26s %-6s %+5.1f | %+6.2f %5.2f | %+5.1f %+5.1f | %5.1f %5.1f %5.1f %+6.2f | %5.2f %+6.2f %6.2f %5.2f | %5.2f %5.2f | %6.0f\n", name.substring(0, 26).toRawUTF8(), engine.toRawUTF8(), st, s.loud, s.level, s.peak, s.pk95, s.cents, s.gross, s.octave, s.rough, s.env, s.air, s.clicks, s.cons, s.rt, s.ideal, s.ms); std::fflush(stdout); };
    for (auto& take : takes)
    {
        const auto analysed = editor.analyse(take.x);
        if (!analysed) { std::printf("%-26s no notes found\n", take.name.toRawUTF8()); continue; }
        const auto voiced = analysed->getAudioData().voicedMask;
        if (keep != juce::File()) write(keep.getChildFile(take.name.replaceCharacter('/', '_') + "_source.wav"), take.x);
        for (auto& engine : engines) for (auto& word : shifts)
        {
            const double st = word.getDoubleValue(); const auto type = engine == "psola" ? SynthesisEngineType::Psola : SynthesisEngineType::Vocoder; double ms = 0;
            const auto out = editor.move(*analysed, st, type, ms);
            if (out.empty()) { std::printf("%-26s %-6s %+5.1f | no render\n", take.name.toRawUTF8(), engine.toRawUTF8(), st); continue; }
            auto s = score(take.x, out, voiced, st); s.ms = ms;
            if (take.singer)
            {
                auto ideal = sing(*take.singer, std::pow(2.0, st / 12.0), take.gain); ideal.pop_back();
                // the engines keep the original's loudness on purpose: compare the sound, not the level
                double a = 0, b = 0; for (float v : kWeighted(out)) a += v * (double)v; for (float v : kWeighted(ideal)) b += v * (double)v;
                for (auto& v : ideal) v *= (float)std::sqrt(a / b);
                s.ideal = distance(out, ideal);
                if (engine == engines[0]) { auto f = score(take.x, ideal, voiced, st); f.ideal = 0; print(take.name, "ideal", st, f); }
            }
            if (keep != juce::File()) write(keep.getChildFile(take.name.replaceCharacter('/', '_') + "_" + engine + "_" + word + ".wav"), out);
            if (roundTrip) if (const auto again = editor.analyse(out)) { double unused = 0; const auto back = editor.move(*again, -st, type, unused); if (!back.empty()) s.rt = distance(back, take.x); }
            print(take.name, engine, st, s); totals[{engine, (int)std::lround(st * 100)}].all.push_back(s);
        }
    }
    std::printf("\nmean over the takes\n");
    for (auto& [key, total] : totals)
    {
        Score m; auto mean = [&](double Score::*f) { double v = 0; int n = 0; for (auto& s : total.all) if (std::isfinite(s.*f)) { v += s.*f; ++n; } return n ? v / n : NAN; };
        for (auto f : { &Score::loud, &Score::level, &Score::peak, &Score::pk95, &Score::cents, &Score::gross, &Score::octave, &Score::rough, &Score::env, &Score::air, &Score::clicks, &Score::cons, &Score::rt, &Score::ideal, &Score::ms }) m.*f = mean(f);
        print(juce::String((int)total.all.size()) + " takes", key.first, key.second / 100.0, m);
    }
    return 0;
}
