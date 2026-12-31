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
 * vocoder sings what it is given, so a voice came back 12 to 18 % steadier
 * than it was sung. Here the pitch is read from the sound itself, period
 * against period, in the recording and in the render, and what the render
 * lacks is put back: first in the curve the vocoder is asked to sing, then,
 * for the rest, by playing the render a little faster or slower.
 *
 * Only movement within about 0.12 s is touched. The note itself, its drift and
 * its vibrato stay exactly where the edited curve puts them.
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

/// Per point (@p step samples apart in the render): the recording's small
/// movement against the detector's curve, in cents.
inline void fromRecording(const DspSynthesisRequest &r, const std::vector<float> &low, int step, int points,
                          std::vector<double> &cents, std::vector<std::uint8_t> &clear)
{
  cents.assign(static_cast<size_t>(points), 0.0);
  clear.assign(static_cast<size_t>(points), 0);
  const int frames = static_cast<int>(r.sourceF0.size());
  for (int p = 0; p < points; ++p)
  {
    const double at = dspSynthesis::sampleSourceFrame(r.sourceFrame, static_cast<double>(p) * step / r.hopSize, r.numOutputFrames);
    const int f = static_cast<int>(std::floor(at));
    if (f < 0 || f + 1 >= frames || f + 1 >= static_cast<int>(r.sourceVoiced.size()) ||
        !r.sourceVoiced[static_cast<size_t>(f)] || !r.sourceVoiced[static_cast<size_t>(f + 1)])
      continue;
    const double t = at - f;
    const double hz = r.sourceF0[static_cast<size_t>(f)] * (1.0 - t) + r.sourceF0[static_cast<size_t>(f + 1)] * t;
    clear[static_cast<size_t>(p)] = centsFrom(low, r.sampleRate, at * r.hopSize - r.sourceStartSample, hz, cents[static_cast<size_t>(p)]);
  }
}

/// The curve for the vocoder with the recording's small movement in it.
inline void intoCurve(std::vector<float> &f0, const DspSynthesisRequest &r)
{
  if (r.source.empty() || r.sourceFrame.empty() || r.hopSize <= 0 || r.sampleRate <= 0)
    return;
  std::vector<double> cents;
  std::vector<std::uint8_t> clear;
  const int n = std::min(static_cast<int>(f0.size()), r.numOutputFrames);
  fromRecording(r, lowPart(r.source, r.sampleRate), r.hopSize, n, cents, clear);
  keepSmall(cents, clear, static_cast<int>(0.058 * r.sampleRate / r.hopSize));
  for (int i = 0; i < n; ++i)
    if (f0[static_cast<size_t>(i)] > 0.0f)
      f0[static_cast<size_t>(i)] *= static_cast<float>(std::exp2(cents[static_cast<size_t>(i)] / 1200.0));
}

/// What the render still lacks, by moving its samples: at most a few
/// hundredths of a period, and not at all where a voiced stretch begins and ends.
inline void intoSound(std::vector<float> &out, const DspSynthesisRequest &r, int samples)
{
  const int step = std::max(1, r.sampleRate / 172); // 5.8 ms
  const int points = samples / step;
  if (points < 24 || r.source.empty() || r.sourceF0.empty() || r.hopSize <= 0)
    return;
  const int reach = static_cast<int>(0.058 * r.sampleRate / step);
  std::vector<double> want, have(static_cast<size_t>(points), 0.0);
  std::vector<std::uint8_t> clear, heard(static_cast<size_t>(points), 0);
  fromRecording(r, lowPart(r.source, r.sampleRate), step, points, want, clear);
  const auto low = lowPart(out, r.sampleRate);
  const int frames = static_cast<int>(r.sourceF0.size());
  for (int p = 0; p < points; ++p)
  {
    if (!clear[static_cast<size_t>(p)])
      continue;
    const double frame = static_cast<double>(p) * step / r.hopSize;
    const double at = dspSynthesis::sampleSourceFrame(r.sourceFrame, frame, r.numOutputFrames);
    const int f = std::clamp(static_cast<int>(std::floor(at)), 0, frames - 2);
    const double t = std::clamp(at - f, 0.0, 1.0);
    const double hz = (r.sourceF0[static_cast<size_t>(f)] * (1.0 - t) + r.sourceF0[static_cast<size_t>(f + 1)] * t) *
                      dspSynthesis::samplePitchRatio(r.pitchRatio, frame, r.numOutputFrames);
    heard[static_cast<size_t>(p)] = centsFrom(low, r.sampleRate, static_cast<double>(p) * step, hz, have[static_cast<size_t>(p)]);
  }
  // the difference of the two, small movement only
  std::vector<double> lack(static_cast<size_t>(points), 0.0);
  for (int p = 0; p < points; ++p)
    if (heard[static_cast<size_t>(p)])
      lack[static_cast<size_t>(p)] = want[static_cast<size_t>(p)] - have[static_cast<size_t>(p)];
  keepSmall(lack, heard, reach);

  // read positions: they start and end every clear stretch where they were
  std::vector<double> moved(static_cast<size_t>(points) + 1, 0.0);
  bool any = false;
  for (int a = 0; a < points;)
  {
    if (!heard[static_cast<size_t>(a)]) { ++a; continue; }
    int b = a;
    while (b < points && heard[static_cast<size_t>(b)])
      ++b;
    double sum = 0.0;
    for (int p = a; p < b; ++p)
      moved[static_cast<size_t>(p + 1)] = sum += step * (std::exp2(lack[static_cast<size_t>(p)] / 1200.0) - 1.0);
    for (int p = a; p < b; ++p)
      moved[static_cast<size_t>(p + 1)] -= sum * (p + 1 - a) / (b - a);
    any = true;
    a = b;
  }
  if (!any)
    return;
  const std::vector<float> x(out);
  const int size = static_cast<int>(x.size());
  for (int i = 0; i < points * step; ++i)
  {
    // point p's speed holds from half a step before it to half a step after
    const double place = static_cast<double>(i) / step + 0.5;
    const int p = std::min(points - 1, static_cast<int>(place));
    const double t = std::min(1.0, place - p);
    const double shift = moved[static_cast<size_t>(p)] * (1.0 - t) + moved[static_cast<size_t>(p + 1)] * t;
    if (std::abs(shift) < 1.0e-4)
      continue;
    const int whole = static_cast<int>(std::floor(shift));
    const double frac = shift - whole;
    if (frac < 1.0e-6)
    {
      const int k = i + whole;
      out[static_cast<size_t>(i)] = k >= 0 && k < size ? x[static_cast<size_t>(k)] : 0.0f;
      continue;
    }
    const double s = std::sin(3.14159265358979 * frac);
    double sum = 0.0, weight = 0.0;
    for (int k = -7; k <= 8; ++k)
    {
      const double u = frac - k, w = 1.0 - u * u / 64.0;
      const double tap = ((k & 1) ? -s : s) / u * std::max(0.0, w) * std::max(0.0, w);
      const int j = i + whole + k;
      weight += tap;
      if (j >= 0 && j < size)
        sum += tap * x[static_cast<size_t>(j)];
    }
    out[static_cast<size_t>(i)] = static_cast<float>(sum / weight);
  }
}

} // namespace smallpitch
