#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace pitchgaps
{
/** The 10 ms frames where `curve` has no pitch although something sounds: at
    most 35 dB under the loudest within half a second, and 60 dB under the
    loudest of all. */
inline std::vector<char> find(const std::vector<float>& curve, const float* samples, int numSamples, int sampleRate)
{
    constexpr int around = 50;
    const int frames = static_cast<int>(curve.size());
    std::vector<float> energy(static_cast<size_t>(frames + 1), 0.0f); // of the 10 ms from each frame's centre on
    float top = 0.0f;
    for (int k = 0; k <= frames; ++k)
    {
        const auto at = [&](int f) { return static_cast<int>(std::min<double>(numSamples, f * 0.01 * sampleRate)); };
        float sum = 0.0f;
        for (int i = at(k); i < at(k + 1); ++i)
            sum += samples[i] * samples[i];
        energy[static_cast<size_t>(k)] = sum;
    }
    const auto level = [&](int k)
    { return energy[static_cast<size_t>(k)] + (k > 0 ? energy[static_cast<size_t>(k - 1)] : 0.0f); };
    for (int k = 0; k < frames; ++k)
        top = std::max(top, level(k));

    std::vector<char> gaps(static_cast<size_t>(frames), 0);
    for (int k = 0; k < frames; ++k)
    {
        const float here = level(k);
        if (curve[static_cast<size_t>(k)] > 0.0f || here <= 1.0e-6f * top)
            continue;
        float near = 0.0f;
        for (int j = std::max(0, k - around); j <= std::min(frames - 1, k + around); ++j)
            near = std::max(near, level(j));
        gaps[static_cast<size_t>(k)] = here >= 3.162e-4f * near;
    }
    return gaps;
}
} // namespace pitchgaps
