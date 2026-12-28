// The level match gives a shifted voice's harmonics the original's spectrum. A vocoder that
// leaves the fundamental and the other odd harmonics weak an octave down (heard an octave high)
// has them brought back; an unshifted voice is left bit for bit as it was.
#include "../Source/Audio/Synthesis/PsolaSynthesizer.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
constexpr int kRate = 44100, kHop = 512, kFrames = 120;

int failures = 0;
void check(bool ok, const char* what)
{
    if (!ok) { std::cerr << "FAILED: " << what << "\n"; ++failures; }
}

/// A vowel-like voice: harmonics under one broad formant at 600 Hz; odd ones scaled by oddGain.
std::vector<float> voice(double f0, double oddGain)
{
    std::vector<float> x(static_cast<size_t>(kFrames * kHop));
    for (int h = 1; h * f0 < 5000.0; ++h)
    {
        const double f = h * f0, level = 0.1 / (1.0 + std::pow((f - 600.0) / 400.0, 2.0)) * (h % 2 ? oddGain : 1.0);
        for (size_t i = 0; i < x.size(); ++i)
            x[i] += static_cast<float>(level * std::sin(2.0 * M_PI * f * static_cast<double>(i) / kRate + h * h));
    }
    return x;
}

double levelDb(const std::vector<float>& x, double f)
{
    double re = 0, im = 0, sum = 0;
    const size_t a = x.size() / 4, n = x.size() / 2;
    for (size_t i = 0; i < n; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * static_cast<double>(i) / static_cast<double>(n)), p = 2.0 * M_PI * f * static_cast<double>(i) / kRate;
        re += w * x[a + i] * std::cos(p); im += w * x[a + i] * std::sin(p); sum += w;
    }
    return 20.0 * std::log10(2.0 * std::hypot(re, im) / sum + 1.0e-9);
}

PsolaSynthesizer::Request request(const std::vector<float>& source, double f0, float ratio)
{
    PsolaSynthesizer::Request r;
    r.source = source; r.sampleRate = kRate; r.hopSize = kHop; r.numOutputFrames = kFrames;
    for (int i = 0; i < kFrames; ++i)
    {
        r.sourceFrame.push_back(i); r.pitchRatio.push_back(ratio);
        r.sourceF0.push_back(static_cast<float>(f0)); r.sourceVoiced.push_back(1);
    }
    return r;
}
}

int main()
{
    const auto source = voice(220.0, 1.0);
    auto weak = voice(110.0, 0.1);              // odd harmonics 20 dB down
    const auto ideal = voice(110.0, 1.0);
    auto fixed = weak;
    PsolaSynthesizer::matchLevel(fixed, request(source, 220.0, 0.5f));
    for (int h : { 1, 3, 5 })
    {
        // odd harmonic against the even one above it, compared with the same vowel sung lower
        auto step = [&](const std::vector<float>& x) { return levelDb(x, h * 110.0) - levelDb(x, (h + 1) * 110.0); };
        std::cout << "harmonic " << h << ": " << step(weak) - step(ideal) << " dB off, then " << step(fixed) - step(ideal) << " dB\n";
        check(std::abs(step(fixed) - step(ideal)) < 0.55 * std::abs(step(weak) - step(ideal)), "a weak harmonic is brought back");
    }

    {
        // nearly a pure tone with a little breath: an octave up the loudness match must not lift the treble with it
        std::vector<float> pure(static_cast<size_t>(kFrames * kHop)), up(pure.size());
        unsigned seed = 1; double last = 0.0;
        for (size_t i = 0; i < pure.size(); ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            const double white = seed / 4294967296.0 - 0.5, breath = 0.004 * (white - last); last = white;
            const double t = static_cast<double>(i) / kRate;
            pure[i] = static_cast<float>(0.2 * std::sin(2.0 * M_PI * 300.0 * t) + breath);
            up[i] = static_cast<float>(0.01 * std::sin(2.0 * M_PI * 600.0 * t) + breath);
        }
        PsolaSynthesizer::matchLevel(up, request(pure, 300.0, 2.0f));
        auto treble = [](const std::vector<float>& x) { double p = 1e-12; for (size_t i = x.size() / 4; i < x.size() * 3 / 4; ++i) { const double d = x[i + 1] - 2.0 * x[i] + x[i - 1]; p += d * d; } return 10.0 * std::log10(p); };
        std::cout << "treble of a pure tone an octave up: " << treble(up) - treble(pure) << " dB against the original\n";
        check(treble(up) - treble(pure) < 3.0, "the treble is not lifted with the loudness");
    }

    auto same = source;
    PsolaSynthesizer::matchLevel(same, request(source, 220.0, 1.0f));
    double worst = 0.0;
    for (size_t i = 0; i < same.size(); ++i) worst = std::max(worst, static_cast<double>(std::abs(same[i] - source[i])));
    std::cout << "unshifted: largest change " << worst << "\n";
    check(worst < 1.0e-6, "an unshifted voice is unchanged");
    return failures == 0 ? 0 : 1;
}
