#pragma once

#include "../JuceHeader.h"

#include <cmath>
#include <limits>
#include <memory>

// Rendered audio, packed without loss at 24 bits (FLAC) for an archive: about a
// fifth of its size as floats. A four-minute take is 45 MB as floats, and a host
// writes the archive into its project file, as text, at every save.
namespace pitchnet::packedAudio
{
// `gain` is what the unpacked audio is multiplied by: 1, or its peak where that
// is over full scale. False: it can't be packed (write it plain).
inline bool pack(juce::AudioBuffer<float> audio, double rate,
                 juce::MemoryBlock &out, float &gain)
{
  out.reset();
  if (audio.getNumSamples() == 0 || audio.getNumChannels() == 0)
    return false;
  const float peak = audio.getMagnitude(0, audio.getNumSamples());
  if (!std::isfinite(peak))
    return false;
  gain = juce::jmax(1.0f, peak * 1.0001f);
  audio.applyGain(1.0f / gain);

  juce::FlacAudioFormat flac;
  auto stream = std::make_unique<juce::MemoryOutputStream>(out, false);
  std::unique_ptr<juce::AudioFormatWriter> writer(flac.createWriterFor(
      stream.get(), rate, static_cast<unsigned>(audio.getNumChannels()), 24, {},
      0));
  if (writer == nullptr)
    return false;
  stream.release(); // the writer's now
  const bool written =
      writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
  writer.reset();
  if (!written)
    out.reset();
  return written && out.getSize() > 0;
}

inline bool unpack(const juce::MemoryBlock &data, int numSamples, float gain,
                   juce::AudioBuffer<float> &audio)
{
  juce::FlacAudioFormat flac;
  std::unique_ptr<juce::AudioFormatReader> reader(
      flac.createReaderFor(new juce::MemoryInputStream(data, false), true));
  if (reader == nullptr || numSamples <= 0 ||
      reader->lengthInSamples < numSamples)
    return false;
  audio.setSize(static_cast<int>(reader->numChannels), numSamples);
  if (!reader->read(&audio, 0, numSamples, 0, true, true))
    return false;
  audio.applyGain(gain);
  return true;
}
} // namespace pitchnet::packedAudio
