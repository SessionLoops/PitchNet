#include "IncrementalSynthesizer.h"
#include "PeakCeiling.h"
#include "SmallPitch.h"
#include "CommitPhaseAlign.h"
#include "UntouchedRestore.h"
#include "BreathSibilanceProtection.h"
#include "FormantShifter.h"
#include "../BreathSibilanceAnalysis.h"
#include "../NoteTiming.h"
#include "../ProjectGain.h"
#include "OriginalWaveformRestore.h"
#include "../../Utils/NoteGainCurve.h"
#include "../../Utils/AppLogger.h"
#include "../../Utils/Constants.h"
#include "../../Utils/Localization.h"
#include "../../Utils/TimingRegionUtils.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace {
constexpr int kAdjacentFrameTolerance = 1;
constexpr int kTimingClearFadeSamples = 128;

struct EditedClusterSelection {
  std::vector<uint8_t> members;
  int startFrame = -1;
  int endFrame = -1;
};

struct PreservedTimingSpan {
  int sourceStart = 0;
  int sourceEnd = 0;
  int destinationStart = 0;
  int destinationEnd = 0;
  bool leading = false;
};

struct AudioMovePatch {
  int destinationStartSample = 0;
  std::vector<float> samples;
  int clearStartSample = -1;
  int clearEndSample = -1;
  bool releaseBeforeClear = false;
  bool attackAfterClear = false;
};

struct CommitFrameRange {
  int start = 0;
  int end = 0;
};

bool hasTimingEdit(const Note &note) {
  return note.getStartFrame() != note.getSrcStartFrame() ||
         note.getEndFrame() != note.getSrcEndFrame();
}

// A timing edit needs a broad waveform commit only while its output position
// differs from the position already represented in the composite waveform.
// A note can remain timing-edited after that render, so comparing against the
// immutable source bounds here would incorrectly broaden later pitch commits.
bool hasPendingTimingPositionChange(const Note &note) {
  // Which position this note's audio currently occupies in the composite.
  //
  // The rendered frames only mean anything once something has actually been
  // rendered: they are stamped at construction and are not maintained by
  // setStartFrame, so on a note that has never been rendered they are a
  // stale snapshot of wherever the note was first created. Measured on a
  // freshly detected take: cur=[12,41) src=[12,41) rendered=[14,41) - two
  // frames of drift, no timing edit anywhere, yet the naive comparison
  // reported a pending move. That false positive sets needsF0RangeCommit,
  // which replaces the commit range for one note with the entire F0 dirty
  // range: a single pitch edit rewriting 1.74 s of a 2.4 s region.
  //
  // Before the first render the note's audio is still sitting at its source
  // position, so that is what a move has to be measured against. This keeps
  // the case the expansion exists for - a note retimed but not yet rendered
  // still reports the move, and both its old and new positions get
  // committed - while a pitch-only edit correctly reports none.
  const bool rendered = note.hasRenderedEdit();
  const int occupiedStart =
      rendered ? note.getRenderedStartFrame() : note.getSrcStartFrame();
  const int occupiedEnd =
      rendered ? note.getRenderedEndFrame() : note.getSrcEndFrame();

  return note.getStartFrame() != occupiedStart ||
         note.getEndFrame() != occupiedEnd;
}

std::vector<PreservedTimingSpan>
getPreservedTimingSpans(const Project &project, const Note &note) {
  std::vector<PreservedTimingSpan> spans;
  if (note.isRest())
    return spans;

  const auto region = timingRegions::getSourceRegion(project, note);
  if (note.getStartFrame() != note.getSrcStartFrame() &&
      timingRegions::isFirstNote(project, note)) {
    const int offset = note.getStartFrame() - note.getSrcStartFrame();
    if (region.start < note.getSrcStartFrame())
      spans.push_back({region.start, note.getSrcStartFrame(),
                       region.start + offset, note.getStartFrame(), true});
  }
  if (note.getEndFrame() != note.getSrcEndFrame() &&
      timingRegions::isLastNote(project, note)) {
    const int offset = note.getEndFrame() - note.getSrcEndFrame();
    if (note.getSrcEndFrame() < region.end)
      spans.push_back({note.getSrcEndFrame(), region.end, note.getEndFrame(),
                       region.end + offset, false});
  }
  return spans;
}

std::vector<float> interpolateMelFrame(
    const std::vector<std::vector<float>> &mel, double sourceFrame) {
  if (mel.empty())
    return {};

  sourceFrame = std::clamp(sourceFrame, 0.0,
                           static_cast<double>(mel.size() - 1));
  const int left = static_cast<int>(std::floor(sourceFrame));
  const int right = std::min(left + 1, static_cast<int>(mel.size()) - 1);
  const float amount = static_cast<float>(sourceFrame - left);
  const size_t bins = std::min(mel[static_cast<size_t>(left)].size(),
                               mel[static_cast<size_t>(right)].size());
  std::vector<float> frame(bins, 0.0f);
  for (size_t bin = 0; bin < bins; ++bin)
    frame[bin] = mel[static_cast<size_t>(left)][bin] * (1.0f - amount) +
                 mel[static_cast<size_t>(right)][bin] * amount;
  return frame;
}

// A retimed note's frames read the mel through its time map
// (NoteTiming.h): the vowel is stretched, consonants are copied frame for
// frame, so an "s" or a "t" keeps its recorded length.
void retimeMelInterval(const std::vector<std::vector<float>> &sourceMel,
                       const notetiming::TimeMap &map, int destinationStart,
                       int destinationEnd, int rangeStart, int rangeEnd,
                       std::vector<std::vector<float>> &melRange) {
  if (destinationEnd <= destinationStart)
    return;

  const int overlapStart = std::max(rangeStart, destinationStart);
  const int overlapEnd = std::min(rangeEnd, destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame)
    melRange[static_cast<size_t>(frame - rangeStart)] =
        interpolateMelFrame(sourceMel, map.sourceFrameAt(frame));
}

void moveMelInterval(const std::vector<std::vector<float>> &sourceMel,
                     const PreservedTimingSpan &span, int rangeStart,
                     int rangeEnd,
                     std::vector<std::vector<float>> &melRange) {
  const int overlapStart = std::max(rangeStart, span.destinationStart);
  const int overlapEnd = std::min(rangeEnd, span.destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame) {
    const int sourceFrame = span.sourceStart + frame - span.destinationStart;
    if (sourceFrame >= 0 && sourceFrame < static_cast<int>(sourceMel.size()))
      melRange[static_cast<size_t>(frame - rangeStart)] =
          sourceMel[static_cast<size_t>(sourceFrame)];
  }
}

void applyNoteTimingToMel(const Project &project, int rangeStart,
                          int rangeEnd,
                          std::vector<std::vector<float>> &melRange) {
  const auto &sourceMel = project.getAudioData().melSpectrogram;
  for (const auto &note : project.getNotes()) {
    if (note.isRest() || !hasTimingEdit(note))
      continue;

    for (const auto &span : getPreservedTimingSpans(project, note))
      moveMelInterval(sourceMel, span, rangeStart, rangeEnd, melRange);

    if (note.getSrcDurationFrames() > 0)
      retimeMelInterval(sourceMel,
                        notetiming::forNote(project.getAudioData(), note),
                        note.getStartFrame(), note.getEndFrame(), rangeStart,
                        rangeEnd, melRange);
  }
}

void moveSourceFrameInterval(const PreservedTimingSpan &span, int rangeStart,
                             int rangeEnd,
                             std::vector<double> &sourceFrameMap) {
  const int overlapStart = std::max(rangeStart, span.destinationStart);
  const int overlapEnd = std::min(rangeEnd, span.destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame)
    sourceFrameMap[static_cast<size_t>(frame - rangeStart)] =
        static_cast<double>(span.sourceStart + frame - span.destinationStart);
}

void retimeSourceFrameInterval(const notetiming::TimeMap &map,
                               int destinationStart, int destinationEnd,
                               int rangeStart, int rangeEnd,
                               std::vector<double> &sourceFrameMap) {
  if (destinationEnd <= destinationStart)
    return;

  const int overlapStart = std::max(rangeStart, destinationStart);
  const int overlapEnd = std::min(rangeEnd, destinationEnd);
  for (int frame = overlapStart; frame < overlapEnd; ++frame)
    sourceFrameMap[static_cast<size_t>(frame - rangeStart)] =
        map.sourceFrameAt(frame);
}

// The phase-vocoder counterpart of applyNoteTimingToMel(): the vocoder path
// retimes the mel it feeds the model, this path retimes where the analysis
// window reads from. Same spans, same order, so both engines place a
// retimed note identically.
void applyNoteTimingToSourceFrames(const Project &project, int rangeStart,
                                   int rangeEnd,
                                   std::vector<double> &sourceFrameMap) {
  for (const auto &note : project.getNotes()) {
    if (note.isRest() || !hasTimingEdit(note))
      continue;

    for (const auto &span : getPreservedTimingSpans(project, note))
      moveSourceFrameInterval(span, rangeStart, rangeEnd, sourceFrameMap);

    if (note.getSrcDurationFrames() > 0)
      retimeSourceFrameInterval(
          notetiming::forNote(project.getAudioData(), note),
          note.getStartFrame(), note.getEndFrame(), rangeStart, rangeEnd,
          sourceFrameMap);
  }
}

float interpolateF0(const std::vector<float> &f0, double frame) {
  if (f0.empty())
    return 0.0f;

  frame = std::clamp(frame, 0.0, static_cast<double>(f0.size() - 1));
  const int left = static_cast<int>(std::floor(frame));
  const int right = std::min(left + 1, static_cast<int>(f0.size()) - 1);
  const float leftValue = f0[static_cast<size_t>(left)];
  const float rightValue = f0[static_cast<size_t>(right)];

  // Never interpolate across an unvoiced gap: averaging a real pitch with a
  // zero would halve it and swing the ratio wildly for one frame.
  if (leftValue <= 0.0f)
    return rightValue;
  if (rightValue <= 0.0f)
    return leftValue;

  const float amount = static_cast<float>(frame - left);
  return leftValue * (1.0f - amount) + rightValue * amount;
}

void applyPreservedTimingToF0(const Project &project, int rangeStart,
                              int rangeEnd,
                              std::vector<float> &adjustedF0Range) {
  const auto &audioData = project.getAudioData();
  const auto &sourceF0 =
      audioData.denseF0.empty() ? audioData.f0 : audioData.denseF0;
  if (sourceF0.empty() || adjustedF0Range.empty())
    return;

  for (const auto &note : project.getNotes()) {
    for (const auto &span : getPreservedTimingSpans(project, note)) {
      const int overlapStart = std::max(rangeStart, span.destinationStart);
      const int overlapEnd = std::min(rangeEnd, span.destinationEnd);
      for (int frame = overlapStart; frame < overlapEnd; ++frame) {
        const int sourceFrame =
            span.sourceStart + frame - span.destinationStart;
        if (sourceFrame >= 0 &&
            sourceFrame < static_cast<int>(sourceF0.size()))
          adjustedF0Range[static_cast<size_t>(frame - rangeStart)] =
              sourceF0[static_cast<size_t>(sourceFrame)];
      }
    }
  }
}

// First frame at or after `frame` that is unvoiced (or the end of the take).
int voicedRunEnd(const Project &project, int frame) {
  const auto &voiced = project.getAudioData().voicedMask;
  const int count = static_cast<int>(voiced.size());
  frame = std::clamp(frame, 0, count);
  while (frame < count && voiced[static_cast<size_t>(frame)])
    ++frame;
  return frame;
}

// How far a note's pitch change reaches into its neighbours. The base pitch
// is smoothed with an 80 ms cosine kernel (BasePitchCurve::SMOOTH_WINDOW), so
// moving a note bends the curve up to 40 ms (3.4 frames at 512/44.1 kHz) past
// each of its edges. Committing only the note's own frames put the splice
// where the render and the recording are still ~0.8 st apart, and the two
// beat and cancel across the crossfade (#38: a dip of up to -12 dB after a
// split + move). One spare frame keeps the splice on audio whose pitch the
// edit did not touch.
constexpr int kPitchTransitionReachFrames = 5;

// Unvoiced holes this short inside a vowel are analysis dropouts, not
// consonants: the audio there is still periodic, so a splice in one would
// cancel like any other splice inside a vowel.
constexpr int kVoicedHoleBridgeFrames = 3;

// [start, end) widened to the whole voiced stretch(es) it touches, bridging
// holes up to kVoicedHoleBridgeFrames. Its edges are unvoiced (or the take's
// ends), where a splice has no cycles to cancel.
CommitFrameRange voicedStretchAround(const Project &project, int start,
                                     int end) {
  const auto &voiced = project.getAudioData().voicedMask;
  const int count = static_cast<int>(voiced.size());
  auto isVoiced = [&](int frame) {
    return frame >= 0 && frame < count && voiced[static_cast<size_t>(frame)];
  };
  start = std::clamp(start, 0, count);
  end = std::clamp(end, start, count);

  for (;;) {
    while (isVoiced(start - 1))
      --start;
    int k = start;
    while (k > 0 && !isVoiced(k - 1) && start - k <= kVoicedHoleBridgeFrames)
      --k;
    if (k > 0 && isVoiced(k - 1) && start - k <= kVoicedHoleBridgeFrames)
      start = k;
    else
      break;
  }
  for (;;) {
    while (isVoiced(end))
      ++end;
    int k = end;
    while (k < count && !isVoiced(k) && k - end <= kVoicedHoleBridgeFrames)
      ++k;
    if (k < count && isVoiced(k) && k - end <= kVoicedHoleBridgeFrames)
      end = k;
    else
      break;
  }
  return {start, end};
}

// Where an AI Resynthesis edit of [start, end) replaces the waveform: the
// note plus its pitch transition, run out to the unvoiced edges of the
// voiced stretch around it. The vocoder's output is never in phase with the
// recording, and every splice inside a vowel needed phase alignment that
// could only shrink the bump, not remove it (#38). Like Melodyne, render
// the whole voiced phrase instead, so no splice ever sits inside a vowel.
// The unedited notes it covers get the recording back (UntouchedRestore.h).
CommitFrameRange vocoderCommitExtent(const Project &project, int start,
                                     int end) {
  const int frameCount =
      static_cast<int>(project.getAudioData().voicedMask.size());
  start = std::max(0, start - kPitchTransitionReachFrames);
  end += kPitchTransitionReachFrames;
  if (frameCount > 0)
    end = std::min(frameCount, end);
  if (frameCount == 0)
    return {start, end};
  const auto stretch = voicedStretchAround(project, start, end);
  return {std::min(start, stretch.start), std::max(end, stretch.end)};
}

// Classic (PSOLA) mode keeps its output in phase with the recording up to an
// edited note, then carries that note's phase drift (its pitch shift) onward
// until the next voiced onset re-anchors it. Ending the commit at the note's
// right edge crossfaded the drifted render against the recording in the middle
// of a vowel, where they cancel (#38). So a PSOLA commit runs on to the end of
// the voiced run, where there is nothing to cancel - as Melodyne does. The
// unedited notes it covers come out of PSOLA at their own pitch, which is the
// recording delayed by the drift (a few ms) and otherwise ~38 dB below it.
std::vector<CommitFrameRange>
collectCommitFrameRanges(const Project &project, bool hasDirtyNoteAnchors,
                         int f0DirtyStart, int f0DirtyEnd,
                         bool extendToVoicedRunEnd,
                         bool extendToVoicedStretch) {
  std::vector<CommitFrameRange> ranges;
  bool needsF0RangeCommit = !hasDirtyNoteAnchors;
  bool hasTimingMove = false;

  if (hasDirtyNoteAnchors) {
    for (const auto &note : project.getNotes()) {
      if (note.isRest() || !note.isDirty())
        continue;

      int start = note.getStartFrame();
      int end = note.getEndFrame();

      // Timing moves need their old and new output positions committed. A
      // previously rendered timing edit is not a pending move, so a later
      // pitch edit on that note keeps its waveform commit local.
      const bool timingMove = hasPendingTimingPositionChange(note);
      if (timingMove) {
        needsF0RangeCommit = true;
        hasTimingMove = true;
        start = std::min(
            {start, note.getSrcStartFrame(), note.getRenderedStartFrame()});
        end = std::max(
            {end, note.getSrcEndFrame(), note.getRenderedEndFrame()});
        for (const auto &span : getPreservedTimingSpans(project, note)) {
          start = std::min({start, span.sourceStart, span.destinationStart});
          end = std::max({end, span.sourceEnd, span.destinationEnd});
        }
      }

      const int frameCount =
          static_cast<int>(project.getAudioData().voicedMask.size());
      start = std::max(0, start - kPitchTransitionReachFrames);
      end = frameCount > 0
                ? std::max(end, std::min(frameCount,
                                         end + kPitchTransitionReachFrames))
                : end + kPitchTransitionReachFrames;

      if (extendToVoicedRunEnd)
        end = std::max(end, voicedRunEnd(project, end));

      // Timing moves keep their own commit layout (patches and clears).
      if (extendToVoicedStretch && !timingMove) {
        const auto extent = vocoderCommitExtent(project, note.getStartFrame(),
                                                note.getEndFrame());
        start = std::min(start, extent.start);
        end = std::max(end, extent.end);
      }

      if (end > start)
        ranges.push_back({start, end});
    }
  }

  // F0-only tools have no dirty-note anchor, so their edited curve range is
  // the commit range. Timing undo/reset also needs it to restore a vacated
  // destination. Ordinary pitch drags use this range only as render context;
  // committing it would replace neighboring notes' waveform.
  if (needsF0RangeCommit && f0DirtyStart >= 0 &&
      f0DirtyEnd > f0DirtyStart) {
    if (extendToVoicedStretch && !hasTimingMove)
      ranges.push_back(vocoderCommitExtent(project, f0DirtyStart, f0DirtyEnd));
    else
      ranges.push_back({f0DirtyStart, f0DirtyEnd});
  }

  std::sort(ranges.begin(), ranges.end(),
            [](const CommitFrameRange &a, const CommitFrameRange &b) {
              return a.start < b.start;
            });

  std::vector<CommitFrameRange> merged;
  for (const auto &range : ranges) {
    if (merged.empty() || range.start > merged.back().end) {
      merged.push_back(range);
    } else {
      merged.back().end = std::max(merged.back().end, range.end);
    }
  }
  return merged;
}

int findBestSpliceCenter(const float *existing,
                         const std::vector<float> &rendered,
                         int nominalCenter, int searchRadius,
                         int analysisHalfSamples) {
  const int sampleCount = static_cast<int>(rendered.size());
  if (existing == nullptr || sampleCount <= 0)
    return std::clamp(nominalCenter, 0, std::max(0, sampleCount - 1));

  const int firstCenter =
      std::max({1, analysisHalfSamples, nominalCenter - searchRadius});
  const int lastCenter = std::min(
      sampleCount - analysisHalfSamples - 1, nominalCenter + searchRadius);
  if (firstCenter > lastCenter)
    return std::clamp(nominalCenter, 0, sampleCount - 1);

  double bestScore = std::numeric_limits<double>::infinity();
  int bestCenter = std::clamp(nominalCenter, firstCenter, lastCenter);
  const double distanceScale = 1.0 / std::max(1, searchRadius);

  for (int center = firstCenter; center <= lastCenter; ++center) {
    double squaredError = 0.0;
    double signalEnergy = 1.0e-12;
    for (int offset = -analysisHalfSamples;
         offset <= analysisHalfSamples; ++offset) {
      const int sample = center + offset;
      const double weight =
          1.0 - static_cast<double>(std::abs(offset)) /
                    static_cast<double>(analysisHalfSamples + 1);
      const double oldSample = existing[sample];
      const double newSample = rendered[static_cast<size_t>(sample)];
      const double difference = oldSample - newSample;
      squaredError += weight * difference * difference;
      signalEnergy +=
          weight * (oldSample * oldSample + newSample * newSample);
    }

    const double oldValue = existing[center];
    const double newValue = rendered[static_cast<size_t>(center)];
    const double valueDifference = oldValue - newValue;
    const double valueEnergy =
        oldValue * oldValue + newValue * newValue + signalEnergy * 1.0e-3;

    const double oldSlope = existing[center] - existing[center - 1];
    const double newSlope = rendered[static_cast<size_t>(center)] -
                            rendered[static_cast<size_t>(center - 1)];
    const double slopeDifference = oldSlope - newSlope;
    const double slopeEnergy =
        oldSlope * oldSlope + newSlope * newSlope + signalEnergy * 1.0e-4;

    // Waveform agreement dominates. Matching the exact value and first
    // derivative at the splice center further suppresses residual clicks.
    const double score =
        squaredError / signalEnergy +
        0.25 * valueDifference * valueDifference / valueEnergy +
        0.10 * slopeDifference * slopeDifference / slopeEnergy +
        1.0e-6 * std::abs(center - nominalCenter) * distanceScale;
    if (score < bestScore) {
      bestScore = score;
      bestCenter = center;
    }
  }

  return bestCenter;
}

// Commit fades use their entire overlap as the comparison window. Keep the
// nominal boundary unless the improvement is substantial; timing patches keep
// their existing search policy in findBestSpliceCenter().
int findBestCommitSpliceCenter(const float *existing,
                              const std::vector<float> &rendered,
                              int nominalCenter, int searchRadius,
                              int fadeHalf) {
  const int sampleCount = static_cast<int>(rendered.size());
  // A truncated nominal fade cannot be compared fairly with a full candidate.
  if (existing == nullptr || fadeHalf <= 0 || searchRadius <= 0 ||
      nominalCenter < fadeHalf || nominalCenter > sampleCount - fadeHalf)
    return nominalCenter;

  auto scoreAt = [&](int center) {
    double error = 0.0;
    double energy = 0.0;
    for (int offset = -fadeHalf; offset < fadeHalf; ++offset) {
      const double t = static_cast<double>(offset + fadeHalf) / (2 * fadeHalf);
      const double blend = t * t * (3.0 - 2.0 * t);
      // Emphasize where both signals contribute, for either fade direction.
      const double weight = 4.0 * blend * (1.0 - blend);
      const double oldValue = existing[center + offset];
      const double newValue = rendered[static_cast<size_t>(center + offset)];
      const double difference = oldValue - newValue;
      error += weight * difference * difference;
      energy += weight * (oldValue * oldValue + newValue * newValue);
    }
    // Stabilize near-silent windows instead of chasing tiny numerical changes.
    return error / (energy + 2 * fadeHalf * 1.0e-10);
  };

  const double nominalScore = scoreAt(nominalCenter);
  double bestScore = nominalScore;
  int bestCenter = nominalCenter;
  const int radius = std::min(searchRadius, fadeHalf);
  // Visit nearest candidates first so equal scores prefer less displacement.
  for (int distance = 1; distance <= radius; ++distance) {
    for (int direction : {-1, 1}) {
      const int center = nominalCenter + direction * distance;
      if (center < fadeHalf || center > sampleCount - fadeHalf)
        continue;
      const double score = scoreAt(center);
      if (score < bestScore) {
        bestScore = score;
        bestCenter = center;
      }
    }
  }
  // Require both a 10% relative and 0.01 absolute normalized improvement.
  return nominalScore - bestScore > std::max(0.01, nominalScore * 0.10)
             ? bestCenter
             : nominalCenter;
}

EditedClusterSelection
selectConnectedEditedNotes(const Project &project, bool hasDirtyNoteAnchors,
                           int f0DirtyStart, int f0DirtyEnd) {
  const auto &notes = project.getNotes();
  EditedClusterSelection selection;
  selection.members.assign(notes.size(), uint8_t{0});

  const bool hasF0DirtyRange = f0DirtyStart >= 0 && f0DirtyEnd >= 0;
  auto isF0Anchor = [&](const Note &note) {
    return !hasDirtyNoteAnchors && hasF0DirtyRange &&
           note.getStartFrame() < f0DirtyEnd &&
           note.getEndFrame() > f0DirtyStart;
  };
  auto isSeed = [&](const Note &note) {
    if (note.isRest())
      return false;
    if (isF0Anchor(note))
      return true;
    return note.isDirty() && (std::abs(project.getFormantShift()) > 0.001f ||
                              !note.isNeutralForOriginalWaveform());
  };
  auto isEditedClusterCandidate = [&](const Note &note) {
    if (note.isRest())
      return false;

    // A dirty neutral note is being reset. It must split the edited cluster
    // instead of pulling its neighbours into the new pass.
    if (std::abs(project.getFormantShift()) <= 0.001f &&
        note.isDirty() && note.isNeutralForOriginalWaveform() &&
        !isF0Anchor(note))
      return false;

    return std::abs(project.getFormantShift()) > 0.001f ||
           isF0Anchor(note) || note.hasRenderedEdit() ||
           !note.isNeutralForOriginalWaveform();
  };
  auto areAdjacent = [&](size_t leftIndex, size_t rightIndex) {
    const auto &left = notes[leftIndex];
    const auto &right = notes[rightIndex];
    return right.getStartFrame() - left.getEndFrame() <=
           kAdjacentFrameTolerance;
  };

  std::vector<size_t> sortedIndices;
  sortedIndices.reserve(notes.size());
  for (size_t i = 0; i < notes.size(); ++i)
    if (!notes[i].isRest())
      sortedIndices.push_back(i);
  std::sort(sortedIndices.begin(), sortedIndices.end(),
            [&](size_t a, size_t b) {
              return notes[a].getStartFrame() < notes[b].getStartFrame();
            });

  // Every dirty/F0-edited note seeds a component. Walk transitively through
  // adjacent edited notes so the vocoder receives one continuous phrase as
  // render context. A separate commit mask later limits waveform replacement
  // to the notes that were actually edited.
  for (size_t seedPosition = 0; seedPosition < sortedIndices.size();
       ++seedPosition) {
    const size_t seedIndex = sortedIndices[seedPosition];
    if (!isSeed(notes[seedIndex]))
      continue;

    selection.members[seedIndex] = 1;

    size_t leftPosition = seedPosition;
    while (leftPosition > 0) {
      const size_t candidateIndex = sortedIndices[leftPosition - 1];
      const size_t currentIndex = sortedIndices[leftPosition];
      if (!isEditedClusterCandidate(notes[candidateIndex]) ||
          !areAdjacent(candidateIndex, currentIndex))
        break;
      selection.members[candidateIndex] = 1;
      --leftPosition;
    }

    size_t rightPosition = seedPosition;
    while (rightPosition + 1 < sortedIndices.size()) {
      const size_t currentIndex = sortedIndices[rightPosition];
      const size_t candidateIndex = sortedIndices[rightPosition + 1];
      if (!isEditedClusterCandidate(notes[candidateIndex]) ||
          !areAdjacent(currentIndex, candidateIndex))
        break;
      selection.members[candidateIndex] = 1;
      ++rightPosition;
    }
  }

  for (size_t i = 0; i < notes.size(); ++i) {
    if (selection.members[i] == 0)
      continue;
    const auto &note = notes[i];
    if (selection.startFrame < 0 ||
        note.getStartFrame() < selection.startFrame)
      selection.startFrame = note.getStartFrame();
    if (selection.endFrame < 0 || note.getEndFrame() > selection.endFrame)
      selection.endFrame = note.getEndFrame();
  }

  return selection;
}

// A vocoder commit that ends next to an earlier edit splices this render
// into the previous render, which it matches in phase as it stands. That
// edge then held the phase alignment (CommitPhaseAlign.h) at no delay, and
// with only a 3-cent stretch to work with the far edge, against the
// recording, could not be lined up: a -8 dB dip where moving the last of
// several edited notes met untouched audio (#38). Render phase relative to
// the recording drifts from note to note, so no single delay suits both.
//
// So commit every note of the edited cluster, not only the dirty ones. The
// render already covers the whole cluster with its current curve, and the
// notes added here hold rendered audio anyway. Every splice then meets the
// recording, where the alignment is free to fit it.
std::vector<CommitFrameRange>
widenCommitToEditedClusters(const Project &project,
                            std::vector<CommitFrameRange> ranges,
                            const EditedClusterSelection &clusters) {
  const auto &notes = project.getNotes();
  for (size_t i = 0; i < notes.size() && i < clusters.members.size(); ++i) {
    if (clusters.members[i] == 0 || notes[i].isRest())
      continue;
    // A pending timing move is already in `ranges` with its own layout.
    if (hasPendingTimingPositionChange(notes[i]))
      continue;
    const auto extent = vocoderCommitExtent(project, notes[i].getStartFrame(),
                                            notes[i].getEndFrame());
    if (extent.end > extent.start)
      ranges.push_back(extent);
  }

  std::sort(ranges.begin(), ranges.end(),
            [](const CommitFrameRange &a, const CommitFrameRange &b) {
              return a.start < b.start;
            });
  std::vector<CommitFrameRange> merged;
  for (const auto &range : ranges) {
    if (merged.empty() || range.start > merged.back().end)
      merged.push_back(range);
    else
      merged.back().end = std::max(merged.back().end, range.end);
  }
  return merged;
}
} // namespace

IncrementalSynthesizer::IncrementalSynthesizer() = default;

IncrementalSynthesizer::~IncrementalSynthesizer() {
  state->alive = false;
  cancel();
}

void IncrementalSynthesizer::cancel() {
  if (cancelFlag)
    cancelFlag->store(true);
}

// ---------------------------------------------------------------------------
// computeSynthesisRange: find voiced segments overlapping dirty range,
// expand to include complete segments + padding.
// ---------------------------------------------------------------------------
std::pair<int, int>
IncrementalSynthesizer::computeSynthesisRange(int dirtyStart, int dirtyEnd) {
  if (!project)
    return {dirtyStart, dirtyEnd};

  auto &voicedMask = project->getAudioData().voicedMask;
  const int totalFrames = static_cast<int>(voicedMask.size());
  if (totalFrames == 0)
    return {dirtyStart, dirtyEnd};

  dirtyStart = std::max(0, dirtyStart);
  dirtyEnd = std::min(totalFrames, dirtyEnd);

  // Give the vocoder enough temporal context to stabilize local phase when
  // doing chunked re-synthesis.
  constexpr int kPadFrames = 24;
  // Bridge short UV gaps so adjacent notes around consonants are synthesized
  // together; this avoids junction phase resets between neighboring notes.
  constexpr int kGapBridgeFrames = 16;

  auto isVoiced = [&](int idx) -> bool {
    return idx >= 0 && idx < totalFrames && static_cast<bool>(voicedMask[idx]);
  };

  // Expand backward to include neighboring voiced segments across short gaps.
  int start = dirtyStart;
  int backGap = 0;
  while (start > 0) {
    if (isVoiced(start - 1)) {
      --start;
      backGap = 0;
      continue;
    }
    if (backGap < kGapBridgeFrames) {
      --start;
      ++backGap;
      continue;
    }
    break;
  }
  start = std::max(0, start - kPadFrames);

  // Expand forward to include neighboring voiced segments across short gaps.
  int end = dirtyEnd;
  int fwdGap = 0;
  while (end < totalFrames) {
    if (isVoiced(end)) {
      ++end;
      fwdGap = 0;
      continue;
    }
    if (fwdGap < kGapBridgeFrames) {
      ++end;
      ++fwdGap;
      continue;
    }
    break;
  }
  end = std::min(totalFrames, end + kPadFrames);

  return {start, end};
}

/// Whether the recording repeats itself around @p centre at a sung pitch
/// (70 to 1000 Hz). Near-silence does not count as periodic. Read on the
/// sample-to-sample difference: room rumble under a consonant is not a voice.
static bool looksPeriodic(const float *audio, int numSamples, int centre,
                          int sampleRate) {
  const int longest = sampleRate / 70, shortest = sampleRate / 1000;
  const int window = longest;
  const int first = centre - (window + longest) / 2;
  if (shortest < 1 || first < 1 || first + window + longest > numSamples)
    return false;

  std::vector<float> x(static_cast<size_t>(window + longest));
  double power = 0.0;
  for (size_t i = 0; i < x.size(); ++i) {
    const float *at = audio + first + i;
    power += static_cast<double>(at[0]) * at[0];
    x[i] = at[0] - at[-1];
  }
  if (power / static_cast<double>(x.size()) < 1.0e-7) // -70 dBFS
    return false;

  double energy = 0.0;
  for (int i = 0; i < window; ++i)
    energy += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
  if (energy <= 0.0)
    return false;
  for (int lag = shortest; lag <= longest; ++lag) {
    double dot = 0.0, other = 0.0;
    for (int i = 0; i < window; ++i) {
      const double moved = x[static_cast<size_t>(i + lag)];
      dot += x[static_cast<size_t>(i)] * moved;
      other += moved * moved;
    }
    if (dot > 0.6 * std::sqrt(energy * other))
      return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// generateBlendMask: per-sample blend factor from voicedMask and the
// breath/sibilance labels.
// 1.0 = synthesized, 0.0 = original, smooth ramps at transitions.
// ---------------------------------------------------------------------------
std::vector<float>
IncrementalSynthesizer::generateBlendMask(int startFrame, int endFrame,
                                          int hopSize) {
  auto &voicedMask = project->getAudioData().voicedMask;
  const int totalFrames = static_cast<int>(voicedMask.size());
  const int numFrames = endFrame - startFrame;
  const int numSamples = numFrames * hopSize;

  // Step 1: stability-first frame mask.
  // Default to synthesized audio in the whole region to avoid internal
  // orig/synth combing artifacts at note junctions.
  std::vector<float> frameMask(numFrames, 1.0f);

  // Keep original audio for unvoiced runs: clear breaths and silence, and the
  // consonants between notes, which a synthesizer only blurs.
  //
  // The voiced mask alone is not trusted for the short ones: where it misses a
  // piece of a sung note, keeping the original would play that piece at its
  // old pitch. A short run is kept only where the recording really has no
  // period, so an overlooked note is still synthesized with its neighbours.
  constexpr int kKeepOriginalUnvoicedFrames = 24;
  constexpr int kKeepConsonantFrames = 8;
  const auto &recording = project->getAudioData().originalWaveform.getNumSamples() > 0
                              ? project->getAudioData().originalWaveform
                              : project->getAudioData().waveform;
  const auto hasPeriod = [&](int frame) {
    return recording.getNumChannels() > 0 &&
           looksPeriodic(recording.getReadPointer(0), recording.getNumSamples(),
                         frame * hopSize, project->getAudioData().sampleRate);
  };
  if (numFrames > 0 && totalFrames > 0) {
    int i = 0;
    while (i < numFrames) {
      const int gf = startFrame + i;
      const bool voiced =
          gf >= 0 && gf < totalFrames && static_cast<bool>(voicedMask[gf]);
      if (voiced) {
        ++i;
        continue;
      }

      const int runStart = i;
      while (i < numFrames) {
        const int g = startFrame + i;
        const bool v =
            g >= 0 && g < totalFrames && static_cast<bool>(voicedMask[g]);
        if (v)
          break;
        ++i;
      }
      const int runEnd = i;
      if (runEnd - runStart >= kKeepOriginalUnvoicedFrames) {
        for (int k = runStart; k < runEnd; ++k)
          frameMask[k] = 0.0f;
        continue;
      }
      // The pieces of a short run without a period, each long enough for the
      // two ramps below and some original between them.
      for (int k = runStart; k < runEnd;) {
        if (hasPeriod(startFrame + k)) {
          ++k;
          continue;
        }
        const int pieceStart = k;
        while (k < runEnd && !hasPeriod(startFrame + k))
          ++k;
        if (k - pieceStart >= kKeepConsonantFrames)
          for (int j = pieceStart; j < k; ++j)
            frameMask[j] = 0.0f;
      }
    }
  }

  // Step 2: expand to per-sample (sample-and-hold)
  std::vector<float> mask(numSamples, 0.0f);
  for (int i = 0; i < numFrames; ++i) {
    int ss = i * hopSize;
    int se = std::min(ss + hopSize, numSamples);
    for (int s = ss; s < se; ++s)
      mask[s] = frameMask[i];
  }

  // Step 3: smooth transitions with a linear ramp at frame boundaries.
  // The ramp lies entirely inside the kept unvoiced run, never in the voiced
  // frames beside it: there it would mix the original voice with the
  // shifted one, which combs (the same rule as BreathSibilanceProtection.h).
  // A kept run is at least kKeepConsonantFrames long, so it has room for both.
  constexpr int kMinRampSamples = 512;
  const int kRampSamples = std::max(kMinRampSamples, hopSize * 2);
  for (int i = 0; i < numFrames - 1; ++i) {
    if (frameMask[i] == frameMask[i + 1])
      continue;
    // Transition at frame boundary
    const int center = (i + 1) * hopSize;
    // Synthesized -> original: the run starts here, ramp after the boundary.
    // Original -> synthesized: the run ends here, ramp before it.
    const bool intoOriginal = frameMask[i + 1] < frameMask[i];
    int rampStart = intoOriginal ? center : center - kRampSamples;
    int rampEnd = intoOriginal ? center + kRampSamples : center;
    rampStart = std::clamp(rampStart, 0, numSamples);
    rampEnd = std::clamp(rampEnd, 0, numSamples);
    if (rampEnd <= rampStart)
      continue;
    float fromVal = frameMask[i];
    float toVal = frameMask[i + 1];
    for (int s = rampStart; s < rampEnd; ++s) {
      float t = static_cast<float>(s - rampStart) /
                static_cast<float>(rampEnd - rampStart);
      mask[s] = fromVal + (toVal - fromVal) * t;
    }
  }

  // Step 4: detected breaths and sibilants keep the original recording at
  // any length (see BreathSibilanceProtection.h for why and how).
  breathsibilance::protectNoiseInBlendMask(
      mask, project->getAudioData().breathSibilance, startFrame, numFrames,
      hopSize);

  return mask;
}

// ---------------------------------------------------------------------------
// synthesizeRegion: Voiced-Only Blend approach.
// ---------------------------------------------------------------------------
std::vector<double>
IncrementalSynthesizer::buildSourceFrameMap(int startFrame, int endFrame) const {
  std::vector<double> sourceFrameMap;
  if (!project || endFrame <= startFrame)
    return sourceFrameMap;

  sourceFrameMap.resize(static_cast<size_t>(endFrame - startFrame));
  for (int frame = startFrame; frame < endFrame; ++frame)
    sourceFrameMap[static_cast<size_t>(frame - startFrame)] =
        static_cast<double>(frame);

  applyNoteTimingToSourceFrames(*project, startFrame, endFrame, sourceFrameMap);
  return sourceFrameMap;
}

std::vector<float> IncrementalSynthesizer::buildPitchRatioCurve(
    int startFrame, int endFrame, const std::vector<double> &sourceFrameMap,
    const std::vector<float> &targetF0) const {
  std::vector<float> ratio;
  if (!project || endFrame <= startFrame)
    return ratio;

  const auto &audioData = project->getAudioData();
  const auto &sourceF0 =
      audioData.denseF0.empty() ? audioData.f0 : audioData.denseF0;

  const int numFrames = endFrame - startFrame;
  ratio.assign(static_cast<size_t>(numFrames), 1.0f);
  if (sourceF0.empty())
    return ratio;

  for (int frame = 0; frame < numFrames; ++frame) {
    const size_t index = static_cast<size_t>(frame);
    if (index >= targetF0.size() || index >= sourceFrameMap.size())
      break;

    const float target = targetF0[index];
    const float source = interpolateF0(sourceF0, sourceFrameMap[index]);

    // An unvoiced frame has no meaningful pitch to move. Those frames come
    // from the original side of the blend anyway, so leaving the ratio at
    // unity keeps the transform out of their way.
    if (target > 0.0f && source > 0.0f)
      ratio[index] = target / source;
  }

  return ratio;
}

void IncrementalSynthesizer::synthesizeRegion(ProgressCallback onProgress,
                                              CompleteCallback onComplete) {
  // PSOLA transforms the original waveform, so it needs neither the model nor
  // a loaded one, and it does not want the mel.
  const bool usePsola = synthesisEngine == SynthesisEngineType::Psola;

  if (!project || (!usePsola && !vocoder)) {
    if (onComplete)
      onComplete(false);
    return;
  }

  auto &audioData = project->getAudioData();
  if (audioData.melSpectrogram.empty() || audioData.f0.empty()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (!usePsola && !vocoder->isLoaded()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (usePsola && audioData.originalWaveform.getNumSamples() == 0 &&
      audioData.waveform.getNumSamples() == 0) {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (!project->hasDirtyNotes() && !project->hasF0DirtyRange()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  auto [dirtyStart, dirtyEnd] = project->getDirtyFrameRange();
  const int rawDirtyStart = dirtyStart;
  const int rawDirtyEnd = dirtyEnd;
  if (dirtyStart < 0 || dirtyEnd < 0) {
    if (onComplete)
      onComplete(false);
    return;
  }
  const bool hasDirtyNoteAnchors = project->hasDirtyNotes();
  const auto [f0DirtyStart, f0DirtyEnd] = project->getF0DirtyRange();
  auto commitFrameRanges = collectCommitFrameRanges(
      *project, hasDirtyNoteAnchors, f0DirtyStart, f0DirtyEnd, usePsola,
      !usePsola);
  if (commitFrameRanges.empty()) {
    if (onComplete)
      onComplete(false);
    return;
  }
  auto editedClusters = selectConnectedEditedNotes(
      *project, hasDirtyNoteAnchors, f0DirtyStart, f0DirtyEnd);
  if (editedClusters.startFrame >= 0)
    dirtyStart = std::min(dirtyStart, editedClusters.startFrame);
  if (editedClusters.endFrame >= 0)
    dirtyEnd = std::max(dirtyEnd, editedClusters.endFrame);
  // Classic mode stays as it is: PSOLA is anchored to the recording's phase,
  // so its splices into an earlier edit already line up.
  if (!usePsola) {
    commitFrameRanges = widenCommitToEditedClusters(
        *project, std::move(commitFrameRanges), editedClusters);
    // The commit runs to the edges of the voiced phrase; render all of it,
    // so no commit edge falls on the render's own start-up or tail.
    dirtyStart = std::min(dirtyStart, commitFrameRanges.front().start);
    dirtyEnd = std::max(dirtyEnd, commitFrameRanges.back().end);
  }

  // Compute synthesis range after expanding to complete connected edited-note
  // clusters, then add voiced-segment context and padding.
  auto [startFrame, endFrame] = computeSynthesisRange(dirtyStart, dirtyEnd);
  startFrame = std::max(0, startFrame);
  endFrame =
      std::min(static_cast<int>(audioData.melSpectrogram.size()), endFrame);

  if (startFrame >= endFrame) {
    if (onComplete)
      onComplete(false);
    return;
  }

  // Breath/sibilance labels are not saved with a project. Every load path
  // rebuilds them; this catches any path that did not, before the blend
  // mask reads them.
  breathsibilance::ensure(audioData);

  // Generate blend mask before async call (voicedMask is stable here).
  // Both engines share the analysis frame grid; the phase vocoder just may
  // not have a model to ask for it.
  const int hopSize = (vocoder != nullptr && vocoder->isLoaded())
                          ? vocoder->getHopSize()
                          : HOP_SIZE;
  // Kept deliberately, not leftover debugging. Four lines and roughly 250
  // bytes per pass, against a log already dominated by model loading and
  // detection - cheap enough to leave on, and it turns "editing one note
  // rewrote the region" from a discussion into a question a user's debug log
  // answers directly. That is how the commit-range bug in 717ad6f was found.
  //
  // One line per synthesis pass. Two ranges matter and they are easy to
  // confuse: `commit` is what actually replaces waveform, `render` is only
  // the context handed to the engine and is expected to be far wider. If a
  // single note edit ever shows a commit spanning more than that note, the
  // discriminator is `noteAnchors` - `no` means the F0 branch of
  // collectCommitFrameRanges fired and committed the whole edited curve
  // range instead of one note.
  {
    const double framesToSeconds =
        static_cast<double>(hopSize) /
        static_cast<double>(std::max(1, audioData.sampleRate));

    int dirtyNoteCount = 0;
    for (const auto &note : project->getNotes())
      if (!note.isRest() && note.isDirty())
        ++dirtyNoteCount;

    juce::String commitText;
    int committedFrames = 0;
    for (const auto &range : commitFrameRanges) {
      commitText << "[" << range.start << "," << range.end << ") ";
      committedFrames += range.end - range.start;
    }
    if (commitText.isEmpty())
      commitText = "(none)";

    LOG(juce::String("synthesizeRegion: engine=") +
        (usePsola ? "PSOLA" : "Vocoder") +
        "  noteAnchors=" + (hasDirtyNoteAnchors ? "yes" : "NO") +
        "  dirtyNotes=" + juce::String(dirtyNoteCount) +
        "  f0Dirty=[" + juce::String(f0DirtyStart) + "," +
        juce::String(f0DirtyEnd) + ")");
    LOG(juce::String("  dirty=[") + juce::String(rawDirtyStart) + "," +
        juce::String(rawDirtyEnd) + ")  cluster=[" +
        juce::String(editedClusters.startFrame) + "," +
        juce::String(editedClusters.endFrame) + ")  render=[" +
        juce::String(startFrame) + "," + juce::String(endFrame) + ") " +
        juce::String(static_cast<double>(endFrame - startFrame) *
                         framesToSeconds,
                     2) + "s");
    LOG(juce::String("  commit=") + commitText + " " +
        juce::String(static_cast<double>(committedFrames) * framesToSeconds,
                     2) + "s");

#if PITCHNET_SYNTH_NOTE_DIAGNOSTICS
    // The exact inputs to collectCommitFrameRanges' branch, per dirty note.
    // pendingTiming=YES on an edit that moved nothing is the false positive
    // that promotes the commit from one note to the whole F0 dirty range.
    const auto &allNotes = project->getNotes();
    for (size_t i = 0; i < allNotes.size(); ++i) {
      const auto &note = allNotes[i];
      if (note.isRest() || !note.isDirty())
        continue;
      LOG(juce::String("  dirtyNote[") + juce::String(static_cast<int>(i)) +
          "] cur=[" + juce::String(note.getStartFrame()) + "," +
          juce::String(note.getEndFrame()) + ")  src=[" +
          juce::String(note.getSrcStartFrame()) + "," +
          juce::String(note.getSrcEndFrame()) + ")  rendered=[" +
          juce::String(note.getRenderedStartFrame()) + "," +
          juce::String(note.getRenderedEndFrame()) + ")" +
          "  hasRenderedEdit=" + (note.hasRenderedEdit() ? "yes" : "no") +
          "  pendingTiming=" +
          (hasPendingTimingPositionChange(note) ? "YES" : "no") +
          "  neutral=" +
          (note.isNeutralForOriginalWaveform() ? "yes" : "no"));
    }
#endif
  }

  std::vector<float> blendMask = generateBlendMask(startFrame, endFrame, hopSize);

  // Timing edits cannot be mixed with pristine samples at their destination
  // positions: even an originally unvoiced/consonant frame has moved. Keep
  // the entire retimed note on the synthesized side of the blend.
  for (const auto &note : project->getNotes()) {
    if (note.isRest() || !hasTimingEdit(note))
      continue;
    int timingStart = std::min(note.getSrcStartFrame(), note.getStartFrame());
    int timingEnd = std::max(note.getSrcEndFrame(), note.getEndFrame());
    for (const auto &span : getPreservedTimingSpans(*project, note)) {
      timingStart = std::min(
          {timingStart, span.sourceStart, span.destinationStart});
      timingEnd =
          std::max({timingEnd, span.sourceEnd, span.destinationEnd});
    }
    const int first = std::max(startFrame, timingStart);
    const int last = std::min(endFrame, timingEnd);
    const int firstSample = (first - startFrame) * hopSize;
    const int lastSample = (last - startFrame) * hopSize;
    for (int sample = std::max(0, firstSample);
         sample < std::min(static_cast<int>(blendMask.size()), lastSample);
         ++sample)
      blendMask[static_cast<size_t>(sample)] = 1.0f;
  }

  // Early exit: if blend mask is all-zero, nothing to synthesize
  bool hasVoiced = std::any_of(blendMask.begin(), blendMask.end(),
                               [](float v) { return v > 0.0f; });
  if (!hasVoiced) {
    project->clearAllDirty();
    if (onComplete)
      onComplete(true);
    return;
  }

  // Copy original waveform segment for blending
  const auto &origWaveform = audioData.originalWaveform.getNumSamples() > 0
                                 ? audioData.originalWaveform
                                 : audioData.waveform;
  int startSample = startFrame * hopSize;
  int numSynthSamples = (endFrame - startFrame) * hopSize;
  int totalOrigSamples = origWaveform.getNumSamples();

  std::vector<float> originalSegment(numSynthSamples, 0.0f);
  {
    const float *origPtr = origWaveform.getReadPointer(0);
    int copyLen = std::min(numSynthSamples,
                           std::max(0, totalOrigSamples - startSample));
    if (copyLen > 0 && startSample >= 0)
      std::copy(origPtr + startSample, origPtr + startSample + copyLen,
                originalSegment.begin());
  }

  // A retimed note is synthesized whole (above), except its breaths and
  // sibilants: they keep their recorded length when the note is stretched,
  // so they can play the recording, copied from where it was recorded.
  if (origWaveform.getNumChannels() > 0 && !audioData.breathSibilance.empty()) {
    for (const auto &note : project->getNotes()) {
      if (note.isRest() || !hasTimingEdit(note) ||
          note.getSrcDurationFrames() <= 0 ||
          note.getEndFrame() <= startFrame || note.getStartFrame() >= endFrame)
        continue;
      breathsibilance::protectMovedNoiseInBlend(
          blendMask, originalSegment, origWaveform.getReadPointer(0),
          totalOrigSamples, audioData.breathSibilance,
          notetiming::forNote(audioData, note), note.getStartFrame(),
          note.getEndFrame(), startFrame, endFrame - startFrame, hopSize);
    }
  }

  // Preserve the audio attached outside a region's first/last pitched note as
  // immutable waveform patches. They are captured before the async render so
  // repeated edits and undo do not accumulate synthesis or splice artifacts.
  std::vector<AudioMovePatch> audioMovePatches;
  if (origWaveform.getNumChannels() > 0) {
    const float *origPtr = origWaveform.getReadPointer(0);
    std::vector<CommitFrameRange> clearFrameRanges;
    std::vector<CommitFrameRange> noteVacatedFrameRanges;
    auto addClearFrameRange = [&](int start, int end) {
      start = std::clamp(start, 0, audioData.getNumFrames());
      end = std::clamp(end, start, audioData.getNumFrames());
      if (end > start)
        clearFrameRanges.push_back({start, end});
    };
    auto addClearPatch = [&](int startSample, int endSample,
                             bool releaseBefore, bool attackAfter) {
      startSample = std::clamp(startSample, 0, totalOrigSamples);
      endSample = std::clamp(endSample, startSample, totalOrigSamples);
      if (endSample <= startSample)
        return;

      AudioMovePatch patch;
      patch.clearStartSample = startSample;
      patch.clearEndSample = endSample;
      patch.releaseBeforeClear = releaseBefore;
      patch.attackAfterClear = attackAfter;
      audioMovePatches.push_back(std::move(patch));
    };

    for (const auto &note : project->getNotes()) {
      if (note.isRest())
        continue;

      const auto region = timingRegions::getSourceRegion(*project, note);

      // A region edge moving inward from its last rendered position vacates
      // that part of the composite. Compare against the rendered edge rather
      // than only the immutable source edge so extend-then-shorten sequences
      // clear the previous extension as well.
      //
      // The rendered bounds only describe the composite once the note has
      // actually been rendered (see hasPendingTimingPositionChange). Before
      // that they are a stale snapshot from note creation, and the note's
      // audio still sits at its source position. Trusting the snapshot made a
      // pitch-only edit on a region's first note clear the audio in front of
      // the region (e.g. a breath) whenever the snapshot lagged the note.
      const bool rendered = note.hasRenderedEdit();
      const int occupiedStart =
          rendered ? note.getRenderedStartFrame() : note.getSrcStartFrame();
      const int occupiedEnd =
          rendered ? note.getRenderedEndFrame() : note.getSrcEndFrame();
      if (note.isDirty() && timingRegions::isFirstNote(*project, note) &&
          note.getStartFrame() > occupiedStart) {
        const int renderedOffset = occupiedStart - note.getSrcStartFrame();
        const int destinationOffset =
            note.getStartFrame() - note.getSrcStartFrame();
        addClearFrameRange(region.start + renderedOffset,
                           region.start + destinationOffset);
      }
      if (note.isDirty() && timingRegions::isLastNote(*project, note) &&
          note.getEndFrame() < occupiedEnd) {
        const int destinationOffset =
            note.getEndFrame() - note.getSrcEndFrame();
        const int renderedOffset = occupiedEnd - note.getSrcEndFrame();
        addClearFrameRange(region.end + destinationOffset,
                           region.end + renderedOffset);
      }

      // Keep every currently vacated source interval clear. A later edit to an
      // adjacent region can otherwise blend immutable waveform samples back
      // into a gap created by an earlier timing edit.
      if (timingRegions::isFirstNote(*project, note) &&
          note.getStartFrame() > note.getSrcStartFrame()) {
        const int offset = note.getStartFrame() - note.getSrcStartFrame();
        addClearFrameRange(region.start, region.start + offset);
      }
      if (timingRegions::isLastNote(*project, note) &&
          note.getEndFrame() < note.getSrcEndFrame()) {
        const int offset = note.getEndFrame() - note.getSrcEndFrame();
        addClearFrameRange(region.end + offset, region.end);
      }

      // A note edge moved inward that is not a region edge (e.g. the first
      // note of a phrase that shares a slicer chunk with the previous phrase)
      // leaves part of the note's own source audio outside it. That audio has
      // been retimed into the note, so the original frames must go silent;
      // otherwise they are resynthesized from their untouched mel and the old
      // attack/release stays audible and visible next to the shortened note.
      if (note.getStartFrame() > note.getSrcStartFrame() &&
          !timingRegions::isFirstNote(*project, note))
        noteVacatedFrameRanges.push_back(
            {note.getSrcStartFrame(), note.getStartFrame()});
      if (note.getEndFrame() < note.getSrcEndFrame() &&
          !timingRegions::isLastNote(*project, note))
        noteVacatedFrameRanges.push_back(
            {note.getEndFrame(), note.getSrcEndFrame()});

      if (!note.isDirty() || !hasTimingEdit(note))
        continue;

      for (const auto &span : getPreservedTimingSpans(*project, note)) {
        const int sourceStartSample = span.sourceStart * hopSize;
        const int sourceEndSample = span.sourceEnd * hopSize;
        const int destinationStartSample = span.destinationStart * hopSize;
        const int sampleCount = sourceEndSample - sourceStartSample;
        if (sampleCount <= 0 || sourceStartSample < 0 ||
            sourceEndSample > totalOrigSamples || destinationStartSample < 0 ||
            destinationStartSample + sampleCount > totalOrigSamples)
          continue;

        AudioMovePatch patch;
        patch.destinationStartSample = destinationStartSample;
        patch.samples.assign(origPtr + sourceStartSample,
                             origPtr + sourceEndSample);
        // A breath in the moved lead-in or tail keeps its level, as does a
        // stray sibilant the gain of its note.
        {
          const auto regions = projectgain::outsideNoteRegions(*project);
          if (!regions.empty()) {
            const auto gain = NoteGainCurve::build(
                regions, destinationStartSample, sampleCount,
                totalOrigSamples, hopSize);
            for (size_t i = 0; i < patch.samples.size() && i < gain.size(); ++i)
              patch.samples[i] *= gain[i];
          }
        }
        audioMovePatches.push_back(std::move(patch));
      }
    }

    // Merge overlapping clear requests, then remove any interval occupied by
    // the current region layout. This lets an adjacent region extend into a
    // previously vacated area while the remainder of the gap stays silent.
    std::sort(clearFrameRanges.begin(), clearFrameRanges.end(),
              [](const CommitFrameRange &a, const CommitFrameRange &b) {
                return a.start < b.start ||
                       (a.start == b.start && a.end < b.end);
              });
    std::vector<CommitFrameRange> mergedClearRanges;
    for (const auto &range : clearFrameRanges) {
      if (mergedClearRanges.empty() ||
          range.start > mergedClearRanges.back().end) {
        mergedClearRanges.push_back(range);
      } else {
        mergedClearRanges.back().end =
            std::max(mergedClearRanges.back().end, range.end);
      }
    }

    std::vector<CommitFrameRange> occupiedRegionRanges;
    for (int index = 0; index < timingRegions::regionCount(*project); ++index) {
      const auto region = timingRegions::regionAt(*project, index);
      const int currentStart =
          static_cast<int>(std::lround(timingRegions::visualStart(*project,
                                                                  region)));
      const int currentEnd =
          static_cast<int>(std::lround(timingRegions::visualEnd(*project,
                                                                region)));
      if (currentEnd > currentStart)
        occupiedRegionRanges.push_back({currentStart, currentEnd});
    }
    std::sort(occupiedRegionRanges.begin(), occupiedRegionRanges.end(),
              [](const CommitFrameRange &a, const CommitFrameRange &b) {
                return a.start < b.start;
              });

    std::vector<CommitFrameRange> unoccupiedClearRanges;
    for (const auto &clearRange : mergedClearRanges) {
      int cursor = clearRange.start;
      for (const auto &occupied : occupiedRegionRanges) {
        if (occupied.end <= cursor)
          continue;
        if (occupied.start >= clearRange.end)
          break;
        if (occupied.start > cursor)
          unoccupiedClearRanges.push_back(
              {cursor, std::min(occupied.start, clearRange.end)});
        cursor = std::max(cursor, occupied.end);
        if (cursor >= clearRange.end)
          break;
      }
      if (cursor < clearRange.end)
        unoccupiedClearRanges.push_back({cursor, clearRange.end});
    }

    // If a vacated interval lies between two current regions, clear the whole
    // current gap. The release and attack are then placed inside the adjacent
    // regions instead of leaving fade remnants in the gap itself.
    std::vector<CommitFrameRange> currentGapRanges;
    for (const auto &range : unoccupiedClearRanges) {
      CommitFrameRange gap = range;
      bool hasLeftRegion = false;
      bool hasRightRegion = false;
      for (const auto &occupied : occupiedRegionRanges) {
        if (occupied.end <= range.start) {
          gap.start = occupied.end;
          hasLeftRegion = true;
          continue;
        }
        if (occupied.start >= range.end) {
          gap.end = occupied.start;
          hasRightRegion = true;
          break;
        }
      }
      if (!hasLeftRegion)
        gap.start = range.start;
      if (!hasRightRegion)
        gap.end = range.end;
      if (gap.end > gap.start)
        currentGapRanges.push_back(gap);
    }
    std::sort(currentGapRanges.begin(), currentGapRanges.end(),
              [](const CommitFrameRange &a, const CommitFrameRange &b) {
                return a.start < b.start ||
                       (a.start == b.start && a.end < b.end);
              });
    std::vector<CommitFrameRange> mergedGapRanges;
    for (const auto &range : currentGapRanges) {
      if (mergedGapRanges.empty() || range.start > mergedGapRanges.back().end)
        mergedGapRanges.push_back(range);
      else
        mergedGapRanges.back().end =
            std::max(mergedGapRanges.back().end, range.end);
    }

    for (const auto &gap : mergedGapRanges) {
      const bool releaseBefore = std::any_of(
          occupiedRegionRanges.begin(), occupiedRegionRanges.end(),
          [&](const CommitFrameRange &occupied) {
            return occupied.end == gap.start;
          });
      const bool attackAfter = std::any_of(
          occupiedRegionRanges.begin(), occupiedRegionRanges.end(),
          [&](const CommitFrameRange &occupied) {
            return occupied.start == gap.end;
          });
      addClearPatch(gap.start * hopSize, gap.end * hopSize, releaseBefore,
                    attackAfter);
    }

    // Silence the note-level vacated frames, minus anything currently
    // occupied by a note or by moved lead/tail audio. Only ranges this render
    // commits are touched, so an untouched gap is not faded again on every
    // unrelated edit.
    if (!noteVacatedFrameRanges.empty()) {
      std::vector<CommitFrameRange> occupiedNoteRanges;
      for (const auto &other : project->getNotes()) {
        if (other.isRest())
          continue;
        if (other.getEndFrame() > other.getStartFrame())
          occupiedNoteRanges.push_back(
              {other.getStartFrame(), other.getEndFrame()});
        if (hasTimingEdit(other))
          for (const auto &span : getPreservedTimingSpans(*project, other))
            if (span.destinationEnd > span.destinationStart)
              occupiedNoteRanges.push_back(
                  {span.destinationStart, span.destinationEnd});
      }
      std::sort(occupiedNoteRanges.begin(), occupiedNoteRanges.end(),
                [](const CommitFrameRange &a, const CommitFrameRange &b) {
                  return a.start < b.start;
                });

      const int frameCount = audioData.getNumFrames();
      for (auto range : noteVacatedFrameRanges) {
        range.start = std::clamp(range.start, 0, frameCount);
        range.end = std::clamp(range.end, range.start, frameCount);
        if (range.end <= range.start)
          continue;
        const bool committed = std::any_of(
            commitFrameRanges.begin(), commitFrameRanges.end(),
            [&](const CommitFrameRange &commit) {
              return commit.start < range.end && commit.end > range.start;
            });
        if (!committed)
          continue;

        int cursor = range.start;
        auto emit = [&](int start, int end) {
          if (end > start)
            addClearPatch(start * hopSize, end * hopSize, true, true);
        };
        for (const auto &occupied : occupiedNoteRanges) {
          if (occupied.end <= cursor)
            continue;
          if (occupied.start >= range.end)
            break;
          emit(cursor, std::min(occupied.start, range.end));
          cursor = std::max(cursor, occupied.end);
          if (cursor >= range.end)
            break;
        }
        if (cursor < range.end)
          emit(cursor, range.end);
      }
    }
  }

  std::vector<float> adjustedF0Range =
      project->getAdjustedF0ForRange(startFrame, endFrame);
  applyPreservedTimingToF0(*project, startFrame, endFrame, adjustedF0Range);

  if (adjustedF0Range.empty()) {
    if (onComplete)
      onComplete(false);
    return;
  }

  // Snapshot controls before dispatch: workers must not read live note edits.
  std::vector<float> formantShifts(endFrame - startFrame, project->getFormantShift());
  for (const auto& note : project->getNotes()) {
    if (note.isRest()) continue;
    for (int frame = std::max(startFrame, note.getStartFrame());
         frame < std::min(endFrame, note.getEndFrame()); ++frame)
      formantShifts[frame - startFrame] += note.getFormantShift();
  }
  const auto formantF0 = adjustedF0Range;
  const int formantSampleRate = audioData.sampleRate;
  const bool hasGlobalFormant = std::abs(project->getFormantShift()) > 0.001f;

  const float originalPeak =
      origWaveform.getNumChannels() > 0
          ? origWaveform.getMagnitude(0, 0, totalOrigSamples)
          : 0.0f;

  // Mel is the neural vocoder's input and is not cheap to copy, so the PSOLA
  // path skips building it entirely.
  std::vector<std::vector<float>> melRange;
  if (!usePsola) {
    melRange.assign(audioData.melSpectrogram.begin() + startFrame,
                    audioData.melSpectrogram.begin() + endFrame);
    applyNoteTimingToMel(*project, startFrame, endFrame, melRange);

    if (melRange.empty()) {
      if (onComplete)
        onComplete(false);
      return;
    }
  }

  // PSOLA's two input curves: where each output frame reads from in the
  // original audio, and how far its pitch has to move once it gets there.
  // Built here on the message thread while the project is stable. The neural
  // path uses them too, to match its output's level to the original.
  DspSynthesisRequest dspRequest;
  {
    const auto sourceFrameMap = buildSourceFrameMap(startFrame, endFrame);
    auto pitchRatio =
        buildPitchRatioCurve(startFrame, endFrame, sourceFrameMap, adjustedF0Range);

    if (usePsola && (sourceFrameMap.empty() || pitchRatio.empty())) {
      if (onComplete)
        onComplete(false);
      return;
    }

    // Copy only the span the curves actually reach, plus a window of context
    // on each side, rather than the whole track on every keystroke.
    double minSourceFrame = sourceFrameMap.empty() ? startFrame : sourceFrameMap.front();
    double maxSourceFrame = minSourceFrame;
    for (double frame : sourceFrameMap) {
      minSourceFrame = std::min(minSourceFrame, frame);
      maxSourceFrame = std::max(maxSourceFrame, frame);
    }

    // Enough margin for the widest grain PSOLA can ask for at the lowest
    // pitch it will track, plus room for the mark search either side.
    const int context = 4096;
    const int totalSourceSamples = origWaveform.getNumSamples();
    const int sourceStart = std::clamp(
        static_cast<int>(std::floor(minSourceFrame)) * hopSize - context, 0,
        std::max(0, totalSourceSamples));
    const int sourceEnd = std::clamp(
        (static_cast<int>(std::ceil(maxSourceFrame)) + 1) * hopSize + context, 0,
        totalSourceSamples);

    const bool hasSource =
        sourceEnd > sourceStart && origWaveform.getNumChannels() > 0;
    if (usePsola && !hasSource) {
      if (onComplete)
        onComplete(false);
      return;
    }

    const float *sourcePtr = hasSource ? origWaveform.getReadPointer(0) : nullptr;
    if (hasSource)
      dspRequest.source.assign(sourcePtr + sourceStart, sourcePtr + sourceEnd);
    dspRequest.sourceStartSample = sourceStart;
    dspRequest.sourceFrame = sourceFrameMap;
    dspRequest.pitchRatio = std::move(pitchRatio);
    dspRequest.hopSize = hopSize;
    dspRequest.numOutputFrames = endFrame - startFrame;
    dspRequest.sampleRate = audioData.sampleRate;

    // PSOLA places one grain per pitch period, so it needs the original pitch
    // itself rather than only the ratio, and the voiced mask to know where a
    // period is meaningful at all. Absolute frame indexing, so a retimed note
    // reading outside the range still resolves.
    dspRequest.sourceF0 =
        audioData.denseF0.empty() ? audioData.f0 : audioData.denseF0;
    dspRequest.sourceVoiced.resize(audioData.voicedMask.size());
    for (size_t frame = 0; frame < audioData.voicedMask.size(); ++frame)
      dspRequest.sourceVoiced[frame] =
          audioData.voicedMask[frame] ? uint8_t{1} : uint8_t{0};
  }

  // The frames an edit reaches, for the neural engine: every other frame of
  // the phrase it renders gets the recording back (UntouchedRestore.h).
  std::vector<uint8_t> editedFrames, voicedFrames;
  std::vector<float> recordedF0;
  if (!usePsola && !hasGlobalFormant && dspRequest.pitchRatio.size() ==
                       static_cast<size_t>(endFrame - startFrame)) {
    editedFrames.assign(static_cast<size_t>(endFrame - startFrame), 0);
    voicedFrames.assign(editedFrames.size(), 0);
    recordedF0.assign(editedFrames.size(), 0.0f);
    for (int frame = startFrame; frame < endFrame; ++frame) {
      const auto i = static_cast<size_t>(frame - startFrame);
      voicedFrames[i] = frame < static_cast<int>(audioData.voicedMask.size()) &&
                        audioData.voicedMask[static_cast<size_t>(frame)];
      if (frame < static_cast<int>(dspRequest.sourceF0.size()))
        recordedF0[i] = dspRequest.sourceF0[static_cast<size_t>(frame)];
      editedFrames[i] =
          std::abs(dspRequest.pitchRatio[i] - 1.0f) > 0.001f ||
          std::abs(formantShifts[i]) > 0.001f ||
          (i < dspRequest.sourceFrame.size() &&
           std::abs(dspRequest.sourceFrame[i] - frame) > 0.01);
    }
    for (const auto &note : project->getNotes()) {
      if (note.isRest() || note.isNeutralForOriginalWaveform())
        continue;
      for (int frame = std::max(startFrame, note.getStartFrame());
           frame < std::min(endFrame, note.getEndFrame()); ++frame)
        editedFrames[static_cast<size_t>(frame - startFrame)] = 1;
    }
  }

  if (onProgress)
    onProgress(TR("progress.synthesizing"));

  // Cancel previous job
  if (cancelFlag)
    cancelFlag->store(true);
  cancelFlag = std::make_shared<std::atomic<bool>>(false);
  uint64_t currentJobId = ++state->jobId;
  state->isBusy = true;

  int capturedStartFrame = startFrame;
  int capturedEndFrame = endFrame;
  const size_t capturedNoteCount = project->getNotes().size();
  auto capturedCancelFlag = cancelFlag;
  auto capturedProject = project;
  // Paired with the synthesizeRegion lines above: without an outcome line a
  // log cannot tell a render that committed from one that was superseded.
  const double renderStartMs = juce::Time::getMillisecondCounterHiRes();
  auto elapsedText = [renderStartMs]() {
    return juce::String((juce::Time::getMillisecondCounterHiRes() -
                         renderStartMs) / 1000.0, 1) + "s";
  };


  // Reports from the worker thread. The window may be gone by the time the
  // message arrives, and onComplete with it.
  const auto reportFailure = [state = state, onComplete]() {
    juce::MessageManager::callAsync([state, onComplete]() {
      if (state->alive)
        onComplete(false);
    });
  };

  // Everything past the render is engine-agnostic: both paths hand back the
  // same span of samples and share this callback verbatim.
  auto onRendered =
      [state = state, capturedCancelFlag, capturedProject, capturedStartFrame,
       capturedEndFrame, hopSize, currentJobId, onComplete, reportFailure, elapsedText,
       formantShifts, formantF0, formantSampleRate, hasGlobalFormant,
       originalPeak, hasDirtyNoteAnchors, f0DirtyStart, f0DirtyEnd, usePsola,
       capturedNoteCount, commitFrameRanges = std::move(commitFrameRanges),
       blendMask = std::move(blendMask),
       originalSegment = std::move(originalSegment),
       editedFrames = std::move(editedFrames),
       voicedFrames = std::move(voicedFrames),
       recordedF0 = std::move(recordedF0),
       audioMovePatches = std::move(audioMovePatches)](
          std::vector<float> synthesizedAudio) {
        if (!state->alive || currentJobId != state->jobId.load())
          return;
        if (capturedCancelFlag->load()) {
          LOG("synthesizeRegion: cancelled after " + elapsedText() +
              " (superseded by a newer edit)");
          state->isBusy = false;
          if (onComplete)
            onComplete(false);
          return;
        }
        if (synthesizedAudio.empty()) {
          LOG("synthesizeRegion: render returned no audio after " +
              elapsedText());
          state->isBusy = false;
          if (onComplete)
            onComplete(false);
          return;
        }

        std::thread([state = state, capturedCancelFlag, capturedProject,
                     capturedStartFrame, capturedEndFrame, hopSize,
                     currentJobId, onComplete, reportFailure, elapsedText, hasDirtyNoteAnchors,
                     f0DirtyStart, f0DirtyEnd, capturedNoteCount,
                     commitFrameRanges, blendMask, originalSegment,
                     editedFrames, voicedFrames, recordedF0, audioMovePatches, formantShifts, formantF0, formantSampleRate, hasGlobalFormant,
                     usePsola, originalPeak, synthesizedAudio = std::move(synthesizedAudio)]() mutable {
          if (currentJobId != state->jobId.load())
            return;
          if (capturedCancelFlag->load()) {
            state->isBusy = false;
            if (onComplete)
              reportFailure();
            return;
          }

          // Only work that reads nothing from the project runs on this thread:
          // padding a short render and the formant pass. Everything that reads
          // or writes the project (notes, waveform) is done on the message
          // thread below, where edits and undo also run. Doing it here raced
          // with note edits and ARA re-merges that reallocate the note vector
          // or the waveform buffer, corrupting the heap (issue #26).
          const int expectedSamples =
              (capturedEndFrame - capturedStartFrame) * hopSize;

          if (expectedSamples <= 0) {
            state->isBusy = false;
            if (onComplete)
              reportFailure();
            return;
          }

          // Back a short render with the original, never with silence.
          //
          // A render that returns fewer samples than the frame count asks for
          // used to be zero-filled to length. Those samples land where the
          // blend mask reads 1.0 - fully synthesized - so the hole is
          // committed with no fade on either side and reads as a dropout.
          // Continuing with the original samples degrades to leaving that
          // stretch unedited, which is what the blend already does for every
          // unvoiced frame. The short fade keeps the handover from being a
          // step in its own right.
          //
          // Whether this ever fires is unknown, hence the log line: if the
          // model is truncating, that is worth finding out from a user's
          // debug log rather than by inference.
          {
            const size_t target = static_cast<size_t>(expectedSamples);
            const size_t rendered = std::min(synthesizedAudio.size(), target);
            if (rendered < target) {
              LOG("IncrementalSynthesizer: short render, " +
                  juce::String(static_cast<int>(rendered)) + " of " +
                  juce::String(expectedSamples) +
                  " samples; padding from original");
            }
            synthesizedAudio.resize(target, 0.0f);
            for (size_t i = rendered; i < target; ++i)
              synthesizedAudio[i] =
                  i < originalSegment.size() ? originalSegment[i] : 0.0f;

            const size_t fade = std::min<size_t>(128, rendered);
            if (rendered < target && fade > 0) {
              for (size_t i = rendered - fade; i < rendered; ++i) {
                if (i >= originalSegment.size())
                  break;
                const float t = static_cast<float>(i - (rendered - fade)) /
                                static_cast<float>(fade);
                synthesizedAudio[i] +=
                    t * (originalSegment[i] - synthesizedAudio[i]);
              }
            }
          }

          if (!formant::process(synthesizedAudio, formantShifts, formantF0,
                                hopSize, formantSampleRate, capturedCancelFlag.get())) {
            if (currentJobId == state->jobId.load()) {
              state->isBusy = false;
              if (onComplete)
                reportFailure();
            }
            return;
          }

          // Both engines match the original's loudness; hold the peaks to the
          // original's own, so a downward shift of a hot take cannot clip.
          peakceiling::apply(synthesizedAudio, originalPeak, formantSampleRate);

          juce::MessageManager::callAsync(
              [state = state, capturedCancelFlag, capturedProject, capturedStartFrame,
               capturedEndFrame, hopSize, currentJobId, onComplete, reportFailure, elapsedText,
               hasDirtyNoteAnchors, f0DirtyStart, f0DirtyEnd, capturedNoteCount,
               expectedSamples, hasGlobalFormant, usePsola,
               commitFrameRanges = std::move(commitFrameRanges),
               blendMask = std::move(blendMask),
               originalSegment = std::move(originalSegment),
               editedFrames = std::move(editedFrames),
               voicedFrames = std::move(voicedFrames),
               recordedF0 = std::move(recordedF0),
               audioMovePatches = std::move(audioMovePatches),
               synthesizedAudio = std::move(synthesizedAudio)]() mutable {
            // The window may have closed, or a newer edit started, while the
            // formant pass ran.
            if (!state->alive || currentJobId != state->jobId.load())
              return;
            if (capturedCancelFlag->load()) {
              state->isBusy = false;
              if (onComplete)
                onComplete(false);
              return;
            }

            auto &audioData = capturedProject->getAudioData();
            if (capturedProject->getNotes().size() != capturedNoteCount) {
              LOG("synthesizeRegion: discarded after " + elapsedText() +
                  " (note count changed during render)");
              state->isBusy = false;
              if (onComplete)
                onComplete(false);
              return;
            }
            int totalSamples = audioData.waveform.getNumSamples();
            int startSample = capturedStartFrame * hopSize;

            int samplesToWrite =
                std::min(expectedSamples, totalSamples - startSample);
            if (samplesToWrite <= 0) {
              state->isBusy = false;
              if (onComplete)
                reportFailure();
              return;
            }

            // Build blended target from model/original.
            std::vector<float> targetSegment(samplesToWrite, 0.0f);
            for (int i = 0; i < samplesToWrite; ++i) {
              const float b =
                  (i < static_cast<int>(blendMask.size())) ? blendMask[i] : 0.0f;
              const float synth = synthesizedAudio[static_cast<size_t>(i)];
              const float orig = originalSegment[static_cast<size_t>(i)];
              targetSegment[static_cast<size_t>(i)] =
                  b * synth + (1.0f - b) * orig;
            }

            // Notes nobody edited keep the recording itself.
            if (!editedFrames.empty()) {
              originalSegment.resize(targetSegment.size()); // a take can end inside the last frame
              untouched::restore(targetSegment, originalSegment, editedFrames,
                                 voicedFrames, recordedF0, hopSize, audioData.sampleRate);
            }

            // Use the same gain envelope as direct gain edits (GainEditAction):
            // note volumes, sibilant balance and breath levels.
            const auto gainRegions = projectgain::regions(*capturedProject);
            const auto sampleGain = NoteGainCurve::build(
                gainRegions, startSample, samplesToWrite,
                audioData.waveform.getNumSamples(), hopSize);
            // Gains outside the notes alone (breath levels, stray sibilants):
            // a restore of pristine audio around a neutral note must keep them.
            const auto breathRegions =
                projectgain::outsideNoteRegions(*capturedProject);
            const auto breathGain =
                breathRegions.empty()
                    ? std::vector<float>{}
                    : NoteGainCurve::build(breathRegions, startSample,
                                           samplesToWrite,
                                           audioData.waveform.getNumSamples(),
                                           hopSize);

            for (int i = 0; i < samplesToWrite; ++i) {
              targetSegment[static_cast<size_t>(i)] *=
                  sampleGain[static_cast<size_t>(i)];
            }

            // A neutral dirty note is an explicit reset: its body must be the
            // pristine source, not a vocoder round-trip at neutral pitch.
            //
            // Consecutive neutral notes form one contiguous reset span. Fading
            // at every internal note boundary crossfaded the synthesized pass
            // against the original, and those two match in energy but not in
            // phase, so the blend cancels instead of smoothing - no fade length
            // avoids that. Inside a span there is nothing to smooth between,
            // since both sides are the same source audio, so the span is copied
            // wholesale. Only its outer edges, where it meets genuinely edited
            // audio, need a transition, and those are placed where the two
            // signals agree best rather than on the note boundary.
            constexpr int kResetFadeHalfSamples = 256;
            constexpr int kResetSpliceSearchRadiusSamples = 128;

            struct ResetSpan {
              int startSample;
              int endSample;
            };
            std::vector<ResetSpan> resetSpans;
            if (!hasGlobalFormant) {
              // Notes are not guaranteed to be in frame order, so collect and
              // sort before looking for contiguity.
              std::vector<std::pair<int, int>> neutralFrameRanges;
              for (const auto &note : capturedProject->getNotes()) {
                if (note.isRest() || !note.isDirty() ||
                    !note.isNeutralForOriginalWaveform())
                  continue;
                int end = note.getEndFrame();
                if (usePsola) {
                  // An earlier classic-mode edit committed through the rest
                  // of the voiced run (collectCommitFrameRanges), so restore
                  // that too, up to the first note that still carries an
                  // edit of its own.
                  int limit = voicedRunEnd(*capturedProject, end);
                  for (const auto &other : capturedProject->getNotes()) {
                    if (other.isRest() || &other == &note ||
                        other.getStartFrame() < end)
                      continue;
                    const bool edited = !other.isNeutralForOriginalWaveform() ||
                                        (other.hasRenderedEdit() && !other.isDirty());
                    if (edited)
                      limit = std::min(limit, other.getStartFrame());
                  }
                  end = std::max(end, limit);
                }
                int start = note.getStartFrame();
                if (!usePsola) {
                  // An AI Resynthesis edit committed its whole voiced phrase
                  // (vocoderCommitExtent). Restore all of it once nothing in
                  // the phrase carries an edit any more. While something
                  // still does, the reset note stays rendered at its own
                  // pitch: restoring just the note would splice the
                  // recording into the render inside the vowel, the very
                  // bump the phrase-wide commit exists to avoid.
                  const auto extent = vocoderCommitExtent(
                      *capturedProject, note.getStartFrame(), note.getEndFrame());
                  bool phraseStillEdited = false;
                  for (const auto &other : capturedProject->getNotes()) {
                    if (other.isRest() || &other == &note)
                      continue;
                    const bool edited = !other.isNeutralForOriginalWaveform() ||
                                        (other.hasRenderedEdit() && !other.isDirty());
                    if (!edited)
                      continue;
                    const auto otherExtent = vocoderCommitExtent(
                        *capturedProject, other.getStartFrame(),
                        other.getEndFrame());
                    if (otherExtent.start < extent.end &&
                        otherExtent.end > extent.start) {
                      phraseStillEdited = true;
                      break;
                    }
                  }
                  if (phraseStillEdited)
                    continue;
                  start = extent.start;
                  end = extent.end;
                }
                neutralFrameRanges.emplace_back(start, end);
              }
              std::sort(neutralFrameRanges.begin(), neutralFrameRanges.end());

              int spanStartFrame = -1;
              int spanEndFrame = -1;
              auto flushSpan = [&]() {
                if (spanStartFrame < 0)
                  return;
                const int first =
                    std::max(0, (spanStartFrame - capturedStartFrame) * hopSize);
                const int last =
                    std::min(samplesToWrite,
                             (spanEndFrame - capturedStartFrame) * hopSize);
                if (last > first)
                  resetSpans.push_back({first, last});
                spanStartFrame = -1;
                spanEndFrame = -1;
              };
              for (const auto &range : neutralFrameRanges) {
                // Only exactly contiguous notes join a span. Any gap - a rest,
                // or an edited note between two neutral ones - ends it, so the
                // restore is never silently widened past what it covered before.
                // Ranges widened to their phrase (or voiced run) can overlap;
                // overlapping ones are the same restore and join too.
                if (spanStartFrame >= 0 && range.first <= spanEndFrame) {
                  spanEndFrame = std::max(spanEndFrame, range.second);
                } else {
                  flushSpan();
                  spanStartFrame = range.first;
                  spanEndFrame = range.second;
                }
              }
              flushSpan();
            }

            // The reset spans below put the source back sample for sample.
            // The commit may then delay the render to line it up with the
            // audio it fades into (CommitPhaseAlign.h); that delay must not
            // reach the restored source, or the restored body comes out a few
            // ms late and the exact restore further down butts the undelayed
            // original against it - a hard click (#38: undo next to an edited
            // note left a 0.3 step). So keep the render as it was before the
            // restore, plus what the restore wrote, and re-apply the restore
            // after any delay.
            const std::vector<float> renderBeforeReset = targetSegment;
            std::vector<float> resetWeight;
            std::vector<float> resetSource;

            auto resetSmoothstep = [](float t) {
              t = std::clamp(t, 0.0f, 1.0f);
              return t * t * (3.0f - 2.0f * t);
            };

            for (size_t spanIndex = 0; spanIndex < resetSpans.size();
                 ++spanIndex) {
              const auto &span = resetSpans[spanIndex];
              const int bodySamples = span.endSample - span.startSample;
              if (bodySamples <= 0)
                continue;

              const int fadeHalf =
                  std::min(kResetFadeHalfSamples, std::max(1, bodySamples / 4));
              const int searchRadius =
                  std::min(kResetSpliceSearchRadiusSamples,
                           std::max(0, bodySamples / 2 - fadeHalf));
              const bool fadeLeft = span.startSample > 0;
              const bool fadeRight = span.endSample < samplesToWrite;

              const int leftCenter =
                  fadeLeft ? findBestCommitSpliceCenter(
                                 originalSegment.data(), targetSegment,
                                 span.startSample, searchRadius, fadeHalf)
                           : span.startSample;
              const int rightCenter =
                  fadeRight ? findBestCommitSpliceCenter(
                                  originalSegment.data(), targetSegment,
                                  span.endSample, searchRadius, fadeHalf)
                            : span.endSample;

              // A fade needs room outside the span, so keep it from reaching
              // into a neighbouring span and blending the same samples twice.
              const int previousEnd =
                  spanIndex > 0 ? resetSpans[spanIndex - 1].endSample : 0;
              const int nextStart = spanIndex + 1 < resetSpans.size()
                                        ? resetSpans[spanIndex + 1].startSample
                                        : samplesToWrite;
              const int firstSample = std::max(
                  {0, previousEnd,
                   fadeLeft ? leftCenter - fadeHalf : span.startSample});
              const int lastSample = std::min(
                  {samplesToWrite, nextStart,
                   fadeRight ? rightCenter + fadeHalf : span.endSample});

              for (int sample = firstSample; sample < lastSample; ++sample) {
                float leftBlend = 1.0f;
                if (fadeLeft && sample < leftCenter + fadeHalf)
                  leftBlend = resetSmoothstep(
                      static_cast<float>(sample - (leftCenter - fadeHalf)) /
                      static_cast<float>(2 * fadeHalf));

                float rightBlend = 1.0f;
                if (fadeRight && sample >= rightCenter - fadeHalf)
                  rightBlend = resetSmoothstep(
                      static_cast<float>((rightCenter + fadeHalf) - sample) /
                      static_cast<float>(2 * fadeHalf));

                const float blend = std::min(leftBlend, rightBlend);
                const auto index = static_cast<size_t>(sample);
                const float restored =
                    breathGain.empty() ? originalSegment[index]
                                       : originalSegment[index] * breathGain[index];
                targetSegment[index] += blend * (restored - targetSegment[index]);
                if (resetWeight.empty()) {
                  resetWeight.assign(targetSegment.size(), 0.0f);
                  resetSource.assign(targetSegment.size(), 0.0f);
                }
                resetWeight[index] = blend;
                resetSource[index] = restored;
              }
            }

            // Commit only the edited interval. Preserve the 1024-sample
            // smoothstep fade (~23 ms at 44.1 kHz), allowing a conservative
            // displacement of at most 128 samples (~2.9 ms) when agreement
            // across the full overlap meaningfully improves.
            constexpr int kCommitFadeHalfSamples = 512;
            constexpr int kSpliceSearchRadiusSamples = 128;
            std::vector<float> commitMask(static_cast<size_t>(samplesToWrite),
                                          0.0f);
            const float *existingSamples =
                audioData.waveform.getReadPointer(0, startSample);
            // Each commit range writes the render delayed by its own
            // phase-alignment lag (CommitPhaseAlign.h); outside the ranges
            // this is the render as is.
            std::vector<float> alignedSegment = targetSegment;
            auto smoothstep = [](float t) {
              t = std::clamp(t, 0.0f, 1.0f);
              return t * t * (3.0f - 2.0f * t);
            };
            for (const auto &range : commitFrameRanges) {
              const int bodyStart =
                  (range.start - capturedStartFrame) * hopSize;
              const int bodyEnd = (range.end - capturedStartFrame) * hopSize;
              const int bodySamples = bodyEnd - bodyStart;
              if (bodySamples <= 0)
                continue;

              // Quarter of the body rather than a half: the fade is centred on
              // a searched point, not on the boundary, so it needs room to be
              // displaced into without colliding with the fade at the far end.
              const int fadeHalf =
                  std::min(kCommitFadeHalfSamples,
                           std::max(1, bodySamples / 4));
              const bool fadeLeft = range.start > 0;
              const bool fadeRight = range.end * hopSize < totalSamples;
              const int nonOverlappingSearchRadius =
                  std::max(0, bodySamples / 2 - fadeHalf);
              const int searchRadius =
                  std::min(kSpliceSearchRadiusSamples, nonOverlappingSearchRadius);

              // Line the render's cycles up with the audio it fades into
              // before choosing where to fade (#38): otherwise the fade blends
              // two out-of-phase copies of the vowel and they cancel.
              //
              // Only joins inside voiced audio need it. A join on a consonant
              // or a gap has no cycles to cancel, but its fade window can still
              // catch the end of a neighbouring vowel and look periodic; letting
              // it constrain the alignment spent the stretch budget on it and
              // left the real vowel join out of phase (a split at the start of
              // a word: -4.3 dB instead of -0.7 dB).
              const auto &voicedMask = audioData.voicedMask;
              const auto voicedJoin = [&](int frame) {
                const int count = static_cast<int>(voicedMask.size());
                return frame > 0 && frame < count &&
                       voicedMask[static_cast<size_t>(frame - 1)] &&
                       voicedMask[static_cast<size_t>(frame)];
              };
              const auto alignment = commitphase::findAlignment(
                  existingSamples, targetSegment.data(), samplesToWrite,
                  fadeLeft && voicedJoin(range.start) ? bodyStart : -1,
                  fadeRight && voicedJoin(range.end) ? bodyEnd : -1,
                  fadeHalf);
              std::vector<float> rangeRender = targetSegment;
              if (!alignment.isIdentity()) {
                const int alignFirst = bodyStart - fadeHalf - searchRadius;
                const int alignLast = bodyEnd + fadeHalf + searchRadius;
                commitphase::writeAligned(renderBeforeReset, alignment,
                                          bodyStart, bodyEnd, alignFirst,
                                          alignLast, rangeRender);
                // Restored source stays where it is (see renderBeforeReset).
                if (!resetWeight.empty()) {
                  for (int sample = std::max(0, alignFirst);
                       sample < std::min(samplesToWrite, alignLast); ++sample) {
                    const auto index = static_cast<size_t>(sample);
                    const float weight = resetWeight[index];
                    if (weight > 0.0f)
                      rangeRender[index] +=
                          weight * (resetSource[index] - rangeRender[index]);
                  }
                }
              }

              const int leftCenter = fadeLeft
                                         ? findBestCommitSpliceCenter(
                                               existingSamples, rangeRender,
                                               bodyStart, searchRadius, fadeHalf)
                                         : bodyStart;
              const int rightCenter = fadeRight
                                          ? findBestCommitSpliceCenter(
                                                existingSamples, rangeRender,
                                                bodyEnd, searchRadius, fadeHalf)
                                          : bodyEnd;
              const int leftFadeStart = leftCenter - fadeHalf;
              const int leftFadeEnd = leftCenter + fadeHalf;
              const int rightFadeStart = rightCenter - fadeHalf;
              const int rightFadeEnd = rightCenter + fadeHalf;
              const int firstSample =
                  std::max(0, fadeLeft ? leftFadeStart : bodyStart);
              const int lastSample = std::min(
                  samplesToWrite, fadeRight ? rightFadeEnd : bodyEnd);

              for (int sample = firstSample; sample < lastSample; ++sample) {
                float leftBlend = 1.0f;
                if (fadeLeft && sample < leftFadeEnd)
                  leftBlend = smoothstep(
                      static_cast<float>(sample - leftFadeStart) /
                      static_cast<float>(2 * fadeHalf));

                float rightBlend = 1.0f;
                if (fadeRight && sample >= rightFadeStart)
                  rightBlend = smoothstep(
                      static_cast<float>(rightFadeEnd - sample) /
                      static_cast<float>(2 * fadeHalf));

                const float blend = std::min(leftBlend, rightBlend);
                auto &mask = commitMask[static_cast<size_t>(sample)];
                if (blend > mask)
                  alignedSegment[static_cast<size_t>(sample)] =
                      rangeRender[static_cast<size_t>(sample)];
                mask = std::max(mask, blend);
              }
            }

            for (int channel = 0; channel < audioData.waveform.getNumChannels();
                 ++channel) {
              auto *destination =
                  audioData.waveform.getWritePointer(channel, startSample);
              for (int sample = 0; sample < samplesToWrite; ++sample) {
                const float blend = commitMask[static_cast<size_t>(sample)];
                if (blend <= 0.0f)
                  continue;
                const float current = destination[sample];
                const float rendered = alignedSegment[static_cast<size_t>(sample)];
                destination[sample] = current + blend * (rendered - current);
              }
            }

            // Exact restore next to unedited audio.
            //
            // Reverting a note (undo or Restore) copies the original into its
            // body, but the splices above still crossfade each edge between the
            // original, this pass's render and whatever the composite already
            // held - which includes the reverted edit's own earlier crossfade.
            // So a revert never gave back the original around the edges, and
            // every edit/revert cycle left slightly different audio there (up to
            // -21 dBFS in an A/B of two identical edit/undo exports).
            //
            // Where no edited audio is nearby, the composite around the note
            // should simply be the original, so copy it sample for sample over
            // the note and past each such edge far enough to cover any earlier
            // splice. A straight copy, not a blend: blending with weight 1.0 is
            // not bit-exact in float. Edges next to edited audio keep their
            // crossfade; there the body is still copied up to where it starts.
            //
            // Timing patches protect only their own samples (including fades).
            // A global formant shift still means no note is neutral.
            {
              // Covers the widest splice any version has written past a note
              // edge: the commit range reaches kPitchTransitionReachFrames past
              // the note, then commit fade (512 before, 384 now) + 128 search;
              // the reset fade is 256 + 128 search.
              constexpr int kExactRestoreReachSamples =
                  kPitchTransitionReachFrames * 512 + 2 * 512;
              static_assert(kExactRestoreReachSamples >=
                                kCommitFadeHalfSamples + kSpliceSearchRadiusSamples,
                            "exact restore must cover the commit splice");
              static_assert(kExactRestoreReachSamples >=
                                kResetFadeHalfSamples +
                                    kResetSpliceSearchRadiusSamples,
                            "exact restore must cover the reset splice");

              const auto &original = audioData.originalWaveform;
              const int originalSamples = original.getNumSamples();
              if (!hasGlobalFormant && !resetSpans.empty() && originalSamples > 0 &&
                  original.getNumChannels() > 0) {
                std::vector<OriginalWaveformRestore::Range> timingProtectedRanges;
                // A breath with its level changed is not pristine either; its
                // gain curve is smoothed 128 samples past its ends.
                for (const auto &region : breathRegions)
                  timingProtectedRanges.push_back({region.start - 128,
                                                   region.end + 128});
                for (const auto &patch : audioMovePatches) {
                  // Timing clear fades extend 128 samples outside the gap.
                  if (patch.clearStartSample >= 0 &&
                      patch.clearEndSample > patch.clearStartSample)
                    timingProtectedRanges.push_back({
                        patch.clearStartSample - kTimingClearFadeSamples,
                        patch.clearEndSample + kTimingClearFadeSamples});
                  if (!patch.samples.empty())
                    timingProtectedRanges.push_back({
                        patch.destinationStartSample,
                        patch.destinationStartSample +
                            static_cast<int>(patch.samples.size())});
                }
                const auto &allNotes = capturedProject->getNotes();

                // True if audio of an edited note (current edit, or rendered
                // audio still in the composite) can reach [absStart, absEnd).
                // Notes being reverted in this pass are excluded: their
                // renderedEdit flag is only cleared after this block.
                auto editedAudioNear = [&](int absStart, int absEnd) {
                  for (const auto &note : allNotes) {
                    if (note.isRest())
                      continue;
                    const bool neutral = note.isNeutralForOriginalWaveform();
                    if (note.isDirty() && neutral)
                      continue;
                    if (neutral && !note.hasRenderedEdit())
                      continue;
                    int first = std::min(
                        {note.getStartFrame(), note.getSrcStartFrame(),
                         note.getRenderedStartFrame()});
                    int last = std::max(
                        {note.getEndFrame(), note.getSrcEndFrame(),
                         note.getRenderedEndFrame()});
                    if (!usePsola) {
                      // An AI Resynthesis edit's audio fills its phrase.
                      const auto extent = vocoderCommitExtent(
                          *capturedProject, first, last);
                      first = std::min(first, extent.start);
                      last = std::max(last, extent.end);
                    }
                    const int footprintStart =
                        first * hopSize - kExactRestoreReachSamples;
                    const int footprintEnd =
                        last * hopSize + kExactRestoreReachSamples;
                    if (footprintStart < absEnd && footprintEnd > absStart)
                      return true;
                  }
                  return false;
                };

                const int writeLimit =
                    std::min(samplesToWrite, originalSamples - startSample);
                for (const auto &span : resetSpans) {
                  const int absStart = startSample + span.startSample;
                  const int absEnd = startSample + span.endSample;
                  const bool leftExact = !editedAudioNear(
                      absStart - kExactRestoreReachSamples, absStart);
                  const bool rightExact = !editedAudioNear(
                      absEnd, absEnd + kExactRestoreReachSamples);

                  const int copyStart = std::max(
                      0, leftExact ? span.startSample - kExactRestoreReachSamples
                                   : span.startSample + kExactRestoreReachSamples);
                  const int copyEnd = std::min(
                      writeLimit, rightExact
                                      ? span.endSample + kExactRestoreReachSamples
                                      : span.endSample - kExactRestoreReachSamples);
                  if (copyEnd <= copyStart)
                    continue;

                  for (int channel = 0;
                       channel < audioData.waveform.getNumChannels(); ++channel) {
                    const int sourceChannel =
                        std::min(channel, original.getNumChannels() - 1);
                    OriginalWaveformRestore::copy(
                        audioData.waveform.getWritePointer(channel),
                        original.getReadPointer(sourceChannel),
                        startSample + copyStart, startSample + copyEnd,
                        timingProtectedRanges);
                  }
                }
              }
            }

            // Apply fixed-length audio attached to timing-region boundaries.
            // These joins happen after the synthesized commit, so they need
            // their own smoothing instead of hard clear/copy operations.
            constexpr int kTimingPatchBoundaryMarginSamples = 512;
            constexpr int kTimingPatchFadeHalfSamples = 128;
            constexpr int kTimingPatchAnalysisHalfSamples = 128;

            // Vacated timing gaps are fully silent. Their click prevention is
            // applied as a release/attack inside the adjacent regions below.
            for (int channel = 0; channel < audioData.waveform.getNumChannels();
                 ++channel) {
              auto *destination = audioData.waveform.getWritePointer(channel);
              for (const auto &patch : audioMovePatches) {
                if (patch.clearStartSample < 0 ||
                    patch.clearEndSample <= patch.clearStartSample)
                  continue;

                const int clearStart =
                    std::clamp(patch.clearStartSample, 0, totalSamples);
                const int clearEnd =
                    std::clamp(patch.clearEndSample, clearStart, totalSamples);
                const int clearCount = clearEnd - clearStart;
                if (clearCount <= 0)
                  continue;
                std::fill(destination + clearStart, destination + clearEnd,
                          0.0f);
              }
            }

            // Adaptively crossfade each moved patch at both ends. The shorter
            // fades stay inside the patch while the search remains bounded by
            // the same 512-sample timing margin.
            for (const auto &patch : audioMovePatches) {
              const int copyStart = std::clamp(
                  patch.destinationStartSample, 0, totalSamples);
              const int sourceOffset = copyStart - patch.destinationStartSample;
              const int copyCount = std::min(
                  static_cast<int>(patch.samples.size()) - sourceOffset,
                  totalSamples - copyStart);
              if (copyCount <= 0)
                continue;

              std::vector<float> movedSamples(
                  patch.samples.begin() + sourceOffset,
                  patch.samples.begin() + sourceOffset + copyCount);
              const int fadeHalf =
                  std::min(kTimingPatchFadeHalfSamples,
                           std::max(1, copyCount / 4));
              const int searchRadius = std::min(
                  std::max(0, kTimingPatchBoundaryMarginSamples - 2 * fadeHalf),
                  std::max(0, copyCount / 2 - 2 * fadeHalf));
              const int analysisHalf =
                  std::min(kTimingPatchAnalysisHalfSamples, fadeHalf);
              const float *existing =
                  audioData.waveform.getReadPointer(0, copyStart);
              const int leftCenter = findBestSpliceCenter(
                  existing, movedSamples, fadeHalf, searchRadius, analysisHalf);
              const int rightCenter = findBestSpliceCenter(
                  existing, movedSamples, copyCount - fadeHalf, searchRadius,
                  analysisHalf);
              const int leftFadeStart = leftCenter - fadeHalf;
              const int leftFadeEnd = leftCenter + fadeHalf;
              const int rightFadeStart = rightCenter - fadeHalf;
              const int rightFadeEnd = rightCenter + fadeHalf;

              std::vector<float> patchMask(static_cast<size_t>(copyCount), 0.0f);
              for (int sample = std::max(0, leftFadeStart);
                   sample < std::min(copyCount, rightFadeEnd); ++sample) {
                float leftBlend = 1.0f;
                if (sample < leftFadeEnd)
                  leftBlend = smoothstep(
                      static_cast<float>(sample - leftFadeStart) /
                      static_cast<float>(2 * fadeHalf));

                float rightBlend = 1.0f;
                if (sample >= rightFadeStart)
                  rightBlend = smoothstep(
                      static_cast<float>(rightFadeEnd - sample) /
                      static_cast<float>(2 * fadeHalf));

                patchMask[static_cast<size_t>(sample)] =
                    std::min(leftBlend, rightBlend);
              }

              for (int channel = 0;
                   channel < audioData.waveform.getNumChannels(); ++channel) {
                auto *destination =
                    audioData.waveform.getWritePointer(channel, copyStart);
                for (int sample = 0; sample < copyCount; ++sample) {
                  const float blend = patchMask[static_cast<size_t>(sample)];
                  if (blend <= 0.0f)
                    continue;
                  destination[sample] +=
                      blend * (movedSamples[static_cast<size_t>(sample)] -
                               destination[sample]);
                }
              }
            }

            // Shape audio on the occupied sides of each gap. Keeping these
            // envelopes outside the cleared samples guarantees that the gap
            // remains visually and audibly silent.
            for (int channel = 0; channel < audioData.waveform.getNumChannels();
                 ++channel) {
              auto *destination = audioData.waveform.getWritePointer(channel);
              for (const auto &patch : audioMovePatches) {
                if (patch.clearStartSample < 0 ||
                    patch.clearEndSample <= patch.clearStartSample)
                  continue;

                const int clearStart =
                    std::clamp(patch.clearStartSample, 0, totalSamples);
                const int clearEnd =
                    std::clamp(patch.clearEndSample, clearStart, totalSamples);
                if (patch.releaseBeforeClear && clearStart > 0) {
                  const int fadeCount =
                      std::min(kTimingClearFadeSamples, clearStart);
                  const int fadeStart = clearStart - fadeCount;
                  const float denominator =
                      static_cast<float>(std::max(1, fadeCount - 1));
                  for (int sample = 0; sample < fadeCount; ++sample) {
                    const float gain = smoothstep(
                        static_cast<float>(fadeCount - 1 - sample) /
                        denominator);
                    destination[fadeStart + sample] *= gain;
                  }
                }
                if (patch.attackAfterClear && clearEnd < totalSamples) {
                  const int fadeCount = std::min(kTimingClearFadeSamples,
                                                 totalSamples - clearEnd);
                  const float denominator =
                      static_cast<float>(std::max(1, fadeCount - 1));
                  for (int sample = 0; sample < fadeCount; ++sample) {
                    const float gain = smoothstep(
                        static_cast<float>(sample) / denominator);
                    destination[clearEnd + sample] *= gain;
                  }
                }
              }
            }

            // Persist only semantic render state. Previously this loop stored a
            // copy of the rendered samples on every note; the composite waveform
            // is now authoritative, while this flag keeps adjacency selection and
            // project edit detection independent of audio caches.
            const bool hasF0DirtyRange = f0DirtyStart >= 0 && f0DirtyEnd >= 0;
            auto overlapsF0DirtyRange = [&](const Note &note) {
              return hasF0DirtyRange && note.getStartFrame() < f0DirtyEnd &&
                     note.getEndFrame() > f0DirtyStart;
            };
            auto isCommitAnchor = [&](const Note &note) {
              if (note.isRest())
                return false;
              if (note.isDirty())
                return true;

              // F0-range edits may not mark a specific note dirty. In that case,
              // notes overlapping the F0 dirty range are the edited anchors.
              return !hasDirtyNoteAnchors && overlapsF0DirtyRange(note);
            };

            auto &notes = capturedProject->getNotes();
            for (auto &note : notes) {
              if (note.isRest())
                continue;

              const int noteStart = note.getStartFrame();
              const int noteEnd = note.getEndFrame();
              const int overlapStart = std::max(capturedStartFrame, noteStart);
              const int overlapEnd = std::min(capturedEndFrame, noteEnd);
              if (overlapEnd <= overlapStart)
                continue;

              const bool isF0Anchor =
                  !hasDirtyNoteAnchors && overlapsF0DirtyRange(note);
              if (!isCommitAnchor(note))
                continue;

              const bool isNeutralReset =
                  !hasGlobalFormant && note.isDirty() && note.isNeutralForOriginalWaveform() &&
                  !isF0Anchor;
              note.setRenderedEdit(!isNeutralReset);
              note.setSynthDirty(false);
            }

            LOG("synthesizeRegion: committed after " + elapsedText());
            state->isBusy = false;
            capturedProject->clearAllDirty();
            if (onComplete)
              onComplete(true);
          });
        }).detach();
      };

  if (usePsola) {
    psola.renderAsync(std::move(dspRequest), std::move(onRendered),
                      capturedCancelFlag);
  } else {
    // Pass the cancel flag so the worker skips stale queued jobs instead of
    // running full inference on renders a newer edit already superseded.
    // Voiced frames of the render, so a long render's chunk joins can land
    // on breaths and consonants rather than inside a vowel (#39). It is a
    // placement hint only: under a pending timing move the source frames no
    // longer match the render's exactly, and a join on a voiced frame is
    // still phase-aligned.
    std::vector<uint8_t> voicedRange(static_cast<size_t>(endFrame - startFrame),
                                     uint8_t{0});
    const auto &voicedMask = audioData.voicedMask;
    for (int frame = startFrame; frame < endFrame; ++frame)
      if (frame >= 0 && frame < static_cast<int>(voicedMask.size()) &&
          voicedMask[static_cast<size_t>(frame)])
        voicedRange[static_cast<size_t>(frame - startFrame)] = 1;
    // A steady voice sounds made: the movement the detector smoothed away goes back in.
    smallpitch::intoCurve(adjustedF0Range, dspRequest);
    auto onInferred = [request = std::move(dspRequest),
                       deliver = std::function<void(std::vector<float>)>(
                           std::move(onRendered))](std::vector<float> audio) {
      if (!audio.empty())
        PsolaSynthesizer::matchLevel(audio, request);
      deliver(std::move(audio));
    };
    vocoder->inferAsync(std::move(melRange), std::move(adjustedF0Range),
                        std::move(onInferred), capturedCancelFlag,
                        std::move(voicedRange));
  }
}
