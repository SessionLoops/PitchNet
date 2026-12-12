#pragma once

// Folding back octave errors in a detected F0 track.
//
// Every pitch detector occasionally locks onto the 2nd harmonic (or the
// sub-octave) for a stretch of a sustained note: the curve leaps exactly an
// octave in a single frame, sits there with high confidence, then leaps back.
// The singer's pitch never moved - the fundamental is still in the audio.
// F0Smoother::removeOutliers only patches the frame where the leap happens, so
// a plateau of more than one frame survives and shows up in the piano roll as
// a block an octave above (or below) the note.
//
// A real singer cannot move an octave within one 10-16 ms hop and come back
// the same way a fraction of a second later, so within one voiced run:
//   1. Cut the run wherever two neighbouring frames differ by a jump of
//      kCutSemitones or more - no sung interval happens within one hop.
//   2. A piece entered by an octave leap one way and left by an octave leap
//      the other way, no longer than kMaxExcursionSeconds, is an excursion:
//      shift it an octave back towards its neighbours. A leap counts as an
//      octave when it is 12 semitones give or take kToleranceSemitones; an
//      excursion may use the wider kExcursionToleranceSemitones, because
//      the singer's own movement during a glide, or a reverb tail still
//      sounding the previous note, adds to the 12 semitones on each side.
//   3. A short piece at the very start or end of the run (onset or release),
//      no longer than kMaxEdgeSeconds and shorter than the piece it leaps
//      to, is shifted onto that piece's octave.
//   5. A piece no longer than kMaxSpikeSeconds, entered by a jump of
//      kSpikeMinSemitones or more and left by a jump back, where the frames on
//      either side agree within kSpikeReturnSemitones, is a spike: the
//      detector locked onto a higher harmonic (or a subharmonic) for a few
//      frames - SwiftF0 read ~1399 Hz, the 11th harmonic, for 48 ms inside a
//      126 Hz note. Octaves are folded by step 2. When the jump is a whole
//      harmonic ratio (x3, x4, ... or the inverse) within
//      kHarmonicToleranceSemitones, the piece is divided by it, which keeps
//      its vibrato; otherwise it is bridged by interpolating between its
//      neighbours in log frequency. A harmonic jump of kFarSpikeSemitones or
//      more may last up to kMaxExcursionSeconds (vocadito 2 at 5.17 s: the
//      4th harmonic for 176 ms) - no sung leap goes that far in one hop.
// Repeated until nothing changes, so an excursion nested inside another
// (or a two-octave error done in two steps) is also undone.
//
// Unvoiced frames (f0 <= 0) separate runs, so a real octave leap across a
// breath or consonant is left alone. The one exception is step 4: a fragment
// of voicing no longer than kMaxIslandSeconds, between unvoiced gaps, that
// sits an octave from the notes on both sides of it (each within
// kIslandGapSeconds and at least twice its length) is a detector lock on the
// edge of a consonant - a whole note is never sung in a fragment that short.
// Each of its frames is shifted onto the neighbours' octave when that lands
// it within kIslandToleranceSemitones of both. A fragment with a note on one
// side only is left alone: in reverb, the tail of another note can sit there.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace octaverepair
{

constexpr double kToleranceSemitones = 1.5;
constexpr double kExcursionToleranceSemitones = 3.5;
constexpr double kCutSemitones = 7.0;
constexpr double kMaxExcursionSeconds = 0.75;
constexpr double kMaxEdgeSeconds = 0.15;
constexpr double kMaxIslandSeconds = 0.08;
constexpr double kIslandGapSeconds = 0.3;
constexpr double kIslandReferenceSeconds = 0.08;
constexpr double kIslandToleranceSemitones = 4.0;
constexpr double kMaxSpikeSeconds = 0.1;
constexpr double kSpikeMinSemitones = 10.0; // above any quick sung leap
constexpr double kSpikeReturnSemitones = 3.0;
constexpr double kFarSpikeSemitones = 15.0;
constexpr double kHarmonicToleranceSemitones = 0.5;
constexpr int kMaxHarmonic = 16;
constexpr int kMaxPasses = 8;

inline double semitones(float a, float b)
{
  return 12.0 * std::log2(static_cast<double>(b) / a);
}

// +1 when a jump of `semis` is an octave up within `tolerance`, -1 when an
// octave down, otherwise 0.
inline int octaveOf(double semis, double tolerance)
{
  if (std::abs(semis - 12.0) <= tolerance)
    return 1;
  if (std::abs(semis + 12.0) <= tolerance)
    return -1;
  return 0;
}

// +1 when b is an octave above a, -1 when an octave below, otherwise 0.
inline int octaveLeap(float a, float b)
{
  if (a <= 0.0f || b <= 0.0f)
    return 0;
  return octaveOf(semitones(a, b), kToleranceSemitones);
}

namespace detail
{
inline void shiftFrames(std::vector<float> &f0, size_t begin, size_t end,
                        int octaves)
{
  const float factor = octaves > 0 ? 2.0f : 0.5f;
  for (size_t i = begin; i < end; ++i)
    f0[i] *= factor;
}

// Steps 1-3 and 5 on one pass over every voiced run. Returns frames moved.
inline size_t foldRuns(std::vector<float> &f0, size_t maxExcursion,
                       size_t maxEdge, size_t maxSpike)
{
  struct Piece
  {
    size_t begin, end;    // [begin, end)
    double leapIn = 0.0;  // semitones from the previous piece into this one
    double leapOut = 0.0; // semitones from this piece into the next one
  };

  size_t moved = 0;
  size_t i = 0;
  while (i < f0.size())
  {
    if (f0[i] <= 0.0f)
    {
      ++i;
      continue;
    }
    size_t runEnd = i;
    while (runEnd < f0.size() && f0[runEnd] > 0.0f)
      ++runEnd;

    std::vector<Piece> pieces;
    pieces.push_back({i, i});
    for (size_t k = i + 1; k < runEnd; ++k)
    {
      const double leap = semitones(f0[k - 1], f0[k]);
      if (std::abs(leap) >= kCutSemitones)
      {
        pieces.back().end = k;
        pieces.back().leapOut = leap;
        pieces.push_back({k, k, leap, 0.0});
      }
    }
    pieces.back().end = runEnd;

    for (size_t p = 0; pieces.size() > 1 && p < pieces.size(); ++p)
    {
      const Piece &piece = pieces[p];
      const size_t len = piece.end - piece.begin;
      const bool first = p == 0;
      const bool last = p + 1 == pieces.size();

      if (!first && !last && len <= maxExcursion)
      {
        const int in = octaveOf(piece.leapIn, kExcursionToleranceSemitones);
        const int out = octaveOf(piece.leapOut, kExcursionToleranceSemitones);
        if (in != 0 && out == -in)
        {
          shiftFrames(f0, piece.begin, piece.end, -in);
          moved += len;
          ++p; // the next piece is now continuous with this one
          continue;
        }
      }
      if (!first && !last &&
          std::abs(piece.leapIn) >= kSpikeMinSemitones &&
          piece.leapIn * piece.leapOut < 0.0 &&
          std::abs(piece.leapIn + piece.leapOut) <= kSpikeReturnSemitones)
      {
        // Whole harmonic ratio of the jump, judged on both sides of it.
        const double jump = 0.5 * (std::abs(piece.leapIn) + std::abs(piece.leapOut));
        const double ratio = std::exp2(jump / 12.0);
        const int harmonic = static_cast<int>(std::lround(ratio));
        const bool whole = harmonic >= 2 && harmonic <= kMaxHarmonic &&
                           std::abs(12.0 * std::log2(ratio / harmonic)) <=
                               kHarmonicToleranceSemitones;
        const size_t maxLen =
            whole && jump >= kFarSpikeSemitones ? maxExcursion : maxSpike;
        if (len <= maxLen)
        {
          if (whole)
          {
            const float factor = piece.leapIn > 0.0
                                     ? 1.0f / static_cast<float>(harmonic)
                                     : static_cast<float>(harmonic);
            for (size_t k = piece.begin; k < piece.end; ++k)
              f0[k] *= factor;
          }
          else
          {
            const double a = std::log(static_cast<double>(f0[piece.begin - 1]));
            const double b = std::log(static_cast<double>(f0[piece.end]));
            for (size_t k = piece.begin; k < piece.end; ++k)
            {
              const double frac = static_cast<double>(k - piece.begin + 1) /
                                  static_cast<double>(len + 1);
              f0[k] = static_cast<float>(std::exp(a + (b - a) * frac));
            }
          }
          moved += len;
          ++p;
          continue;
        }
      }
      if (first && len <= maxEdge &&
          len < pieces[1].end - pieces[1].begin)
      {
        const int out = octaveOf(piece.leapOut, kToleranceSemitones);
        if (out != 0)
        {
          shiftFrames(f0, piece.begin, piece.end, out);
          moved += len;
          ++p; // the next piece's leaps are stale until the next pass
          continue;
        }
      }
      if (last && len <= maxEdge &&
          len < pieces[p - 1].end - pieces[p - 1].begin)
      {
        const int in = octaveOf(piece.leapIn, kToleranceSemitones);
        if (in != 0)
        {
          shiftFrames(f0, piece.begin, piece.end, -in);
          moved += len;
        }
      }
    }
    i = runEnd;
  }
  return moved;
}

inline float median(std::vector<float> v)
{
  std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
  return v[v.size() / 2];
}

// Step 4. Returns frames moved.
inline size_t foldIslands(std::vector<float> &f0, double frameSeconds)
{
  struct Run
  {
    size_t begin, end;
  };
  std::vector<Run> runs;
  for (size_t i = 0; i < f0.size();)
  {
    if (f0[i] <= 0.0f)
    {
      ++i;
      continue;
    }
    size_t e = i;
    while (e < f0.size() && f0[e] > 0.0f)
      ++e;
    runs.push_back({i, e});
    i = e;
  }

  const auto frames = [frameSeconds](double seconds)
  { return static_cast<size_t>(std::max(1.0, std::floor(seconds / frameSeconds))); };
  const size_t maxIsland = frames(kMaxIslandSeconds);
  const size_t maxGap = frames(kIslandGapSeconds);
  const size_t refLen = frames(kIslandReferenceSeconds);

  size_t moved = 0;
  for (size_t r = 0; r < runs.size(); ++r)
  {
    const size_t len = runs[r].end - runs[r].begin;
    if (len > maxIsland)
      continue;

    // Pitch of the neighbouring notes, from their frames nearest the island.
    std::vector<float> refs;
    if (r > 0 && runs[r].begin - runs[r - 1].end <= maxGap &&
        runs[r - 1].end - runs[r - 1].begin >= 2 * len)
    {
      const size_t n = std::min(refLen, runs[r - 1].end - runs[r - 1].begin);
      refs.push_back(median({f0.begin() + static_cast<long>(runs[r - 1].end - n),
                             f0.begin() + static_cast<long>(runs[r - 1].end)}));
    }
    if (r + 1 < runs.size() && runs[r + 1].begin - runs[r].end <= maxGap &&
        runs[r + 1].end - runs[r + 1].begin >= 2 * len)
    {
      const size_t n = std::min(refLen, runs[r + 1].end - runs[r + 1].begin);
      refs.push_back(median({f0.begin() + static_cast<long>(runs[r + 1].begin),
                             f0.begin() + static_cast<long>(runs[r + 1].begin + n)}));
    }
    if (refs.size() < 2)
      continue;

    for (size_t k = runs[r].begin; k < runs[r].end; ++k)
    {
      int octave = 0;
      for (const float ref : refs)
      {
        const int o = octaveOf(semitones(f0[k], ref), kIslandToleranceSemitones);
        if (o == 0 || (octave != 0 && o != octave))
        {
          octave = 0;
          break;
        }
        octave = o;
      }
      if (octave != 0)
      {
        shiftFrames(f0, k, k + 1, octave);
        ++moved;
      }
    }
  }
  return moved;
}
} // namespace detail

// Repairs `f0` (Hz, 0 = unvoiced) in place. `frameSeconds` is the hop of the
// track. Returns the number of frames that were moved.
inline size_t repairOctaveJumps(std::vector<float> &f0, double frameSeconds)
{
  if (f0.size() < 3 || frameSeconds <= 0.0)
    return 0;

  const auto frames = [frameSeconds](double seconds)
  { return static_cast<size_t>(std::max(1.0, std::floor(seconds / frameSeconds))); };
  const size_t maxExcursion = frames(kMaxExcursionSeconds);
  const size_t maxEdge = frames(kMaxEdgeSeconds);
  const size_t maxSpike = frames(kMaxSpikeSeconds);

  size_t moved = 0;
  for (int pass = 0; pass < kMaxPasses; ++pass)
  {
    const size_t movedThisPass = detail::foldRuns(f0, maxExcursion, maxEdge, maxSpike);
    moved += movedThisPass;
    if (movedThisPass == 0)
      break;
  }
  moved += detail::foldIslands(f0, frameSeconds);
  return moved;
}

} // namespace octaverepair
