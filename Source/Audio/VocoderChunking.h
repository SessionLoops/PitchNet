#pragma once

// Joining the chunks of a long vocoder render (#39).
//
// The vocoder renders long inputs in chunks. Each chunk starts its harmonic
// oscillator at its own phase, so two chunks rendering the same vowel are
// arbitrarily out of phase. The old join was a 186 ms linear crossfade at a
// fixed 1008-frame step, starting on the new chunk's first frames: when that
// landed inside a sustained vowel the two copies cancelled, a dip of 3-8 dB.
//
// Here each join goes where it does least harm and is lined up first:
//   1. The join sits in the longest unvoiced run in the last 40% of the chunk
//      (a breath, pause or consonant), so in real vocals there is nothing to
//      cancel. With no unvoiced frame there, it takes the quietest frame.
//   2. The next chunk starts kLeadFrames before the join, so its own start-up
//      is discarded, and the join stays kTailFrames clear of the previous
//      chunk's end. Overlap is the same 16 frames as before.
//   3. The new chunk is delayed by up to half a period so its cycles line up
//      with the previous chunk's at the join (as CommitPhaseAlign.h does for
//      commits), then crossfaded over ~23 ms. The delay relaxes back to zero
//      across the new chunk, so timing never drifts (well under a cent).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace vocoderchunk
{

constexpr size_t kLeadFrames = 8;
constexpr size_t kTailFrames = 8;
constexpr int kFadeHalfSamples = 512;
constexpr int kCorrelationWindow = 1024;
constexpr double kMinAlignedCorrelation = 0.5;

// Frame of the join between a chunk starting at `chunkStart` and its
// successor, given the previous chunk ends at `chunkEnd`. `voiced` may be
// empty (no hint); `energy` is a per-frame loudness (may be empty).
inline size_t chooseJoinFrame(size_t chunkStart, size_t chunkEnd,
                              size_t maxChunkFrames,
                              const std::vector<uint8_t> &voiced,
                              const std::vector<float> &energy)
{
  const size_t lo = chunkStart + std::max<size_t>(kLeadFrames + 1,
                                                  maxChunkFrames * 6 / 10);
  const size_t hi =
      std::max(lo + 1, chunkEnd > kTailFrames ? chunkEnd - kTailFrames : lo + 1);

  if (!voiced.empty())
  {
    size_t bestStart = 0, bestLength = 0;
    for (size_t i = lo; i < hi && i < voiced.size();)
    {
      if (voiced[i] != 0)
      {
        ++i;
        continue;
      }
      size_t j = i;
      while (j < hi && j < voiced.size() && voiced[j] == 0)
        ++j;
      if (j - i > bestLength)
      {
        bestStart = i;
        bestLength = j - i;
      }
      i = j;
    }
    if (bestLength > 0)
      return bestStart + bestLength / 2;
  }

  if (!energy.empty())
  {
    size_t best = hi - 1;
    float bestEnergy = 0.0f;
    bool found = false;
    for (size_t i = lo; i < hi && i < energy.size(); ++i)
      if (!found || energy[i] < bestEnergy)
      {
        best = i;
        bestEnergy = energy[i];
        found = true;
      }
    return best;
  }
  return hi - 1;
}

// Delay (in samples, |lag| <= ~half a period) that best lines `next` up with
// `prev` around sample `centre`; 0 when nothing periodic matches well.
inline int alignmentLag(const std::vector<float> &prev, size_t prevValidEnd,
                        const std::vector<float> &next, long nextOffset,
                        long centre, double periodSamples)
{
  const long half = kCorrelationWindow / 2;
  const int maxLag = static_cast<int>(
      std::clamp(periodSamples * 0.5 + 1.0, 1.0, 400.0));
  const long first = centre - half;
  const long last = centre + half;
  if (first < 0 || last > static_cast<long>(prevValidEnd))
    return 0;
  auto nextAt = [&](long sample) -> double {
    const long i = sample - nextOffset;
    return (i >= 0 && i < static_cast<long>(next.size()))
               ? next[static_cast<size_t>(i)]
               : 0.0;
  };
  double prevEnergy = 0.0;
  for (long s = first; s < last; ++s)
    prevEnergy += double(prev[size_t(s)]) * prev[size_t(s)];
  if (prevEnergy <= 1.0e-9)
    return 0;

  double bestScore = -2.0;
  int bestLag = 0;
  for (int lag = -maxLag; lag <= maxLag; ++lag)
  {
    double dot = 0.0, nextEnergy = 0.0;
    for (long s = first; s < last; ++s)
    {
      const double n = nextAt(s - lag);
      dot += double(prev[size_t(s)]) * n;
      nextEnergy += n * n;
    }
    if (nextEnergy <= 1.0e-9)
      continue;
    const double score = dot / std::sqrt(prevEnergy * nextEnergy);
    if (score > bestScore ||
        (score == bestScore && std::abs(lag) < std::abs(bestLag)))
    {
      bestScore = score;
      bestLag = lag;
    }
  }
  return bestScore >= kMinAlignedCorrelation ? bestLag : 0;
}

// Renders `numFrames` in chunks of at most `maxChunkFrames` through
// `renderChunk(start, end)` (empty result = failure) and joins them.
// Returns empty on failure or cancellation.
inline std::vector<float> renderChunked(
    size_t numFrames, size_t maxChunkFrames, int hopSize, int sampleRate,
    const std::vector<float> &f0, const std::vector<uint8_t> &voiced,
    const std::vector<float> &energy,
    const std::function<std::vector<float>(size_t, size_t)> &renderChunk,
    const std::function<bool()> &cancelled = {})
{
  if (numFrames == 0 || hopSize <= 0)
    return {};
  if (numFrames <= maxChunkFrames || maxChunkFrames <= kLeadFrames + kTailFrames + 4)
    return renderChunk(0, numFrames);

  const size_t hop = static_cast<size_t>(hopSize);
  const size_t totalSamples = numFrames * hop;
  std::vector<float> out(totalSamples, 0.0f);

  size_t chunkStart = 0;
  size_t chunkEnd = std::min(maxChunkFrames, numFrames);
  {
    auto first = renderChunk(chunkStart, chunkEnd);
    if (first.empty())
      return {};
    const size_t n = std::min(first.size(), totalSamples);
    std::copy_n(first.begin(), n, out.begin());
  }
  size_t validEnd = std::min(chunkEnd * hop, totalSamples);

  while (chunkEnd < numFrames)
  {
    if (cancelled && cancelled())
      return {};
    const size_t join = chooseJoinFrame(chunkStart, chunkEnd, maxChunkFrames,
                                        voiced, energy);
    const size_t nextStart = join - kLeadFrames;
    const size_t nextEnd = std::min(nextStart + maxChunkFrames, numFrames);
    auto next = renderChunk(nextStart, nextEnd);
    if (next.empty())
      return {};

    const long nextOffset = static_cast<long>(nextStart * hop);
    const long centre = static_cast<long>(join * hop);
    const float hz = join < f0.size() ? f0[join] : 0.0f;
    const int lag =
        hz > 0.0f ? alignmentLag(out, validEnd, next, nextOffset, centre,
                                 sampleRate / double(hz))
                  : 0;

    const long fadeStart = centre - kFadeHalfSamples;
    const long writeEnd = std::min<long>(
        nextOffset + static_cast<long>(next.size()),
        static_cast<long>(totalSamples));
    // The delay holds through the fade, then relaxes to zero by the end of
    // this chunk - or by the end of the render if this is the last chunk.
    const double relaxSpan =
        std::max(1.0, double(writeEnd) - double(centre + kFadeHalfSamples));
    for (long s = std::max<long>(0, fadeStart); s < writeEnd; ++s)
    {
      double delay = lag;
      if (s > centre + kFadeHalfSamples)
        delay = lag * (1.0 - (double(s) - (centre + kFadeHalfSamples)) / relaxSpan);
      const double pos = double(s - nextOffset) - delay;
      const long i = static_cast<long>(std::floor(pos));
      const double f = pos - double(i);
      auto at = [&](long k) -> double {
        k = std::clamp<long>(k, 0, static_cast<long>(next.size()) - 1);
        return next[static_cast<size_t>(k)];
      };
      const float value = static_cast<float>(at(i) + f * (at(i + 1) - at(i)));

      float blend = 1.0f;
      if (s < centre + kFadeHalfSamples)
      {
        const float t = float(s - fadeStart) / float(2 * kFadeHalfSamples);
        const float u = std::clamp(t, 0.0f, 1.0f);
        blend = u * u * (3.0f - 2.0f * u);
      }
      auto &dst = out[static_cast<size_t>(s)];
      dst = dst + blend * (value - dst);
    }

    validEnd = static_cast<size_t>(writeEnd);
    chunkStart = nextStart;
    chunkEnd = nextEnd;
  }

  out.resize(validEnd);
  return out;
}

// Per-frame loudness for choosing quiet joins: mean of the log-mel bins.
inline std::vector<float>
melEnergy(const std::vector<std::vector<float>> &mel, size_t numFrames)
{
  std::vector<float> energy(numFrames, 0.0f);
  for (size_t i = 0; i < numFrames && i < mel.size(); ++i)
  {
    double sum = 0.0;
    for (float v : mel[i])
      sum += v;
    energy[i] = mel[i].empty() ? 0.0f : static_cast<float>(sum / mel[i].size());
  }
  return energy;
}

} // namespace vocoderchunk
