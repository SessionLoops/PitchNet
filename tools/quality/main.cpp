// PitchNet sound-quality harness (headless).
//
// Synthetic voices whose ideal shifted version is known exactly: the same vocal tract (formant resonators) driven at the
// new pitch. The engine gets the original and a pitch ratio; its output is compared with that ideal:
//   - pitch error (cents) against the target pitch, and octave errors
//   - log-spectral distance (dB) to the ideal shifted voice: moves with wrong formants, grain artifacts, roughness
//   - harmonic-to-interharmonic ratio (dB): how clean the harmonics are against the ideal's
//   - level change against the input (dB)
//   - identity (ratio 1.0): how close the output is to the input
//   - unvoiced material left alone (a noise burst flagged unvoiced), and no pre-echo ahead of it
// Prints a table and a PASS/FAIL against the limits below. Limits are first-pass guesses, kept loose so known gaps show as FAIL; tighten them to a committed reference when
// this harness was written, plus margin: they stop a regression, they do not say the sound is good. The numbers are the point.
#include "PsolaSynthesizer.h"
#include "FormantShifter.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int kRate = 44100, kHop = 512;

// ---------- a small FFT ----------
using Cx = std::complex<double>;
void fft (std::vector<Cx>& a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap (a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1)
    {
        const double ang = -2.0 * kPi / (double) len;
        const Cx wl (std::cos (ang), std::sin (ang));
        for (size_t i = 0; i < n; i += len)
        {
            Cx w (1.0, 0.0);
            for (size_t k = 0; k < len / 2; ++k)
            {
                const Cx u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v; a[i + k + len / 2] = u - v; w *= wl;
            }
        }
    }
}

// ---------- the synthetic voice ----------
struct Voice
{
    const char* name;
    double f0;                  // centre pitch, Hz
    double formant[4], bw[4];   // Hz
};
const Voice kVoices[] = {
    { "low /a/ 110 Hz",  110.0, { 700, 1220, 2600, 3300 }, { 80, 90, 120, 130 } },
    { "mid /e/ 190 Hz",  190.0, { 530, 1840, 2480, 3300 }, { 60, 90, 120, 130 } },
    { "high /i/ 330 Hz", 330.0, { 270, 2290, 3010, 3400 }, { 60, 100, 120, 130 } },
};

// F0 in Hz at time t: the voice's pitch, 5.5 Hz vibrato of +-35 cents, and a slow rise and fall of a whole tone
bool g_glottal = false;  // --glottal: a differentiated Rosenberg glottal pulse (closed phase, sharp closure) instead of a sawtooth
bool g_steady = false;   // --steady: a constant pitch, so a harmonic sits on one FFT bin for the whole window

double f0At (const Voice& v, double t, double total)
{
    if (g_steady) return v.f0;
    const double cents = 35.0 * std::sin (2.0 * kPi * 5.5 * t) + 100.0 * std::sin (2.0 * kPi * t / total);
    return v.f0 * std::pow (2.0, cents / 1200.0);
}

// The voice at a pitch scaled by `ratio` (1 = original). Same tract, so ratio != 1 is the ideal pitch-shifted voice.
std::vector<double> rawVoice (const Voice& v, double ratio, int n)
{
    std::vector<double> y (n);
    const double total = (double) n / kRate;
    double phase = 0.0, lp = 0.0, lastFlow = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double f = f0At (v, i / (double) kRate, total) * ratio;
        phase += f / kRate; phase -= std::floor (phase);
        double saw = 2.0 * phase - 1.0;
        if (g_glottal)
        {
            auto flow = [] (double ph) { return ph < 0.4 ? 0.5 * (1.0 - std::cos (kPi * ph / 0.4)) : ph < 0.6 ? std::cos (0.5 * kPi * (ph - 0.4) / 0.2) : 0.0; };
            const double now = flow (phase);
            saw = 25.0 * (now - lastFlow);       // flow derivative, scaled to a similar level
            lastFlow = now;
        }
        lp += g_glottal ? 1.0 * (saw - lp) : 0.35 * (saw - lp);
        y[i] = lp;
    }
    for (int k = 0; k < 4; ++k)                  // cascade of formant resonators, each unit gain at its centre
    {
        const double th = 2.0 * kPi * v.formant[k] / kRate, r = std::exp (-kPi * v.bw[k] / kRate);
        const double a1 = 2.0 * r * std::cos (th), a2 = -r * r;
        double y1 = 0, y2 = 0;
        const double g = 1.0 - r;
        for (int i = 0; i < n; ++i) { const double o = g * y[i] + a1 * y1 + a2 * y2; y2 = y1; y1 = o; y[i] = o; }
    }
    return y;
}

// The same scale (the ORIGINAL voice's peak) for every ratio, so a level difference is a real one
std::vector<float> makeVoice (const Voice& v, double ratio, int n, bool noiseBurst = false)
{
    const auto base = rawVoice (v, 1.0, n);
    double peak = 1e-9;
    for (double s : base) peak = std::max (peak, std::abs (s));
    const auto y = rawVoice (v, ratio, n);
    std::vector<float> out (n);
    for (int i = 0; i < n; ++i) out[i] = (float) (0.6 * y[i] / peak);
    if (noiseBurst)  // a "t": 80 ms silence then 25 ms of noise, over the voice, from 1.2 s (not scaled with the pitch)
    {
        unsigned s = 12345;
        const int a = (int) (1.2 * kRate), b = a + (int) (0.025 * kRate), gap0 = a - (int) (0.08 * kRate);
        for (int i = gap0; i < b; ++i) out[i] = 0.0f;
        for (int i = a; i < b; ++i) { s = s * 1664525u + 1013904223u; out[i] = 0.35f * ((float) (s >> 8) / 8388608.0f - 1.0f); }
    }
    return out;
}

// ---------- measurement ----------
// YIN-style pitch of a window; 0 when unvoiced
double yinPitch (const float* x, int len)
{
    const int tMin = kRate / 900, tMax = std::min (len / 2, kRate / 40);
    std::vector<double> d (tMax + 1, 0.0), cm (tMax + 1, 1.0);
    for (int tau = 1; tau <= tMax; ++tau)
    {
        double s = 0; for (int i = 0; i < len - tMax; ++i) { const double e = x[i] - x[i + tau]; s += e * e; }
        d[tau] = s;
    }
    double run = 0;
    for (int tau = 1; tau <= tMax; ++tau) { run += d[tau]; cm[tau] = run > 0 ? d[tau] * tau / run : 1.0; }
    int best = -1;
    for (int tau = tMin; tau <= tMax; ++tau)
        if (cm[tau] < 0.15) { while (tau + 1 <= tMax && cm[tau + 1] < cm[tau]) ++tau; best = tau; break; }
    if (best < 0) return 0.0;
    double t = best;
    if (best > 1 && best < tMax)   // parabolic refinement
    {
        const double a = cm[best - 1], b = cm[best], c = cm[best + 1], den = a - 2 * b + c;
        if (std::abs (den) > 1e-12) t += 0.5 * (a - c) / den;
    }
    return kRate / t;
}

// magnitude spectrum (dB) of a Hann-windowed 4096 frame
std::vector<double> spectrumDb (const float* x, int len)
{
    const int N = 4096;
    std::vector<Cx> a (N);
    for (int i = 0; i < N; ++i) { const double w = 0.5 - 0.5 * std::cos (2 * kPi * i / N); a[i] = (i < len ? x[i] : 0.0f) * w; }
    fft (a);
    std::vector<double> m (N / 2);
    for (int i = 0; i < N / 2; ++i) m[i] = 20.0 * std::log10 (std::abs (a[i]) + 1e-9);
    return m;
}

struct Result { double pitchMedCents = 0, pitchP95Cents = 0; int octaveErrors = 0, frames = 0; double lsd = 0, hnrOut = 0, hnrIdeal = 0, levelDb = 0; };

// bins: 4096-FFT bin = kRate/4096 Hz = 10.77 Hz
Result compare (const std::vector<float>& out, const std::vector<float>& ideal, const std::vector<float>& input, const Voice& v, double ratio, int n)
{
    Result r;
    const double total = (double) n / kRate;
    std::vector<double> errs, lsds, hOut, hIdeal;
    const int win = 4096, skip = (int) (0.15 * kRate);
    for (int c = skip; c + win < n - skip; c += 2048)
    {
        const double f = f0At (v, (c + win / 2) / (double) kRate, total) * ratio;
        (void) total;
        const double p = yinPitch (out.data() + c, win), piRaw = yinPitch (ideal.data() + c, win);
        // The tracker's reading of the ideal cancels its own bias, but it can jump an octave on a voice whose 2nd harmonic sits on a formant;
        // when it disagrees with the known target by over a semitone, use the known target instead.
        const double pi = (piRaw > 0.0 && std::abs (1200.0 * std::log2 (piRaw / f)) < 100.0) ? piRaw : (piRaw > 0.0 ? f : 0.0);
        if (pi <= 0.0) continue;                 // the tracker can't read the ideal here (below its range): nothing to judge
        r.frames++;
        if (p <= 0.0) { errs.push_back (1200.0); r.octaveErrors++; continue; }
        const double cents = 1200.0 * std::log2 (p / pi);
        if (std::abs (cents) > 600.0) { r.octaveErrors++; errs.push_back (1200.0); }
        else errs.push_back (std::abs (cents));

        const auto so = spectrumDb (out.data() + c, win), si = spectrumDb (ideal.data() + c, win);
        // error of each harmonic's level (dB) against the ideal's, 100 Hz to 5 kHz: formants and level, not the valleys between harmonics
        double acc = 0; int cnt = 0;
        for (int k = 1; k * f < 5000.0; ++k)
        {
            if (k * f < 100.0) continue;
            const int b0 = (int) std::lround (k * f / 10.77);
            if (b0 + 2 >= (int) so.size()) break;
            double mo = -1e9, mi = -1e9;
            for (int d = -1; d <= 1; ++d) { mo = std::max (mo, so[b0 + d]); mi = std::max (mi, si[b0 + d]); }
            const double e = mo - mi; acc += e * e; ++cnt;
        }
        if (cnt) lsds.push_back (std::sqrt (acc / cnt));
        auto hnr = [&] (const std::vector<double>& s)
        {
            double hp = 0, ip = 0; int hc = 0, ic = 0;
            for (int k = 1; k * f < 4000.0; ++k)
            {
                const int b = (int) std::lround (k * f / 10.77), m = (int) std::lround ((k + 0.5) * f / 10.77);
                if (b + 1 >= (int) s.size() || m + 1 >= (int) s.size()) break;
                hp += std::pow (10.0, s[b] / 10.0); ++hc;
                ip += std::pow (10.0, s[m] / 10.0); ++ic;
            }
            return 10.0 * std::log10 ((hp / std::max (1, hc)) / (ip / std::max (1, ic) + 1e-12));
        };
        hOut.push_back (hnr (so)); hIdeal.push_back (hnr (si));
    }
    auto mean = [] (const std::vector<double>& x) { double s = 0; for (double q : x) s += q; return x.empty() ? 0.0 : s / x.size(); };
    std::sort (errs.begin(), errs.end());
    if (!errs.empty()) { r.pitchMedCents = errs[errs.size() / 2]; r.pitchP95Cents = errs[(size_t) (errs.size() * 0.95)]; }
    std::sort (lsds.begin(), lsds.end()); r.lsd = lsds.empty() ? 0.0 : lsds[lsds.size() / 2];
    r.hnrOut = mean (hOut); r.hnrIdeal = mean (hIdeal);
    double eo = 0, ei = 0; for (int i = 0; i < n; ++i) { eo += (double) out[i] * out[i]; ei += (double) input[i] * input[i]; }
    r.levelDb = 10.0 * std::log10 ((eo + 1e-12) / (ei + 1e-12));
    return r;
}

PsolaSynthesizer::Request makeRequest (const Voice& v, const std::vector<float>& src, double semitones)
{
    PsolaSynthesizer::Request q;
    const int n = (int) src.size(), frames = n / kHop;
    q.source = src; q.sourceStartSample = 0; q.hopSize = kHop; q.sampleRate = kRate; q.numOutputFrames = frames;
    q.sourceFrame.resize (frames); q.pitchRatio.assign (frames, (float) std::pow (2.0, semitones / 12.0));
    q.sourceF0.resize (frames + 8); q.sourceVoiced.assign (frames + 8, 1);
    const double total = (double) n / kRate;
    for (int i = 0; i < frames; ++i) q.sourceFrame[i] = i;
    for (int i = 0; i < frames + 8; ++i) q.sourceF0[i] = (float) f0At (v, std::min ((double) (i * kHop) / kRate, total), total);
    q.preserveFormants = true;
    return q;
}

int failures = 0;
void check (bool ok, const char* what, double value, double limit)
{
    if (!ok) { ++failures; std::printf ("   FAIL  %s: %.3f (limit %.3f)\n", what, value, limit); }
}
}

int main (int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) { if (std::string (argv[i]) == "--steady") g_steady = true; if (std::string (argv[i]) == "--glottal") g_glottal = true; }
    if (argc >= 2 && std::string (argv[1]) == "--formant")   // the formant shifter against the same voice with its formants moved (report only)
    {
        const int m = 3 * kRate - (3 * kRate) % kHop;
        std::printf ("formant shifter: harmonic level error vs ideal (dB), 'bypass' = the same figure with nothing done\n");
        for (const auto& v : kVoices)
            for (double st : { -5.0, -3.0, -1.0, 1.0, 3.0, 5.0 })
            {
                Voice moved = v;
                for (double& f : moved.formant) f *= std::pow (2.0, st / 12.0);
                const auto src = makeVoice (v, 1.0, m);
                auto ideal = makeVoice (moved, 1.0, m), out = src;
                // makeVoice scales by the voice's own peak; match the ideal's loudness to the input so only shape is scored
                auto energy = [] (const std::vector<float>& x) { double e = 0; for (float q : x) e += (double) q * q; return e; };
                const float g = (float) std::sqrt (energy (src) / energy (ideal));
                for (auto& q : ideal) q *= g;
                std::vector<float> f0 ((size_t) (m / kHop + 1));
                for (size_t i = 0; i < f0.size(); ++i) f0[i] = (float) f0At (v, (double) (i * kHop) / kRate, (double) m / kRate);
                formant::process (out, std::vector<float> (f0.size(), (float) st), f0, kHop, kRate);
                const auto r = compare (out, ideal, src, v, 1.0, m), b = compare (src, ideal, src, v, 1.0, m);
                double pk = 0, pi = 0; for (float q : out) pk = std::max (pk, (double) std::abs (q)); for (float q : src) pi = std::max (pi, (double) std::abs (q));
                std::printf ("  %-18s %+3.0f st | error %5.2f (bypass %5.2f) | level %+5.1f dB | peak %+5.1f dB | pitch %.1f c\n", v.name, st, r.lsd, b.lsd, r.levelDb, 20.0 * std::log10 (pk / pi), r.pitchMedCents);
            }
        return 0;
    }
    if (argc >= 4 && std::string (argv[1]) == "--frames")   // --frames <voice> <semitones>: the pitch the tracker reads, frame by frame
    {
        const auto& v = kVoices[std::atoi (argv[2])];
        const double st = std::atof (argv[3]), ratio = std::pow (2.0, st / 12.0);
        const int n = 3 * kRate - (3 * kRate) % kHop;
        const auto src = makeVoice (v, 1.0, n), ideal = makeVoice (v, ratio, n);
        const auto out = PsolaSynthesizer::render (makeRequest (v, src, st));
        for (int c = (int) (0.15 * kRate); c + 4096 < n - (int) (0.15 * kRate); c += 2048)
        {
            const double po = yinPitch (out.data() + c, 4096), pi = yinPitch (ideal.data() + c, 4096);
            if (po <= 0 || std::abs (1200.0 * std::log2 (po / pi)) > 600.0)
                std::printf ("t %.3f s  out %.1f Hz  ideal %.1f Hz\n", (c + 2048) / (double) kRate, po, pi);
        }
        return 0;
    }
    if (argc >= 4 && std::string (argv[1]) == "--levels")   // --levels <voice> <semitones>: RMS of input, ideal and output per window (dB)
    {
        const auto& v = kVoices[std::atoi (argv[2])];
        const double st = std::atof (argv[3]), ratio = std::pow (2.0, st / 12.0);
        const int n = 3 * kRate - (3 * kRate) % kHop;
        const auto src = makeVoice (v, 1.0, n), ideal = makeVoice (v, ratio, n);
        const auto out = PsolaSynthesizer::render (makeRequest (v, src, st));
        auto rms = [] (const std::vector<float>& x, int c) { double e = 0; for (int i = 0; i < 4096; ++i) e += x[(size_t) (c + i)] * x[(size_t) (c + i)]; return 10.0 * std::log10 (e / 4096 + 1e-20); };
        for (int c = 0; c + 4096 < n; c += 8192)
            std::printf ("t %.2f  in %6.1f  ideal %6.1f  out %6.1f dB\n", c / (double) kRate, rms (src, c), rms (ideal, c), rms (out, c));
        return 0;
    }
    if (argc >= 4 && std::string (argv[1]) == "--dump")   // --dump <voice 0-2> <semitones>: harmonic levels of one frame, output against ideal
    {
        const auto& v = kVoices[std::atoi (argv[2])];
        const double st = std::atof (argv[3]), ratio = std::pow (2.0, st / 12.0);
        const int n = 3 * kRate - (3 * kRate) % kHop;
        const auto src = makeVoice (v, 1.0, n), ideal = makeVoice (v, ratio, n);
        const auto out = PsolaSynthesizer::render (makeRequest (v, src, st));
        const int c = n / 2 - 2048;
        const auto so = spectrumDb (out.data() + c, 4096), si = spectrumDb (ideal.data() + c, 4096);
        const double f = f0At (v, (c + 2048) / (double) kRate, (double) n / kRate) * ratio;
        std::printf ("target f0 %.1f Hz; out pitch %.1f Hz, ideal pitch %.1f Hz\n", f, yinPitch (out.data() + c, 4096), yinPitch (ideal.data() + c, 4096));
        for (int k = 1; k * f < 5000.0; ++k)
        {
            const int b0 = (int) std::lround (k * f / 10.77);
            double mo = -1e9, mi = -1e9; for (int d = -1; d <= 1; ++d) { mo = std::max (mo, so[b0 + d]); mi = std::max (mi, si[b0 + d]); }
            std::printf ("  h%-2d %7.1f Hz  out %6.1f  ideal %6.1f  diff %+6.1f\n", k, k * f, mo, mi, mo - mi);
        }
        return 0;
    }

    const int n = 3 * kRate - (3 * kRate) % kHop;
    const double shifts[] = { -12, -7, -5, -2, -1, 1, 2, 5, 12 };
    std::printf ("PitchNet PSOLA quality harness (synthetic voices, ideal = same tract at the new pitch)%s\n\n", g_steady ? " [steady pitch]" : "");
    std::printf ("%-18s %6s | %9s %9s %5s | %7s | %8s %8s | %7s\n", "voice", "shift", "pitch med", "pitch p95", "oct", "harm dB", "HNR out", "HNR ideal", "level/in");

    for (const auto& v : kVoices)
    {
        const auto src = makeVoice (v, 1.0, n);
        for (double st : shifts)
        {
            const double ratio = std::pow (2.0, st / 12.0);
            // the ideal can't have a pitch above what the voice's resonators make sense for; fine for these ranges
            const auto ideal = makeVoice (v, ratio, n);
            const auto req = makeRequest (v, src, st);
            const auto out = PsolaSynthesizer::render (req);
            if ((int) out.size() != req.numOutputFrames * kHop) { ++failures; std::printf ("%-18s %+5.0f | render returned %zu samples\n", v.name, st, out.size()); continue; }
            const auto r = compare (out, ideal, src, v, ratio, (int) out.size());
            double pkOut = 0, pkIn = 0; for (float x : out) pkOut = std::max (pkOut, (double) std::abs (x)); for (float x : src) pkIn = std::max (pkIn, (double) std::abs (x));
            const double peakDb = 20.0 * std::log10 ((pkOut + 1e-9) / (pkIn + 1e-9));
            std::printf ("%-18s %+5.0f | %7.1f c %7.1f c %5d | %7.2f | %8.1f %8.1f | %+6.2f | peak %+5.1f\n", v.name, st, r.pitchMedCents, r.pitchP95Cents, r.octaveErrors, r.lsd, r.hnrOut, r.hnrIdeal, r.levelDb, peakDb);
            check (r.octaveErrors == 0, "octave errors", r.octaveErrors, 0);
            check (r.pitchMedCents < 8.0, "median pitch error (cents)", r.pitchMedCents, 8.0);
            check (r.lsd < 9.0, "harmonic level error vs ideal (dB)", r.lsd, 9.0);
            check (std::abs (r.levelDb) < 3.0, "level change against the input (dB)", r.levelDb, 3.0);
        }
    }

    // the measurement floor: the ideal voice scored against itself (what the tracker and the harmonic metric read on a perfect render)
    std::printf ("\nmeasurement floor (the ideal against itself)\n");
    for (const auto& v : kVoices)
        for (double st : { -12.0, 0.0, 12.0 })
        {
            const double ratio = std::pow (2.0, st / 12.0);
            const auto ideal = makeVoice (v, ratio, n);
            const auto r = compare (ideal, ideal, ideal, v, ratio, n);
            std::printf ("  %-18s %+5.0f | pitch median %.1f c, p95 %.1f c, octave errors %d\n", v.name, st, r.pitchMedCents, r.pitchP95Cents, r.octaveErrors);
        }

    // identity: ratio 1 must be a copy
    std::printf ("\nidentity (ratio 1.0): output against input\n");
    for (const auto& v : kVoices)
    {
        const auto src = makeVoice (v, 1.0, n);
        const auto out = PsolaSynthesizer::render (makeRequest (v, src, 0.0));
        double e = 0, s = 0; const size_t m = std::min (out.size(), src.size());
        for (size_t i = 0; i < m; ++i) { const double d = out[i] - src[i]; e += d * d; s += (double) src[i] * src[i]; }
        const double db = 10.0 * std::log10 ((e + 1e-20) / (s + 1e-20));
        std::printf ("  %-18s error %.1f dB below the signal\n", v.name, -db);
        check (-db > 40.0, "identity: error below signal (dB)", -db, 40.0);
    }

    // unvoiced material: a noise burst flagged unvoiced must come through untouched, with nothing ahead of it
    std::printf ("\nunvoiced burst (shift +5 st, burst flagged unvoiced)\n");
    {
        const auto& v = kVoices[1];
        const auto src = makeVoice (v, 1.0, n, true);
        auto req = makeRequest (v, src, 5.0);
        const int a = (int) (1.2 * kRate), b = a + (int) (0.025 * kRate), gap0 = a - (int) (0.08 * kRate);
        for (int i = 0; i < (int) req.sourceVoiced.size(); ++i) { const int s = i * kHop; if (s + kHop > gap0 && s < b + kHop) req.sourceVoiced[i] = 0; }
        const auto out = PsolaSynthesizer::render (req);
        double e = 0, s = 0;
        for (int i = a; i < b; ++i) { const double d = out[i] - src[i]; e += d * d; s += (double) src[i] * src[i]; }
        const double burstDb = -10.0 * std::log10 ((e + 1e-20) / (s + 1e-20));
        double pre = 0, ref = 0; const int p0 = gap0 + (int) (0.02 * kRate);
        for (int i = p0; i < a - (int) (0.02 * kRate); ++i) pre += (double) out[i] * out[i];
        for (int i = a; i < b; ++i) ref += (double) src[i] * src[i];
        const double preDb = 10.0 * std::log10 ((pre / (a - p0) + 1e-20) / (ref / (b - a) + 1e-20));
        std::printf ("  burst reproduced to %.1f dB below the burst; the silence before it sits %.1f dB under the burst's level\n", burstDb, -preDb);
        check (burstDb > 18.0, "unvoiced burst preserved (dB)", burstDb, 18.0);
        check (-preDb > 40.0, "no pre-echo in the gap (dB under)", -preDb, 40.0);
    }

    std::printf ("\nretimed notes and pitch curves (voice /e/, steady source; pitch read in the middle of the output)\n");
    {
        const auto& v = kVoices[1];
        const int m = 4 * kRate - (4 * kRate) % kHop;
        const auto src = makeVoice (v, 1.0, m);
        // time map slope: 0.5 = twice as long, 2.0 = half as long; the pitch must stay where the ratio puts it
        for (double slope : { 0.5, 0.75, 1.5, 2.0 })
        {
            auto q = makeRequest (v, src, 3.0);
            const int frames = (int) ((m / kHop - 4) / slope);
            q.numOutputFrames = frames; q.sourceFrame.resize (frames);
            q.pitchRatio.assign (frames, (float) std::pow (2.0, 3.0 / 12.0));
            for (int i = 0; i < frames; ++i) q.sourceFrame[i] = (float) (i * slope);
            const auto out = PsolaSynthesizer::render (q);
            const double want = v.f0 * std::pow (2.0, 3.0 / 12.0);
            double worst = 0; int bad = 0, cnt = 0;
            for (int c = (int) (0.2 * kRate); c + 4096 < (int) out.size() - (int) (0.2 * kRate); c += 4096)
            {
                const double p = yinPitch (out.data() + c, 4096);
                const double cents = p > 0 ? std::abs (1200.0 * std::log2 (p / want)) : 1200.0;
                worst = std::max (worst, cents); ++cnt; if (cents > 25.0) ++bad;
            }
            double lvl = 0, ls = 0;
            for (size_t i = 0; i < out.size(); ++i) lvl += (double) out[i] * out[i];
            for (size_t i = 0; i < src.size(); ++i) ls += (double) src[i] * src[i];
            const double dLevel = 10.0 * std::log10 ((lvl / out.size() + 1e-20) / (ls / src.size() + 1e-20));
            std::printf ("  time map x%.2f: length %zu (want %d), worst pitch error %.1f c over %d windows, level %+.2f dB\n", slope, out.size(), frames * kHop, worst, cnt, dLevel);
            check (out.size() == (size_t) frames * kHop, "retimed length", (double) out.size(), (double) frames * kHop);
            check (bad == 0, "pitch holds under a time map (windows over 25 cents)", bad, 0);
            check (std::abs (dLevel) < 3.0, "level holds under a time map (dB)", dLevel, 3.0);
        }
        // a glide: pitch ratio ramps from -3 to +3 semitones over the note; follow it window by window
        {
            auto q = makeRequest (v, src, 0.0);
            for (int i = 0; i < q.numOutputFrames; ++i) q.pitchRatio[i] = (float) std::pow (2.0, (-3.0 + 6.0 * i / (double) q.numOutputFrames) / 12.0);
            const auto out = PsolaSynthesizer::render (q);
            double worst = 0; int cnt = 0;
            for (int c = (int) (0.2 * kRate); c + 4096 < (int) out.size() - (int) (0.2 * kRate); c += 4096)
            {
                const double centre = (c + 2048) / (double) kRate, total = (double) out.size() / kRate;
                const double want = v.f0 * std::pow (2.0, (-3.0 + 6.0 * centre / total) / 12.0);
                const double p = yinPitch (out.data() + c, 4096);
                worst = std::max (worst, p > 0 ? std::abs (1200.0 * std::log2 (p / want)) : 1200.0); ++cnt;
            }
            std::printf ("  glide -3 to +3 st: worst pitch error %.1f c over %d windows\n", worst, cnt);
            check (worst < 40.0, "glide followed (cents)", worst, 40.0);
        }
    }

    std::printf ("\nclick scan and noisy source (voice /e/): largest sample-to-sample step against the ideal's, every semitone\n");
    {
        const auto& v = kVoices[1];
        const int m = 2 * kRate - (2 * kRate) % kHop;
        const auto clean = makeVoice (v, 1.0, m);
        auto stepOf = [] (const std::vector<float>& x) { double mx = 0; for (size_t i = 8192; i + 8192 < x.size(); ++i) mx = std::max (mx, (double) std::abs (x[i] - x[i - 1])); return mx; };
        double worstRatio = 0; int worstSt = 0;
        for (int st = -12; st <= 12; ++st)
        {
            if (st == 0) continue;
            const double r = stepOf (PsolaSynthesizer::render (makeRequest (v, clean, st))) / (stepOf (makeVoice (v, std::pow (2.0, st / 12.0), m)) + 1e-9);
            if (r > worstRatio) { worstRatio = r; worstSt = st; }
        }
        std::printf ("  worst step ratio %.2f at %+d st\n", worstRatio, worstSt);
        // the same step against the source's own largest step: PSOLA re-lays the source's pulses, so a seam click would stand out here
        std::printf ("  largest step at -12 st / the source's largest step: %.2f\n", stepOf (PsolaSynthesizer::render (makeRequest (v, clean, -12))) / (stepOf (clean) + 1e-9));
        check (worstRatio < 3.0, "no clicks: largest step against the ideal's", worstRatio, 3.0);

        // the same note with 40 dB SNR white noise; pitch must still hold
        auto noisy = clean; unsigned seed = 99; double sp = 0; for (float x : clean) sp += (double) x * x;
        const double amp = std::sqrt (sp / clean.size()) * 0.01 * 1.732;
        for (auto& x : noisy) { seed = seed * 1664525u + 1013904223u; x += (float) (amp * ((seed >> 8) / 8388608.0 - 1.0)); }
        for (int st : { -5, 3, 7 })
        {
            const auto out = PsolaSynthesizer::render (makeRequest (v, noisy, st));
            double worst = 0;
            for (int c = (int) (0.2 * kRate); c + 4096 < m - (int) (0.2 * kRate); c += 4096)
            { const double want = f0At (v, (c + 2048) / (double) kRate, (double) m / kRate) * std::pow (2.0, st / 12.0);
              const double p = yinPitch (out.data() + c, 4096); worst = std::max (worst, p > 0 ? std::abs (1200.0 * std::log2 (p / want)) : 1200.0); }
            std::printf ("  40 dB SNR, %+d st: worst pitch error %.1f c\n", st, worst);
            check (worst < 30.0, "pitch holds on a noisy source (cents)", worst, 30.0);
        }
    }

    std::printf ("\n%s (%d check%s failed)\n", failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
