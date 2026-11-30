#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

// Phase alignment for committing a re-rendered note over existing audio (#38).
//
// The vocoder builds its waveform from the F0 curve, so its glottal cycles do
// not line up with the recording's. Crossfading the two at a commit edge in
// the middle of a vowel blends two out-of-phase copies of the same sound: they
// partly cancel (a level dip of up to ~10 dB and doubled, wobbling partials
// on a real take) - the "bump" users hear at the edges of an edited note.
// Moving the fade centre does not help: the phase relationship is the same all
// along the fade.
//
// So the render is delayed by a fraction of a pitch period at each edge, to
// line its cycles up with the audio it fades into. The two edges usually want
// different delays (an edited note's pitch differs from the original, so the
// phase drifts across it); the render is stretched very slightly across the
// note body to get from one to the other. Because the edge delays repeat every
// pitch period, the difference never needs to exceed half a period; the
// stretch is capped below audibility and any remaining phase error is shared
// equally between the two edges.
namespace commitphase {

// Furthest an edge is shifted: half a period of a 74 Hz voice, ~6.8 ms.
constexpr int kMaxLagSamples = 300;
// An edge already within this of its best match is left where it is...
constexpr double kMinImprovement = 0.05;
// ...and only edges that genuinely match at some lag (periodic audio) are
// aligned at all. Unrelated noise shows some chance correlation at one of
// ~600 lags but has no cycles to line up, so it is left alone.
constexpr double kMinAlignedCorrelation = 0.5;
// Lags within this of an edge's best correlation count as equally good (one
// per pitch period); the one nearest the other edge's lag is used.
constexpr double kEquallyGood = 0.02;
// The body stretch shifts the note's pitch by at most this much.
constexpr double kMaxStretchCents = 3.0;
// An edge this much quieter than the other (a decaying tail, a near-silent
// gap) cannot cancel audibly, so it does not constrain the alignment: -30 dB.
constexpr double kQuietEdgeRatio = 0.0316;

// RMS of `existing` over the fade window at `centre`.
inline double edgeLevel(const float *existing, int sampleCount, int centre,
                        int fadeHalf) {
  double sum = 0.0;
  int count = 0;
  for (int s = std::max(0, centre - fadeHalf);
       s < std::min(sampleCount, centre + fadeHalf); ++s, ++count)
    sum += static_cast<double>(existing[s]) * existing[s];
  return count > 0 ? std::sqrt(sum / count) : 0.0;
}

// Normalised correlation over [centre - fadeHalf, centre + fadeHalf) between
// existing[s] and rendered[s - lag]; samples outside the buffers count as 0.
inline double edgeCorrelation(const float *existing, const float *rendered,
                              int sampleCount, int centre, int fadeHalf,
                              int lag) {
  double dot = 0.0, ee = 0.0, rr = 0.0;
  for (int s = centre - fadeHalf; s < centre + fadeHalf; ++s) {
    if (s < 0 || s >= sampleCount)
      continue;
    const int r = s - lag;
    const double e = existing[s];
    const double v = (r >= 0 && r < sampleCount) ? rendered[r] : 0.0;
    dot += e * v;
    ee += e * e;
    rr += v * v;
  }
  if (ee <= 1.0e-12 || rr <= 1.0e-12)
    return 0.0;
  return dot / std::sqrt(ee * rr);
}

// Delay of the render (samples, positive = later) at the left and right
// commit edges. Between them it changes linearly; outside, it stays put.
struct Alignment {
  double left = 0.0;
  double right = 0.0;
  bool isIdentity() const { return left == 0.0 && right == 0.0; }
};

namespace detail {
// The lag to use at one edge, nearest `prefer`. Returns false only if the edge
// has no periodic audio to line up (noise, silence); an edge that is already
// in phase returns true with the lag it already has, so it is kept in place.
inline bool edgeLag(const float *existing, const float *rendered,
                    int sampleCount, int edge, int fadeHalf, int maxLag,
                    double prefer, int &lag) {
  std::vector<double> score(static_cast<size_t>(2 * maxLag + 1));
  double best = -2.0;
  for (int l = -maxLag; l <= maxLag; ++l) {
    score[static_cast<size_t>(l + maxLag)] =
        edgeCorrelation(existing, rendered, sampleCount, edge, fadeHalf, l);
    best = std::max(best, score[static_cast<size_t>(l + maxLag)]);
  }
  if (best < kMinAlignedCorrelation)
    return false;
  // Lags as good as the best (one per pitch period), and no lag at all when
  // the edge is already within kMinImprovement of the best match.
  const double unshifted = score[static_cast<size_t>(maxLag)];
  double distance = 1.0e300;
  for (int l = -maxLag; l <= maxLag; ++l) {
    const bool acceptable =
        score[static_cast<size_t>(l + maxLag)] >= best - kEquallyGood ||
        (l == 0 && unshifted >= best - kMinImprovement);
    if (acceptable && std::abs(l - prefer) < distance) {
      distance = std::abs(l - prefer);
      lag = l;
    }
  }
  return true;
}
} // namespace detail

// How to delay the render so it lines up with `existing` at the commit edges
// that fade (pass -1 for an edge that does not). Identity when no edge has
// periodic audio to line up (noise, silence) or nothing fades.
inline Alignment findAlignment(const float *existing, const float *rendered,
                               int sampleCount, int leftEdge, int rightEdge,
                               int fadeHalf, int maxLag = kMaxLagSamples) {
  Alignment a;
  if (existing == nullptr || rendered == nullptr || fadeHalf <= 0 ||
      sampleCount <= 0)
    return a;
  // A much quieter edge has nothing audible to cancel: leave it unconstrained.
  if (leftEdge >= 0 && rightEdge >= 0) {
    const double levelL = edgeLevel(existing, sampleCount, leftEdge, fadeHalf);
    const double levelR = edgeLevel(existing, sampleCount, rightEdge, fadeHalf);
    if (levelR < kQuietEdgeRatio * levelL)
      rightEdge = -1;
    else if (levelL < kQuietEdgeRatio * levelR)
      leftEdge = -1;
  }
  int lagL = 0, lagR = 0;
  const bool hasL = leftEdge >= 0 &&
                    detail::edgeLag(existing, rendered, sampleCount, leftEdge,
                                    fadeHalf, maxLag, 0.0, lagL);
  const bool hasR = rightEdge >= 0 &&
                    detail::edgeLag(existing, rendered, sampleCount, rightEdge,
                                    fadeHalf, maxLag, hasL ? lagL : 0.0, lagR);
  if (!hasL && !hasR)
    return a;
  if (!hasL || !hasR) { // the other edge has no pitch: shift the whole render
    a.left = a.right = hasL ? lagL : lagR;
    return a;
  }
  a.left = lagL;
  a.right = lagR;
  // Cap the stretch; share what is left over between the two edges.
  const double body = std::max(1, rightEdge - leftEdge);
  const double maxDelta = body * (std::pow(2.0, kMaxStretchCents / 1200.0) - 1.0);
  const double delta = a.right - a.left;
  if (std::abs(delta) > maxDelta) {
    const double excess = (std::abs(delta) - maxDelta) / 2.0;
    const double sign = delta > 0 ? 1.0 : -1.0;
    a.left += sign * excess;
    a.right -= sign * excess;
  }
  return a;
}

// rendered delayed per `a` (cubic interpolation), for s in [first, last),
// written into `out` (same size as `rendered`).
inline void writeAligned(const std::vector<float> &rendered, const Alignment &a,
                         int leftEdge, int rightEdge, int first, int last,
                         std::vector<float> &out) {
  const int count = static_cast<int>(rendered.size());
  if (count == 0)
    return;
  auto at = [&](int i) {
    return static_cast<double>(rendered[static_cast<size_t>(std::clamp(i, 0, count - 1))]);
  };
  const double span = std::max(1, rightEdge - leftEdge);
  for (int s = std::max(0, first); s < std::min(count, last); ++s) {
    const double t = std::clamp((s - leftEdge) / span, 0.0, 1.0);
    const double pos = s - (a.left + (a.right - a.left) * t);
    const int i = static_cast<int>(std::floor(pos));
    const double f = pos - i;
    const double y0 = at(i - 1), y1 = at(i), y2 = at(i + 1), y3 = at(i + 2);
    out[static_cast<size_t>(s)] = static_cast<float>(
        y1 + 0.5 * f * (y2 - y0 + f * (2.0 * y0 - 5.0 * y1 + 4.0 * y2 - y3 +
                                        f * (3.0 * (y1 - y2) + y3 - y0))));
  }
}

} // namespace commitphase
