#include "../Source/Audio/Synthesis/PeakCeiling.h"
#include "TestAssert.h"

#include <iostream>
#include <random>

namespace
{
constexpr int kRate = 44100;

// Decaying pulses at 60 Hz, quiet for a second, loud for a second, quiet again.
std::vector<float> pulses(float quiet, float loud)
{
    std::vector<float> x(3 * kRate, 0.0f);
    for (int start = 0; start < static_cast<int>(x.size()); start += 735)
        for (int i = 0; i < 735 && start + i < static_cast<int>(x.size()); ++i)
            x[start + i] = (start / kRate == 1 ? loud : quiet) * std::exp(-i / 90.0f) *
                           std::cos(0.12f * static_cast<float>(i));
    return x;
}
} // namespace

int main()
{
    // Under the ceiling: not a bit changes.
    const auto low = pulses(0.3f, 0.5f);
    auto same = low;
    peakceiling::apply(same, 0.5f, kRate);
    CHECK(same == low);
    same = low;
    peakceiling::apply(same, 0.0f, kRate); // no ceiling known
    CHECK(same == low);

    // Over it: held to the ceiling, the quiet parts away from it untouched.
    const auto hot = pulses(0.3f, 0.9f);
    auto held = hot;
    peakceiling::apply(held, 0.6f, kRate);
    float peak = 0.0f, steepest = 0.0f, lastGain = 1.0f;
    size_t lastAt = 0;
    for (size_t i = 0; i < held.size(); ++i)
    {
        peak = std::max(peak, std::abs(held[i]));
        if (std::abs(hot[i]) > 1.0e-3f)
        {
            const float gain = held[i] / hot[i];
            if (i > lastAt)
                steepest = std::max(steepest, std::abs(gain - lastGain) / static_cast<float>(i - lastAt));
            lastGain = gain;
            lastAt = i;
        }
    }
    CHECK(peak <= 0.6f && peak > 0.59f);
    CHECK(steepest < 0.001f); // turned down over milliseconds, never a step
    CHECK(std::equal(held.begin(), held.begin() + kRate - 3000, hot.begin()));
    CHECK(std::equal(held.end() - kRate + 3000, held.end(), hot.end() - kRate + 3000));

    // Any material, any ceiling: never above it, always finite.
    std::mt19937 random(5);
    std::uniform_real_distribution<float> level(-1.5f, 1.5f);
    for (int round = 0; round < 200; ++round)
    {
        std::vector<float> x(1 + random() % 9000);
        for (auto& v : x)
            v = random() % 40 ? 0.2f * level(random) : level(random);
        const float ceiling = 0.05f + 0.01f * static_cast<float>(random() % 120);
        peakceiling::apply(x, ceiling, kRate);
        for (float v : x)
            CHECK(std::isfinite(v) && std::abs(v) <= ceiling);
    }
    std::cout << "Peak ceiling tests passed\n";
}
