#pragma once

#include "CommitPhaseAlign.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

// The neural vocoder renders a whole voiced phrase, because its cycles never line up with the
// recording's and a splice inside a vowel cancels (#38). Notes nobody edited then came back as a copy:
// close, but not the recording. This puts the recording back over them and makes the join smooth:
//
//   - the recording is delayed by the part of a pitch period that lines it up with the render, held until
//     the voice stops, and let go in the gap (Classic mode carries the same few ms);
//   - what is left, harmonic by harmonic, is turned from the render's phase and level to the recording's
//     own over up to kMorphSeconds after the join, so nothing beats or cancels.
//
// A join that still does not agree (kMinJoinCorrelation) is not used: the render runs on to where the
// voice stops, as before.
namespace untouched {

constexpr int kFadeHalf = 256;                // 12 ms fade between two signals already in step
constexpr double kMorphSeconds = 0.09;
constexpr double kMinJoinCorrelation = 0.8;   // a fade between signals this alike dips by 0.46 dB
constexpr double kMaxStretchCents = 4.0;
constexpr int kJoinTries[] = {0, 1, 2, 3, 5, 8, 12, 17, 23, 30, 40}; // frames after the edit where a join is tried

namespace detail {
constexpr int kSize = 2048, kStep = 256;

inline void fft(std::vector<std::complex<float>> &x, bool inverse) {
  const size_t n = x.size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1)
      j ^= bit;
    j ^= bit;
    if (i < j)
      std::swap(x[i], x[j]);
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    const double angle = (inverse ? 2.0 : -2.0) * 3.14159265358979323846 / static_cast<double>(len);
    const std::complex<double> turn(std::cos(angle), std::sin(angle));
    for (size_t i = 0; i < n; i += len) {
      std::complex<double> w(1.0, 0.0);
      for (size_t k = 0; k < len / 2; ++k) {
        const auto a = x[i + k];
        const auto b = x[i + k + len / 2] * std::complex<float>(w);
        x[i + k] = a + b;
        x[i + k + len / 2] = a - b;
        w *= turn;
      }
    }
  }
}

inline double smooth(double t) {
  t = std::clamp(t, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

/// `recording` turned to meet `render` at sample `join`, and itself again by `end`, or kMorphSeconds later.
/// `period` in samples. Written into out[first, last).
inline void morph(const std::vector<float> &recording, const std::vector<float> &render, int join,
                  int end, double period, int sampleRate, std::vector<float> &out, int &last) {
  const int count = static_cast<int>(recording.size()), half = kSize / 2;
  const double perHarmonic = kSize / period;                   // bins between harmonics
  const int harmonics = std::max(1, static_cast<int>(half / perHarmonic));
  const int hold = join + 2 * kFadeHalf;                       // fully the render's phase until here
  const int length = std::clamp(end - hold, static_cast<int>(0.04 * sampleRate), static_cast<int>(kMorphSeconds * sampleRate));
  last = std::min(count, hold + length);
  std::vector<float> window(kSize);
  for (int i = 0; i < kSize; ++i)
    window[static_cast<size_t>(i)] =
        static_cast<float>(0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * i / kSize));
  auto spectrum = [&](const std::vector<float> &x, int centre) {
    std::vector<std::complex<float>> s(kSize);
    for (int i = 0; i < kSize; ++i) {
      const int k = centre + i - half;
      if (k >= 0 && k < count)
        s[static_cast<size_t>(i)] = x[static_cast<size_t>(k)] * window[static_cast<size_t>(i)];
    }
    fft(s, false);
    return s;
  };
  auto harmonicOf = [&](int bin) {
    return std::clamp(static_cast<int>(std::lround(bin / perHarmonic)), 0, harmonics);
  };

  std::vector<std::complex<double>> cross(static_cast<size_t>(harmonics + 1));
  std::vector<double> own(cross.size(), 1.0e-12), theirs(cross.size(), 1.0e-12);
  for (int c = join - kFadeHalf; c <= join + 3 * kFadeHalf; c += kStep) {
    const auto a = spectrum(recording, c), b = spectrum(render, c);
    for (int k = 1; k < half; ++k) {
      const size_t h = static_cast<size_t>(harmonicOf(k)), i = static_cast<size_t>(k);
      cross[h] += std::complex<double>(b[i]) * std::conj(std::complex<double>(a[i]));
      own[h] += std::norm(a[i]);
      theirs[h] += std::norm(b[i]);
    }
  }
  std::vector<double> turn(cross.size(), 0.0), gain(cross.size(), 0.0);
  for (size_t h = 0; h < cross.size(); ++h) {
    turn[h] = std::arg(cross[h]);
    gain[h] = std::clamp(0.5 * std::log(theirs[h] / own[h]), -0.7, 0.7); // 6 dB
  }

  const int first = std::max(0, join - 2 * kFadeHalf);
  std::vector<double> sum(static_cast<size_t>(std::max(0, last - first)), 0.0), weight(sum.size(), 0.0);
  for (int c = first - half; c < last + half; c += kStep) {
    auto s = spectrum(recording, c);
    const double w = 1.0 - smooth(static_cast<double>(c - hold) / length);
    if (w > 0.0) {
      for (int k = 1; k < half; ++k) {
        const size_t h = static_cast<size_t>(harmonicOf(k)), i = static_cast<size_t>(k);
        s[i] *= std::complex<float>(std::polar(std::exp(w * gain[h]), w * turn[h]));
        s[static_cast<size_t>(kSize - k)] = std::conj(s[i]);
      }
    }
    fft(s, true);
    for (int i = 0; i < kSize; ++i) {
      const int k = c + i - half - first;
      if (k < 0 || k >= static_cast<int>(sum.size()))
        continue;
      const double win = window[static_cast<size_t>(i)];
      sum[static_cast<size_t>(k)] += win * s[static_cast<size_t>(i)].real() / kSize;
      weight[static_cast<size_t>(k)] += win * win;
    }
  }
  for (size_t i = 0; i < sum.size(); ++i)
    if (weight[i] > 1.0e-3)
      out[static_cast<size_t>(first) + i] = static_cast<float>(sum[i] / weight[i]);
}

/// The recording from `join` to `end` (samples), joined to the render before `join`. The caller passes
/// time-reversed signals for a note before the edit. `delay` is the one used (`prefer` itself if `fixed`,
/// the morph then does the rest); false if nothing joins.
inline bool joinForward(const std::vector<float> &recording, const std::vector<float> &render, int join,
                        int end, double period, int sampleRate, double prefer, std::vector<float> &out,
                        int &delay, bool fixed = false) {
  const int count = static_cast<int>(recording.size());
  if (end - join < 4 * kFadeHalf || join - 2 * kFadeHalf < 0 || period < 20.0)
    return false;
  delay = static_cast<int>(prefer);
  const int reach = fixed ? -1 : std::min(commitphase::kMaxLagSamples, static_cast<int>(0.55 * period));
  double best = -2.0;
  for (int lag = -reach; lag <= reach; ++lag) {
    const double score =
        commitphase::edgeCorrelation(render.data(), recording.data(), count, join + kFadeHalf, 2 * kFadeHalf, lag) -
        1.0e-5 * std::abs(lag - prefer);
    if (score > best) {
      best = score;
      delay = lag;
    }
  }
  std::vector<float> delayed(recording.size(), 0.0f);
  for (int n = 0; n < count; ++n)
    if (n - delay >= 0 && n - delay < count)
      delayed[static_cast<size_t>(n)] = recording[static_cast<size_t>(n - delay)];
  std::vector<float> turned = delayed;
  int last = join;
  morph(delayed, render, join, end, period, sampleRate, turned, last);
  if (commitphase::edgeCorrelation(turned.data(), render.data(), count, join, kFadeHalf, 0) < kMinJoinCorrelation)
    return false;
  for (int n = join - kFadeHalf; n < end; ++n) {
    const float w = static_cast<float>(smooth((n - (join - kFadeHalf)) / (2.0 * kFadeHalf)));
    const auto i = static_cast<size_t>(n);
    out[i] = n >= join + kFadeHalf ? turned[i] : render[i] + w * (turned[i] - render[i]);
  }
  return true;
}
} // namespace detail

/// Voiced stretches next to an edit: how many got the recording back, how many had to stay rendered.
struct Outcome {
  int restored = 0, rendered = 0;
};

/// Replaces the frames of `render` nobody edited with `recording` (same length, hop samples per frame).
/// `edited`, `voiced` and `f0` (Hz) have one entry per frame.
inline Outcome restore(std::vector<float> &render, const std::vector<float> &recording,
                       const std::vector<std::uint8_t> &edited, const std::vector<std::uint8_t> &voiced,
                       const std::vector<float> &f0, int hop, int sampleRate) {
  Outcome outcome;
  if (hop <= 0 || render.size() != recording.size())
    return outcome;
  const int frames = static_cast<int>(std::min({edited.size(), voiced.size(), f0.size(), render.size() / static_cast<size_t>(hop)}));
  if (frames <= 0)
    return outcome;
  const int samples = static_cast<int>(render.size());
  std::vector<float> out = render;
  auto isVoiced = [&](int f) { return f >= 0 && f < frames && voiced[static_cast<size_t>(f)] != 0; };
  auto periodAt = [&](int f) {
    for (int d = 0; d < 6; ++d)
      for (int g : {f + d, f - d})
        if (g >= 0 && g < frames && f0[static_cast<size_t>(g)] > 40.0f)
          return static_cast<double>(sampleRate) / f0[static_cast<size_t>(g)];
    return 0.0;
  };
  std::vector<float> recordingBack(recording.rbegin(), recording.rend()), renderBack(render.rbegin(), render.rend());

  for (int a = 0; a < frames;) {
    if (edited[static_cast<size_t>(a)]) {
      ++a;
      continue;
    }
    int b = a;
    while (b < frames && !edited[static_cast<size_t>(b)])
      ++b;
    const bool editBefore = a > 0, editAfter = b < frames;
    // where the voice that touches each edit stops
    int stopA = a, stopB = b;
    if (editBefore)
      while (stopA < b && (isVoiced(stopA) || isVoiced(stopA - 1)))
        ++stopA;
    if (editAfter)
      while (stopB > a && (isVoiced(stopB) || isVoiced(stopB - 1)))
        --stopB;
    const bool through = editBefore && editAfter && stopA >= b; // one voice from edit to edit
    int delayA = 0, delayB = 0;
    bool okA = true, okB = true;

    if (through) {
      // joined at both ends or not at all; the recording's delay may drift a little between them
      const int length = (b - a) * hop;
      okA = okB = false;
      if (length > static_cast<int>(0.2 * sampleRate)) {
        const int middle = (a + b) / 2 * hop;
        std::vector<float> front = out, backOut(renderBack);
        const double drift = length * (std::pow(2.0, kMaxStretchCents / 1200.0) - 1.0);
        int back = 0, startA = 0, startB = 0;
        const int shortest = 4 * kFadeHalf + static_cast<int>(0.04 * sampleRate);
        for (const int k : kJoinTries) {
          startA = (a + k) * hop;
          if (okA || middle - startA < shortest)
            break;
          okA = detail::joinForward(recording, render, startA, middle, periodAt(a + k + 1), sampleRate, 0.0, front, delayA);
          if (okA)
            break;
        }
        for (const int k : kJoinTries) {
          startB = samples - (b - k) * hop;
          if (!okA || samples - middle - startB < shortest)
            break;
          okB = detail::joinForward(recordingBack, renderBack, startB, samples - middle, periodAt(b - k - 2), sampleRate, -delayA, backOut, back);
          if (okB)
            break;
        }
        delayB = -back;
        if (okB && std::abs(delayA - delayB) > drift) {
          // half a period apart: the recording keeps the first delay and the morph does the rest
          delayB = delayA + static_cast<int>(std::clamp<double>(delayB - delayA, -drift, drift));
          backOut = renderBack;
          okB = detail::joinForward(recordingBack, renderBack, startB, samples - middle, periodAt(b - 2),
                                    sampleRate, -delayB, backOut, back, true);
        }
        if (okB && std::abs(delayA - delayB) <= drift) {
          for (int n = std::max(0, a * hop - kFadeHalf); n < middle; ++n)
            out[static_cast<size_t>(n)] = front[static_cast<size_t>(n)];
          for (int n = middle; n < std::min(samples, b * hop + kFadeHalf); ++n)
            out[static_cast<size_t>(n)] = backOut[static_cast<size_t>(samples - 1 - n)];
          // between the two morphs the delay glides from one to the other
          const int earliest = startA + 3 * kFadeHalf + static_cast<int>(kMorphSeconds * sampleRate);
          const int to = samples - startB - 3 * kFadeHalf - static_cast<int>(kMorphSeconds * sampleRate);
          const int from = std::max(earliest, to - 1 - static_cast<int>(std::abs(delayA - delayB) / (std::pow(2.0, kMaxStretchCents / 1200.0) - 1.0)));
          if (delayA != delayB && to > from)
            for (int n = middle; n < std::min(from, samples); ++n) // still the first delay
              out[static_cast<size_t>(n)] = recording[static_cast<size_t>(std::clamp(n - delayA, 0, samples - 1))];
          if (delayA != delayB && to > from)
            for (int n = to; n < middle; ++n) // already the second
              out[static_cast<size_t>(n)] = recording[static_cast<size_t>(std::clamp(n - delayB, 0, samples - 1))];
          if (delayA != delayB && to > from)
            for (int n = from; n < to; ++n) {
              const double pos = n - (delayA + (delayB - delayA) * static_cast<double>(n - from) / (to - from));
              const int i = static_cast<int>(std::floor(pos));
              const double t = pos - i;
              auto at = [&](int k) { return static_cast<double>(recording[static_cast<size_t>(std::clamp(k, 0, samples - 1))]); };
              const double y0 = at(i - 1), y1 = at(i), y2 = at(i + 1), y3 = at(i + 2);
              out[static_cast<size_t>(n)] = static_cast<float>(
                  y1 + 0.5 * t * (y2 - y0 + t * (2.0 * y0 - 5.0 * y1 + 4.0 * y2 - y3 + t * (3.0 * (y1 - y2) + y3 - y0))));
            }
          else if (delayA != delayB)
            okA = false;
        } else {
          okA = false;
        }
      }
      ++(okA ? outcome.restored : outcome.rendered);
          a = b;
      continue;
    }

    if (editBefore && stopA > a) {
      okA = false;
      for (const int k : kJoinTries)
        if (!okA && a + k < stopA)
          okA = detail::joinForward(recording, render, (a + k) * hop, stopA * hop, periodAt(a + k + 1), sampleRate, 0.0, out, delayA);
      if (!okA)
        delayA = 0;
      ++(okA ? outcome.restored : outcome.rendered);
    }
    if (editAfter && stopB < b) {
      okB = false;
      std::vector<float> backOut(out.rbegin(), out.rend());
      int back = 0;
      for (const int k : kJoinTries)
        if (!okB && b - k > stopB)
          okB = detail::joinForward(recordingBack, renderBack, samples - (b - k) * hop, samples - stopB * hop, periodAt(b - k - 2), sampleRate, 0.0, backOut, back);
      if (okB) {
        delayB = -back;
        for (int n = stopB * hop; n < std::min(samples, b * hop + kFadeHalf); ++n)
          out[static_cast<size_t>(n)] = backOut[static_cast<size_t>(samples - 1 - n)];
      }
      ++(okB ? outcome.restored : outcome.rendered);
    }

    // between the voices: the recording, letting go of the delays
    const int from = stopA * hop, to = stopB * hop;
    const int ease = std::max(1, std::min((to - from) / 2, static_cast<int>(0.04 * sampleRate)));
    for (int n = from; n < to; ++n) {
      double delay = 0.0;
      if (n < from + ease)
        delay = delayA * (1.0 - detail::smooth(static_cast<double>(n - from) / ease));
      else if (n >= to - ease)
        delay = delayB * detail::smooth(static_cast<double>(n - (to - ease)) / ease);
      if (delay == 0.0) {
        out[static_cast<size_t>(n)] = recording[static_cast<size_t>(n)];
        continue;
      }
      const double pos = n - delay;
      const int i = static_cast<int>(std::floor(pos));
      const double t = pos - i;
      auto at = [&](int k) { return static_cast<double>(recording[static_cast<size_t>(std::clamp(k, 0, samples - 1))]); };
      out[static_cast<size_t>(n)] = static_cast<float>(at(i) + t * (at(i + 1) - at(i)));
    }
    // where the render met a stop without a join, a short fade
    auto fadeAt = [&](int centre, bool renderBefore) {
      const int half = std::min(kFadeHalf, ease / 2);
      for (int n = std::max(from, centre - half); n < std::min(to, centre + half); ++n) {
        const double w = detail::smooth((n - centre + half) / (2.0 * half));
        const auto i = static_cast<size_t>(n);
        const double r = renderBefore ? 1.0 - w : w;
        out[i] += static_cast<float>(r) * (render[i] - out[i]);
      }
    };
    if (editBefore && (!okA || stopA == a) && to > from)
      fadeAt(from + std::min(kFadeHalf, ease / 2), true);
    if (editAfter && (!okB || stopB == b) && to > from)
      fadeAt(to - std::min(kFadeHalf, ease / 2), false);
    a = b;
  }
  if (!edited[static_cast<size_t>(frames - 1)])
    std::copy(recording.begin() + frames * hop, recording.end(), out.begin() + frames * hop);
  render = std::move(out);
  return outcome;
}

} // namespace untouched
