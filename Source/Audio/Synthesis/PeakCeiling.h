#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace peakceiling {

/**
 * Keeps a render's peaks at or under a ceiling: the recording's own peak.
 *
 * Matching the loudness of a downward shift raises its peaks, because the same
 * energy sits in fewer pulses (about 3 dB for an octave). On a hot take they
 * would pass full scale, and the plug-in clips its output there.
 *
 * The gain is turned down smoothly around the peaks that need it and left at
 * exactly 1 everywhere else. It moves over a window longer than the lowest
 * pitch period, so it follows the phrase, not the waveform inside a cycle.
 */
inline void apply(std::vector<float> &audio, float ceiling, int sampleRate) {
  if (audio.empty() || !(ceiling > 0.0f) || sampleRate <= 0)
    return;

  constexpr int kBlock = 32;
  const int blocks = (static_cast<int>(audio.size()) + kBlock - 1) / kBlock;
  // Reach of the smoothing on each side of a peak.
  const int reach = std::max(2, static_cast<int>(std::lround(0.030 * sampleRate / kBlock)));

  std::vector<float> needed(static_cast<size_t>(blocks), 1.0f);
  bool over = false;
  for (int block = 0; block < blocks; ++block) {
    float peak = 0.0f;
    const size_t end = std::min(audio.size(), static_cast<size_t>(block + 1) * kBlock);
    for (size_t i = static_cast<size_t>(block) * kBlock; i < end; ++i)
      peak = std::max(peak, std::abs(audio[i]));
    if (peak > ceiling) {
      needed[static_cast<size_t>(block)] = ceiling / peak;
      over = true;
    }
  }
  if (!over)
    return;

  // The lowest gain any block within reach needs, then a Hann average over a
  // window one block shorter: every average that covers a peak is made only of
  // values low enough for it, including the interpolation between blocks.
  std::vector<float> held(needed.size(), 1.0f);
  for (int block = 0; block < blocks; ++block) {
    if (needed[static_cast<size_t>(block)] >= 1.0f)
      continue;
    const int first = std::max(0, block - reach), last = std::min(blocks - 1, block + reach);
    for (int i = first; i <= last; ++i)
      held[static_cast<size_t>(i)] =
          std::min(held[static_cast<size_t>(i)], needed[static_cast<size_t>(block)]);
  }
  const int half = reach - 1;
  std::vector<double> weight(static_cast<size_t>(2 * half + 1));
  double total = 0.0;
  for (int i = -half; i <= half; ++i)
    total += weight[static_cast<size_t>(i + half)] =
        0.5 + 0.5 * std::cos(3.14159265358979323846 * i / (half + 1));
  std::vector<float> gain(needed.size(), 1.0f);
  for (int block = 0; block < blocks; ++block) {
    double sum = 0.0;
    bool touched = false;
    for (int i = -half; i <= half; ++i) {
      const float value = held[static_cast<size_t>(std::clamp(block + i, 0, blocks - 1))];
      touched |= value < 1.0f;
      sum += weight[static_cast<size_t>(i + half)] * value;
    }
    if (touched)
      gain[static_cast<size_t>(block)] = static_cast<float>(sum / total);
  }

  for (size_t i = 0; i < audio.size(); ++i) {
    const double position = (static_cast<double>(i) - 0.5 * (kBlock - 1)) / kBlock;
    const int left = std::clamp(static_cast<int>(std::floor(position)), 0, blocks - 1);
    const int right = std::min(left + 1, blocks - 1);
    const float a = gain[static_cast<size_t>(left)], b = gain[static_cast<size_t>(right)];
    if (a >= 1.0f && b >= 1.0f)
      continue;
    const float amount = static_cast<float>(std::clamp(position - left, 0.0, 1.0));
    audio[i] = std::clamp(audio[i] * (a + (b - a) * amount), -ceiling, ceiling);
  }
}

} // namespace peakceiling
