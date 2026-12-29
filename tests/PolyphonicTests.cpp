// Polyphonic engine - note analysis and per-note resynthesis (Source/Audio/Polyphonic).
// Self-contained: synthetic harmonic tones, no model files, DSP-only purification.

#include "../Source/Audio/Polyphonic/PolyEngine.h"
#include "../Source/Audio/Polyphonic/PolyInternal.h"   // test 15 calls the fragment merge directly
#include "TestAssert.h"

#include <mutex>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kRate = 44100;

// A plucked-string-like tone: 1/h partials with slight inharmonicity, faster decay for higher
// partials, 5 ms attack.
void addTone(std::vector<float>& x, double f0, double start, double dur, double gain, double B = 0.0002)
{
    const int s0 = static_cast<int>(start * kRate), n = static_cast<int>(dur * kRate);
    for (int h = 1; h <= 24; ++h)
    {
        const double fh = h * f0 * std::sqrt(1.0 + B * h * h);
        if (fh > 15000.0)
            break;
        const double phase = 0.37 * h * h;
        for (int i = 0; i < n && s0 + i < static_cast<int>(x.size()); ++i)
        {
            const double t = static_cast<double>(i) / kRate;
            const double env = std::min(1.0, t / 0.005) * std::exp(-t * (0.8 + 0.15 * h)) * std::min(1.0, (dur - t) / 0.02);
            x[static_cast<size_t>(s0 + i)] += static_cast<float>(gain / h * env * std::sin(2 * kPi * fh * t + phase));
        }
    }
}

double midiToHz(double m) { return 440.0 * std::pow(2.0, (m - 69.0) / 12.0); }

// Magnitude of a sinusoid at `hz` in x[from, to) (DFT at one frequency).
double toneAmplitude(const std::vector<float>& x, double hz, int from, int to)
{
    double re = 0, im = 0, wsum = 0;
    for (int i = from; i < to; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos(2 * kPi * (i - from) / (to - from));
        re += w * x[static_cast<size_t>(i)] * std::cos(2 * kPi * hz * i / kRate);
        im += w * x[static_cast<size_t>(i)] * std::sin(2 * kPi * hz * i / kRate);
        wsum += w;
    }
    return 2.0 * std::hypot(re, im) / wsum;
}

double db(double v) { return 20.0 * std::log10(std::max(v, 1e-12)); }

struct SineFit
{
    double amplitude, residualSnr;
};

// Fit both quadratures at the requested frequency: this measures amplitude and spurious
// content without assuming the renderer's constant phase or an integer number of cycles.
SineFit fitSine(const std::vector<float>& x, double hz, double sampleRate, int from, int to)
{
    double ss = 0.0, cc = 0.0, sc = 0.0, xs = 0.0, xc = 0.0;
    for (int i = from; i < to; ++i)
    {
        const double s = std::sin(2 * kPi * hz * i / sampleRate);
        const double c = std::cos(2 * kPi * hz * i / sampleRate);
        ss += s * s;
        cc += c * c;
        sc += s * c;
        xs += x[static_cast<size_t>(i)] * s;
        xc += x[static_cast<size_t>(i)] * c;
    }
    const double det = ss * cc - sc * sc;
    const double a = (xs * cc - xc * sc) / det;
    const double b = (xc * ss - xs * sc) / det;
    double signal = 0.0, error = 0.0;
    for (int i = from; i < to; ++i)
    {
        const double fitted = a * std::sin(2 * kPi * hz * i / sampleRate)
                            + b * std::cos(2 * kPi * hz * i / sampleRate);
        signal += fitted * fitted;
        error += std::pow(x[static_cast<size_t>(i)] - fitted, 2);
    }
    return {std::hypot(a, b), 10.0 * std::log10(signal / std::max(error, 1e-30))};
}

int findNote(const polyphonic::Analysis& A, double midi)
{
    for (size_t i = 0; i < A.notes.size(); ++i)
        if (A.notes[i].active && std::fabs(A.notes[i].medianMidi() - midi) < 0.3)
            return static_cast<int>(i);
    return -1;
}

int countActive(const polyphonic::Analysis& A)
{
    int n = 0;
    for (const auto& note : A.notes)
        n += note.active ? 1 : 0;
    return n;
}

// A sustained tone with vibrato (a bowed or blown note): 1/h partials, constant level.
void addVibratoTone(std::vector<float>& x, double f0, double start, double dur, double gain, double depth = 0.01, double rate = 5.5)
{
    const int s0 = static_cast<int>(start * kRate), n = static_cast<int>(dur * kRate);
    for (int h = 1; h <= 12; ++h)
    {
        double phase = 0.37 * h * h;
        for (int i = 0; i < n && s0 + i < static_cast<int>(x.size()); ++i)
        {
            const double t = static_cast<double>(i) / kRate;
            const double env = std::min(1.0, t / 0.01) * std::min(1.0, (dur - t) / 0.03);
            x[static_cast<size_t>(s0 + i)] += static_cast<float>(gain / h * env * std::sin(phase));
            phase += 2 * kPi * h * f0 * (1.0 + depth * std::sin(2 * kPi * rate * t)) / kRate;
        }
    }
}

// Spectral SNR (dB) of y against a reference: STFT magnitudes, Hann 2048, hop 512.
double spectralSnr(const std::vector<float>& ref, const std::vector<float>& y)
{
    constexpr int N = 2048, H = 512;
    std::vector<std::complex<double>> a(N), b(N);
    const auto fft = [](std::vector<std::complex<double>>& v) {
        const int n = static_cast<int>(v.size());
        for (int i = 1, j = 0; i < n; ++i)
        {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1)
                j ^= bit;
            j ^= bit;
            if (i < j)
                std::swap(v[static_cast<size_t>(i)], v[static_cast<size_t>(j)]);
        }
        for (int len = 2; len <= n; len <<= 1)
        {
            const std::complex<double> w = std::polar(1.0, -2 * kPi / len);
            for (int i = 0; i < n; i += len)
            {
                std::complex<double> wk = 1.0;
                for (int k = 0; k < len / 2; ++k, wk *= w)
                {
                    const auto u = v[static_cast<size_t>(i + k)], t = wk * v[static_cast<size_t>(i + k + len / 2)];
                    v[static_cast<size_t>(i + k)] = u + t;
                    v[static_cast<size_t>(i + k + len / 2)] = u - t;
                }
            }
        }
    };
    double sig = 0.0, err = 0.0;
    for (size_t s = 0; s + N <= std::min(ref.size(), y.size()); s += H)
    {
        for (int i = 0; i < N; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos(2 * kPi * i / N);
            a[static_cast<size_t>(i)] = w * ref[s + static_cast<size_t>(i)];
            b[static_cast<size_t>(i)] = w * y[s + static_cast<size_t>(i)];
        }
        fft(a);
        fft(b);
        for (int k = 0; k <= N / 2; ++k)
        {
            const double ma = std::abs(a[static_cast<size_t>(k)]), mb = std::abs(b[static_cast<size_t>(k)]);
            sig += ma * ma;
            err += (ma - mb) * (ma - mb);
        }
    }
    return 10.0 * std::log10(sig / std::max(err, 1e-30));
}

double rmsDb(const std::vector<float>& y, double t0, double t1)
{
    double s = 0.0;
    for (int i = static_cast<int>(t0 * kRate); i < static_cast<int>(t1 * kRate); ++i)
        s += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)];
    return 10.0 * std::log10(s / ((t1 - t0) * kRate) + 1e-30);
}
} // namespace

int main()
{
    const auto params = polyphonic::Params::forSampleRate(kRate);

    // ---- 0. a moved note's attack: all its partials line up in one click, and still do an interval lower ----
    {
        std::vector<float> x(static_cast<size_t>(1.6 * kRate), 0.0f);
        const int on = static_cast<int>(0.4 * kRate) + 137;
        for (size_t i = static_cast<size_t>(on); i < x.size(); ++i)
        {
            const double t = (static_cast<double>(i) - on) / kRate;
            for (int h = 1; h <= 40; ++h)
                x[i] += static_cast<float>(0.02 * std::exp(-t * (2.0 + 1.5 * h)) * std::cos(2 * kPi * 110.0 * h * t));
        }
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        std::map<int, polyphonic::NoteEdit> edits;
        for (size_t i = 0; i < A.notes.size(); ++i)
            if (A.notes[i].active)
                edits[static_cast<int>(i)].semitones = -3.0f;
        CHECK(!edits.empty());
        const auto y = polyphonic::render(A, {x}, edits)[0];
        auto click = [&](const std::vector<float>& v) { double m = 0; for (int i = on - 90; i < on + 90; ++i) m = std::max(m, static_cast<double>(std::abs(v[static_cast<size_t>(i)]))); return m; };
        const double kept = 20.0 * std::log10(click(y) / click(x));
        std::printf("attack of a note moved -3 st: %.1f dB of its click\n", kept);
        CHECK(kept > -3.0);
        // and nothing of it sounds before it does
        double ahead = 0.0;
        for (int i = on - static_cast<int>(0.06 * kRate); i < on - static_cast<int>(0.004 * kRate); ++i)
            ahead = std::max(ahead, static_cast<double>(std::abs(y[static_cast<size_t>(i)])));
        std::printf("before that attack: %.1f dB under it\n", 20.0 * std::log10(click(x) / std::max(ahead, 1e-9)));
        CHECK(ahead < 1e-3 * click(x));
    }

    // ---- 1. a single tone: one note, right pitch; unedited render is the input ----
    {
        std::vector<float> x(static_cast<size_t>(1.6 * kRate), 0.0f);
        addTone(x, midiToHz(57), 0.1, 1.4, 0.3);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        std::printf("single tone: %d active notes\n", countActive(A));
        const int ni = findNote(A, 57);
        CHECK(ni >= 0);
        CHECK(countActive(A) == 1);
        CHECK(std::fabs(A.frameToSeconds(A.notes[static_cast<size_t>(ni)].startFrame) - 0.1) < 0.05);

        const auto same = polyphonic::render(A, {x}, {});
        double err = 0.0;
        for (size_t i = 0; i < x.size(); ++i)
            err = std::max(err, static_cast<double>(std::fabs(same[0][i] - x[i])));
        std::printf("identity render max error %.3g\n", err);
        CHECK(err < 1e-4);

        // pitch shift +3 semitones: the energy moves to the new fundamental
        // These checks measure plain shares (NoteEdit::takeBackground off); the default
        // with the background is covered on its own further down.
        polyphonic::NoteEdit up;
        up.takeBackground = false;
        up.semitones = 3.0f;
        const auto shifted = polyphonic::render(A, {x}, {{ni, up}})[0];
        const int a = static_cast<int>(0.3 * kRate), b = static_cast<int>(1.2 * kRate);
        const double oldF = midiToHz(57), newF = midiToHz(60);
        const double before = db(toneAmplitude(x, oldF, a, b)), afterOld = db(toneAmplitude(shifted, oldF, a, b));
        const double afterNew = db(toneAmplitude(shifted, newF, a, b));
        std::printf("shift +3: old f0 %.1f dB -> %.1f dB, new f0 %.1f dB\n", before, afterOld, afterNew);
        CHECK(afterNew > before - 2.0);
        CHECK(afterOld < before - 25.0);
        // second harmonic follows the note (no time stretching, partials stay harmonic)
        CHECK(db(toneAmplitude(shifted, 2 * newF, a, b)) > db(toneAmplitude(x, 2 * oldF, a, b)) - 3.0);

        // gain edit: -6 dB on the fundamental
        polyphonic::NoteEdit quieter;
        quieter.takeBackground = false;
        quieter.gainDb = -6.0f;
        const auto q = polyphonic::render(A, {x}, {{ni, quieter}})[0];
        const double d = db(toneAmplitude(q, oldF, a, b)) - before;
        std::printf("gain -6 dB: measured %.2f dB\n", d);
        CHECK(std::fabs(d + 6.0) < 1.0);
    }

    // ---- 2. a chord: C4 + F#4 + B4 (no shared partials below the 6th); edit one note ----
    {
        std::vector<float> x(static_cast<size_t>(2.0 * kRate), 0.0f);
        addTone(x, midiToHz(60), 0.1, 1.8, 0.25);
        addTone(x, midiToHz(66), 0.1, 1.8, 0.2);
        addTone(x, midiToHz(71), 0.1, 1.8, 0.2);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        std::printf("chord: %d active notes\n", countActive(A));
        const int c4 = findNote(A, 60), fs4 = findNote(A, 66), b4 = findNote(A, 71);
        CHECK(c4 >= 0 && fs4 >= 0 && b4 >= 0);

        const int a = static_cast<int>(0.4 * kRate), b = static_cast<int>(1.4 * kRate);
        polyphonic::NoteEdit mute;
        mute.takeBackground = false;
        mute.mute = true;
        const auto m = polyphonic::render(A, {x}, {{fs4, mute}})[0];
        const double fsBefore = db(toneAmplitude(x, midiToHz(66), a, b)), fsAfter = db(toneAmplitude(m, midiToHz(66), a, b));
        const double cBefore = db(toneAmplitude(x, midiToHz(60), a, b)), cAfter = db(toneAmplitude(m, midiToHz(60), a, b));
        std::printf("mute F#4: F#4 %.1f -> %.1f dB, C4 %.1f -> %.1f dB\n", fsBefore, fsAfter, cBefore, cAfter);
        CHECK(fsAfter < fsBefore - 20.0);
        CHECK(std::fabs(cAfter - cBefore) < 1.0);

        // "major to minor": move the middle note down a semitone, others untouched
        polyphonic::NoteEdit down;
        down.takeBackground = false;
        down.semitones = -1.0f;
        const auto e = polyphonic::render(A, {x}, {{fs4, down}})[0];
        const double fNew = db(toneAmplitude(e, midiToHz(65), a, b)), fOld = db(toneAmplitude(e, midiToHz(66), a, b));
        const double bAfter = db(toneAmplitude(e, midiToHz(71), a, b)), bBefore = db(toneAmplitude(x, midiToHz(71), a, b));
        std::printf("F#4 -> F4: F4 %.1f dB, F#4 %.1f dB, B4 %.1f -> %.1f dB\n", fNew, fOld, bBefore, bAfter);
        CHECK(fNew > fsBefore - 3.0);
        CHECK(fOld < fsBefore - 20.0);
        CHECK(std::fabs(bAfter - bBefore) < 1.0);

        // stereo: the same analysis drives both channels; an unedited channel pair is unchanged
        std::vector<float> right(x.size());
        for (size_t i = 0; i < x.size(); ++i)
            right[i] = 0.5f * x[i];
        const auto st = polyphonic::render(A, {x, right}, {{fs4, down}});
        CHECK(st.size() == 2);
        CHECK(std::fabs(db(toneAmplitude(st[1], midiToHz(65), a, b)) - (fNew - 6.02)) < 0.5);

        // solo extraction of C4 contains C4 and hardly any B4
        const auto solo = polyphonic::extractNote(A, x, c4);
        const double soloC = db(toneAmplitude(solo, midiToHz(60), a, b)), soloB = db(toneAmplitude(solo, midiToHz(71), a, b));
        std::printf("solo C4: C4 %.1f dB, B4 leakage %.1f dB\n", soloC, soloB);
        CHECK(soloC > cBefore - 1.5);
        CHECK(soloB < bBefore - 25.0);

        // a solo set: C4 and B4 together, without F#4
        const auto pair = polyphonic::extractNotes(A, {x}, {c4, b4});
        CHECK(pair.size() == 1 && pair[0].size() == x.size());
        const double pairC = db(toneAmplitude(pair[0], midiToHz(60), a, b));
        const double pairB = db(toneAmplitude(pair[0], midiToHz(71), a, b));
        const double pairFs = db(toneAmplitude(pair[0], midiToHz(66), a, b));
        std::printf("solo C4+B4: C4 %.1f dB, B4 %.1f dB, F#4 leakage %.1f dB\n", pairC, pairB, pairFs);
        CHECK(std::fabs(pairC - soloC) < 0.5);
        CHECK(pairB > bBefore - 1.5);
        CHECK(pairFs < fsBefore - 25.0);
        const auto none = polyphonic::extractNotes(A, {x, right}, {});
        CHECK(none.size() == 2 && none[1].size() == x.size());
        for (float v : none[0])
            CHECK(v == 0.0f);
    }

    // ---- 3. moving a note in time ----
    {
        std::vector<float> x(static_cast<size_t>(2.0 * kRate), 0.0f);
        addTone(x, midiToHz(64), 0.1, 0.8, 0.3);
        addTone(x, midiToHz(55), 0.1, 1.8, 0.2);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int e4 = findNote(A, 64);
        CHECK(e4 >= 0);
        polyphonic::NoteEdit later;
        later.takeBackground = false;
        later.timeOffsetSeconds = 0.5;
        const auto y = polyphonic::render(A, {x}, {{e4, later}})[0];
        const double early = db(toneAmplitude(y, midiToHz(64), static_cast<int>(0.15 * kRate), static_cast<int>(0.5 * kRate)));
        const double late = db(toneAmplitude(y, midiToHz(64), static_cast<int>(0.65 * kRate), static_cast<int>(1.0 * kRate)));
        const double orig = db(toneAmplitude(x, midiToHz(64), static_cast<int>(0.15 * kRate), static_cast<int>(0.5 * kRate)));
        std::printf("move +0.5 s: E4 early %.1f dB (was %.1f), late %.1f dB\n", early, orig, late);
        CHECK(early < orig - 20.0);
        CHECK(late > orig - 3.0);
    }

    // ---- 4. degenerate input ----
    {
        std::vector<float> silence(4096, 0.0f);
        const auto A = polyphonic::analyze(silence.data(), static_cast<int>(silence.size()), params);
        CHECK(countActive(A) == 0);
        const auto y = polyphonic::render(A, {silence}, {});
        CHECK(y.size() == 1 && y[0].size() == silence.size());
        for (float v : y[0])
            CHECK(v == 0.0f);
        const auto empty = polyphonic::analyze(nullptr, 0, params);
        CHECK(empty.notes.empty());
    }

    // ---- 5. frames no edit reaches come back exactly ----
    {
        std::vector<float> x(static_cast<size_t>(2.0 * kRate), 0.0f);
        addTone(x, midiToHz(62), 0.1, 0.4, 0.3);
        addTone(x, midiToHz(69), 1.2, 0.6, 0.3);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int d4 = findNote(A, 62);
        CHECK(d4 >= 0);
        polyphonic::NoteEdit up;
        up.takeBackground = false;
        up.semitones = 2.0f;
        const auto y = polyphonic::render(A, {x}, {{d4, up}})[0];
        double far = 0.0;
        for (size_t i = static_cast<size_t>(1.0 * kRate); i < x.size(); ++i)
            far = std::max(far, static_cast<double>(std::fabs(y[i] - x[i])));
        const int a = static_cast<int>(0.15 * kRate), b = static_cast<int>(0.45 * kRate);
        const double was = db(toneAmplitude(x, midiToHz(62), a, b));
        const double now = db(toneAmplitude(y, midiToHz(64), a, b));
        std::printf("edit elsewhere: untouched frames max error %.2e; D4 -> E4 %.1f dB (was %.1f)\n", far, now, was);
        CHECK(far < 1e-6);
        CHECK(now > was - 3.0);
    }

    // ---- 6. a repeated note at one pitch is split where its own partials rise again ----
    {
        std::vector<float> x(static_cast<size_t>(2.3 * kRate), 0.0f);
        addTone(x, midiToHz(57), 0.1, 2.0, 0.3);
        addTone(x, midiToHz(57), 1.1, 1.0, 0.3);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        std::vector<double> starts;
        for (const auto& n : A.notes)
            if (n.active && std::fabs(n.medianMidi() - 57) < 0.3)
                starts.push_back(A.frameToSeconds(n.startFrame));
        std::printf("repeated A3: %d notes at A3, starts", static_cast<int>(starts.size()));
        for (double s : starts)
            std::printf(" %.3f", s);
        std::printf(" s\n");
        CHECK(starts.size() == 2);
        CHECK(starts.size() == 2 && std::fabs(starts[0] - 0.1) < 0.05 && std::fabs(starts[1] - 1.1) < 0.05);
    }

    // ---- 7. unpitched sound is not a note and stays put when a note is muted ----
    {
        std::vector<float> x(static_cast<size_t>(1.6 * kRate), 0.0f);
        addTone(x, midiToHz(60), 0.1, 1.4, 0.3);
        uint32_t seed = 12345u;                       // a 3 ms noise burst on the attack, like a hammer
        for (int i = 0; i < static_cast<int>(0.003 * kRate); ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            x[static_cast<size_t>(0.1 * kRate) + static_cast<size_t>(i)] += 0.3f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
        }
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int c4 = findNote(A, 60);
        CHECK(c4 >= 0);
        CHECK(countActive(A) == 1);
        polyphonic::NoteEdit mute;
        mute.takeBackground = false;
        mute.mute = true;
        const auto y = polyphonic::render(A, {x}, {{c4, mute}})[0];
        // energy of the burst above the note's partials (12-18 kHz), before and after the mute
        const int a = static_cast<int>(0.09 * kRate), b = static_cast<int>(0.13 * kRate);
        std::vector<float> diff(x.size());
        for (size_t i = 0; i < x.size(); ++i)
            diff[i] = y[i] - x[i];
        double burst = 0.0, changed = 0.0;
        for (double hz = 12000.0; hz <= 18000.0; hz += 100.0)
        {
            burst += std::pow(toneAmplitude(x, hz, a, b), 2.0);
            changed += std::pow(toneAmplitude(diff, hz, a, b), 2.0);
        }
        const int c = static_cast<int>(0.4 * kRate), d = static_cast<int>(1.2 * kRate);
        const double cBefore = db(toneAmplitude(x, midiToHz(60), c, d)), cAfter = db(toneAmplitude(y, midiToHz(60), c, d));
        std::printf("mute C4 with a noise burst: C4 %.1f -> %.1f dB, burst change %.1f dB below the burst\n",
                    cBefore, cAfter, 10.0 * std::log10(burst / std::max(changed, 1e-30)));
        CHECK(cAfter < cBefore - 20.0);
        CHECK(changed < 1e-6 * burst);
    }

    // ---- 8. stretching: a note lengthened or shortened; its attack and the other note unchanged ----
    {
        std::vector<float> x(static_cast<size_t>(3.0 * kRate), 0.0f);    // room for the longer note
        addTone(x, midiToHz(57), 0.1, 1.0, 0.3);
        addTone(x, midiToHz(65), 0.1, 2.6, 0.2);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int a3 = findNote(A, 57), f4 = findNote(A, 65);
        CHECK(a3 >= 0 && f4 >= 0);
        const auto at = [&](const std::vector<float>& y, double hz, double t0, double t1) {
            return db(toneAmplitude(y, hz, static_cast<int>(t0 * kRate), static_cast<int>(t1 * kRate)));
        };
        const auto rms = [&](const std::vector<float>& y, double t0, double t1) {
            double s = 0.0;
            for (int i = static_cast<int>(t0 * kRate); i < static_cast<int>(t1 * kRate); ++i)
                s += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)];
            return 10.0 * std::log10(s / ((t1 - t0) * kRate) + 1e-30);
        };
        const double fA = midiToHz(57), fF = midiToHz(65);
        polyphonic::NoteEdit longer;
        longer.takeBackground = false;
        longer.stretch = 2.0f;
        // The tone decays (piano-like), so by default it is not slowed down but rings on at its own
        // decay rate (Params::naturalDecaySlopeDb): compare it with the same tone played longer.
        {
            const auto yNatural = polyphonic::render(A, {x}, {{a3, longer}})[0];
            std::vector<float> played(x.size(), 0.0f);
            addTone(played, fA, 0.1, 2.5, 0.3);
            std::printf("lengthen a decaying note x2: A3 at 1.3-1.7 s %.1f dB, played longer %.1f dB; attack %.2f -> %.2f dB\n",
                        at(yNatural, fA, 1.3, 1.7), at(played, fA, 1.3, 1.7), rms(x, 0.09, 0.16), rms(yNatural, 0.09, 0.16));
            CHECK(std::fabs(at(yNatural, fA, 1.3, 1.7) - at(played, fA, 1.3, 1.7)) < 2.0);
            CHECK(std::fabs(rms(yNatural, 0.09, 0.16) - rms(x, 0.09, 0.16)) < 0.5);
            CHECK(std::fabs(at(yNatural, fF, 0.3, 1.0) - at(x, fF, 0.3, 1.0)) < 0.5);
        }
        // With natural decay off the note is time-stretched after its attack.
        auto stretchedA = A;
        stretchedA.params.naturalDecaySlopeDb = 0.0f;
        const auto y = polyphonic::render(stretchedA, {x}, {{a3, longer}})[0];
        const auto map = polyphonic::stretchMap(stretchedA, a3, longer);
        // output 1.3..1.7 s plays source time tau(1.3..1.7 s)
        const double hopS = static_cast<double>(params.hop) / kRate;
        const double s0 = map.sourceFrame(1.3 / hopS) * hopS, s1 = map.sourceFrame(1.7 / hopS) * hopS;
        std::printf("stretch x2: attack %.2f -> %.2f dB; A3 at 1.3-1.7 s %.1f dB (source %.2f-%.2f s: %.1f dB, before %.1f dB); "
                    "A3 a semitone up %.1f dB; F4 %.2f -> %.2f dB\n",
                    rms(x, 0.09, 0.16), rms(y, 0.09, 0.16), at(y, fA, 1.3, 1.7), s0, s1, at(x, fA, s0, s1), at(x, fA, 1.3, 1.7),
                    at(y, fA * std::pow(2.0, 1.0 / 12.0), 1.3, 1.7), at(x, fF, 0.3, 1.0), at(y, fF, 0.3, 1.0));
        CHECK(std::fabs(rms(y, 0.09, 0.16) - rms(x, 0.09, 0.16)) < 0.5);
        CHECK(std::fabs(at(y, fA, 1.3, 1.7) - at(x, fA, s0, s1)) < 2.0);
        CHECK(at(y, fA, 1.3, 1.7) > at(x, fA, 1.3, 1.7) + 30.0);
        CHECK(at(y, fA * std::pow(2.0, 1.0 / 12.0), 1.3, 1.7) < at(y, fA, 1.3, 1.7) - 25.0);
        CHECK(std::fabs(at(y, fF, 0.3, 1.0) - at(x, fF, 0.3, 1.0)) < 0.5);

        // shortened: played as recorded up to its new end, then cut (no faster playback)
        polyphonic::NoteEdit shorter;
        shorter.takeBackground = false;
        shorter.stretch = 0.5f;
        const auto z = polyphonic::render(A, {x}, {{a3, shorter}})[0];
        const double cutEnd = polyphonic::stretchMap(A, a3, shorter).end * hopS;
        const double body = cutEnd - params.cutFadeSeconds - 0.05;   // before the fade
        std::printf("stretch x0.5: ends at %.2f s; A3 at 0.25-%.2f s %.1f dB (was %.1f), after the end %.1f dB (was %.1f); F4 %.2f -> %.2f dB\n",
                    cutEnd, body, at(z, fA, 0.25, body), at(x, fA, 0.25, body), at(z, fA, cutEnd + 0.05, cutEnd + 0.25),
                    at(x, fA, cutEnd + 0.05, cutEnd + 0.25), at(x, fF, 0.3, 1.0), at(z, fF, 0.3, 1.0));
        CHECK(std::fabs(at(z, fA, 0.25, body) - at(x, fA, 0.25, body)) < 0.5);
        CHECK(at(z, fA, cutEnd + 0.05, cutEnd + 0.25) < at(x, fA, cutEnd + 0.05, cutEnd + 0.25) - 20.0);
        CHECK(std::fabs(at(z, fF, 0.3, 1.0) - at(x, fF, 0.3, 1.0)) < 0.5);

        // shortened to 5 % of its length, which ends inside the attack: the onset stays, the rest goes
        polyphonic::NoteEdit stub;
        stub.takeBackground = false;
        stub.stretch = 0.05f;
        const auto w = polyphonic::render(A, {x}, {{a3, stub}})[0];
        const double stubEnd = polyphonic::stretchMap(A, a3, stub).end * hopS;
        const double expected = (A.notes[static_cast<size_t>(a3)].startFrame
                                 + 0.05 * (A.notes[static_cast<size_t>(a3)].endFrame - A.notes[static_cast<size_t>(a3)].startFrame)) * hopS;
        std::printf("stretch x0.05: ends at %.3f s; A3 at 0.10-0.14 s %.1f dB (was %.1f), from 0.3 s %.1f dB (was %.1f); F4 %.2f -> %.2f dB\n",
                    stubEnd, at(w, fA, 0.10, 0.14), at(x, fA, 0.10, 0.14), at(w, fA, 0.3, 1.0), at(x, fA, 0.3, 1.0),
                    at(x, fF, 0.3, 1.0), at(w, fF, 0.3, 1.0));
        CHECK(std::fabs(stubEnd - expected) < 1e-9);
        CHECK(stubEnd < polyphonic::stretchMap(A, a3, stub).anchor * hopS);
        CHECK(at(w, fA, 0.10, 0.14) > at(x, fA, 0.10, 0.14) - 6.0);
        CHECK(at(w, fA, 0.3, 1.0) < at(x, fA, 0.3, 1.0) - 20.0);
        CHECK(std::fabs(at(w, fF, 0.3, 1.0) - at(x, fF, 0.3, 1.0)) < 0.5);
    }

    // ---- 9. vibrato: partials keep their phase when they move between bins ----
    {
        // a pitch shift, against the same tone synthesised a semitone lower
        std::vector<float> x(static_cast<size_t>(2.0 * kRate), 0.0f), ref(x.size(), 0.0f);
        addVibratoTone(x, midiToHz(72), 0.1, 1.8, 0.3);
        addVibratoTone(ref, midiToHz(71), 0.1, 1.8, 0.3);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int c5 = findNote(A, 72);
        CHECK(c5 >= 0);
        polyphonic::NoteEdit down;
        down.takeBackground = false;
        down.semitones = -1.0f;
        const auto y = polyphonic::render(A, {x}, {{c5, down}})[0];
        const double shifted = spectralSnr(ref, y), untouched = spectralSnr(ref, x);
        std::printf("vibrato C5 -> B4: %.1f dB against the tone played a semitone lower (unedited %.1f dB)\n", shifted, untouched);
        CHECK(shifted > 18.0);

        // stretching keeps the level of a note whose partials wander between bins
        std::vector<float> v(static_cast<size_t>(2.5 * kRate), 0.0f);
        addVibratoTone(v, midiToHz(72), 0.1, 1.0, 0.3);
        const auto B = polyphonic::analyze(v.data(), static_cast<int>(v.size()), params);
        const int n = findNote(B, 72);
        CHECK(n >= 0);
        for (float ratio : {0.6f, 1.5f})
        {
            polyphonic::NoteEdit e;
            e.takeBackground = false;
            e.stretch = ratio;
            const auto z = polyphonic::render(B, {v}, {{n, e}})[0];
            const auto map = polyphonic::stretchMap(B, n, e);
            const double hopS = static_cast<double>(params.hop) / kRate;
            // lengthened, source 0.4-0.9 s plays later and slower; shortened, it plays as recorded up to the fade
            const double s1 = map.cuts() ? std::min(0.9, map.end * hopS - params.cutFadeSeconds - 0.05) : 0.9;
            const double t0 = map.outputFrame(0.4 / hopS) * hopS, t1 = map.outputFrame(s1 / hopS) * hopS;
            std::printf("vibrato C5 stretched x%.1f: body %.2f dB (source %.2f dB)\n", ratio, rmsDb(z, t0, t1), rmsDb(v, 0.4, s1));
            CHECK(std::fabs(rmsDb(z, t0, t1) - rmsDb(v, 0.4, s1)) < 1.0);
        }
    }

    // ---- 10. a pitch curve returning to zero keeps its accumulated phase ----
    {
        // An exact bin-centred sinusoid occupies three Hann bins. Supplying that known mask
        // isolates the renderer from pitch detection and lets us check phase, not just pitch
        // or spectral magnitude. Raising the frequency by half a cycle over 40 hops must
        // leave the original-frequency waveform inverted when the pitch offset returns to 0.
        constexpr int bin = 40, raisedFrames = 40;
        const double f = static_cast<double>(bin) * kRate / params.fftSize;
        std::vector<float> x(static_cast<size_t>(2 * kRate));
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = static_cast<float>(0.3 * std::sin(2 * kPi * f * i / kRate));
        polyphonic::Analysis A;
        A.params = params;
        A.numSamples = static_cast<int>(x.size());
        A.numFrames = 1 + (A.numSamples + params.hop - 1) / params.hop;
        A.numBins = params.fftSize / 2 + 1;
        polyphonic::Note n;
        n.endFrame = A.numFrames - 1;
        n.f0.assign(static_cast<size_t>(A.numFrames), static_cast<float>(f));
        A.notes.push_back(n);
        A.masks.resize(1);
        for (int t = 0; t < A.numFrames; ++t)
        {
            polyphonic::PartialMask pm;
            pm.frame = t;
            pm.harmonic = 1;
            pm.lo = bin - 1;
            pm.count = 3;
            pm.weightOffset = static_cast<int>(A.masks[0].weights.size());
            pm.freqHz = static_cast<float>(f);
            pm.amplitude = 0.3f;
            A.masks[0].partials.push_back(pm);
            A.masks[0].weights.insert(A.masks[0].weights.end(), 3, 1.0f);
        }
        polyphonic::NoteEdit curve;
        curve.takeBackground = false;
        curve.pitchCurve.assign(static_cast<size_t>(A.numFrames), 0.0f);
        const float offset = static_cast<float>(12.0 * std::log2(1.0 + kRate / (2.0 * raisedFrames * params.hop * f)));
        std::fill(curve.pitchCurve.begin(), curve.pitchCurve.begin() + raisedFrames, offset);
        // A second rise after the zero plateau also checks that the new offset is integrated
        // for its own duration, rather than for all the frames since the first rise ended.
        std::fill(curve.pitchCurve.begin() + 100, curve.pitchCurve.begin() + 120, offset);
        const auto y = polyphonic::render(A, {x}, {{0, curve}})[0];
        for (const auto& interval : {std::pair<int, int>{50, 90}, {140, 165}})
        {
            const double phase = interval.first == 50 ? kPi : 1.5 * kPi;
            double sig = 0.0, err = 0.0;
            for (int i = interval.first * params.hop; i < interval.second * params.hop; ++i)
            {
                const double ref = 0.3 * std::sin(2 * kPi * f * i / kRate + phase);
                sig += ref * ref;
                err += std::pow(y[static_cast<size_t>(i)] - ref, 2);
            }
            const double snr = 10.0 * std::log10(sig / std::max(err, 1e-30));
            std::printf("pitch curve zero plateau %d-%d: %.1f dB waveform SNR against continuous phase\n",
                        interval.first, interval.second, snr);
            CHECK(snr > 75.0);
        }
    }

    // ---- 11. fractional-bin shifts preserve amplitude without adding distortion ----
    for (const int sampleRate : {44100, 48000, 96000})
    {
        const auto p = polyphonic::Params::forSampleRate(sampleRate);
        constexpr int bin = 40;
        const double binHz = static_cast<double>(sampleRate) / p.fftSize;
        // The exact-bin sine has only three Hann bins, so its analytic output is independent
        // of analysis, mask estimation, and the pitch-shift implementation. A low off-bin sine
        // also catches interpolation spurs where the positive and negative spectra are close.
        for (const bool offBin : {false, true})
        {
            const double f = (offBin ? 2.8 : bin) * binHz;
            std::vector<float> left(static_cast<size_t>(sampleRate)), right(left.size());
            for (size_t i = 0; i < left.size(); ++i)
            {
                left[i] = static_cast<float>(0.3 * std::sin(2 * kPi * f * i / sampleRate + 0.37));
                right[i] = -0.375f * left[i];
            }
            polyphonic::Analysis A;
            A.params = p;
            A.numSamples = static_cast<int>(left.size());
            A.numFrames = 1 + (A.numSamples + p.hop - 1) / p.hop;
            A.numBins = p.fftSize / 2 + 1;
            polyphonic::Note n;
            n.endFrame = A.numFrames - 1;
            n.f0.assign(static_cast<size_t>(A.numFrames), static_cast<float>(f));
            A.notes.push_back(n);
            A.masks.resize(1);
            const int center = static_cast<int>(std::lround(f / binHz));
            const int lo = std::max(1, center - (offBin ? 5 : 1));
            const int hi = center + (offBin ? 5 : 1);
            for (int t = 0; t < A.numFrames; ++t)
            {
                polyphonic::PartialMask pm;
                pm.frame = t;
                pm.harmonic = 1;
                pm.lo = lo;
                pm.count = hi - lo + 1;
                pm.weightOffset = static_cast<int>(A.masks[0].weights.size());
                pm.freqHz = static_cast<float>(f);
                pm.amplitude = 0.3f;
                A.masks[0].partials.push_back(pm);
                A.masks[0].weights.insert(A.masks[0].weights.end(), static_cast<size_t>(pm.count), 1.0f);
            }
            const std::vector<double> shifts = offBin ? std::vector<double>{-1.0, 1.0}
                : std::vector<double>{-2.0, -0.51, -0.5, -0.49, 0.125, 0.49, 0.5, 0.51, 1.0, 2.5};
            for (const double shift : shifts)
            {
                polyphonic::NoteEdit edit;
                edit.takeBackground = false;
                edit.semitones = static_cast<float>(offBin ? shift : 12.0 * std::log2(1.0 + shift / bin));
                const double target = f * std::pow(2.0, static_cast<double>(edit.semitones) / 12.0);
                const auto output = polyphonic::render(A, {left, right}, {{0, edit}});
                CHECK(output.size() == 2);
                const int from = sampleRate / 5, to = 4 * sampleRate / 5;
                for (int channel = 0; channel < 2; ++channel)
                {
                    const auto fit = fitSine(output[static_cast<size_t>(channel)], target, sampleRate, from, to);
                    const double amplitudeDb = db(fit.amplitude / (channel == 0 ? 0.3 : 0.3 * 0.375));
                    std::printf("shift sine %d Hz rate, %.2f -> %.2f Hz, channel %d: %+.5f dB gain, %.1f dB residual SNR\n",
                                sampleRate, f, target, channel, amplitudeDb, fit.residualSnr);
                    CHECK(std::fabs(amplitudeDb) < 0.01);
                    CHECK(fit.residualSnr > 75.0);
                }
                double stereoError = 0.0, stereoSignal = 0.0;
                for (int i = from; i < to; ++i)
                {
                    stereoError += std::pow(output[1][static_cast<size_t>(i)] + 0.375 * output[0][static_cast<size_t>(i)], 2);
                    stereoSignal += std::pow(output[0][static_cast<size_t>(i)], 2);
                }
                CHECK(stereoError / stereoSignal < 1e-12);
            }
        }
    }

    // ---- 12. a note on its own with its edit: what the full render adds for that note ----
    {
        std::vector<float> x(static_cast<size_t>(2.4 * kRate), 0.0f);
        addTone(x, midiToHz(60), 0.1, 1.8, 0.25);
        addTone(x, midiToHz(66), 0.1, 1.8, 0.2);
        addTone(x, midiToHz(71), 0.1, 1.8, 0.2);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int c4 = findNote(A, 60), fs4 = findNote(A, 66), b4 = findNote(A, 71);
        CHECK(c4 >= 0 && fs4 >= 0 && b4 >= 0);
        const int a = static_cast<int>(0.4 * kRate), b = static_cast<int>(1.4 * kRate);
        polyphonic::NoteEdit muted;
        muted.takeBackground = false;
        muted.mute = true;
        // the span as a whole-length signal, for comparison with full renders
        auto placed = [&](const polyphonic::AudioSpan& s) {
            std::vector<float> y(x.size(), 0.0f);
            CHECK(s.channels.size() == 1 && s.start >= 0 && s.start + s.channels[0].size() <= x.size());
            std::copy(s.channels[0].begin(), s.channels[0].end(), y.begin() + s.start);
            return y;
        };
        // render(edit) - render(mute) is exactly the edited note's contribution, and nothing is
        // left out of the span
        polyphonic::NoteEdit down, warped;
        down.takeBackground = false;
        warped.takeBackground = false;
        down.semitones = -1.0f;
        warped.semitones = -1.0f;
        warped.stretch = 1.5f;
        warped.timeOffsetSeconds = 0.1;
        for (const auto& ed : { down, warped })
        {
            const auto full = polyphonic::render(A, {x}, {{fs4, ed}})[0];
            const auto without = polyphonic::render(A, {x}, {{fs4, muted}})[0];
            const auto span = polyphonic::renderNotes(A, {x}, {fs4}, {{fs4, ed}, {c4, down}});
            const auto alone = placed(span);
            double err = 0.0;
            for (size_t i = 0; i < x.size(); ++i)
                err = std::max(err, std::fabs(static_cast<double>(full[i]) - without[i] - alone[i]));
            std::printf("F#4 on its own (stretch %.1f): %.2f-%.2f s, differs from the full render's share by %.1e\n", ed.stretch,
                        span.start / static_cast<double>(kRate), (span.start + span.channels[0].size()) / static_cast<double>(kRate), err);
            CHECK(err < 1e-4);
            CHECK(span.channels[0].size() < x.size());
        }
        // the edited note alone: F4, without F#4 or the other notes
        const auto alone = placed(polyphonic::renderNotes(A, {x}, {fs4}, {{fs4, down}}));
        const double f4 = db(toneAmplitude(alone, midiToHz(65), a, b)), fs = db(toneAmplitude(alone, midiToHz(66), a, b));
        const double c = db(toneAmplitude(alone, midiToHz(60), a, b)), bb = db(toneAmplitude(alone, midiToHz(71), a, b));
        std::printf("F#4 -> F4 on its own: F4 %.1f dB, F#4 %.1f dB, C4 %.1f dB, B4 %.1f dB\n", f4, fs, c, bb);
        CHECK(f4 > db(toneAmplitude(x, midiToHz(66), a, b)) - 1.5);
        CHECK(fs < f4 - 30.0 && c < f4 - 25.0 && bb < f4 - 25.0);
        // unedited notes come out as their separated signal; other notes' edits are ignored
        const auto plain = placed(polyphonic::renderNotes(A, {x}, {c4}, {{fs4, down}}));
        const auto separated = polyphonic::extractNotes(A, {x}, {c4})[0];
        for (size_t i = 0; i < x.size(); ++i)
            CHECK(std::fabs(plain[i] - separated[i]) < 1e-6f);
        // a muted note on its own is an empty span
        const auto silent = polyphonic::renderNotes(A, {x}, {fs4}, {{fs4, muted}});
        CHECK(silent.channels.size() == 1 && silent.channels[0].empty());
    }

    // ---- 13. a note taking its background (the default): a muted note removes its part of what no
    //      note owns, a moved one takes it along, and on its own it is what the full render adds ----
    {
        // a tone whose onset comes with a noise burst (its attack), over a quiet noise floor
        std::vector<float> x(static_cast<size_t>(2.2 * kRate), 0.0f);
        uint32_t seed = 4242u;
        auto noise = [&seed]() {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
        };
        for (auto& v : x)
            v = 0.003f * noise();
        const double on = 0.4;
        const int burst = static_cast<int>(0.03 * kRate);
        for (int i = 0; i < burst; ++i)
            x[static_cast<size_t>(on * kRate) + static_cast<size_t>(i)] += 0.2f * noise() * (1.0f - static_cast<float>(i) / burst);
        addTone(x, midiToHz(64), on, 1.4, 0.25);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int e4 = findNote(A, 64);
        CHECK(e4 >= 0);
        polyphonic::NoteEdit flagOnly, ownMute, plainMove, ownMove;
        flagOnly.takeBackground = true;               // with no other change the flag changes nothing
        ownMute.mute = true;
        ownMute.takeBackground = true;
        CHECK(polyphonic::NoteEdit{}.takeBackground);  // the default, as the editor uses it
        plainMove.timeOffsetSeconds = 0.3;
        plainMove.takeBackground = false;
        ownMove = plainMove;
        ownMove.takeBackground = true;
        const auto same = polyphonic::render(A, {x}, {{e4, flagOnly}})[0];
        double err = 0.0;
        for (size_t i = 0; i < x.size(); ++i)
            err = std::max(err, std::fabs(static_cast<double>(same[i]) - x[i]));
        CHECK(err < 1e-4);

        // muting the only note with its background leaves next to nothing while it sounds
        const auto muted = polyphonic::render(A, {x}, {{e4, ownMute}})[0];
        double eIn = 0.0, eLeft = 0.0;
        for (int i = static_cast<int>((on + 0.1) * kRate); i < static_cast<int>((on + 1.3) * kRate); ++i)
        {
            eIn += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
            eLeft += static_cast<double>(muted[static_cast<size_t>(i)]) * muted[static_cast<size_t>(i)];
        }
        // moving it takes the attack along: the burst's energy above the tone's partials (9-14 kHz),
        // around the old onset and around the new one
        const auto pMoved = polyphonic::render(A, {x}, {{e4, plainMove}})[0];
        const auto oMoved = polyphonic::render(A, {x}, {{e4, ownMove}})[0];
        auto burstEnergy = [&](const std::vector<float>& y, double t) {
            double e = 0.0;
            for (double hz = 9000.0; hz < 14000.0; hz += 50.0)
                e += std::pow(toneAmplitude(y, hz, static_cast<int>((t - 0.01) * kRate), static_cast<int>((t + 0.05) * kRate)), 2.0);
            return 10.0 * std::log10(e + 1e-30);
        };
        const double orig = burstEnergy(x, on);
        const double oldPlain = burstEnergy(pMoved, on), oldOwn = burstEnergy(oMoved, on);
        const double newPlain = burstEnergy(pMoved, on + 0.3), newOwn = burstEnergy(oMoved, on + 0.3);
        std::printf("own background: muted %.1f dB re input; attack burst %.1f dB, moved 0.3 s: at the old onset %.1f (plain %.1f), at the new %.1f (plain %.1f)\n",
                    10.0 * std::log10(eLeft / eIn), orig, oldOwn, oldPlain, newOwn, newPlain);
        CHECK(10.0 * std::log10(eLeft / eIn) < -40.0);
        CHECK(oldOwn < orig - 10.0 && oldPlain > orig - 3.0);
        CHECK(std::fabs(newOwn - orig) < 3.0 && newPlain < orig - 10.0);

        // on its own it is exactly what the full render adds for it, and Solo with the background
        // is exactly what such a mute removes
        const auto span = polyphonic::renderNotes(A, {x}, {e4}, {{e4, ownMove}});
        std::vector<float> alone(x.size(), 0.0f);
        CHECK(span.channels.size() == 1 && span.start >= 0 && span.start + span.channels[0].size() <= x.size());
        std::copy(span.channels[0].begin(), span.channels[0].end(), alone.begin() + span.start);
        const auto solo = polyphonic::extractNotes(A, {x}, {e4}, nullptr, true)[0];
        double aloneErr = 0.0, soloErr = 0.0;
        for (size_t i = 0; i < x.size(); ++i)
        {
            aloneErr = std::max(aloneErr, std::fabs(static_cast<double>(oMoved[i]) - muted[i] - alone[i]));
            soloErr = std::max(soloErr, std::fabs(static_cast<double>(x[i]) - muted[i] - solo[i]));
        }
        std::printf("own background: moved note on its own differs from the full render's share by %.1e, Solo from the mute by %.1e\n",
                    aloneErr, soloErr);
        CHECK(aloneErr < 1e-4 && soloErr < 1e-4);
    }

    // ---- 14. notes starting together share what is new by their own spectra: a quiet note keeps the
    //      onset noise around its partials beside a louder note ----
    {
        std::vector<float> x(static_cast<size_t>(2.2 * kRate), 0.0f);
        uint32_t seed = 777u;
        auto uniform = [&seed]() {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<double>(seed >> 8) / 16777216.0;
        };
        // a 30 ms burst of noise around the quiet E5's fundamental, between the loud D3's 4th and 5th partials
        const double on = 0.4;
        const int burst = static_cast<int>(0.03 * kRate);
        for (double hz = 620.0; hz <= 700.0; hz += 2.0)
        {
            const double phase = 2 * kPi * uniform();
            for (int i = 0; i < burst; ++i)
                x[static_cast<size_t>(on * kRate) + static_cast<size_t>(i)] +=
                    static_cast<float>(0.06 * (1.0 - static_cast<double>(i) / burst) * std::sin(2 * kPi * hz * i / kRate + phase));
        }
        addTone(x, midiToHz(50), on, 1.4, 0.3);
        addTone(x, midiToHz(76), on, 1.4, 0.1);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int d3 = findNote(A, 50), e5 = findNote(A, 76);
        CHECK(d3 >= 0 && e5 >= 0);
        auto onsetBand = [&](const std::vector<float>& y) {
            double e = 0.0;
            for (double hz = 624.0; hz <= 696.0; hz += 4.0)
                e += std::pow(toneAmplitude(y, hz, static_cast<int>((on - 0.005) * kRate), static_cast<int>((on + 0.035) * kRate)), 2.0);
            return 10.0 * std::log10(e + 1e-30);
        };
        const double orig = onsetBand(x);
        const double quiet = onsetBand(polyphonic::extractNotes(A, {x}, {e5}, nullptr, true)[0]) - orig;
        const double loud = onsetBand(polyphonic::extractNotes(A, {x}, {d3}, nullptr, true)[0]) - orig;
        std::printf("onset shared by spectra: 620-700 Hz at the onset with the quiet E5 %.1f dB, with the loud D3 %.1f dB\n",
                    quiet, loud);
        CHECK(quiet > loud + 5.0);
    }

    // ---- 15. one note found twice stays one note; a note struck twice is two, one after the other ----
    {
        using polyphonic::detail::Candidate;
        const double hopS = static_cast<double>(params.hop) / kRate;
        const double hz = midiToHz(81);
        const auto frame = [&](double s) { return static_cast<int>(std::lround(s / hopS)); };
        const auto found = [&](double from, double to) {      // the detector's track of that pitch
            Candidate c;
            c.start = frame(from);
            c.end = frame(to);
            c.f0.assign(static_cast<size_t>(c.end - c.start + 1), static_cast<float>(hz));
            c.cents.assign(c.f0.size(), polyphonic::detail::hzToField(static_cast<float>(hz), params));
            c.strength.assign(c.f0.size(), 1.0f);
            return c;
        };
        for (int twice = 0; twice < 2; ++twice)
        {
            // beating: the level dips and swells 1.4 times a second as the note decays; struck twice:
            // the note is struck again at 1.2 s. Either is found once whole and once from 1.37 / 1.2 s.
            std::vector<float> x(static_cast<size_t>(2.4 * kRate), 0.0f);
            for (int i = static_cast<int>(0.2 * kRate); i < static_cast<int>(2.3 * kRate); ++i)
            {
                const double t = i / static_cast<double>(kRate) - 0.2;
                double a = std::exp(-t / 0.8) * (0.55 + 0.45 * std::cos(2 * kPi * 1.4 * t));
                if (twice)
                    a = t < 1.0 ? std::exp(-t / 0.5)
                                : std::exp(-(t - 1.0) / 0.5) * std::min(1.0, (t - 1.0) / 0.003) + std::exp(-t / 0.5) * std::max(0.0, 1.0 - (t - 1.0) / 0.01);
                for (int h = 1; h <= 6; ++h)
                    x[static_cast<size_t>(i)] += static_cast<float>(0.3 / h * a * std::min(1.0, t / 0.003) * std::sin(2 * kPi * hz * h * t));
            }
            polyphonic::detail::Context ctx;
            ctx.p = params;
            ctx.audio = x.data();
            ctx.numSamples = static_cast<int>(x.size());
            polyphonic::detail::analyzeSpectra(ctx, nullptr);
            const double second = twice ? 1.2 : 1.37;
            const auto notes = polyphonic::detail::mergeFragments(ctx, { found(0.2, 2.2), found(second, 2.2) });
            std::printf("%s, found twice: %zu note(s)", twice ? "struck twice" : "beating", notes.size());
            for (const auto& n : notes)
                std::printf(" %.2f-%.2f s", n.start * hopS, n.end * hopS);
            std::printf("\n");
            if (twice)
                CHECK(notes.size() == 2 && notes[0].end < notes[1].start && std::abs(notes[1].start - frame(1.2)) <= 3);
            else
                CHECK(notes.size() == 1 && notes[0].start == frame(0.2) && notes[0].end == frame(2.2));
        }
    }

    // ---- 16. a slow attack keeps its start: its partials rising within one analysis window of it is
    //      the window still sliding over the attack, not a later onset ----
    {
        std::vector<float> x(static_cast<size_t>(2.4 * kRate), 0.0f);
        addTone(x, midiToHz(60), 0.2, 2.0, 0.3);
        // G4 swelling in over 0.2 s with the C4, then held
        const int s0 = static_cast<int>(0.2 * kRate), len = static_cast<int>(2.0 * kRate);
        for (int h = 1; h <= 8; ++h)
            for (int i = 0; i < len; ++i)
            {
                const double t = static_cast<double>(i) / kRate;
                const double env = std::pow(std::min(1.0, t / 0.2), 3.0) * std::min(1.0, (2.0 - t) / 0.02);
                x[static_cast<size_t>(s0 + i)] += static_cast<float>(0.2 / h * env * std::sin(2 * kPi * h * midiToHz(67) * t + 0.37 * h * h));
            }
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int g = findNote(A, 67);
        const double start = g >= 0 ? A.frameToSeconds(A.notes[static_cast<size_t>(g)].startFrame) : -1.0;
        std::printf("slow attack: G4 starts at %.3f s (played from 0.200 s)\n", start);
        CHECK(g >= 0 && std::fabs(start - 0.2) < 0.04);
    }

    // ---- 17. a note lengthened past the end of the recording: with the input padded with
    //      silence (as the editor does), the render carries on past the old end, and the
    //      recording before the edit's reach is untouched ----
    {
        std::vector<float> x(static_cast<size_t>(1.2 * kRate), 0.0f);
        addTone(x, midiToHz(64), 0.3, 0.9, 0.3);   // rings to the end of the recording
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int e4 = findNote(A, 64);
        CHECK(e4 >= 0);
        std::vector<float> padded = x;
        padded.resize(static_cast<size_t>(2.4 * kRate), 0.0f);
        polyphonic::NoteEdit longer;
        longer.stretch = 2.0f;
        const auto y = polyphonic::render(A, {padded}, {{e4, longer}})[0];
        CHECK(y.size() == padded.size());
        const auto at = [](double t) { return static_cast<int>(t * kRate); };
        const double inside = db(toneAmplitude(x, midiToHz(64), at(0.6), at(0.9)));
        const double past = db(toneAmplitude(y, midiToHz(64), at(1.3), at(1.6)));
        double before = 0.0;
        for (int i = 0; i < at(0.2); ++i)
            before = std::max(before, static_cast<double>(std::fabs(y[static_cast<size_t>(i)] - x[static_cast<size_t>(i)])));
        std::printf("past the end: E4 %.1f dB after the old end (%.1f dB inside it), before the note max error %.2e\n",
                    past, inside, before);
        CHECK(past > inside - 20.0);
        CHECK(before < 1e-4);
    }

    // ---- 18. restore(): an analysis rebuilt from its notes (a saved project) has the same masks
    //      and renders the same as the analysis it came from ----
    {
        std::vector<float> x(static_cast<size_t>(2.5 * kRate), 0.0f);
        addTone(x, midiToHz(60), 0.2, 1.8, 0.2);
        addTone(x, midiToHz(64), 0.2, 1.8, 0.2);
        addTone(x, midiToHz(67), 0.9, 1.2, 0.2);
        addTone(x, midiToHz(48), 1.3, 1.0, 0.25);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const auto R = polyphonic::restore(x.data(), static_cast<int>(x.size()), params, A.notes);
        bool same = R.masks.size() == A.masks.size() && R.numFrames == A.numFrames && R.numBins == A.numBins;
        size_t partials = 0;
        for (size_t i = 0; same && i < A.masks.size(); ++i)
        {
            const auto& a0 = A.masks[i];
            const auto& r0 = R.masks[i];
            same = a0.partials.size() == r0.partials.size() && a0.weights == r0.weights;
            for (size_t q = 0; same && q < a0.partials.size(); ++q)
            {
                const auto& pa = a0.partials[q];
                const auto& pr = r0.partials[q];
                same = pa.frame == pr.frame && pa.harmonic == pr.harmonic && pa.lo == pr.lo && pa.count == pr.count
                       && pa.weightOffset == pr.weightOffset && pa.freqHz == pr.freqHz && pa.amplitude == pr.amplitude;
            }
            partials += a0.partials.size();
        }
        polyphonic::NoteEdit up;
        up.semitones = 2.0f;
        up.timeOffsetSeconds = 0.1;
        const int moved = findNote(A, 67);
        CHECK(moved >= 0);
        const auto ya = polyphonic::render(A, {x}, {{moved, up}})[0];
        const auto yr = polyphonic::render(R, {x}, {{moved, up}})[0];
        double err = 0.0;
        for (size_t i = 0; i < ya.size() && i < yr.size(); ++i)
            err = std::max(err, std::fabs(static_cast<double>(ya[i]) - yr[i]));
        std::printf("restore: %zu notes, %zu partials, masks %s, edited render max difference %.2e\n",
                    A.notes.size(), partials, same ? "identical" : "DIFFERENT", err);
        CHECK(same);
        CHECK(err == 0.0);
    }

    // ---- 19. re-rendering only what a change of edits reaches: the previous render with
    //          changedRange() replaced by renderRange() is exactly the new full render ----
    {
        // overlapping and separate notes over 6 s, so ranges start inside other edited notes
        std::vector<float> x(static_cast<size_t>(6.0 * kRate), 0.0f);
        const double tones[][3] = { {48, 0.1, 2.0}, {55, 0.3, 1.6}, {60, 0.8, 1.5}, {64, 1.6, 1.4},
                                    {67, 2.4, 1.2}, {72, 3.0, 1.5}, {59, 4.0, 1.4}, {62, 4.6, 1.2} };
        for (const auto& t : tones)
            addTone(x, midiToHz(t[0]), t[1], t[2], 0.15);
        std::vector<float> right(x.size());
        for (size_t i = 0; i < x.size(); ++i)
            right[i] = 0.6f * x[i];
        const std::vector<std::vector<float>> channels{x, right};
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        std::vector<int> notes;
        for (const auto& t : tones)
            if (const int ni = findNote(A, t[0]); ni >= 0)
                notes.push_back(ni);
        CHECK(notes.size() >= 6);

        std::map<int, polyphonic::NoteEdit> edits;
        auto previous = polyphonic::render(A, channels, edits);
        // the background split kept between renders must not change a single sample
        const auto cache = polyphonic::makeRenderCache();
        // renderChange(): the previous render plus the changed notes' difference, kept running
        // over all the changes (rounding may add up, but stays far below anything audible)
        auto running = previous;
        double worstChange = 0.0;
        uint32_t seed = 12345;
        auto rnd = [&seed](int n) { seed = seed * 1664525u + 1013904223u; return static_cast<int>((seed >> 8) % static_cast<uint32_t>(n)); };
        double worst = 0.0;
        long renderedSamples = 0, fullSamples = 0;
        for (int step = 0; step < 40; ++step)
        {
            auto next = edits;
            const int changes = 1 + rnd(2);
            for (int c = 0; c < changes; ++c)
            {
                const int ni = notes[static_cast<size_t>(rnd(static_cast<int>(notes.size())))];
                polyphonic::NoteEdit ed = next.count(ni) ? next[ni] : polyphonic::NoteEdit{};
                switch (rnd(8))
                {
                    case 0: ed.semitones = static_cast<float>(rnd(7) - 3); break;
                    case 1: ed.gainDb = static_cast<float>(rnd(13) - 9); break;
                    case 2: ed.mute = !ed.mute; break;
                    case 3: ed.timeOffsetSeconds = (rnd(9) - 4) * 0.037; break;
                    case 4: ed.stretch = 0.5f + 0.25f * static_cast<float>(rnd(6)); break;
                    case 5: ed.takeBackground = !ed.takeBackground; break;
                    case 6:
                        ed.pitchCurve.assign(static_cast<size_t>(40 + rnd(80)), 0.0f);
                        for (size_t k = 0; k < ed.pitchCurve.size(); ++k)
                            ed.pitchCurve[k] = 0.5f * static_cast<float>(std::sin(0.2 * static_cast<double>(k)));
                        break;
                    default: ed = polyphonic::NoteEdit{}; break;   // reset
                }
                if (ed.isIdentity() && ed.takeBackground)
                    next.erase(ni);
                else
                    next[ni] = ed;
            }
            const auto range = polyphonic::changedRange(A, { x }, edits, next);
            const auto part = polyphonic::renderRange(A, channels, next, range, nullptr, cache.get());
            auto spliced = previous;
            CHECK(part.size() == channels.size());
            for (size_t c = 0; c < part.size(); ++c)
            {
                CHECK(static_cast<int>(part[c].size()) == range.end - range.start);
                std::copy(part[c].begin(), part[c].end(), spliced[c].begin() + range.start);
            }
            const auto change = polyphonic::renderChange(A, channels, edits, next, nullptr, cache.get());
            CHECK(change.channels.size() == channels.size());
            for (size_t c = 0; c < change.channels.size(); ++c)
            {
                CHECK(change.start >= 0 && change.start + change.channels[c].size() <= running[c].size());
                CHECK(static_cast<int>(change.channels[c].size()) == range.end - range.start);
                for (size_t i = 0; i < change.channels[c].size(); ++i)
                    running[c][static_cast<size_t>(change.start) + i] += change.channels[c][i];
            }
            const auto full = polyphonic::render(A, channels, next);
            for (size_t c = 0; c < full.size(); ++c)
                for (size_t i = 0; i < full[c].size(); ++i)
                    worstChange = std::max(worstChange, std::fabs(static_cast<double>(full[c][i]) - running[c][i]));
            for (size_t c = 0; c < full.size(); ++c)
                for (size_t i = 0; i < full[c].size(); ++i)
                    worst = std::max(worst, std::fabs(static_cast<double>(full[c][i]) - spliced[c][i]));
            renderedSamples += range.end - range.start;
            fullSamples += static_cast<long>(x.size());
            previous = full;
            edits = std::move(next);
        }
        // nothing changed: nothing to render
        CHECK(polyphonic::changedRange(A, { x }, edits, edits).empty());
        // a full render through the now well-filled cache is the full render, as is one through a
        // cache made for other channels (it starts over)
        {
            const auto cached = polyphonic::render(A, channels, edits, nullptr, cache.get());
            CHECK(cached == previous);
            const auto mono = polyphonic::render(A, {x}, edits, nullptr, cache.get());
            CHECK(mono == polyphonic::render(A, {x}, edits));
            // a budget far too small for the take: frames are dropped and worked out again,
            // the output does not change and the cache stays within it
            const size_t budget = 1u << 20;
            const auto small = polyphonic::makeRenderCache(budget);
            CHECK(polyphonic::render(A, channels, edits, nullptr, small.get()) == previous);
            CHECK(polyphonic::render(A, channels, edits, nullptr, small.get()) == previous);
            std::printf("render cache: %.1f MB for the whole take, %.2f MB within a 1 MB budget\n",
                        polyphonic::renderCacheBytes(*cache) / 1048576.0, polyphonic::renderCacheBytes(*small) / 1048576.0);
            CHECK(polyphonic::renderCacheBytes(*small) <= budget);
        }
        std::printf("incremental render: 40 changes, max difference from full render %.2e, %.0f%% of the samples re-rendered\n",
                    worst, 100.0 * static_cast<double>(renderedSamples) / static_cast<double>(fullSamples));
        CHECK(worst == 0.0);
        CHECK(renderedSamples < fullSamples);
        std::printf("renderChange: 40 changes added up, max difference from full render %.2e (%.0f dB)\n",
                    worstChange, db(worstChange));
        CHECK(worstChange < 1e-5);
        CHECK(polyphonic::renderChange(A, channels, edits, edits).channels[0].empty());
    }

    // ---- 20. detect() then restore(): the notes at once, the masks later, together exactly
    //          analyze(); detect()'s levels stand in for the masks' until then ----
    {
        std::vector<float> x(static_cast<size_t>(4.0 * kRate), 0.0f);
        addTone(x, midiToHz(48), 0.1, 3.0, 0.2);
        addTone(x, midiToHz(55), 0.3, 1.5, 0.15);
        addTone(x, midiToHz(64), 0.6, 2.0, 0.12);
        addTone(x, midiToHz(67), 1.9, 1.6, 0.12);
        addTone(x, midiToHz(72), 2.4, 1.2, 0.1);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        std::vector<std::vector<float>> levels;
        float last = -1.0f;
        bool rising = true;
        const auto D = polyphonic::detect(x.data(), static_cast<int>(x.size()), params, nullptr, nullptr,
                                          [&](float v) { rising = rising && v >= last; last = v; }, &levels);
        CHECK(rising && last == 1.0f);
        CHECK(D.notes.size() == A.notes.size());
        bool sameNotes = D.notes.size() == A.notes.size();
        for (size_t i = 0; sameNotes && i < D.notes.size(); ++i)
            sameNotes = D.notes[i].startFrame == A.notes[i].startFrame && D.notes[i].endFrame == A.notes[i].endFrame
                        && D.notes[i].f0 == A.notes[i].f0 && D.notes[i].active == A.notes[i].active
                        && D.notes[i].parent == A.notes[i].parent && D.notes[i].probability == A.notes[i].probability;
        CHECK(sameNotes);
        CHECK(D.masks.size() == D.notes.size());
        for (const auto& m : D.masks)
            CHECK(m.partials.empty());
        const auto R = polyphonic::restore(x.data(), static_cast<int>(x.size()), params, D.notes);
        bool sameMasks = R.masks.size() == A.masks.size();
        for (size_t i = 0; sameMasks && i < A.masks.size(); ++i)
        {
            sameMasks = R.masks[i].weights == A.masks[i].weights && R.masks[i].partials.size() == A.masks[i].partials.size();
            for (size_t q = 0; sameMasks && q < A.masks[i].partials.size(); ++q)
            {
                const auto& a = A.masks[i].partials[q];
                const auto& r = R.masks[i].partials[q];
                sameMasks = a.frame == r.frame && a.harmonic == r.harmonic && a.lo == r.lo && a.count == r.count
                            && a.weightOffset == r.weightOffset && a.freqHz == r.freqHz && a.amplitude == r.amplitude;
            }
        }
        CHECK(sameMasks);
        // the estimated levels against the masks' (as PolyphonicTake's noteLevelsFromMasks): same
        // layout, and close where the note sounds
        CHECK(levels.size() == A.notes.size());
        double worstDb = 0.0;
        for (size_t i = 0; i < A.notes.size(); ++i)
        {
            const auto& n = A.notes[i];
            if (!n.active)
            {
                // a candidate: the level analyze() keeps for it
                CHECK(levels[i] == A.candidateLevels[i] && D.candidateLevels[i] == A.candidateLevels[i]);
                CHECK(static_cast<int>(levels[i].size()) == n.numFrames());
                continue;
            }
            CHECK(static_cast<int>(levels[i].size()) == n.numFrames());
            std::vector<double> energy(static_cast<size_t>(n.numFrames()), 0.0);
            for (const auto& pm : A.masks[i].partials)
                if (pm.frame >= n.startFrame && pm.frame <= n.endFrame)
                    energy[static_cast<size_t>(pm.frame - n.startFrame)] += static_cast<double>(pm.amplitude) * pm.amplitude;
            double sumModel = 0.0, sumEstimate = 0.0;
            for (size_t k = 0; k < energy.size(); ++k)
            {
                sumModel += std::sqrt(energy[k]);
                sumEstimate += levels[i][k];
            }
            if (sumModel > 0.0)
                worstDb = std::max(worstDb, std::fabs(db(sumEstimate / sumModel)));
        }
        std::printf("detect + restore: %zu notes and their masks identical to analyze(); estimated levels within %.1f dB of the masks'\n",
                    A.notes.size(), worstDb);
        CHECK(worstDb < 6.0);
    }

    // ---- 21. evidence delivered when needed (EvidenceSource): asked for once, the same result as
    //          passing it at the start; guided without evidence falls back to harmonic ----
    {
        std::vector<float> x(static_cast<size_t>(3.0 * kRate), 0.0f);
        addTone(x, midiToHz(52), 0.1, 2.5, 0.2);
        addTone(x, midiToHz(59), 0.4, 2.0, 0.15);
        addTone(x, midiToHz(64), 1.0, 1.5, 0.12);
        // a posteriorgram that knows the three keys (frames every 256 samples at 22.05 kHz)
        polyphonic::NoteEvidence ev;
        for (int f = 0; f < static_cast<int>(3.0 * 22050 / 256); ++f)
        {
            const float sec = static_cast<float>(f * 256.0 / 22050.0);
            ev.frameTimes.push_back(sec);
            for (int key = 0; key < 88; ++key)
            {
                const int midi = key + 21;
                const bool on = (midi == 52 && sec > 0.1f && sec < 2.6f) || (midi == 59 && sec > 0.4f && sec < 2.4f)
                                || (midi == 64 && sec > 1.0f && sec < 2.5f);
                ev.note.push_back(on ? 0.9f : 0.02f);
            }
        }
        auto same = [](const polyphonic::Analysis& a, const polyphonic::Analysis& b) {
            if (a.notes.size() != b.notes.size() || a.masks.size() != b.masks.size()
                || a.params.detectionMode != b.params.detectionMode)
                return false;
            for (size_t i = 0; i < a.notes.size(); ++i)
                if (a.notes[i].startFrame != b.notes[i].startFrame || a.notes[i].f0 != b.notes[i].f0
                    || a.notes[i].probability != b.notes[i].probability || a.notes[i].active != b.notes[i].active)
                    return false;
            for (size_t i = 0; i < a.masks.size(); ++i)
                if (a.masks[i].weights != b.masks[i].weights)
                    return false;
            return true;
        };
        for (const auto mode : { polyphonic::DetectionMode::Harmonic, polyphonic::DetectionMode::NeuralGuided })
        {
            auto pm = params;
            pm.detectionMode = mode;
            const auto direct = polyphonic::analyze(x.data(), static_cast<int>(x.size()), pm, &ev);
            int calls = 0;
            const auto lazy = polyphonic::analyze(x.data(), static_cast<int>(x.size()), pm,
                                                  polyphonic::EvidenceSource([&] { ++calls; return &ev; }));
            CHECK(calls == 1);
            CHECK(same(direct, lazy));
            CHECK(lazy.params.detectionMode == mode);
        }
        // guided, but the evidence did not come: the harmonic analysis
        auto guided = params;
        guided.detectionMode = polyphonic::DetectionMode::NeuralGuided;
        const polyphonic::NoteEvidence none;
        const auto fallback = polyphonic::analyze(x.data(), static_cast<int>(x.size()), guided,
                                                  polyphonic::EvidenceSource([&] { return &none; }));
        const auto harmonic = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        CHECK(fallback.params.detectionMode == polyphonic::DetectionMode::Harmonic);
        CHECK(same(fallback, harmonic));
        std::printf("evidence when needed: asked once, same result in both modes; guided without it = harmonic\n");
    }

    // ---- 21b. notes read from evidence with onsets: a close chord (C D Eb G and the octave), one key struck
    //           again, a slide of a semitone that stays one note, and what is only half believed kept as a candidate ----
    {
        std::vector<float> x(static_cast<size_t>(3.0 * kRate), 0.0f);
        const int chord[] = { 60, 62, 63, 67, 72 };
        for (int m : chord)
            addTone(x, midiToHz(m), 0.2, 1.2, 0.08);
        addTone(x, midiToHz(60), 1.5, 1.2, 0.1);
        polyphonic::NoteEvidence ev;
        for (int t = 0; t < 260; ++t)
        {
            const float sec = static_cast<float>(t * 256.0 / 22050.0);
            ev.frameTimes.push_back(sec);
            for (int k = 0; k < 88; ++k)
            {
                const int midi = k + 21;
                const bool first = sec >= 0.2f && sec < 1.4f && std::find(std::begin(chord), std::end(chord), midi) != std::end(chord);
                const bool again = midi == 60 && sec >= 1.4f && sec < 2.7f;
                const bool maybe = midi == 79 && sec >= 0.4f && sec < 0.8f;
                ev.note.push_back(first || again ? 0.95f : maybe ? 0.35f : 0.02f);
                const bool on = (first && sec < 0.215f) || (midi == 60 && std::fabs(sec - 1.5f) < 0.006f);
                ev.onset.push_back(on ? 0.9f : 0.02f);
            }
        }
        auto pm = params;
        pm.detectionMode = polyphonic::DetectionMode::Learned;
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), pm, &ev);
        CHECK(A.params.detectionMode == polyphonic::DetectionMode::Learned);
        int active = 0, c4 = 0;
        for (const auto& n : A.notes)
        {
            const float midi = n.medianMidi(), nearest = std::round(midi);
            if (!n.active)
            {
                CHECK(nearest == 79.0f && n.probability < pm.activationThreshold);
                continue;
            }
            ++active;
            CHECK(std::fabs(midi - nearest) < 0.06f);          // in tune, whatever sounds a semitone away
            CHECK(n.probability >= pm.activationThreshold);
            c4 += nearest == 60.0f ? 1 : 0;
        }
        CHECK(active == 6 && c4 == 2);
        // a tone halfway between two keys, with both of them lit, is one note at its real pitch
        {
            std::vector<float> between(static_cast<size_t>(2.0 * kRate), 0.0f);
            addTone(between, midiToHz(64) * std::pow(2.0, 0.5 / 12.0), 0.2, 1.5, 0.2);
            polyphonic::NoteEvidence both;
            for (int t = 0; t < 172; ++t)
            {
                const float sec = static_cast<float>(t * 256.0 / 22050.0);
                both.frameTimes.push_back(sec);
                for (int k = 0; k < 88; ++k)
                {
                    const bool on = (k == 43 || k == 44) && sec >= 0.2f && sec < 1.7f;
                    both.note.push_back(on ? 0.9f : 0.02f);
                    both.onset.push_back(on && sec < 0.215f ? 0.9f : 0.02f);
                }
            }
            const auto one = polyphonic::analyze(between.data(), static_cast<int>(between.size()), pm, &both);
            CHECK(one.notes.size() == 1 && one.notes[0].active);
            CHECK(std::fabs(one.notes[0].medianMidi() - 64.5f) < 0.08f);
        }
        // ... and when it swings from one key to the other (a tremolo arm), its curve follows all the way
        {
            const int n2 = static_cast<int>(2.4 * kRate);
            std::vector<float> swing(static_cast<size_t>(n2), 0.0f);
            double phase = 0.0;
            auto pitch = [](double t) { return 64.5 + 0.45 * std::sin(2.0 * 3.14159265358979 * 1.5 * t); };
            for (int i = 0; i < n2; ++i)
            {
                phase += 2.0 * 3.14159265358979 * midiToHz(static_cast<float>(pitch(i / static_cast<double>(kRate)))) / kRate;
                for (int h = 1; h <= 8; ++h)
                    swing[static_cast<size_t>(i)] += static_cast<float>(0.15 / h * std::sin(h * phase));
            }
            polyphonic::NoteEvidence both;
            for (int t = 0; t < 206; ++t)
            {
                both.frameTimes.push_back(static_cast<float>(t * 256.0 / 22050.0));
                for (int k = 0; k < 88; ++k)
                {
                    both.note.push_back(k == 43 || k == 44 ? 0.9f : 0.02f);
                    both.onset.push_back(0.02f);
                }
            }
            const auto one = polyphonic::analyze(swing.data(), n2, pm, &both);
            CHECK(one.notes.size() == 1);
            const auto& n = one.notes[0];
            double worst = 0.0;
            for (int t = std::max(8, n.startFrame); t < std::min(n.endFrame, 195); ++t)
                worst = std::max(worst, std::fabs(69.0 + 12.0 * std::log2(n.f0At(t) / 440.0) - pitch(t * pm.hop / static_cast<double>(kRate))));
            CHECK(worst < 0.2);
        }
        // evidence without onsets: the guided search instead
        auto noOnsets = ev;
        noOnsets.onset.clear();
        CHECK(polyphonic::analyze(x.data(), static_cast<int>(x.size()), pm, &noOnsets).params.detectionMode == polyphonic::DetectionMode::NeuralGuided);
        // learned shares: asked for every note; the model's own when the refiner declines; never more than the whole bin
        auto declined = pm;
        int asked = 0;
        std::mutex lock;
        declined.refiner = std::make_shared<const polyphonic::ShareRefiner>([&](const polyphonic::SharePatch& q, std::vector<float>&) {
            const std::lock_guard<std::mutex> hold(lock);
            ++asked;
            CHECK(q.cells() == q.mix.size() && q.frames > 0 && q.harmonics > 0);
            return false;
        });
        const auto D = polyphonic::analyze(x.data(), static_cast<int>(x.size()), declined, &ev);
        CHECK(asked >= active);
        for (size_t i = 0; i < A.masks.size(); ++i)
            CHECK(D.masks[i].weights == A.masks[i].weights);
        std::printf("evidence with onsets: %d notes of a close chord, a second stroke, one candidate; learned shares optional\n", active);
    }

    // ---- 21c. a strum whose notes all move alike is moved as one sound: in tune, nothing left at the old pitch,
    //           nothing ahead of the stroke, the rest of the recording untouched; one note moved otherwise and the
    //           stroke is notes again; changing the edit re-renders exactly ----
    {
        const int n = static_cast<int>(4.0 * kRate);
        std::vector<float> x(static_cast<size_t>(n), 0.0f);
        const int strum[] = { 52, 59, 63, 68 }, held[] = { 57, 64 };
        for (const double at : { 0.5, 1.5 })
            for (int k = 0; k < 4; ++k)
                for (int i = static_cast<int>((at + 0.008 * k) * kRate), i0 = i; i < static_cast<int>((at + 0.95) * kRate); ++i)
                {
                    const double t = (i - i0) / static_cast<double>(kRate), end = std::min(1.0, (at + 0.95 - i / static_cast<double>(kRate)) / 0.02);
                    for (int h = 1; h <= 12; ++h)
                        x[static_cast<size_t>(i)] += static_cast<float>(0.05 * end / h * std::exp(-t * (2.0 + 0.5 * h))
                                                                        * std::sin(2.0 * 3.14159265358979 * h * midiToHz(static_cast<float>(strum[k])) * t));
                }
        for (int m : held)
            addTone(x, midiToHz(static_cast<float>(m)), 2.7, 1.0, 0.1);
        polyphonic::NoteEvidence ev;
        for (int t = 0; t < 345; ++t)
        {
            const float sec = static_cast<float>(t * 256.0 / 22050.0);
            ev.frameTimes.push_back(sec);
            for (int k = 0; k < 88; ++k)
            {
                float note = 0.02f, onset = 0.02f;
                auto put = [&](int midi, float from, float to) {
                    if (k + 21 == midi && sec >= from && sec < to) { note = 0.95f; if (sec < from + 0.013f) onset = 0.9f; }
                };
                for (int m : strum) { put(m, 0.5f, 1.44f); put(m, 1.5f, 2.44f); }
                for (int m : held) put(m, 2.7f, 3.7f);
                ev.note.push_back(note);
                ev.onset.push_back(onset);
            }
        }
        auto pm = params;
        pm.detectionMode = polyphonic::DetectionMode::Learned;
        pm.bodyHold = 0.0f;                                    // each partial keeps its own level (21e has the body)
        const auto A = polyphonic::analyze(x.data(), n, pm, &ev);
        std::map<int, polyphonic::NoteEdit> all;
        for (int i = 0; i < static_cast<int>(A.notes.size()); ++i)
            if (A.notes[static_cast<size_t>(i)].active && A.notes[static_cast<size_t>(i)].startFrame * pm.hop < 2.5 * kRate)
                all[i].semitones = 4.0f;
        CHECK(all.size() == 8);
        const std::vector<std::vector<float>> in{ x, x };
        const auto up = polyphonic::render(A, in, all);
        CHECK(up[0] == up[1]);                                 // both channels alike
        // level of a partial, 0.15 to 0.4 s into a stroke
        auto level = [&](const std::vector<float>& y, double hz, double at) {
            double re = 0.0, im = 0.0, w = 0.0;
            for (int i = static_cast<int>((at + 0.15) * kRate); i < static_cast<int>((at + 0.4) * kRate); ++i)
            {
                const double u = (i - (at + 0.15) * kRate) / (0.25 * kRate), g = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * u), p = 2.0 * 3.14159265358979 * hz * i / kRate;
                re += g * y[static_cast<size_t>(i)] * std::cos(p);
                im += g * y[static_cast<size_t>(i)] * std::sin(p);
                w += g;
            }
            return 20.0 * std::log10(2.0 * std::sqrt(re * re + im * im) / w + 1e-9);
        };
        for (const double at : { 0.5, 1.5 })
            for (int k = 0; k < 4; ++k)
            {
                const double was = midiToHz(static_cast<float>(strum[k])), is = midiToHz(static_cast<float>(strum[k] + 4));
                const double off = level(up[0], is, at) - level(x, was, at);
                if (std::fabs(off) >= 1.0)
                    std::printf("string %d of the stroke at %.1f s: %.1f dB off\n", k, at, off);
                CHECK(std::fabs(off) < 1.0);
            }
        CHECK(level(up[0], midiToHz(59), 0.5) < level(x, midiToHz(59), 0.5) - 40.0);
        double ahead = 0.0, after = 0.0;
        for (int i = 0; i < static_cast<int>(0.496 * kRate); ++i)
            ahead = std::max(ahead, static_cast<double>(std::fabs(up[0][static_cast<size_t>(i)])));
        for (int i = static_cast<int>(3.0 * kRate); i < n; ++i)
            after = std::max(after, static_cast<double>(std::fabs(up[0][static_cast<size_t>(i)] - x[static_cast<size_t>(i)])));
        CHECK(ahead < 1e-6);
        CHECK(after < 1e-6);                                   // the held notes nobody moved
        // the same note by note, for comparison, is another sound: the whole move is really in use
        auto apart = A;
        apart.params.wholeNotes = 0;
        CHECK(polyphonic::render(apart, in, all) != up);
        // one note otherwise: its stroke goes note by note, the other stays one sound; the change alone gives the same
        auto one = all;
        one.begin()->second.semitones = 3.0f;
        const auto mixed = polyphonic::render(A, in, one);
        const auto range = polyphonic::changedRange(A, in, all, one);
        CHECK(range.end <= static_cast<int>(1.55 * kRate) || range.end < n);
        auto patched = up;
        const auto part = polyphonic::renderRange(A, in, one, range);
        for (size_t c = 0; c < part.size(); ++c)
            std::copy(part[c].begin(), part[c].end(), patched[c].begin() + range.start);
        CHECK(patched == mixed);
        const auto change = polyphonic::renderChange(A, in, all, one);
        double worst = 0.0;
        for (size_t i = 0; i < change.channels[0].size(); ++i)
            worst = std::max(worst, std::fabs(static_cast<double>(up[0][static_cast<size_t>(change.start) + i]) + change.channels[0][i] - mixed[0][static_cast<size_t>(change.start) + i]));
        CHECK(worst < 1e-5);
        std::printf("a strum moved as one sound: old pitch %.0f dB under, silent ahead of it, the rest untouched; change alone within %.0e\n",
                    level(up[0], midiToHz(59), 0.5) - level(x, midiToHz(59), 0.5), worst);
    }

    // ---- 21d. a run of single notes (a bass line) moved alike goes as one sound; five notes or one left out do not ----
    {
        const int line[] = { 33, 36, 38, 40, 36, 33, 31 };
        const int n = static_cast<int>(4.0 * kRate);
        std::vector<float> x(static_cast<size_t>(n), 0.0f);
        polyphonic::NoteEvidence ev;
        for (int k = 0; k < 7; ++k)
            for (int h = 1; h <= 14; ++h)
                for (int i0 = static_cast<int>((0.3 + 0.5 * k) * kRate), i = i0; i < i0 + static_cast<int>(0.48 * kRate); ++i)
                {
                    const double t = (i - i0) / static_cast<double>(kRate), end = std::min(1.0, (0.48 - t) / 0.02);
                    x[static_cast<size_t>(i)] += static_cast<float>(0.15 * end / h * std::exp(-t * 2.0) * std::sin(2.0 * 3.14159265358979 * h * midiToHz(static_cast<float>(line[k])) * t));
                }
        for (int t = 0; t < 345; ++t)
        {
            const double sec = t * 256.0 / 22050.0, at = (sec - 0.3) / 0.5;
            const int k = at < 0.0 ? -1 : static_cast<int>(at);
            ev.frameTimes.push_back(static_cast<float>(sec));
            for (int key = 0; key < 88; ++key)
            {
                const bool on = k >= 0 && k < 7 && at - k < 0.94 && key + 21 == line[k];
                ev.note.push_back(on ? 0.95f : 0.02f);
                ev.onset.push_back(on && at - k < 0.03 ? 0.9f : 0.02f);
            }
        }
        auto pm = params;
        pm.detectionMode = polyphonic::DetectionMode::Learned;
        const auto A = polyphonic::analyze(x.data(), n, pm, &ev);
        std::vector<int> found;
        for (int i = 0; i < static_cast<int>(A.notes.size()); ++i)
            if (A.notes[static_cast<size_t>(i)].active)
                found.push_back(i);
        std::sort(found.begin(), found.end(), [&](int a, int b) { return A.notes[static_cast<size_t>(a)].startFrame < A.notes[static_cast<size_t>(b)].startFrame; });
        CHECK(found.size() == 7);
        auto apart = A;
        apart.params.wholeRun = 1000;
        apart.params.wholeRise = 0.0;
        auto runs = A;
        runs.params.wholeRise = 0.0;
        const std::vector<std::vector<float>> in{ x };
        std::map<int, polyphonic::NoteEdit> all;
        for (int i : found)
            all[i].semitones = -4.0f;
        auto five = all;
        five.erase(found[5]);
        five.erase(found[6]);
        auto gap = all;
        gap.erase(found[3]);
        CHECK(polyphonic::render(A, in, all) != polyphonic::render(apart, in, all));
        CHECK(polyphonic::render(runs, in, five) == polyphonic::render(apart, in, five));
        CHECK(polyphonic::render(runs, in, gap) == polyphonic::render(apart, in, gap));
        // these start out of silence, so even one of them is moved as one sound
        std::map<int, polyphonic::NoteEdit> alone;
        alone[found[3]].semitones = -4.0f;
        CHECK(polyphonic::render(A, in, alone) != polyphonic::render(apart, in, alone));
        std::printf("a line of 7 notes moved as one sound, 5 of them note by note; one alone out of silence as one sound\n");
    }

    // ---- 21f. fades and attack speed: on one note of a chord, and on a strum moved as one sound ----
    {
        const int n = static_cast<int>(3.0 * kRate);
        std::vector<float> x(static_cast<size_t>(n), 0.0f);
        const int chord[] = { 48, 55, 64 };
        polyphonic::NoteEvidence ev;
        for (int m : chord)
        {
            for (int h = 1; h <= 10; ++h)
                for (int i = static_cast<int>(0.5 * kRate); i < static_cast<int>(2.5 * kRate); ++i)
                    x[static_cast<size_t>(i)] += static_cast<float>(0.1 / h * std::min({ 1.0, (i - 0.5 * kRate) / 100.0, (2.5 * kRate - i) / 800.0 })
                                                                    * std::sin(2.0 * 3.14159265358979 * h * midiToHz(static_cast<float>(m)) * i / kRate));
        }
        const auto A = polyphonic::analyze(x.data(), n, params);
        int high = -1;
        for (int i = 0; i < static_cast<int>(A.notes.size()); ++i)
            if (A.notes[static_cast<size_t>(i)].active && std::fabs(A.notes[static_cast<size_t>(i)].medianMidi() - 64.0f) < 0.5f)
                high = i;
        CHECK(high >= 0);
        const std::vector<std::vector<float>> in{ x };
        auto level = [&](const std::vector<float>& y, double hz, double from, double to) {
            double re = 0.0, im = 0.0;
            const int a = static_cast<int>(from * kRate), b = static_cast<int>(to * kRate);
            for (int i = a; i < b; ++i)
            {
                const double p = 2.0 * 3.14159265358979 * hz * i / kRate, g = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * (i - a) / (b - a));
                re += g * y[static_cast<size_t>(i)] * std::cos(p);
                im += g * y[static_cast<size_t>(i)] * std::sin(p);
            }
            return 20.0 * std::log10(std::sqrt(re * re + im * im) / (b - a) + 1e-9);
        };
        std::map<int, polyphonic::NoteEdit> one;
        one[high].shape.fadeOut = 1.0f;
        CHECK(!one[high].isIdentity());
        const auto faded = polyphonic::render(A, in, one);
        const double e4 = midiToHz(64), c3 = midiToHz(48);
        CHECK(std::fabs(level(faded[0], e4, 0.8, 1.2) - level(x, e4, 0.8, 1.2)) < 0.5);
        CHECK(std::fabs(level(faded[0], e4, 1.85, 2.15) - level(x, e4, 1.85, 2.15) + 6.0) < 1.5);   // half way
        CHECK(level(faded[0], e4, 2.3, 2.5) < level(x, e4, 2.3, 2.5) - 15.0);
        for (const double at : { 0.8, 1.8, 2.2 })
            CHECK(std::fabs(level(faded[0], c3, at, at + 0.3) - level(x, c3, at, at + 0.3)) < 0.5);
        one[high].shape = { 0.0f, 0.0f, 1.0f };
        const auto sharp = polyphonic::extractNotes(A, in, { high });
        const auto louder = polyphonic::renderNotes(A, in, { high }, one);
        double before = 0.0, now = 0.0;
        for (int i = static_cast<int>(0.503 * kRate); i < static_cast<int>(0.509 * kRate); ++i)
        {
            before = std::max(before, static_cast<double>(std::fabs(sharp[0][static_cast<size_t>(i)])));
            now = std::max(now, static_cast<double>(std::fabs(louder.channels[0][static_cast<size_t>(i - louder.start)])));
        }
        CHECK(now > 2.0 * before);
        // all of it moved and faded in: one sound (every note alike), silent at its attack, whole after the fade
        std::map<int, polyphonic::NoteEdit> all;
        for (int i = 0; i < static_cast<int>(A.notes.size()); ++i)
            if (A.notes[static_cast<size_t>(i)].active)
            {
                all[i].semitones = 2.0f;
                all[i].shape.fadeIn = 0.5f;
            }
        const auto swell = polyphonic::render(A, in, all);
        all.begin()->second.shape = {};
        double start = 0.0, whole = 0.0;
        for (int i = static_cast<int>(0.4 * kRate); i < static_cast<int>(0.53 * kRate); ++i)
        {
            start = std::max(start, static_cast<double>(std::fabs(swell[0][static_cast<size_t>(i)])));
            whole = std::max(whole, static_cast<double>(std::fabs(x[static_cast<size_t>(i)])));
        }
        std::printf("fades: a chord swelling in starts at %.3f of its level\n", start / whole);
        CHECK(start < 0.05 * whole);
        CHECK(std::fabs(level(swell[0], midiToHz(66), 1.2, 1.8) - level(x, e4, 1.2, 1.8)) < 2.0);
    }

    // ---- 21g. the percussive mode: hits to the millisecond, an untouched take the recording itself, and hits moved, turned
    //           down, deleted and pasted without a gap, a click or a trace elsewhere ----
    {
        const int n = static_cast<int>(3.0 * kRate);
        std::vector<float> x(static_cast<size_t>(n), 0.0f);
        const double at[] = { 0.25, 0.5, 0.76, 1.0, 1.24, 1.5, 1.75, 2.0 };
        std::uint32_t seed = 7;
        for (int k = 0; k < 8; ++k)
            for (int i = static_cast<int>(at[k] * kRate); i < n; ++i)
            {
                const double t = (i - at[k] * kRate) / kRate;
                seed = seed * 1664525u + 1013904223u;
                const double noise = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
                x[static_cast<size_t>(i)] += static_cast<float>(k % 4 == 0 ? 0.5 * std::exp(-t * 14.0) * std::sin(2.0 * 3.14159265358979 * (55.0 * t + 2.0 * (1.0 - std::exp(-t * 40.0))))
                                                                          : (k % 4 == 2 ? 0.3 * std::exp(-t * 18.0) : 0.06 * std::exp(-t * 40.0)) * noise);
            }
        auto pm = params;
        pm.detectionMode = polyphonic::DetectionMode::Percussive;
        const auto A = polyphonic::analyze(x.data(), n, pm);
        CHECK(A.notes.size() == 8);
        for (int k = 0; k < 8; ++k)
            CHECK(std::fabs(A.notes[static_cast<size_t>(k)].energy / kRate - at[k]) < 0.0025);
        CHECK(A.notes[0].medianMidi() < 50.0f && A.notes[1].medianMidi() > 65.0f && A.notes[0].medianMidi() == A.notes[4].medianMidi());
        const std::vector<std::vector<float>> in{ x, x };
        CHECK(polyphonic::render(A, in, {}) == in);
        const auto again = polyphonic::restore(x.data(), n, pm, A.notes);
        CHECK(again.notes.size() == 8 && again.masks[3].partials.size() == A.masks[3].partials.size());

        std::map<int, polyphonic::NoteEdit> edits;
        edits[2].timeOffsetSeconds = -0.01;                    // the late one on the beat
        edits[4].timeOffsetSeconds = 0.01;                     // the early one: the hit before it rings on into the gap
        edits[6].gainDb = -6.0f;
        const auto y = polyphonic::render(A, in, edits);
        CHECK(y[0] == y[1]);
        const int s2 = static_cast<int>(A.notes[2].energy), s4 = static_cast<int>(A.notes[4].energy), s6 = static_cast<int>(A.notes[6].energy), d = static_cast<int>(std::lround(0.01 * kRate));
        for (int i = 0; i < 3000; ++i)
        {
            CHECK(y[0][static_cast<size_t>(s2 - d + i)] == x[static_cast<size_t>(s2 + i)]);
            CHECK(y[0][static_cast<size_t>(s4 + d + i)] == x[static_cast<size_t>(s4 + i)]);
            CHECK(std::fabs(y[0][static_cast<size_t>(s6 + i)] - 0.5011872f * x[static_cast<size_t>(s6 + i)]) < 1e-6f);
        }
        for (int i = 0; i < static_cast<int>(0.7 * kRate); ++i)
            CHECK(y[0][static_cast<size_t>(i)] == x[static_cast<size_t>(i)]);
        // a part and a change are the whole's
        const auto range = polyphonic::changedRange(A, in, {}, edits);
        CHECK(range.start > static_cast<int>(0.49 * kRate) && range.start < s2 && range.end <= static_cast<int>(2.0 * kRate) + 5);
        const auto part = polyphonic::renderRange(A, in, edits, range);
        const auto change = polyphonic::renderChange(A, in, {}, edits);
        for (int i = range.start; i < range.end; ++i)
        {
            CHECK(part[0][static_cast<size_t>(i - range.start)] == y[0][static_cast<size_t>(i)]);
            CHECK(std::fabs(x[static_cast<size_t>(i)] + change.channels[0][static_cast<size_t>(i - change.start)] - y[0][static_cast<size_t>(i)]) < 1e-6f);
        }
        // deleted: silence there; pasted: on top of what is there
        std::map<int, polyphonic::NoteEdit> other;
        other[0].mute = true;
        other[polyphonic::kFirstCopyKey].copyOf = 2;
        other[polyphonic::kFirstCopyKey].timeOffsetSeconds = 1.64;       // 0.76 -> 2.4 s
        const auto z = polyphonic::render(A, in, other);
        for (int i = static_cast<int>(0.26 * kRate); i < static_cast<int>(0.49 * kRate); ++i)
            CHECK(z[0][static_cast<size_t>(i)] == 0.0f);
        const int paste = s2 + static_cast<int>(std::lround(1.64 * kRate));
        for (int i = 0; i < 2000; ++i)
            CHECK(std::fabs(z[0][static_cast<size_t>(paste + i)] - x[static_cast<size_t>(paste + i)] - x[static_cast<size_t>(s2 + i)]) < 1e-6f);
        // re-pitched, a kick keeps its length and its attack
        std::map<int, polyphonic::NoteEdit> up;
        up[0].semitones = 3.0f;
        const auto w = polyphonic::render(A, in, up);
        CHECK(w[0] != x);
        for (int i = static_cast<int>(0.5 * kRate); i < n; ++i)
            CHECK(w[0][static_cast<size_t>(i)] == x[static_cast<size_t>(i)]);
        // the soft start of a hit goes with it: nothing of it stays behind where it was, before the moved attack
        {
            std::vector<float> soft(static_cast<size_t>(n), 0.0f);
            const int s0 = static_cast<int>(1.0 * kRate), pre = static_cast<int>(0.004 * kRate);
            for (int i = s0 - pre; i < n; ++i)
                soft[static_cast<size_t>(i)] = static_cast<float>((i < s0 ? 0.03 : 0.5 * std::exp(-(i - s0) / (0.03 * kRate))) * std::sin(2.0 * 3.14159265358979 * 700.0 * (i - s0) / kRate));
            for (int i = static_cast<int>(0.4 * kRate); i < static_cast<int>(0.6 * kRate); ++i)
                soft[static_cast<size_t>(i)] += static_cast<float>(0.4 * std::exp(-(i - 0.4 * kRate) / (0.01 * kRate)) * std::sin(0.13 * i));
            const auto S = polyphonic::analyze(soft.data(), n, pm);
            CHECK(S.notes.size() == 2);
            std::map<int, polyphonic::NoteEdit> later;
            later[1].timeOffsetSeconds = 0.015;
            const auto v = polyphonic::render(S, { soft }, later);
            const int to = static_cast<int>(S.notes[1].energy + 0.0095 * kRate);
            for (int i = s0 - 2 * pre; i < to; ++i)
                CHECK(std::fabs(v[0][static_cast<size_t>(i)]) < 0.003f);
        }
        std::printf("percussive: 8 hits found, moved, turned down, deleted and pasted; nothing else touched\n");
    }

    // ---- 21e. the body: a formant move changes the tone and not the pitch, note by note and as one sound alike; a held body
    //           keeps its peak where it is; the level stays; nothing else changes ----
    {
        const int n = static_cast<int>(3.0 * kRate);
        std::vector<float> x(static_cast<size_t>(n), 0.0f);
        const int chord[] = { 48, 52, 55, 60 };
        for (int m : chord)
            for (int h = 1; h <= 40; ++h)
            {
                const double f = h * midiToHz(static_cast<float>(m));
                if (f > 9000.0) break;
                const double peak = std::log2(f / 900.0) / 0.5;          // the body: a broad peak at 900 Hz
                const double a = 0.05 * (0.05 + std::exp(-0.5 * peak * peak));
                for (int i = static_cast<int>(0.5 * kRate); i < static_cast<int>(2.0 * kRate); ++i)
                    x[static_cast<size_t>(i)] += static_cast<float>(a * std::min({ 1.0, (i - 0.5 * kRate) / 200.0, (2.0 * kRate - i) / 800.0 })
                                                                    * std::sin(2.0 * 3.14159265358979 * f * i / kRate + 0.7 * h));
            }
        polyphonic::NoteEvidence ev;
        for (int t = 0; t < 258; ++t)
        {
            const double sec = t * 256.0 / 22050.0;
            ev.frameTimes.push_back(static_cast<float>(sec));
            for (int k = 0; k < 88; ++k)
            {
                const bool on = sec >= 0.5 && sec < 1.98 && std::find(std::begin(chord), std::end(chord), k + 21) != std::end(chord);
                ev.note.push_back(on ? 0.95f : 0.02f);
                ev.onset.push_back(on && sec < 0.515 ? 0.9f : 0.02f);
            }
        }
        auto pm = params;
        pm.detectionMode = polyphonic::DetectionMode::Learned;
        const auto A = polyphonic::analyze(x.data(), n, pm, &ev);
        CHECK(!A.body.empty());
        auto edit = [&](float semis, float formant) {
            std::map<int, polyphonic::NoteEdit> e;
            for (int i = 0; i < static_cast<int>(A.notes.size()); ++i)
                if (A.notes[static_cast<size_t>(i)].active)
                {
                    e[i].semitones = semis;
                    e[i].formant = formant;
                }
            return e;
        };
        CHECK(edit(0.0f, 0.0f).begin()->second.isIdentity() && !edit(0.0f, 3.0f).begin()->second.isIdentity());
        // energy around f, and the tone's centre (octaves) and level
        auto centre = [&](const std::vector<float>& y, double& level) {
            polyphonic::RealFFT fft(32768);
            std::vector<std::complex<float>> s(16385);
            fft.forward(y.data() + static_cast<int>(0.9 * kRate), s.data());
            double sum = 0.0, at = 0.0;
            for (int k = 60; k < 7000; ++k)
            {
                sum += std::norm(s[static_cast<size_t>(k)]);
                at += std::norm(s[static_cast<size_t>(k)]) * std::log2(k * kRate / 32768.0);
            }
            level = 10.0 * std::log10(sum + 1e-12);
            return at / sum;
        };
        const std::vector<std::vector<float>> in{ x };
        double l0 = 0.0, l = 0.0;
        const double c0 = centre(x, l0);
        for (const int whole : { 3, 0 })
        {
            auto B = A;
            B.params.wholeNotes = whole;
            if (whole == 0) B.params.wholeRun = 1000;
            const auto up = polyphonic::render(B, in, edit(0.0f, 5.0f))[0];
            const double cu = centre(up, l);
            CHECK(cu - c0 > 0.15 && cu - c0 < 0.6);
            CHECK(std::fabs(l - l0) < 1.5);
            const double cd = centre(polyphonic::render(B, in, edit(0.0f, -5.0f))[0], l);
            CHECK(c0 - cd > 0.15 && c0 - cd < 0.6);
            // moved down a fourth: the tone falls less with the body held than without
            B.params.bodyHold = 0.0f;
            const double plain = c0 - centre(polyphonic::render(B, in, edit(-5.0f, 0.0f))[0], l);
            B.params.bodyHold = 0.5f;
            const double held = c0 - centre(polyphonic::render(B, in, edit(-5.0f, 0.0f))[0], l);
            CHECK(std::fabs(plain - 5.0 / 12.0) < 0.06);
            CHECK(held < plain * 0.85 && held > plain * 0.3);
            CHECK(std::fabs(l - l0) < 1.5);
            double before = 0.0;
            for (int i = 0; i < static_cast<int>(0.45 * kRate); ++i)
                before = std::max(before, static_cast<double>(std::fabs(up[static_cast<size_t>(i)] - x[static_cast<size_t>(i)])));
            CHECK(before < 1e-5);
            // the change alone gives the same
            const auto a = edit(-5.0f, 0.0f), b = edit(-5.0f, 2.0f);
            const auto first = polyphonic::render(B, in, a), then = polyphonic::render(B, in, b);
            const auto change = polyphonic::renderChange(B, in, a, b);
            double worst = 0.0;
            for (size_t i = 0; i < change.channels[0].size(); ++i)
                worst = std::max(worst, std::fabs(static_cast<double>(first[0][static_cast<size_t>(change.start) + i]) + change.channels[0][i] - then[0][static_cast<size_t>(change.start) + i]));
            CHECK(worst < 1e-5);
            std::printf("body, %s: a fourth down the tone falls %.2f octaves held, %.2f with the notes; formant +5 raises it %.2f\n", whole ? "as one sound" : "note by note", held, plain, cu - c0);
        }
    }

    // ---- 22. note assignment: restore() takes any active set and rescaled pitches (the
    //          editor's Note Assignment Mode). Notes keep their order, a deactivated note
    //          gets no masks and stays in the recording, a note moved to its octave gets
    //          masks on the partials it shares, and edits keyed by index still apply ----
    {
        std::vector<float> x(static_cast<size_t>(3.0 * kRate), 0.0f);
        addTone(x, midiToHz(48), 0.1, 2.6, 0.2);
        addTone(x, midiToHz(55), 0.3, 2.2, 0.15);
        addTone(x, midiToHz(64), 0.5, 2.0, 0.12);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int c3 = findNote(A, 48), g3 = findNote(A, 55), e4 = findNote(A, 64);
        CHECK(c3 >= 0 && g3 >= 0 && e4 >= 0);

        // the note assignment slider's ball at the analysis's own threshold gives back the
        // detection: every active note (merged ones carry their pieces' highest probability) is
        // at or above it, every candidate below it
        {
            const float threshold = params.activationThresholdFor(A.params.detectionMode);
            bool same = true;
            for (const auto& n : A.notes)
                same = same && (n.probability >= threshold) == n.active;
            CHECK(same);
        }

        // G3 deactivated: no masks; the others keep theirs in place
        auto notes = A.notes;
        notes[static_cast<size_t>(g3)].active = false;
        const auto R = polyphonic::restore(x.data(), static_cast<int>(x.size()), params, notes);
        CHECK(R.notes.size() == A.notes.size());
        CHECK(R.masks[static_cast<size_t>(g3)].partials.empty());
        CHECK(!R.masks[static_cast<size_t>(c3)].partials.empty() && !R.masks[static_cast<size_t>(e4)].partials.empty());
        // ... and, as a candidate, a level of its own from the spectral peaks: where it sounds,
        // within a few dB of its masks' level as a note
        {
            const auto& level = R.candidateLevels[static_cast<size_t>(g3)];
            const auto& n = A.notes[static_cast<size_t>(g3)];
            CHECK(static_cast<int>(level.size()) == n.numFrames());
            CHECK(R.candidateLevels[static_cast<size_t>(c3)].empty());
            std::vector<double> energy(level.size(), 0.0);
            for (const auto& pm : A.masks[static_cast<size_t>(g3)].partials)
                if (pm.frame >= n.startFrame && pm.frame <= n.endFrame)
                    energy[static_cast<size_t>(pm.frame - n.startFrame)] += static_cast<double>(pm.amplitude) * pm.amplitude;
            double model = 0.0, estimate = 0.0;
            for (size_t k = 0; k < level.size(); ++k)
            {
                model += std::sqrt(energy[k]);
                estimate += level[k];
            }
            std::printf("assignment: deactivated G3's estimated level %.1f dB from its masks'\n", db(estimate / model));
            CHECK(std::fabs(db(estimate / model)) < 6.0);
        }
        // muting every active note leaves the deactivated one sounding: nothing owns it now
        std::map<int, polyphonic::NoteEdit> muteAll;
        for (size_t i = 0; i < R.notes.size(); ++i)
            if (R.notes[i].active)
            {
                polyphonic::NoteEdit m;
                m.mute = true;
                m.takeBackground = false;
                muteAll[static_cast<int>(i)] = m;
            }
        const auto left = polyphonic::render(R, {x}, muteAll)[0];
        const int a = static_cast<int>(0.8 * kRate), b = static_cast<int>(1.8 * kRate);
        const double g3Before = db(toneAmplitude(x, midiToHz(55), a, b));
        const double g3After = db(toneAmplitude(left, midiToHz(55), a, b));
        const double c3After = db(toneAmplitude(left, midiToHz(48), a, b));
        std::printf("assignment: G3 deactivated, all notes muted: G3 %.1f -> %.1f dB, C3 left at %.1f dB\n",
                    g3Before, g3After, c3After);
        CHECK(g3After > g3Before - 3.0);
        CHECK(c3After < db(toneAmplitude(x, midiToHz(48), a, b)) - 20.0);

        // reactivated: the same masks as the analysis
        const auto back = polyphonic::restore(x.data(), static_cast<int>(x.size()), params, A.notes);
        CHECK(back.masks[static_cast<size_t>(g3)].weights == A.masks[static_cast<size_t>(g3)].weights);

        // E4 moved down an octave (f0 halved, as dragging it to /2 does): it gets masks, on
        // its even partials the real E4's partials
        notes = A.notes;
        for (auto& f : notes[static_cast<size_t>(e4)].f0)
            f *= 0.5f;
        const auto O = polyphonic::restore(x.data(), static_cast<int>(x.size()), params, notes);
        CHECK(!O.masks[static_cast<size_t>(e4)].partials.empty());
        CHECK(std::fabs(O.notes[static_cast<size_t>(e4)].medianMidi() - 52.0f) < 0.3f);
        std::printf("assignment: deactivate, reactivate and octave move rebuild masks in place\n");
    }

    // ---- 23. copies (NoteEdit::copyOf, a pasted note): the note plays once more where its edit puts
    //      it, on top of everything, and nothing is taken from the note itself ----
    {
        // a tone over a quiet noise floor, with room after it for the copy
        std::vector<float> x(static_cast<size_t>(2.6 * kRate), 0.0f);
        uint32_t seed = 777u;
        for (auto& v : x)
        {
            seed = seed * 1664525u + 1013904223u;
            v = 0.002f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
        }
        addTone(x, midiToHz(62), 0.2, 0.9, 0.25);
        const auto A = polyphonic::analyze(x.data(), static_cast<int>(x.size()), params);
        const int d4 = findNote(A, 62);
        CHECK(d4 >= 0);
        auto maxDiff = [&](const std::vector<float>& y, const std::vector<float>& z, const std::vector<float>* w = nullptr) {
            double err = 0.0;
            for (size_t i = 0; i < x.size(); ++i)
                err = std::max(err, std::fabs(static_cast<double>(y[i]) - z[i] - (w != nullptr ? (*w)[i] : 0.0f)));
            return err;
        };
        CHECK(polyphonic::isCopyKey(-2) && !polyphonic::isCopyKey(-1) && !polyphonic::isCopyKey(0));

        for (const bool background : { false, true })
        {
            polyphonic::NoteEdit move, mute, copy;
            move.timeOffsetSeconds = 1.2;
            move.semitones = 2.0f;
            move.takeBackground = background;
            mute.mute = true;
            mute.takeBackground = background;
            copy = move;
            copy.copyOf = d4;
            CHECK(!copy.isIdentity() && polyphonic::sourceNote(-2, copy) == d4);

            // render(copy) - input == what a move adds where it puts the note
            const auto withCopy = polyphonic::render(A, {x}, {{-2, copy}})[0];
            const auto moved = polyphonic::render(A, {x}, {{d4, move}})[0];
            const auto muted = polyphonic::render(A, {x}, {{d4, mute}})[0];
            std::vector<float> added(x.size());
            for (size_t i = 0; i < x.size(); ++i)
                added[i] = moved[i] - muted[i];
            const double copyErr = maxDiff(withCopy, x, &added);
            // the copy with the original muted is the move
            const auto both = polyphonic::render(A, {x}, {{d4, mute}, {-2, copy}})[0];
            const double moveErr = maxDiff(both, moved);
            // the original keeps sounding where it was
            const int a = static_cast<int>(0.35 * kRate), b = static_cast<int>(0.9 * kRate);
            const double origBefore = db(toneAmplitude(x, midiToHz(62), a, b));
            const double origAfter = db(toneAmplitude(withCopy, midiToHz(62), a, b));
            const int ca = static_cast<int>(1.55 * kRate), cb = static_cast<int>(2.1 * kRate);
            const double copyLevel = db(toneAmplitude(withCopy, midiToHz(64), ca, cb));
            std::printf("copy (background %d): differs from a move's share by %.1e, copy + muted original from a move by %.1e; "
                        "original %.1f -> %.1f dB, copy at E4 %.1f dB\n",
                        background ? 1 : 0, copyErr, moveErr, origBefore, origAfter, copyLevel);
            CHECK(copyErr < 1e-4);
            CHECK(moveErr < 1e-4);
            CHECK(std::fabs(origAfter - origBefore) < 0.5);
            CHECK(copyLevel > origBefore - 2.0);

            // on its own, a copy is exactly what it adds, and only where it plays
            const auto span = polyphonic::renderNotes(A, {x}, {-2}, {{-2, copy}});
            CHECK(span.channels.size() == 1 && !span.channels[0].empty());
            CHECK(span.start >= static_cast<int>(1.2 * kRate));
            std::vector<float> alone(x.size(), 0.0f);
            std::copy(span.channels[0].begin(), span.channels[0].end(), alone.begin() + span.start);
            std::vector<float> zero(x.size(), 0.0f);
            std::vector<float> share(x.size());
            for (size_t i = 0; i < x.size(); ++i)
                share[i] = withCopy[i] - x[i];
            CHECK(maxDiff(alone, share) < 1e-4);

            // renderChange() adds a copy, and takes it away again
            const auto channels = std::vector<std::vector<float>>{x};
            const auto change = polyphonic::renderChange(A, channels, {}, {{-2, copy}});
            CHECK(!change.channels.empty() && !change.channels[0].empty());
            CHECK(change.start >= static_cast<int>(1.0 * kRate)); // the original's frames are untouched
            std::vector<float> patched = x;
            for (size_t i = 0; i < change.channels[0].size(); ++i)
                patched[static_cast<size_t>(change.start) + i] += change.channels[0][i];
            CHECK(maxDiff(patched, withCopy) < 1e-4);
            const auto undo = polyphonic::renderChange(A, channels, {{-2, copy}}, {});
            std::vector<float> back = withCopy;
            for (size_t i = 0; i < undo.channels[0].size(); ++i)
                back[static_cast<size_t>(undo.start) + i] += undo.channels[0][i];
            CHECK(maxDiff(back, x) < 1e-4);

            // a muted copy plays nothing
            auto silent = copy;
            silent.mute = true;
            CHECK(maxDiff(polyphonic::render(A, {x}, {{-2, silent}})[0], x) < 1e-4);
            CHECK(polyphonic::renderNotes(A, {x}, {-2}, {{-2, silent}}).channels[0].empty());
        }

        // an unmoved copy doubles the note: the input plus the note's separated signal
        polyphonic::NoteEdit twice;
        twice.copyOf = d4;
        twice.takeBackground = false;
        const auto doubled = polyphonic::render(A, {x}, {{-3, twice}})[0];
        const auto separated = polyphonic::extractNotes(A, {x}, {d4})[0];
        const double doubleErr = maxDiff(doubled, x, &separated);
        std::printf("unmoved copy: input + separated note, max difference %.1e\n", doubleErr);
        CHECK(doubleErr < 1e-4);
        // a copy of a note that does not exist is nothing
        auto stray = twice;
        stray.copyOf = 999;
        CHECK(maxDiff(polyphonic::render(A, {x}, {{-4, stray}})[0], x) < 1e-4);

        // keys for new copies, and copies following their notes when the notes are renumbered
        std::map<int, polyphonic::NoteEdit> keyed;
        CHECK(polyphonic::nextCopyKey(keyed) == polyphonic::kFirstCopyKey);
        keyed[3] = polyphonic::NoteEdit{};
        CHECK(polyphonic::nextCopyKey(keyed) == polyphonic::kFirstCopyKey);
        polyphonic::NoteEdit c1, c2, c3;
        c1.copyOf = 1;
        c2.copyOf = 5;
        c3.copyOf = 7;
        keyed[-2] = c1;
        keyed[-3] = c2;
        keyed[-4] = c3;
        CHECK(polyphonic::nextCopyKey(keyed) == -5);
        polyphonic::remapCopies(keyed, [](int source) { return source == 5 ? -1 : (source > 5 ? source - 1 : source); });
        CHECK(keyed.size() == 3 && keyed.count(-3) == 0 && keyed.count(3) == 1);
        CHECK(keyed.at(-2).copyOf == 1 && keyed.at(-4).copyOf == 6);
        std::printf("copy keys: new keys below the others, renumbering keeps copies with their notes\n");
    }

    std::printf("PolyphonicTests passed\n");
    return 0;
}
