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
//   1. Cut the run wherever two neighbouring frames differ by an octave
//      (12 +/- kToleranceSemitones semitones).
//   2. A piece entered by a leap one way and left by a leap the other way,
//      no longer than kMaxExcursionSeconds, is an excursion: shift it an
//      octave back towards its neighbours.
//   3. A short piece at the very start or end of the run (onset or release),
//      no longer than kMaxEdgeSeconds and shorter than the piece it leaps
//      to, is shifted onto that piece's octave.
// Repeated until nothing changes, so an excursion nested inside another
// (or a two-octave error done in two steps) is also undone.
//
// Unvoiced frames (f0 <= 0) separate runs and are never touched, so a real
// octave leap across a breath or consonant is left alone.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace octaverepair
{

constexpr double kToleranceSemitones = 1.5;
constexpr double kMaxExcursionSeconds = 0.75;
constexpr double kMaxEdgeSeconds = 0.15;
constexpr int kMaxPasses = 8;

// +1 when b is an octave above a, -1 when an octave below, otherwise 0.
inline int octaveLeap(float a, float b)
{
  if (a <= 0.0f || b <= 0.0f)
    return 0;
  const double semis = 12.0 * std::log2(static_cast<double>(b) / a);
  if (std::abs(semis - 12.0) <= kToleranceSemitones)
    return 1;
  if (std::abs(semis + 12.0) <= kToleranceSemitones)
    return -1;
  return 0;
}

// Repairs `f0` (Hz, 0 = unvoiced) in place. `frameSeconds` is the hop of the
// track. Returns the number of frames that were moved.
inline size_t repairOctaveJumps(std::vector<float> &f0, double frameSeconds)
{
  if (f0.size() < 3 || frameSeconds <= 0.0)
    return 0;

  const size_t maxExcursion = static_cast<size_t>(
      std::max(1.0, std::floor(kMaxExcursionSeconds / frameSeconds)));
  const size_t maxEdge = static_cast<size_t>(
      std::max(1.0, std::floor(kMaxEdgeSeconds / frameSeconds)));

  struct Piece
  {
    size_t begin, end; // [begin, end)
    int leapIn = 0;    // leap from the previous piece into this one
    int leapOut = 0;   // leap from this piece into the next one
  };

  auto shift = [&f0](const Piece &p, int octaves)
  {
    const float factor = octaves > 0 ? 2.0f : 0.5f;
    for (size_t i = p.begin; i < p.end; ++i)
      f0[i] *= factor;
  };

  size_t moved = 0;
  for (int pass = 0; pass < kMaxPasses; ++pass)
  {
    size_t movedThisPass = 0;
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
        const int leap = octaveLeap(f0[k - 1], f0[k]);
        if (leap != 0)
        {
          pieces.back().end = k;
          pieces.back().leapOut = leap;
          pieces.push_back({k, k, leap, 0});
        }
      }
      pieces.back().end = runEnd;

      if (pieces.size() > 1)
      {
        for (size_t p = 0; p < pieces.size(); ++p)
        {
          const Piece &piece = pieces[p];
          const size_t len = piece.end - piece.begin;
          const bool first = p == 0;
          const bool last = p + 1 == pieces.size();

          if (!first && !last && piece.leapIn == -piece.leapOut &&
              len <= maxExcursion)
          {
            shift(piece, -piece.leapIn);
            movedThisPass += len;
            ++p; // the next piece is now continuous with this one
          }
          else if (first && len <= maxEdge &&
                   len < pieces[1].end - pieces[1].begin)
          {
            shift(piece, piece.leapOut);
            movedThisPass += len;
            ++p; // the next piece's leaps are stale until the next pass
          }
          else if (last && len <= maxEdge &&
                   len < pieces[p - 1].end - pieces[p - 1].begin)
          {
            shift(piece, -piece.leapIn);
            movedThisPass += len;
          }
        }
      }
      i = runEnd;
    }
    moved += movedThisPass;
    if (movedThisPass == 0)
      break;
  }
  return moved;
}

} // namespace octaverepair
