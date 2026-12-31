// RMVPE in pieces: a long take stays in time, and reading only the wanted frames gives what reading all of it does. PitchGaps: which are wanted.
#include "../Source/Audio/Analysis/PitchGaps.h"
#include "../Source/Audio/RMVPEPitchDetector.h"
#include "../Source/Utils/OnnxRuntime.h"
#include "TestAssert.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
constexpr int kRate = 44100;

// Voice-like notes of 0.5 s, 220 and 330 Hz in turn.
std::vector<float> song(int seconds)
{
    std::vector<float> x(static_cast<size_t>(seconds * kRate));
    double phase = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const bool high = (i / (kRate / 2)) % 2 == 1;
        phase += 2.0 * 3.14159265358979 * (high ? 330.0 : 220.0) / kRate;
        for (int h = 1; h <= 12; ++h)
            x[i] += static_cast<float>(0.12 * std::sin(phase * h) / h);
    }
    return x;
}

void gaps()
{
    // 1 s of sound, 1 s of near silence, 1 s of sound; a pitch for the first half second only.
    std::vector<float> x(3 * 16000, 1.0e-6f);
    for (int i = 0; i < 16000; ++i)
        x[static_cast<size_t>(i)] = x[static_cast<size_t>(i + 32000)] = 0.3f * std::sin(0.08f * static_cast<float>(i));
    std::vector<float> curve(301, 0.0f);
    std::fill(curve.begin(), curve.begin() + 50, 200.0f);
    const auto g = pitchgaps::find(curve, x.data(), static_cast<int>(x.size()), 16000);
    CHECK(g.size() == curve.size());
    CHECK(!g[20] && g[70] && !g[150] && g[250]);
}
} // namespace

int main()
{
    gaps();
    const juce::File model(PITCHNET_RMVPE_MODEL);
    RMVPEPitchDetector detector;
    if (!model.existsAsFile() || !OnnxRuntime::initialise() || !detector.loadModel(model))
    {
        std::printf("skipped: no RMVPE model or no ONNX Runtime here\n");
        return 0;
    }
    constexpr int seconds = 95;
    const auto x = song(seconds);
    const auto all = detector.extractF0(x.data(), static_cast<int>(x.size()), kRate);
    CHECK(static_cast<int>(all.size()) == seconds * 100 + 1);

    // The middle of each note, to the end of the take.
    int right = 0;
    for (int n = 0; n < seconds * 2; ++n)
    {
        const float hz = all[static_cast<size_t>(n * 50 + 25)];
        right += hz > 0.0f && std::fabs(12.0f * std::log2(hz / (n % 2 ? 330.0f : 220.0f))) < 0.5f ? 1 : 0;
    }
    CHECK(right >= seconds * 2 - 4);
    // The last notes change when they should (each piece once added a frame, 10 ms in 29 s).
    double late = 0.0;
    int changes = 0;
    for (int n = seconds * 2 - 20; n < seconds * 2 - 1; ++n)
        for (int f = n * 50 - 12; f < n * 50 + 12; ++f)
        {
            const bool a = all[static_cast<size_t>(f)] > 270.0f, b = all[static_cast<size_t>(f + 1)] > 270.0f;
            if (a != b)
            {
                late += f + 0.5 - n * 50;
                ++changes;
            }
        }
    std::printf("changes %d, %.2f frames late\n", changes, late / std::max(1, changes));
    CHECK(changes >= 15 && std::fabs(late / changes) < 1.5);

    std::vector<char> wanted(all.size(), 0);
    for (int f = 3000; f < 3120; ++f)
        wanted[static_cast<size_t>(f)] = 1;
    wanted[8000] = 1;
    const auto some = detector.extractF0(x.data(), static_cast<int>(x.size()), kRate,
                                         RMVPEPitchDetector::DEFAULT_THRESHOLD, wanted);
    CHECK(some.size() == all.size());
    int near = 0;
    for (size_t f = 0; f < some.size(); ++f)
    {
        CHECK(wanted[f] || some[f] == 0.0f);
        near += wanted[f] && some[f] > 0.0f && all[f] > 0.0f && std::fabs(some[f] / all[f] - 1.0f) < 0.02f ? 1 : 0;
    }
    CHECK(near >= 110);

    detector.unload();
    CHECK(!detector.isLoaded());
    CHECK(detector.extractF0(x.data(), kRate, kRate).empty());
    CHECK(detector.loadModel(model));
    CHECK(!detector.extractF0(x.data(), kRate, kRate).empty());
    std::printf("RMVPE tests passed\n");
    return 0;
}
