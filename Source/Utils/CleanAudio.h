#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstdint>
#include <cstring>

/** What a recording may bring in and no model or filter can take: samples that
    are not numbers become 0, and ones beyond +60 dB are held there. Returns how
    many there were. */
inline int cleanAudio(juce::AudioBuffer<float>& audio)
{
    constexpr float limit = 1000.0f;
    int changed = 0;
    for (int channel = 0; channel < audio.getNumChannels(); ++channel)
    {
        const float* read = audio.getReadPointer(channel);
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            // By the bits: a compiler told that all numbers are finite drops std::isfinite.
            std::uint32_t bits;
            std::memcpy(&bits, read + i, sizeof(bits));
            const bool number = (bits & 0x7f800000u) != 0x7f800000u;
            if (number && read[i] <= limit && read[i] >= -limit)
                continue;
            audio.setSample(channel, i, !number ? 0.0f : read[i] > 0.0f ? limit : -limit);
            ++changed;
        }
    }
    return changed;
}
