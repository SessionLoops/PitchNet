#pragma once

#include "DspSynthesisRequest.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

/**
 * The small, fast movement of a sung pitch (a few cents, faster than vibrato),
 * kept through the neural vocoder.
 *
 * The pitch detector reads the pitch every 16 ms and smooths it, and the
 * vocoder sings what it is given, so a voice came back 8 to 14 % steadier than
 * it was sung. Here the pitch is read from the recording itself, period
 * against period, and what the detector's curve lacks is put into the curve the
 * vocoder is asked to sing. The Classic engine moves the recorded periods, so
 * it has kept this all along.
 *
 * Only movement within about 0.12 s is added. The note, its drift and its
 * vibrato stay where the edited curve puts them, and where an edit has
 * flattened the curve this is flattened with it.
 */
namespace smallpitch {

constexpr double kFarthestCents = 60.0; // more is a misread or a real slide
constexpr double kSurest = 0.6;         // how alike two periods must be

/// The sound below about 1.2 kHz: the pitch without breath and sibilance.
/// Forwards and backwards, so nothing moves in time.
inline std::vector<float> lowPart(const std::vector<float> &x, int sampleRate)
{
  std::vector<float> y(x);
  const double a = 1.0 - std::exp(-2.0 * 3.14159265358979 * 1200.0 / std::max(1, sampleRate));
  for (int pass = 0; pass < 2; ++pass)
  {
    double z = 0.0;
    for (size_t i = 0; i < y.size(); ++i)
      y[i] = static_cast<float>(z += a * (y[i] - z));
    z = 0.0;
    for (size_t i = y.size(); i-- > 0;)
      y[i] = static_cast<float>(z += a * (y[i] - z));
  }
  return y;
}

/// Cents between the pitch heard around @p centre and @p hz; false where no
/// clear period is near it.
inline bool centsFrom(const std::vector<float> &x, int sampleRate, double centre, double hz, double &cents)
{
  if (!(hz > 40.0) || hz > 1500.0)
    return false;
  const double period = sampleRate / hz;
  const int half = static_cast<int>(std::max(1.5 * period, 0.009 * sampleRate)) / 2;
  const int size = static_cast<int>(x.size());
  // high voices: several periods apart, as a sample is a big step there
  const int apart = std::clamp(static_cast<int>(0.004 * sampleRate / period), 1, 6);
  const int from = std::max(2, static_cast<int>(std::floor(apart * period * 0.95)) - 1);
  const int to = static_cast<int>(std::ceil(apart * period * 1.05)) + 1;
  const int start = static_cast<int>(std::lround(centre - 0.5 * apart * period)) - half;
  if (start < 0 || start + 2 * half + to >= size)
    return false;
  double aa = 1.0e-12;
  for (int i = 0; i < 2 * half; ++i)
    aa += static_cast<double>(x[static_cast<size_t>(start + i)]) * x[static_cast<size_t>(start + i)];
  std::vector<double> r(static_cast<size_t>(to - from + 1));
  int best = 0;
  for (int lag = from; lag <= to; ++lag)
  {
    double ab = 0.0, bb = 1.0e-12;
    for (int i = 0; i < 2 * half; ++i)
    {
      const double b = x[static_cast<size_t>(start + i + lag)];
      ab += x[static_cast<size_t>(start + i)] * b;
      bb += b * b;
    }
    r[static_cast<size_t>(lag - from)] = ab / std::sqrt(aa * bb);
    if (r[static_cast<size_t>(lag - from)] > r[static_cast<size_t>(best)])
      best = lag - from;
  }
  if (best == 0 || best == to - from || r[static_cast<size_t>(best)] < kSurest)
    return false;
  const double y0 = r[static_cast<size_t>(best - 1)], y1 = r[static_cast<size_t>(best)], y2 = r[static_cast<size_t>(best + 1)];
  const double d = y0 - 2.0 * y1 + y2;
  const double lag = from + best + (d < -1.0e-12 ? std::clamp(0.5 * (y0 - y2) / d, -0.5, 0.5) : 0.0);
  cents = -1200.0 * std::log2(lag / apart / period);
  return std::abs(cents) < kFarthestCents;
}

/// Leaves what moves within about 0.12 s; 0 wherever the sound was not clear.
inline void keepSmall(std::vector<double> &cents, const std::vector<std::uint8_t> &clear, int reach)
{
  const int n = static_cast<int>(cents.size());
  std::vector<double> out(cents.size(), 0.0);
  for (int a = 0; a < n;)
  {
    if (!clear[static_cast<size_t>(a)]) { ++a; continue; }
    int b = a;
    while (b < n && clear[static_cast<size_t>(b)])
      ++b;
    if (b - a > 2 * reach)
      for (int i = a; i < b; ++i)
      {
        const int side = std::min({reach, i - a, b - 1 - i}); // even on both sides
        double sum = 0.0;
        for (int j = i - side; j <= i + side; ++j)
          sum += cents[static_cast<size_t>(j)];
        out[static_cast<size_t>(i)] = cents[static_cast<size_t>(i)] - sum / (2 * side + 1);
      }
    a = b;
  }
  cents.swap(out);
}

/// How much of the recorded curve's own movement an edited curve still has, 0
/// to 1: 1 for a moved note, 0 for a flattened one. Read over 0.3 s.
inline double shareKept(const std::vector<double> &recorded, const std::vector<double> &edited,
                        const std::vector<std::uint8_t> &clear, int at, int reach)
{
  int a = at, b = at;
  const int n = static_cast<int>(clear.size());
  while (a > 0 && at - a < reach && clear[static_cast<size_t>(a - 1)])
    --a;
  while (b + 1 < n && b - at < reach && clear[static_cast<size_t>(b + 1)])
    ++b;
  const double count = b - a + 1;
  double mr = 0.0, me = 0.0, rr = count, re = count; // one cent: a curve with no movement of its own counts as kept
  for (int i = a; i <= b; ++i)
  {
    mr += recorded[static_cast<size_t>(i)] / count;
    me += edited[static_cast<size_t>(i)] / count;
  }
  for (int i = a; i <= b; ++i)
  {
    const double r = recorded[static_cast<size_t>(i)] - mr;
    rr += r * r;
    re += r * (edited[static_cast<size_t>(i)] - me);
  }
  return std::clamp(re / rr, 0.0, 1.0);
}

/// Puts the recording's small movement into @p f0, the curve for the vocoder
/// (Hz per output frame of @p r).
inline void intoCurve(std::vector<float> &f0, const DspSynthesisRequest &r)
{
  const int n = std::min(static_cast<int>(f0.size()), r.numOutputFrames);
  const int frames = std::min(static_cast<int>(r.sourceF0.size()), static_cast<int>(r.sourceVoiced.size()));
  if (n <= 0 || r.source.empty() || r.sourceFrame.empty() || r.hopSize <= 0 || r.sampleRate <= 0)
    return;
  const auto low = lowPart(r.source, r.sampleRate);
  std::vector<double> cents(static_cast<size_t>(n), 0.0), recorded(cents), edited(cents);
  std::vector<std::uint8_t> clear(static_cast<size_t>(n), 0);
  for (int i = 0; i < n; ++i)
  {
    const double at = dspSynthesis::sampleSourceFrame(r.sourceFrame, i, r.numOutputFrames);
    const int f = static_cast<int>(std::floor(at));
    if (f < 0 || f + 1 >= frames || !r.sourceVoiced[static_cast<size_t>(f)] ||
        !r.sourceVoiced[static_cast<size_t>(f + 1)] || !(f0[static_cast<size_t>(i)] > 0.0f))
      continue;
    const double t = at - f;
    const double hz = r.sourceF0[static_cast<size_t>(f)] * (1.0 - t) + r.sourceF0[static_cast<size_t>(f + 1)] * t;
    if (!centsFrom(low, r.sampleRate, at * r.hopSize - r.sourceStartSample, hz, cents[static_cast<size_t>(i)]))
      continue;
    clear[static_cast<size_t>(i)] = 1;
    recorded[static_cast<size_t>(i)] = 1200.0 * std::log2(hz);
    edited[static_cast<size_t>(i)] = 1200.0 * std::log2(static_cast<double>(f0[static_cast<size_t>(i)]));
  }
  const double perSecond = static_cast<double>(r.sampleRate) / r.hopSize;
  keepSmall(cents, clear, std::max(1, static_cast<int>(0.058 * perSecond)));
  const int reach = std::max(1, static_cast<int>(0.15 * perSecond));
  for (int i = 0; i < n; ++i)
    if (cents[static_cast<size_t>(i)] != 0.0)
      f0[static_cast<size_t>(i)] *= static_cast<float>(
          std::exp2(cents[static_cast<size_t>(i)] * shareKept(recorded, edited, clear, i, reach) / 1200.0));
}

} // namespace smallpitch
