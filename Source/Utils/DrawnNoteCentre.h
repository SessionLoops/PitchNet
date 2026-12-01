#pragma once

#include <cmath>
#include <vector>

// Where a note's blob goes after a pitch curve is drawn over it.
//
// A note's pitch centre comes from the note detector, not from the mean of
// its curve; on a note whose curve falls away at the end the two differ by up
// to a semitone. Re-centring on the plain mean dropped the blob as soon as a
// drawing touched the note, even with the curve left as it was (#38). So the
// detector's offset from the mean is kept for the part of the curve the
// drawing left alone: an untouched curve keeps its blob exactly where it was,
// a fully redrawn one lands on the mean of what was drawn, and a partly
// redrawn one falls in between.
//
// Curves are absolute MIDI per frame over the whole take; only voiced frames
// in [startFrame, endFrame) count (an empty mask counts every frame). Returns
// `currentMidi` when the note has no usable frames.
inline float drawnNoteCentre(float currentMidi,
                             const std::vector<float> &curveBefore,
                             const std::vector<float> &curveDrawn,
                             const std::vector<bool> &voicedMask,
                             int startFrame, int endFrame) {
  const int limit = static_cast<int>(
      std::min(curveBefore.size(), curveDrawn.size()));
  double drawnSum = 0.0, beforeSum = 0.0;
  int count = 0, unchanged = 0;
  for (int frame = std::max(0, startFrame); frame < std::min(endFrame, limit);
       ++frame) {
    const bool voiced = voicedMask.empty() ||
                        (frame < static_cast<int>(voicedMask.size()) &&
                         voicedMask[static_cast<size_t>(frame)]);
    const float drawn = curveDrawn[static_cast<size_t>(frame)];
    const float before = curveBefore[static_cast<size_t>(frame)];
    if (!voiced || !std::isfinite(drawn) || !std::isfinite(before))
      continue;
    drawnSum += drawn;
    beforeSum += before;
    ++count;
    if (std::abs(drawn - before) < 1.0e-4f)
      ++unchanged;
  }
  if (count == 0)
    return currentMidi;
  const double drawnMean = drawnSum / count;
  const double detectorOffset = currentMidi - beforeSum / count;
  const double keptShare = static_cast<double>(unchanged) / count;
  return static_cast<float>(drawnMean + keptShare * detectorOffset);
}
