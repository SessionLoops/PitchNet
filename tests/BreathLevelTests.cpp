// The breath between a voice's harmonics keeps its level when the voice is moved, in Classic; and sound that is not moved stays as it is.
#include "../Source/Audio/Synthesis/PsolaSynthesizer.h"

#include <cmath>
#include <iostream>
#include <random>

namespace
{
constexpr int kRate = 44100, kHop = 512, kFrames = 200;
constexpr double kPi = 3.14159265358979323846;

DspSynthesisRequest voice(double hz, float ratio)
{
    DspSynthesisRequest r;
    r.sampleRate = kRate; r.hopSize = kHop; r.numOutputFrames = kFrames;
    std::mt19937 random(3); std::normal_distribution<double> noise(0.0, 0.006);
    for (int i = 0; i < kFrames * kHop + 4096; ++i)
    {
        double s = 0.0;
        for (int k = 1; k * hz < 9000.0; ++k) s += std::cos(2.0 * kPi * k * hz * i / kRate) / k;
        r.source.push_back(static_cast<float>(0.1 * s + noise(random)));
    }
    r.sourceF0.assign(kFrames + 8, static_cast<float>(hz));
    r.sourceVoiced.assign(kFrames + 8, 1);
    for (int i = 0; i < kFrames; ++i) { r.sourceFrame.push_back(i); r.pitchRatio.push_back(ratio); }
    return r;
}

/// Power halfway between harmonics from 1 to 6 kHz, dB: one long look at each frequency
double between(const std::vector<float>& x, double hz)
{
    const int n = 32768, from = kRate / 2; double sum = 0.0; int count = 0;
    for (int m = static_cast<int>(1000.0 / hz) + 1; (m + 1) * hz < 6000.0; ++m)
        for (const double part : { 0.42, 0.5, 0.58 })
        {
            const double w = 2.0 * kPi * (m + part) * hz / kRate; double re = 0.0, im = 0.0;
            for (int i = 0; i < n; ++i)
            {
                const double v = x[static_cast<size_t>(from + i)] * (0.5 - 0.5 * std::cos(2.0 * kPi * i / n));
                re += v * std::cos(w * i); im += v * std::sin(w * i);
            }
            sum += re * re + im * im; ++count;
        }
    return 10.0 * std::log10(sum / count);
}
}

int main()
{
    int failures = 0;
    for (const double hz : { 120.0, 210.0 })
    {
        for (const double st : { -7.0, -3.0, 3.0, 7.0 })
        {
            const auto ratio = static_cast<float>(std::exp2(st / 12.0));
            const auto r = voice(hz, ratio);
            const auto y = PsolaSynthesizer::render(r);
            const double change = between(y, hz * ratio) - between(r.source, hz);
            std::cout << hz << " Hz " << st << " st: breath " << change << " dB\n";
            if (!(change > -2.5 && change < 1.5)) { std::cerr << "FAILED: the breath keeps its level\n"; ++failures; }
        }
        const auto same = voice(hz, 1.0f);
        const auto y = PsolaSynthesizer::render(same);
        double most = 0.0;
        for (size_t i = 4096; i + 4096 < y.size(); ++i) most = std::max(most, static_cast<double>(std::abs(y[i] - same.source[i])));
        if (most > 1.0e-4) { std::cerr << "FAILED: an unmoved voice stays as it is (" << most << ")\n"; ++failures; }
    }
    std::cout << (failures ? "BreathLevelTests failed\n" : "BreathLevelTests passed\n");
    return failures ? 1 : 0;
}
