#pragma once

#include <vector>

namespace PitchToolOperations {

/**
 * Applies a linear tilt around a pivot position.
 *
 * The value at the pivot stays unchanged, and the contour is shifted
 * linearly across the note. The furthest end from the pivot reaches
 * the full `amount` in semitones.
 */
std::vector<float> tiltDeltaPitch(const std::vector<float>& deltaPitch,
                                  float pivotPosition,
                                  float amount);

/**
 * Scales deviations from the note center (zero delta pitch).
 *
 * `factor = 0` flattens to zero (base MIDI note) and `factor = 1` keeps
 * the original contour unchanged.
 */
std::vector<float> scaleVibrato(const std::vector<float>& deltaPitch,
                                float factor);

/**
 * Smooths one boundary to connect with adjacent pitch context.
 *
 * For left side, fades from `targetPitch` to the note boundary.
 * For right side, fades from the note boundary to `targetPitch`.
 * Cosine interpolation is used to avoid abrupt slope changes.
 */
std::vector<float> smoothBoundary(const std::vector<float>& deltaPitch,
                                  int side,
                                  int transitionFrames,
                                  float targetPitch);

// Zero-phase Gaussian trend extraction at 2 Hz on the fixed analysis frame grid.
// Scales only the mean-centered trend; the fast residual is retained.
std::vector<float> scalePitchDrift(const std::vector<float>& deltaPitch, float factor);

/**
 * Computes the arithmetic mean of a pitch contour.
 * Returns 0 when the input is empty.
 */
float computeMean(const std::vector<float>& deltaPitch);

/**
 * Context for adjacent notes (for boundary smoothing).
 * Stores boundary delta pitch values from temporally adjacent notes.
 */
struct AdjacentNoteContext
{
  bool hasLeft = false;           // True if a previous note exists
  bool hasRight = false;          // True if a next note exists
  float leftBoundaryDelta = 0.0f;  // Last delta value of previous note
  float rightBoundaryDelta = 0.0f; // First delta value of next note
};

/**
 * Applies all transformation parameters non-destructively.
 * 
 * This function chains multiple transformations in order:
 * 1. Vibrato scaling
 * 2. Slow pitch-drift scaling
 * 3. Tilt (left and right combined)
 * 4. Boundary smoothing (left and right)
 * 
 * @param originalDelta The pristine deltaPitch curve from analysis (never modified)
 * @param tiltLeft Tilt amount at left edge in semitones
 * @param tiltRight Tilt amount at right edge in semitones
 * @param vibrato Vibrato factor (1.0=original, 0.0=flat, >1.0=amplify, <0.0=invert)
 * @param smoothLeftFrames Smoothing transition length at left boundary
 * @param smoothRightFrames Smoothing transition length at right boundary
 * @param adjacentContext Context for adjacent notes (for boundary smoothing)
 * @param pitchDrift Slow-trend factor (1.0=original, 0.0=removed)
 * @return Transformed deltaPitch curve
 */
std::vector<float> applyAllTransformations(const std::vector<float>& originalDelta,
                                           float tiltLeft,
                                           float tiltRight,
                                           float vibrato,
                                           int smoothLeftFrames,
                                           int smoothRightFrames,
                                           const AdjacentNoteContext& adjacentContext = {},
                                           float pitchDrift = 1.0f);

/**
 * One side of a note in blendEditEdges(): whether the edit has to meet a
 * value at that boundary, and which.
 */
struct EditEdge
{
  bool constrained = false; // false: leave the edit as it is at this edge
  float target = 0.0f;      // change (semitones) the edit must reach there
};

/**
 * The pitch change a meeting edit should land on at a boundary between two
 * notes whose own changes end at `a` and `b`. An unedited side holds still
 * (the other side comes to meet it at 0); two edited sides meet halfway.
 * Symmetric, so both notes work out the same value on their own.
 */
float editMeetingPoint(float a, float b);

/**
 * Bends the ends of a note's pitch change so it meets its surroundings
 * instead of stopping dead at the note boundary (#38).
 *
 * `change` is the edit's pitch change on the note's frames (edited delta
 * minus source delta). A slope, drift or offset otherwise ends in a single
 * frame at the note edge, which the vocoder plays as a click. At each
 * constrained edge the change is moved onto `target` at the edge frame and
 * eased back to its own value over `halfWidth` frames with a raised cosine;
 * frames further in are untouched, so vibrato and drift inside the note are
 * kept. The width is clamped to half the note so both ends fit.
 */
void blendEditEdges(std::vector<float>& change,
                    const EditEdge& left,
                    const EditEdge& right,
                    int halfWidth);

} // namespace PitchToolOperations
