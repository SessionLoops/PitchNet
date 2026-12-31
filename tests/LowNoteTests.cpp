// SwiftF0PitchDetector's lowNotes: the lowest notes of a bass guitar, below what the model itself hears.
#include "../Source/Audio/SwiftF0PitchDetector.h"
#include "../Source/Utils/OnnxRuntime.h"
#include "TestAssert.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
constexpr int kRate = 44100;

// Two seconds of a plucked string.
std::vector<float> pluck(double hz)
{
    std::vector<float> x(static_cast<size_t>(2 * kRate), 0.0f);
    for (int k = 1; k * hz < 5000.0; ++k)
    {
        const double level = std::fabs(std::sin(3.14159265 * 0.21 * k)) / k;
        for (size_t i = 0; i < x.size(); ++i)
        {
            const double t = static_cast<double>(i) / kRate;
            x[i] += static_cast<float>(0.25 * level * std::exp(-t * (0.8 + 0.2 * k)) *
                                       std::sin(2.0 * 3.14159265 * hz * k * t + 1.7 * k));
        }
    }
    return x;
}

// Share of the first second within half a semitone of hz.
double found(const std::vector<float> &f0, double hz)
{
    const int frames = static_cast<int>(1.0 / SwiftF0PitchDetector::FRAME_TIME);
    int right = 0;
    for (int f = 0; f < frames && f < static_cast<int>(f0.size()); ++f)
        if (f0[static_cast<size_t>(f)] > 0.0f &&
            std::fabs(12.0 * std::log2(f0[static_cast<size_t>(f)] / hz)) < 0.5)
            ++right;
    return static_cast<double>(right) / frames;
}
} // namespace

int main()
{
    SwiftF0PitchDetector detector;
    if (!OnnxRuntime::initialise() || !detector.loadModel(juce::File(PITCHNET_SWIFT_F0_MODEL)))
    {
        std::printf("skipped: no ONNX Runtime here\n");
        return 0;
    }
    auto run = [&](const std::vector<float> &x, bool lowNotes)
    {
        return detector.extractF0(x.data(), static_cast<int>(x.size()), kRate, SwiftF0PitchDetector::DEFAULT_THRESHOLD,
                                  SwiftF0PitchDetector::F0_MIN, SwiftF0PitchDetector::F0_MAX, lowNotes);
    };

    for (const double hz : {41.2034, 43.6535, 46.2493}) // E1, F1, F#1
    {
        const auto x = pluck(hz);
        if (hz < 45.0) // F#1 is so near the limit that the model may place it there by itself
            CHECK(found(run(x, false), hz) < 0.2);
        CHECK(found(run(x, true), hz) > 0.8);
    }

    // Notes the model hears by itself come out exactly as before.
    const auto a = pluck(110.0);
    CHECK(run(a, true) == run(a, false));

    for (const float hz : run(std::vector<float>(static_cast<size_t>(2 * kRate), 0.0f), true))
        CHECK(hz == 0.0f);

    // Read from both ends: nothing the first pass found changes, and the note
    // starts no later.
    std::vector<float> swell(static_cast<size_t>(kRate), 0.0f);
    const auto tone = pluck(220.0);
    for (size_t i = 0; i < swell.size() / 2; ++i)
        swell[swell.size() / 2 + i] = tone[i] * std::min(1.0f, static_cast<float>(i) / (0.12f * kRate));
    const auto one = run(swell, false);
    const auto two = detector.extractF0(swell.data(), static_cast<int>(swell.size()), kRate,
                                        SwiftF0PitchDetector::DEFAULT_THRESHOLD, SwiftF0PitchDetector::F0_MIN,
                                        SwiftF0PitchDetector::F0_MAX, false, true);
    CHECK(one.size() == two.size());
    for (size_t i = 0; i < one.size(); ++i)
        CHECK(one[i] <= 0.0f || one[i] == two[i]);

    // Gaps in another detector's 10 ms curve.
    std::vector<float> curve{0.0f, 0.0f, 300.0f, 0.0f};
    SwiftF0PitchDetector::fillGaps(curve, 0.010, {100.0f, 100.0f, 0.0f});
    CHECK(curve[0] == 100.0f && std::fabs(curve[1] - 100.0f) < 0.01f && curve[2] == 300.0f && curve[3] == 0.0f);
    return 0;
}
