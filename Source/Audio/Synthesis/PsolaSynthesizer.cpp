// Must precede every include: JuceHeader.h pulls in <cmath> transitively,
// and MSVC only declares M_PI when this is defined beforehand.
#define _USE_MATH_DEFINES

#include "PsolaSynthesizer.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace {

// Period bounds in samples, derived from the app's MIDI range (C1..C7) with
// margin. They only guard against a wild F0 frame producing an absurd grain.
constexpr double kMinPeriodHz = 25.0;
constexpr double kMaxPeriodHz = 2200.0;

// Grain length for unvoiced runs, where there is no period to be synchronous
// with. Short enough not to smear consonants, long enough to overlap smoothly.
constexpr double kUnvoicedGrainSeconds = 0.006;

constexpr float kMinPitchRatio = 0.25f;
constexpr float kMaxPitchRatio = 4.0f;

bool isCancelled(const std::shared_ptr<std::atomic<bool>> &flag) {
  return flag != nullptr && flag->load();
}

/// Frame index in the ORIGINAL audio for a slice-relative sample.
inline double frameForSliceSample(double sliceSample, int sourceStartSample,
                                  int hopSize) {
  return (sliceSample + static_cast<double>(sourceStartSample)) /
         static_cast<double>(hopSize);
}

float f0AtFrame(const std::vector<float> &f0, double frame) {
  if (f0.empty())
    return 0.0f;
  const int index = std::clamp(static_cast<int>(std::lround(frame)), 0,
                               static_cast<int>(f0.size()) - 1);
  return f0[static_cast<size_t>(index)];
}

bool voicedAtFrame(const std::vector<std::uint8_t> &voiced, double frame) {
  if (voiced.empty())
    return true; // no mask supplied: treat everything as pitched
  const int index = std::clamp(static_cast<int>(std::lround(frame)), 0,
                               static_cast<int>(voiced.size()) - 1);
  return voiced[static_cast<size_t>(index)] != 0;
}

/// Period in samples at a slice-relative position, clamped to sane bounds.
double periodAt(const PsolaSynthesizer::Request &request, double sliceSample) {
  const double frame = frameForSliceSample(sliceSample, request.sourceStartSample,
                                           request.hopSize);
  const double hz = std::clamp(static_cast<double>(f0AtFrame(request.sourceF0, frame)),
                               kMinPeriodHz, kMaxPeriodHz);
  return static_cast<double>(request.sampleRate) / hz;
}

/// Normalised cross-correlation of two equal-length windows of @p x centred on
/// @p centreA and @p centreB. Used to place each pitch mark at the same phase
/// of the period as the one before it, which is what keeps consecutive grains
/// from cancelling when they overlap.
double normalisedCorrelation(const std::vector<float> &x, int centreA,
                             int centreB, int half) {
  const int size = static_cast<int>(x.size());
  double dot = 0.0, energyA = 0.0, energyB = 0.0;

  for (int offset = -half; offset < half; ++offset) {
    const int a = centreA + offset;
    const int b = centreB + offset;
    const double va = (a >= 0 && a < size) ? x[static_cast<size_t>(a)] : 0.0;
    const double vb = (b >= 0 && b < size) ? x[static_cast<size_t>(b)] : 0.0;
    dot += va * vb;
    energyA += va * va;
    energyB += vb * vb;
  }

  const double denominator = std::sqrt(energyA * energyB);
  return denominator > 1.0e-12 ? dot / denominator : 0.0;
}


/**
 * A 16-point windowed-sinc kernel for one sub-sample shift. A grain's shift is
 * the same for all its samples, so it is worked out once per grain. A whole
 * number of samples reads the source exactly.
 */
struct FractionalShift
{
  int whole = 0;
  bool exact = true;
  float tap[16] = {};

  explicit FractionalShift(double shift) {
    whole = static_cast<int>(std::floor(shift));
    double frac = shift - whole;
    if (frac > 1.0 - 1.0e-6) {
      ++whole;
      frac = 0.0;
    }
    exact = frac < 1.0e-6;
    if (exact)
      return;
    const double s = std::sin(M_PI * frac);
    double sum = 0.0;
    for (int k = -7; k <= 8; ++k) {
      const double t = frac - k;
      const double value = ((k & 1) ? -s : s) / (M_PI * t) *
                           (0.5 + 0.5 * std::cos(M_PI * t / 8.0));
      tap[k + 7] = static_cast<float>(value);
      sum += value;
    }
    for (float &value : tap)
      value = static_cast<float>(value / sum);
  }

  float read(const std::vector<float> &x, int index) const {
    const int base = index + whole;
    const int size = static_cast<int>(x.size());
    if (exact)
      return base >= 0 && base < size ? x[static_cast<size_t>(base)] : 0.0f;
    float out = 0.0f;
    for (int k = -7; k <= 8; ++k) {
      const int i = base + k;
      if (i >= 0 && i < size)
        out += x[static_cast<size_t>(i)] * tap[k + 7];
    }
    return out;
  }
};

/// RMS over a window centred on @p centre, clipped to the buffer.
double windowRms(const std::vector<float> &buffer, int centre, int halfWidth) {
  const int size = static_cast<int>(buffer.size());
  const int first = std::max(0, centre - halfWidth);
  const int last = std::min(size, centre + halfWidth);
  if (last <= first)
    return 0.0;

  double sum = 0.0;
  for (int index = first; index < last; ++index) {
    const double value = buffer[static_cast<size_t>(index)];
    sum += value * value;
  }
  return std::sqrt(sum / static_cast<double>(last - first));
}

void applyLocalGainMatch(std::vector<float> &output,
                         const PsolaSynthesizer::Request &request,
                         int numOutSamples) {
  const int numOutputFrames = request.numOutputFrames;
  const int hopSize = request.hopSize;
  if (numOutputFrames <= 0 || hopSize <= 0)
    return;

  const int halfWidth = 2 * hopSize;
  constexpr double kMinRms = 1.0e-6;
  constexpr double kMinGain = 0.25;
  // +12 dB covers every shift except large upward ones: an octave up can leave
  // a high voice about 20 dB down (its harmonics move off the first formant),
  // so the cap opens to +21.6 dB between ratios 1.5 and 2.
  constexpr double kMaxGain = 4.0;
  constexpr double kMaxGainOctaveUp = 12.0;
  constexpr int kSmoothingRadius = 2;

  std::vector<double> gain(static_cast<size_t>(numOutputFrames), 1.0);
  for (int frame = 0; frame < numOutputFrames; ++frame) {
    const int outputCentre = frame * hopSize + hopSize / 2;
    const int sourceCentre =
        static_cast<int>(std::lround(request.sourceFrame[static_cast<size_t>(frame)] *
                                     static_cast<double>(hopSize))) -
        request.sourceStartSample + hopSize / 2;

    const double outputRms = windowRms(output, outputCentre, halfWidth);
    const double sourceRms = windowRms(request.source, sourceCentre, halfWidth);

    const double up = std::clamp(
        (static_cast<double>(request.pitchRatio[static_cast<size_t>(frame)]) - 1.5) / 0.5,
        0.0, 1.0);
    const double maxGain = kMaxGain + (kMaxGainOctaveUp - kMaxGain) * up;

    if (outputRms > kMinRms && sourceRms > kMinRms)
      gain[static_cast<size_t>(frame)] =
          std::clamp(sourceRms / outputRms, kMinGain, maxGain);
    else if (sourceRms <= kMinRms)
      gain[static_cast<size_t>(frame)] = 0.0;
  }

  std::vector<double> smoothed(static_cast<size_t>(numOutputFrames), 1.0);
  for (int frame = 0; frame < numOutputFrames; ++frame) {
    const int first = std::max(0, frame - kSmoothingRadius);
    const int last = std::min(numOutputFrames - 1, frame + kSmoothingRadius);
    double sum = 0.0;
    for (int index = first; index <= last; ++index)
      sum += gain[static_cast<size_t>(index)];
    smoothed[static_cast<size_t>(frame)] = sum / static_cast<double>(last - first + 1);
  }

  for (int sample = 0; sample < numOutSamples; ++sample) {
    const double position =
        (static_cast<double>(sample) - 0.5 * hopSize) / static_cast<double>(hopSize);
    const int left = std::clamp(static_cast<int>(std::floor(position)), 0,
                                numOutputFrames - 1);
    const int right = std::min(left + 1, numOutputFrames - 1);
    const double amount = std::clamp(position - static_cast<double>(left), 0.0, 1.0);
    const double frameGain = smoothed[static_cast<size_t>(left)] * (1.0 - amount) +
                             smoothed[static_cast<size_t>(right)] * amount;
    output[static_cast<size_t>(sample)] *= static_cast<float>(frameGain);
  }
}

/// How strongly matchHarmonics acts at a shift. Chosen on ten recorded vocals
/// and three synthetic voices: more than this copies the original's fine
/// detail as well as its vowel, and it is off where it brought nothing (the
/// grains of a moderate downward shift already carry the original's spectrum).
double harmonicStrength(float ratio, bool neural) {
  const double st = 12.0 * std::log2(std::max(1.0e-3, static_cast<double>(ratio)));
  const double most = 0.6;
  if (neural)
    return most * std::min(std::abs(st), 1.0);
  return most * std::clamp(st > 0.0 ? st / 4.0 : (-st - 7.0) / 4.0, 0.0, 1.0);
}

/// Gives each harmonic of the shifted voice the level the original's spectrum
/// has at its new frequency, which is where the vocal tract puts it. Without
/// this the neural vocoder, asked for a pitch it knows badly, leaves the
/// fundamental or every second harmonic weak, and the note is heard an octave
/// high. The loudness is not changed; it is matched elsewhere.
bool matchHarmonicsPass(std::vector<float> &output,
                        const PsolaSynthesizer::Request &request,
                        int numOutSamples, bool neural, int order, bool lowVoices) {
  constexpr double kTopHz = 5000.0, kLimitDb = 12.0;
  constexpr double kLongWindowBelowHz = 110.0; // lower pitches need the longer window to resolve
  const int size = 1 << order, step = size / 8, half = size / 2;
  juce::dsp::FFT fft(order);
  std::vector<float> window(static_cast<size_t>(size));
  for (int i = 0; i < size; ++i)
    window[static_cast<size_t>(i)] =
        static_cast<float>(0.5 - 0.5 * std::cos(2.0 * M_PI * i / size));
  const double binHz = static_cast<double>(request.sampleRate) / size;
  const int total = numOutSamples;
  const int sourceSize = static_cast<int>(request.source.size());
  std::vector<float> shifted(2 * static_cast<size_t>(size)), original(shifted.size());
  std::vector<float> result, weight;
  std::vector<std::uint8_t> touched;

  // The harmonic at hz, in dB: the power of its main lobe.
  auto levelDb = [&](const std::vector<float> &x, double hz, double spacing) {
    const double reach = std::min(2.0, 0.45 * spacing / binHz);
    const int first = std::max(1, static_cast<int>(std::ceil(hz / binHz - reach)));
    const int last = std::min(half - 1, static_cast<int>(std::floor(hz / binHz + reach)));
    double sum = 1.0e-12;
    for (int k = first; k <= last; ++k) {
      const double re = x[static_cast<size_t>(2 * k)], im = x[static_cast<size_t>(2 * k + 1)];
      sum += re * re + im * im;
    }
    return 10.0 * std::log10(sum);
  };
  auto load = [&](std::vector<float> &into, const auto &from, int centre, int length) {
    std::fill(into.begin(), into.end(), 0.0f);
    for (int i = 0; i < size; ++i) {
      const int k = centre + i - half;
      if (k >= 0 && k < length)
        into[static_cast<size_t>(i)] = from[static_cast<size_t>(k)] * window[static_cast<size_t>(i)];
    }
  };

  struct Frame {
    int source = 0;
    double f0 = 0.0, f1 = 0.0, strength = 0.0;
  };
  const int frames = total / step + 1;
  std::vector<Frame> plan(static_cast<size_t>(frames));
  bool any = false;
  for (int f = 0; f < frames; ++f) {
    const double frame = static_cast<double>(f * step) / request.hopSize;
    const double at = dspSynthesis::sampleSourceFrame(request.sourceFrame, frame, request.numOutputFrames);
    const float ratio = dspSynthesis::samplePitchRatio(request.pitchRatio, frame, request.numOutputFrames);
    auto &p = plan[static_cast<size_t>(f)];
    p.source = static_cast<int>(std::lround(at * request.hopSize)) - request.sourceStartSample;
    p.f0 = f0AtFrame(request.sourceF0, at);
    p.f1 = p.f0 * ratio;
    if (p.source < 0 || p.source >= sourceSize || !voicedAtFrame(request.sourceVoiced, at) ||
        !(p.f0 > 40.0 && p.f0 < 2000.0 && p.f1 > 30.0) ||
        (std::min(p.f0, p.f1) < kLongWindowBelowHz) != lowVoices)
      continue;
    p.strength = harmonicStrength(ratio, neural);
    any = any || p.strength > 0.0;
  }
  if (!any)
    return false;
  result.assign(static_cast<size_t>(total), 0.0f);
  weight.assign(static_cast<size_t>(total), 0.0f);
  touched.assign(static_cast<size_t>(total), 0);

  std::vector<double> sourceDb, gains;
  for (int f = 0; f < frames; ++f) {
    const auto &p = plan[static_cast<size_t>(f)];
    // frames with nothing to correct only matter where they overlap one that has
    bool near = false;
    for (int d = -8; d <= 8 && !near; ++d)
      near = f + d >= 0 && f + d < frames && plan[static_cast<size_t>(f + d)].strength > 0.0;
    if (!near)
      continue;
    load(shifted, output, f * step, total);
    if (p.strength > 0.0) {
      load(original, request.source, p.source, sourceSize);
      fft.performRealOnlyForwardTransform(original.data(), true);
      fft.performRealOnlyForwardTransform(shifted.data(), true);
      const double nyquist = 0.5 * request.sampleRate;
      sourceDb.assign(1, 0.0);
      for (int k = 1; k * p.f0 < std::min(kTopHz + 2.0 * p.f0, nyquist); ++k)
        sourceDb.push_back(levelDb(original, k * p.f0, p.f0));
      gains.assign(1, 0.0);
      double sum = 0.0, power = 0.0;
      if (sourceDb.size() > 3)
        for (int m = 1; m * p.f1 < kTopHz; ++m) {
          const double x = m * p.f1 / p.f0;
          const int k = std::clamp(static_cast<int>(x), 1, static_cast<int>(sourceDb.size()) - 2);
          const double low = sourceDb[static_cast<size_t>(k)], high = sourceDb[static_cast<size_t>(k + 1)];
          const double have = levelDb(shifted, m * p.f1, p.f1);
          const double gain = low + (high - low) * std::clamp(x - k, 0.0, 1.0) - have;
          const double w = std::pow(10.0, have / 10.0);
          gains.push_back(gain);
          sum += w * gain;
          power += w;
        }
      if (gains.size() > 1) {
        const double mean = power > 0.0 ? sum / power : 0.0;
        for (size_t m = 1; m < gains.size(); ++m)
          gains[m] = std::clamp(p.strength * (gains[m] - mean), -kLimitDb, kLimitDb);
        gains[0] = gains[1];
        gains.push_back(0.0);
        for (int k = 1; k <= half; ++k) {
          const double x = k * binHz / p.f1;
          const size_t m = static_cast<size_t>(x);
          if (m + 1 >= gains.size())
            break;
          const float g = static_cast<float>(
              std::pow(10.0, (gains[m] + (gains[m + 1] - gains[m]) * (x - static_cast<double>(m))) / 20.0));
          shifted[static_cast<size_t>(2 * k)] *= g;
          shifted[static_cast<size_t>(2 * k + 1)] *= g;
        }
      }
      fft.performRealOnlyInverseTransform(shifted.data());
    }
    for (int i = 0; i < size; ++i) {
      const int k = f * step + i - half;
      if (k < 0 || k >= total)
        continue;
      const size_t n = static_cast<size_t>(k), w = static_cast<size_t>(i);
      result[n] += shifted[w] * window[w];
      weight[n] += window[w] * window[w];
      if (p.strength > 0.0)
        touched[n] = 1;
    }
  }
  for (size_t n = 0; n < result.size(); ++n)
    if (touched[n] && weight[n] > 0.1f)
      output[n] = result[n] / weight[n];
  return true;
}

/// True if anything was changed.
bool matchHarmonics(std::vector<float> &output,
                    const PsolaSynthesizer::Request &request, int numOutSamples, bool neural) {
  if (request.sampleRate <= 0 || request.hopSize <= 0 || request.sourceF0.empty() || numOutSamples <= 0)
    return false;
  const int longOrder = request.sampleRate > 64000 ? 13 : 12;
  const bool low = matchHarmonicsPass(output, request, numOutSamples, neural, longOrder, true);
  const bool high = matchHarmonicsPass(output, request, numOutSamples, neural, longOrder - 1, false);
  return low || high;
}

/// Takes out what the neural vocoder adds between and below the harmonics. It
/// was trained up to about 1 kHz; asked for more it fills the space under the
/// fundamental with noise and with the old pitch (14 to 25 dB below the voice,
/// heard as rumble). Each space between two harmonics is held to the level the
/// recording has there, counted from the harmonics beside it, so breath stays.
bool cleanBetweenHarmonicsPass(std::vector<float> &output,
                               const PsolaSynthesizer::Request &request,
                               int numOutSamples, int order, bool lowVoices) {
  constexpr double kTopHz = 5000.0, kLongWindowBelowHz = 150.0;
  constexpr double kMarginDb = 3.0, kMostCutDb = 40.0, kGuardBins = 2.5;
  const int size = 1 << order, step = size / 8, half = size / 2;
  juce::dsp::FFT fft(order);
  std::vector<float> window(static_cast<size_t>(size));
  for (int i = 0; i < size; ++i)
    window[static_cast<size_t>(i)] =
        static_cast<float>(0.5 - 0.5 * std::cos(2.0 * M_PI * i / size));
  const double binHz = static_cast<double>(request.sampleRate) / size;
  const int sourceSize = static_cast<int>(request.source.size());
  std::vector<float> shifted(2 * static_cast<size_t>(size)), original(shifted.size());
  std::vector<float> change(static_cast<size_t>(numOutSamples), 0.0f);
  auto load = [&](std::vector<float> &into, const auto &from, int centre, int length) {
    std::fill(into.begin(), into.end(), 0.0f);
    for (int i = 0; i < size; ++i) {
      const int k = centre + i - half;
      if (k >= 0 && k < length)
        into[static_cast<size_t>(i)] = from[static_cast<size_t>(k)] * window[static_cast<size_t>(i)];
    }
  };
  auto bin = [](const std::vector<float> &x, int k) {
    const double re = x[static_cast<size_t>(2 * k)], im = x[static_cast<size_t>(2 * k + 1)];
    return re * re + im * im;
  };
  // Mean power in the middle half of the space above harmonic m, over the
  // louder of the two harmonics beside it; dB.
  auto space = [&](const std::vector<float> &x, double f, int m) {
    const double from = m == 0 ? 0.25 : m + 0.3, to = m == 0 ? 0.75 : m + 0.7;
    const int a = std::max(1, static_cast<int>(std::ceil(from * f / binHz)));
    const int b = std::min(half - 1, static_cast<int>(std::floor(to * f / binHz)));
    double sum = 1.0e-12, peak = 1.0e-12;
    for (int k = a; k <= b; ++k)
      sum += bin(x, k);
    for (int h = std::max(1, m); h <= m + 1; ++h)
      for (int d = -2; d <= 2; ++d) {
        const int k = static_cast<int>(std::lround(h * f / binHz)) + d;
        if (k > 0 && k < half)
          peak = std::max(peak, bin(x, k));
      }
    const double mean = sum / std::max(1, b - a + 1);
    return 10.0 * std::log10(mean / peak);
  };
  bool any = false;
  std::vector<double> cut;
  const double norm = 1.0 / 3.0; // the sum of the squared windows, 8 per window
  for (int f = 0; f * step < numOutSamples + half; ++f) {
    const double frame = static_cast<double>(f * step) / request.hopSize;
    if (frame >= request.numOutputFrames)
      break;
    const double at = dspSynthesis::sampleSourceFrame(request.sourceFrame, frame, request.numOutputFrames);
    const double ratio = dspSynthesis::samplePitchRatio(request.pitchRatio, frame, request.numOutputFrames);
    const int source = static_cast<int>(std::lround(at * request.hopSize)) - request.sourceStartSample;
    const double f0 = f0AtFrame(request.sourceF0, at), f1 = f0 * ratio;
    if (source < 0 || source >= sourceSize || !voicedAtFrame(request.sourceVoiced, at) ||
        !(f0 > 40.0 && f0 < 2000.0 && f1 > 30.0) || std::abs(12.0 * std::log2(ratio)) < 0.5)
      continue;
    const double lower = std::min(f0, f1);
    if ((lower < kLongWindowBelowHz) != lowVoices || lower / binHz < 4.0 * kGuardBins / 1.5)
      continue;
    load(shifted, output, f * step, numOutSamples);
    load(original, request.source, source, sourceSize);
    fft.performRealOnlyForwardTransform(original.data(), true);
    fft.performRealOnlyForwardTransform(shifted.data(), true);
    cut.clear();
    bool cuts = false;
    for (int m = 0; (m + 1) * f1 < std::min(kTopHz, 0.45 * request.sampleRate); ++m) {
      const double have = space(shifted, f1, m), want = space(original, f0, m);
      cut.push_back(-std::clamp(have - want - kMarginDb, 0.0, kMostCutDb));
      cuts = cuts || cut.back() < -0.5;
    }
    if (!cuts)
      continue;
    any = true;
    for (int k = 0; k <= half; ++k) {
      const double hz = k * binHz, x = hz / f1;
      const size_t m = static_cast<size_t>(x);
      float g = 1.0f;
      if (m < cut.size()) {
        const double below = m == 0 ? 1.0e9 : hz - static_cast<double>(m) * f1;
        const double distance = std::min(below, static_cast<double>(m + 1) * f1 - hz) / binHz;
        const double amount = std::clamp((distance - kGuardBins) / 2.0, 0.0, 1.0);
        g = static_cast<float>(std::pow(10.0, amount * cut[m] / 20.0));
      }
      shifted[static_cast<size_t>(2 * k)] *= g - 1.0f;
      shifted[static_cast<size_t>(2 * k + 1)] *= g - 1.0f;
    }
    fft.performRealOnlyInverseTransform(shifted.data());
    for (int i = 0; i < size; ++i) {
      const int k = f * step + i - half;
      if (k >= 0 && k < numOutSamples)
        change[static_cast<size_t>(k)] += static_cast<float>(norm * shifted[static_cast<size_t>(i)] * window[static_cast<size_t>(i)]);
    }
  }
  if (any)
    for (int n = 0; n < numOutSamples; ++n)
      output[static_cast<size_t>(n)] += change[static_cast<size_t>(n)];
  return any;
}

/// Holds the breath between the harmonics to the recording's level. Moving a
/// voice up loses some: Classic's pulses overlap more, and the vocoder sings a
/// little too clean. Moving it down adds some, mostly below 1 kHz, where what
/// is left of the old pitch falls between the new harmonics. So the spaces are
/// raised on moves up, by up to kMostDb, and lowered on moves down, by up to
/// kMostCutDb. The harmonics, and sound that is not moved, are not touched.
void restoreBreathPass(std::vector<float> &output, const PsolaSynthesizer::Request &request,
                       int numOutSamples, int order, bool lowVoices) {
  constexpr double kFromHz = 300.0, kTopHz = 14000.0, kLongWindowBelowHz = 150.0;
  constexpr double kMostDb = 5.0, kMostCutDb = 7.0, kAimDb = -0.5, kGuardBins = 2.0;
  const int size = 1 << order, step = size / 8, half = size / 2;
  juce::dsp::FFT fft(order);
  std::vector<float> window(static_cast<size_t>(size));
  for (int i = 0; i < size; ++i)
    window[static_cast<size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * M_PI * i / size));
  const double binHz = static_cast<double>(request.sampleRate) / size;
  const double top = std::min(kTopHz, 0.45 * request.sampleRate);
  const int sourceSize = static_cast<int>(request.source.size());
  std::vector<float> shifted(2 * static_cast<size_t>(size)), original(shifted.size());
  std::vector<float> change(static_cast<size_t>(numOutSamples), 0.0f);
  auto load = [&](std::vector<float> &into, const auto &from, int centre, int length) {
    std::fill(into.begin(), into.end(), 0.0f);
    for (int i = 0; i < size; ++i) {
      const int k = centre + i - half;
      if (k >= 0 && k < length)
        into[static_cast<size_t>(i)] = from[static_cast<size_t>(k)] * window[static_cast<size_t>(i)];
    }
  };
  // Mean power in the middle of the spaces, over bands of a third of an octave:
  // a single space is too noisy to go by.
  constexpr int kBands = 18;
  auto edge = [&](int b) { return kFromHz * std::pow(top / kFromHz, static_cast<double>(b) / kBands); };
  auto floorOf = [&](const std::vector<float> &x, double f, double *power) {
    double sum[kBands] = {}; int count[kBands] = {};
    const double perBand = kBands / std::log(top / kFromHz);
    for (int k = static_cast<int>(kFromHz / binHz); k < std::min(half, static_cast<int>(top / binHz)); ++k) {
      const double hz = k * binHz, h = hz / f, away = std::abs(h - std::round(h)) * f / binHz;
      if (away < 0.3 * f / binHz)
        continue;
      const int b = std::clamp(static_cast<int>(std::log(hz / kFromHz) * perBand), 0, kBands - 1);
      const double re = x[static_cast<size_t>(2 * k)], im = x[static_cast<size_t>(2 * k + 1)];
      sum[b] += re * re + im * im;
      ++count[b];
    }
    for (int b = 0; b < kBands; ++b)
      power[b] = count[b] > 0 ? sum[b] / count[b] : 0.0;
  };
  bool any = false;
  double have[kBands], want[kBands], slowHave[kBands] = {}, slowWant[kBands] = {};
  const double norm = 1.0 / 3.0; // the sum of the squared windows, 8 per window
  const double keep = std::exp(-step / (0.06 * request.sampleRate));
  for (int f = 0; f * step < numOutSamples + half; ++f) {
    const double frame = static_cast<double>(f * step) / request.hopSize;
    if (frame >= request.numOutputFrames)
      break;
    const double at = dspSynthesis::sampleSourceFrame(request.sourceFrame, frame, request.numOutputFrames);
    const double ratio = dspSynthesis::samplePitchRatio(request.pitchRatio, frame, request.numOutputFrames);
    const int source = static_cast<int>(std::lround(at * request.hopSize)) - request.sourceStartSample;
    const double f0 = f0AtFrame(request.sourceF0, at), f1 = f0 * ratio, st = 12.0 * std::log2(std::max(1.0e-3, ratio));
    if (source < 0 || source >= sourceSize || !voicedAtFrame(request.sourceVoiced, at) ||
        !(f0 > 40.0 && f0 < 2000.0) || std::abs(st) < 0.25 || f1 < 30.0) {
      std::fill(slowHave, slowHave + kBands, 0.0);
      std::fill(slowWant, slowWant + kBands, 0.0);
      continue;
    }
    if ((std::min(f0, f1) < kLongWindowBelowHz) != lowVoices || 0.2 * std::min(f0, f1) / binHz < 1.0)
      continue;
    load(shifted, output, f * step, numOutSamples);
    load(original, request.source, source, sourceSize);
    fft.performRealOnlyForwardTransform(shifted.data());
    fft.performRealOnlyForwardTransform(original.data());
    floorOf(shifted, f1, have);
    floorOf(original, f0, want);
    double raise[kBands];
    const double amount = std::min(1.0, std::abs(st)); // nothing at no shift
    for (int b = 0; b < kBands; ++b) {
      const bool first = slowWant[b] <= 0.0;
      slowHave[b] = first ? have[b] : keep * slowHave[b] + (1.0 - keep) * have[b];
      slowWant[b] = first ? want[b] : keep * slowWant[b] + (1.0 - keep) * want[b];
      raise[b] = slowHave[b] > 0.0 && slowWant[b] > 0.0
                     ? amount * std::clamp(10.0 * std::log10(slowWant[b] / slowHave[b]) + (st > 0.0 ? kAimDb : -kAimDb), st > 0.0 ? 0.0 : -kMostCutDb, st > 0.0 ? kMostDb : 0.0)
                     : 0.0;
    }
    any = true;
    const double perBand = kBands / std::log(top / kFromHz);
    for (int k = 0; k <= half; ++k) {
      const double hz = k * binHz;
      double g = 1.0;
      if (hz > 0.8 * kFromHz && hz < 1.1 * top) {
        const double b = std::clamp(std::log(hz / kFromHz) * perBand - 0.5, 0.0, kBands - 1.0);
        const int low = std::min(kBands - 2, static_cast<int>(b));
        const double db = raise[low] + (raise[low + 1] - raise[low]) * (b - low);
        const double h = hz / f1, away = std::abs(h - std::round(h)) * f1 / binHz;
        const double ends = std::clamp((hz / kFromHz - 0.8) / 0.2, 0.0, 1.0) * std::clamp((1.1 - hz / top) / 0.1, 0.0, 1.0);
        g = std::pow(10.0, db * ends * std::clamp((away - kGuardBins) / 1.5, 0.0, 1.0) / 20.0);
      }
      shifted[static_cast<size_t>(2 * k)] *= static_cast<float>(g - 1.0);
      shifted[static_cast<size_t>(2 * k + 1)] *= static_cast<float>(g - 1.0);
    }
    fft.performRealOnlyInverseTransform(shifted.data());
    for (int i = 0; i < size; ++i) {
      const int k = f * step + i - half;
      if (k >= 0 && k < numOutSamples)
        change[static_cast<size_t>(k)] += static_cast<float>(norm * shifted[static_cast<size_t>(i)] * window[static_cast<size_t>(i)]);
    }
  }
  if (any)
    for (int n = 0; n < numOutSamples; ++n)
      output[static_cast<size_t>(n)] += change[static_cast<size_t>(n)];
}

void restoreBreath(std::vector<float> &output, const PsolaSynthesizer::Request &request, int numOutSamples) {
  if (request.sampleRate <= 0 || request.hopSize <= 0 || request.sourceF0.empty() || numOutSamples <= 0)
    return;
  const int longOrder = request.sampleRate > 64000 ? 13 : 12;
  restoreBreathPass(output, request, numOutSamples, longOrder, true);
  restoreBreathPass(output, request, numOutSamples, longOrder - 1, false);
}

bool cleanBetweenHarmonics(std::vector<float> &output,
                           const PsolaSynthesizer::Request &request, int numOutSamples) {
  if (request.sampleRate <= 0 || request.hopSize <= 0 || request.sourceF0.empty() || numOutSamples <= 0)
    return false;
  const int longOrder = request.sampleRate > 64000 ? 13 : 12;
  const bool low = cleanBetweenHarmonicsPass(output, request, numOutSamples, longOrder, true);
  const bool high = cleanBetweenHarmonicsPass(output, request, numOutSamples, longOrder - 1, false);
  return low || high;
}

/// Brings the balance above 2 kHz back to the original's, band by band, over
/// about 120 ms of voiced sound. The loudness match alone cannot: when a shift
/// moves the strongest harmonics off a formant it raises everything, breath
/// and the top end included (audible bursts above 6 kHz an octave up).
/// Unshifted sound, consonants and breaths are left exactly as they are.
void matchTreble(std::vector<float> &output,
                 const PsolaSynthesizer::Request &request, int numOutSamples,
                 bool upwardOnly) {
  // Raised a little, lowered as far as it takes: an octave up from a nearly pure
  // tone the loudness match raises everything by 20 dB or more.
  constexpr double kMostBoostDb = 9.0, kMostCutDb = 36.0;
  constexpr int kReach = 10; // analysis frames (5.8 ms each) either side
  if (request.sampleRate <= 0 || numOutSamples <= 0)
    return;
  constexpr int kOrder = 10, kSize = 1 << kOrder, kStep = kSize / 4;
  constexpr int kBands = 6;
  constexpr double kEdges[kBands + 1] = {2000, 3000, 4500, 7000, 10000, 14000, 18000};
  juce::dsp::FFT fft(kOrder);
  std::vector<float> window(kSize);
  for (int i = 0; i < kSize; ++i)
    window[static_cast<size_t>(i)] =
        static_cast<float>(0.5 - 0.5 * std::cos(2.0 * M_PI * i / kSize));
  const double binHz = static_cast<double>(request.sampleRate) / kSize;
  int edgeBin[kBands + 1];
  for (int b = 0; b <= kBands; ++b)
    edgeBin[b] = std::min(kSize / 2, static_cast<int>(std::lround(kEdges[b] / binHz)));

  const int frames = numOutSamples / kStep + 1;
  std::vector<double> before(static_cast<size_t>(frames * kBands), 0.0), after = before;
  std::vector<float> voiced(static_cast<size_t>(frames), 0.0f), work(2 * kSize);
  const int sourceSize = static_cast<int>(request.source.size());
  auto measure = [&](const std::vector<float> &x, int centre, double *power) {
    std::fill(work.begin(), work.end(), 0.0f);
    const int size = static_cast<int>(x.size());
    for (int i = 0; i < kSize; ++i) {
      const int at = centre + i - kSize / 2;
      if (at >= 0 && at < size)
        work[static_cast<size_t>(i)] = x[static_cast<size_t>(at)] * window[static_cast<size_t>(i)];
    }
    fft.performFrequencyOnlyForwardTransform(work.data());
    for (int b = 0; b < kBands; ++b)
      for (int k = edgeBin[b]; k < edgeBin[b + 1]; ++k)
        power[b] += static_cast<double>(work[static_cast<size_t>(k)]) * work[static_cast<size_t>(k)];
  };
  bool anyShifted = false;
  for (int f = 0; f < frames; ++f) {
    const double at = dspSynthesis::sampleSourceFrame(
        request.sourceFrame, static_cast<double>(f * kStep) / request.hopSize,
        request.numOutputFrames);
    const int source = static_cast<int>(std::lround(at * request.hopSize)) -
                       request.sourceStartSample;
    const float ratio = dspSynthesis::samplePitchRatio(
        request.pitchRatio, static_cast<double>(f * kStep) / request.hopSize,
        request.numOutputFrames);
    const bool shifted = upwardOnly ? ratio > 1.0f + 1.0e-4f
                                    : std::abs(ratio - 1.0f) > 1.0e-4f;
    if (source < 0 || source >= sourceSize || !shifted ||
        !voicedAtFrame(request.sourceVoiced, at))
      continue;
    anyShifted = true;
    voiced[static_cast<size_t>(f)] = 1.0f;
    measure(request.source, source, &before[static_cast<size_t>(f * kBands)]);
    measure(output, f * kStep, &after[static_cast<size_t>(f * kBands)]);
  }
  if (!anyShifted)
    return;
  std::vector<double> gainDb(static_cast<size_t>(frames * kBands), 0.0);
  for (int f = 0; f < frames; ++f) {
    if (voiced[static_cast<size_t>(f)] == 0.0f)
      continue;
    for (int b = 0; b < kBands; ++b) {
      double x = 0.0, y = 0.0;
      for (int g = std::max(0, f - kReach); g <= std::min(frames - 1, f + kReach); ++g) {
        x += before[static_cast<size_t>(g * kBands + b)];
        y += after[static_cast<size_t>(g * kBands + b)];
      }
      if (y > 1.0e-7)
        gainDb[static_cast<size_t>(f * kBands + b)] =
            std::clamp(10.0 * std::log10(std::max(x, 1.0e-7) / y), -kMostCutDb, kMostBoostDb);
    }
  }
  std::vector<double> smooth = gainDb;
  for (int f = 0; f < frames; ++f)
    for (int b = 0; b < kBands; ++b) {
      double sum = 0.0;
      for (int g = f - 2; g <= f + 2; ++g)
        sum += gainDb[static_cast<size_t>(std::clamp(g, 0, frames - 1) * kBands + b)];
      smooth[static_cast<size_t>(f * kBands + b)] = sum / 5.0;
    }

  std::vector<float> result(output.size(), 0.0f), weight(output.size(), 0.0f);
  std::vector<std::uint8_t> touched(output.size(), 0); // the rest stays exact
  const int total = static_cast<int>(output.size());
  for (int f = 0; f < frames; ++f) {
    std::fill(work.begin(), work.end(), 0.0f);
    for (int i = 0; i < kSize; ++i) {
      const int at = f * kStep + i - kSize / 2;
      if (at >= 0 && at < total)
        work[static_cast<size_t>(i)] = output[static_cast<size_t>(at)] * window[static_cast<size_t>(i)];
    }
    const double *g = &smooth[static_cast<size_t>(f * kBands)];
    bool active = false;
    for (int b = 0; b < kBands; ++b)
      active |= std::abs(g[b]) > 0.01;
    if (active) {
      fft.performRealOnlyForwardTransform(work.data(), true);
      for (int k = 1; k <= kSize / 2; ++k) {
        const double hz = k * binHz;
        double db = 0.0;
        // band gains sit at the bands' centres (log frequency), 0 dB at 1.6 kHz
        double lastHz = 1600.0, lastDb = 0.0;
        bool found = hz <= lastHz;
        for (int b = 0; b < kBands && !found; ++b) {
          const double centre = std::sqrt(kEdges[b] * kEdges[b + 1]);
          if (hz <= centre) {
            db = lastDb + (g[b] - lastDb) * std::log(hz / lastHz) / std::log(centre / lastHz);
            found = true;
          }
          lastHz = centre;
          lastDb = g[b];
        }
        if (!found)
          db = lastDb;
        const float gain = static_cast<float>(std::pow(10.0, db / 20.0));
        work[static_cast<size_t>(2 * k)] *= gain;
        work[static_cast<size_t>(2 * k + 1)] *= gain;
      }
      fft.performRealOnlyInverseTransform(work.data());
    }
    for (int i = 0; i < kSize; ++i) {
      const int at = f * kStep + i - kSize / 2;
      if (at < 0 || at >= total)
        continue;
      result[static_cast<size_t>(at)] += work[static_cast<size_t>(i)] * window[static_cast<size_t>(i)];
      weight[static_cast<size_t>(at)] += window[static_cast<size_t>(i)] * window[static_cast<size_t>(i)];
      if (active)
        touched[static_cast<size_t>(at)] = 1;
    }
  }
  for (int i = 0; i < total; ++i)
    if (touched[static_cast<size_t>(i)] && weight[static_cast<size_t>(i)] > 0.1f)
      output[static_cast<size_t>(i)] = result[static_cast<size_t>(i)] / weight[static_cast<size_t>(i)];
}

} // namespace

namespace {

/// Gives hard note starts back. The vocoder works from 23 ms spectra: after a
/// stop it starts 10 to 20 ms late and soft, and the burst of the consonant is
/// lost. Where the recording jumps out of a quiet stretch and the render does
/// not follow, Classic's render of the same moment is played until the vocoder
/// has caught up: the recording's own consonant and attack, at the new pitch.
/// (The recording itself was used once; its few periods at the old pitch left
/// the start of the note without a clear one.)
void keepHardStarts(std::vector<float> &output,
                    const PsolaSynthesizer::Request &request, int numOutSamples) {
  constexpr double kJumpDb = 15.0, kMissingDb = 6.0, kCaughtUpDb = 2.0, kFloorDb = -50.0;
  const int step = std::max(1, request.sampleRate / 400);        // 2.5 ms
  const int blocks = numOutSamples / step;
  constexpr int kBefore = 10, kLongest = 12;                     // 25 ms, 30 ms
  if (blocks < kBefore + kLongest)
    return;
  auto sourceAt = [&](int sample) {
    const double at = dspSynthesis::sampleSourceFrame(
        request.sourceFrame, static_cast<double>(sample) / request.hopSize, request.numOutputFrames);
    return static_cast<int>(std::lround(at * request.hopSize)) - request.sourceStartSample;
  };
  auto levelDb = [&](const std::vector<float> &x, int first) {
    double sum = 1.0e-12;
    for (int i = first; i < first + step; ++i)
      if (i >= 0 && i < static_cast<int>(x.size()))
        sum += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
    return 10.0 * std::log10(sum / step);
  };
  std::vector<float> classic; // rendered at the first start that needs it
  std::vector<double> want(static_cast<size_t>(blocks)), have(want.size());
  for (int k = 0; k < blocks; ++k) {
    want[static_cast<size_t>(k)] = levelDb(request.source, sourceAt(k * step));
    have[static_cast<size_t>(k)] = levelDb(output, k * step);
  }
  for (int k = kBefore; k + kLongest < blocks; ++k) {
    const double now = want[static_cast<size_t>(k)];
    if (now < kFloorDb || now - have[static_cast<size_t>(k)] < kMissingDb)
      continue;
    // quiet before it: most of the 25 ms up to 5 ms ago
    int quiet = 0;
    for (int j = k - kBefore; j < k - 2; ++j)
      quiet += want[static_cast<size_t>(j)] < now - kJumpDb;
    if (quiet < 6)
      continue;
    int end = k + 1;
    while (end < k + kLongest && want[static_cast<size_t>(end)] - have[static_cast<size_t>(end)] > kCaughtUpDb)
      ++end;
    // start where the recording is still quiet
    int start = k;
    while (start > k - 3 && want[static_cast<size_t>(start)] > now - kJumpDb)
      --start;
    const int first = start * step;
    if (classic.empty())
      classic = PsolaSynthesizer::render(request);
    if (static_cast<int>(classic.size()) < numOutSamples)
      return;
    // hand over where the two agree best, within 3 ms, over 5 ms
    const int fade = 2 * step;
    int last = end * step;
    double best = -2.0;
    for (int at = end * step; at < (end + 1) * step + step / 2 && at + fade < numOutSamples; at += 2) {
      double dot = 0.0, aa = 1.0e-12, bb = 1.0e-12;
      for (int i = at; i < at + fade; ++i) {
        const double a = classic[static_cast<size_t>(i)];
        const double b = output[static_cast<size_t>(i)];
        dot += a * b;
        aa += a * a;
        bb += b * b;
      }
      const double agree = dot / std::sqrt(aa * bb);
      if (agree > best) {
        best = agree;
        last = at;
      }
    }
    const double angle = std::clamp(best, 0.0, 1.0); // alike: linear fade; unrelated: equal power
    for (int i = first; i < last + fade; ++i) {
      const double a = classic[static_cast<size_t>(i)];
      const double b = output[static_cast<size_t>(i)];
      double in = 0.0; // the render's share
      if (i < first + step)
        in = 1.0 - static_cast<double>(i - first) / step;
      else if (i >= last)
        in = static_cast<double>(i - last) / fade;
      const double norm = std::sqrt(in * in + (1.0 - in) * (1.0 - in) + 2.0 * angle * in * (1.0 - in));
      output[static_cast<size_t>(i)] = static_cast<float>((in * b + (1.0 - in) * a) / std::max(0.5, norm));
    }
    k = last / step + 1;
  }
}

/// The vocoder can hit a consonant next to a moved note up to 9 dB harder than
/// it was sung. Where the recording has no pitch, a render is held to 3 dB over
/// the loudest the recording gets within 10 ms.
void holdConsonants(std::vector<float> &output, const PsolaSynthesizer::Request &request,
                    int numOutSamples) {
  const int step = std::max(1, request.sampleRate / 400), blocks = numOutSamples / step;
  constexpr int kReach = 4;
  constexpr double kMostOver = 2.0; // power
  const int sourceSize = static_cast<int>(request.source.size());
  std::vector<float> gain(static_cast<size_t>(std::max(0, blocks)), 1.0f);
  bool any = false;
  for (int k = 0; k < blocks; ++k) {
    const double at = dspSynthesis::sampleSourceFrame(
        request.sourceFrame, (k + 0.5) * step / request.hopSize, request.numOutputFrames);
    if (voicedAtFrame(request.sourceVoiced, at))
      continue;
    const int centre = static_cast<int>(std::lround(at * request.hopSize)) - request.sourceStartSample;
    double most = 1.0e-9, have = 0.0;
    for (int j = -kReach; j <= kReach; ++j) {
      double sum = 0.0;
      for (int i = centre + j * step - step / 2; i < centre + j * step + step - step / 2; ++i)
        if (i >= 0 && i < sourceSize)
          sum += static_cast<double>(request.source[static_cast<size_t>(i)]) * request.source[static_cast<size_t>(i)];
      most = std::max(most, sum);
    }
    for (int i = k * step; i < (k + 1) * step; ++i)
      have += static_cast<double>(output[static_cast<size_t>(i)]) * output[static_cast<size_t>(i)];
    if (have > kMostOver * most) {
      gain[static_cast<size_t>(k)] = static_cast<float>(std::sqrt(kMostOver * most / have));
      any = true;
    }
  }
  if (!any)
    return;
  // Straight lines between the blocks' middles.
  auto at = [&](int k) { return gain[static_cast<size_t>(std::clamp(k, 0, blocks - 1))]; };
  for (int n = 0; n < blocks * step; ++n) {
    const double x = (n + 0.5) / step - 0.5;
    const int k = static_cast<int>(std::floor(x));
    output[static_cast<size_t>(n)] *= static_cast<float>(at(k) + (at(k + 1) - at(k)) * (x - k));
  }
}

} // namespace

void PsolaSynthesizer::matchLevel(std::vector<float> &output,
                                  const Request &request) {
  const int frames = request.numOutputFrames;
  if (frames <= 0 || request.hopSize <= 0 || request.source.empty() ||
      static_cast<int>(request.sourceFrame.size()) < frames ||
      static_cast<int>(request.pitchRatio.size()) < frames)
    return;
  const int samples = std::min(static_cast<int>(output.size()), frames * request.hopSize);
  applyLocalGainMatch(output, request, samples);
  const bool cleaned = cleanBetweenHarmonics(output, request, samples);
  if (matchHarmonics(output, request, samples, true) || cleaned)
    applyLocalGainMatch(output, request, samples);
  // The neural vocoder keeps the balance on downward shifts by itself.
  matchTreble(output, request, samples, true);
  restoreBreath(output, request, samples);
  holdConsonants(output, request, samples);
  keepHardStarts(output, request, samples);
}

namespace {

/// Moves the marks of one voiced run, all by the same part of a period, to
/// where the pulses carry their energy. A grain keeps what is under the middle
/// of its window; seeded on a single loud sample the marks can sit beside the
/// pulse, and its ring-down is then faded out and doubled with the next one.
void centreMarksOnEnergy(const std::vector<float> &x, std::vector<int> &marks,
                         size_t firstMark, int runStart, int runEnd) {
  if (marks.size() < firstMark + 4)
    return;

  // Where in the period the energy lies, each period counting the same.
  constexpr int kPhases = 48;
  double profile[kPhases] = {};
  for (size_t mark = firstMark; mark + 1 < marks.size(); ++mark) {
    const int period = marks[mark + 1] - marks[mark];
    double here[kPhases] = {}, total = 1.0e-12;
    for (int i = 0; i < period; ++i) {
      const double value = x[static_cast<size_t>(marks[mark] + i)];
      here[i * kPhases / period] += value * value;
      total += value * value;
    }
    for (int phase = 0; phase < kPhases; ++phase)
      profile[phase] += here[phase] / total;
  }

  int best = 0;
  double bestEnergy = -1.0;
  for (int centre = 0; centre < kPhases; ++centre) {
    double energy = 0.0;
    for (int phase = 0; phase < kPhases; ++phase) {
      const int apart = std::abs(phase - centre);
      const double distance =
          static_cast<double>(std::min(apart, kPhases - apart)) / kPhases;
      energy += profile[phase] * std::pow(0.5 + 0.5 * std::cos(M_PI * distance), 8.0);
    }
    if (energy > bestEnergy) {
      bestEnergy = energy;
      best = centre;
    }
  }
  if (best > kPhases / 2)
    best -= kPhases;
  if (best == 0)
    return;

  std::vector<int> moved;
  moved.reserve(marks.size() - firstMark);
  for (size_t mark = firstMark; mark < marks.size(); ++mark) {
    const int period = mark + 1 < marks.size() ? marks[mark + 1] - marks[mark]
                                               : marks[mark] - marks[mark - 1];
    const int at = marks[mark] + static_cast<int>(std::lround(
                                     static_cast<double>(best) * period / kPhases));
    if (at >= runStart && at < runEnd)
      moved.push_back(at);
  }
  if (moved.size() < 2)
    return;
  marks.resize(firstMark);
  marks.insert(marks.end(), moved.begin(), moved.end());
}

} // namespace

std::vector<int>
PsolaSynthesizer::detectPitchMarks(const Request &request) {
  std::vector<int> marks;
  const int numSamples = static_cast<int>(request.source.size());
  if (numSamples <= 0 || request.hopSize <= 0)
    return marks;

  const auto &x = request.source;

  auto isVoicedSample = [&](int sample) {
    return voicedAtFrame(request.sourceVoiced,
                         frameForSliceSample(sample, request.sourceStartSample,
                                             request.hopSize));
  };

  int sample = 0;
  while (sample < numSamples) {
    // Find the next voiced run.
    while (sample < numSamples && !isVoicedSample(sample))
      ++sample;
    if (sample >= numSamples)
      break;

    const int runStart = sample;
    while (sample < numSamples && isVoicedSample(sample))
      ++sample;
    const int runEnd = sample;

    const double seedPeriod = periodAt(request, runStart);
    if (runEnd - runStart < static_cast<int>(seedPeriod) * 2)
      continue; // too short to be worth marking; the OLA path covers it

    // Seed on the strongest sample in the first period, so the run starts on a
    // glottal pulse rather than wherever the voiced flag happened to turn on.
    int seed = runStart;
    float best = -1.0f;
    const int seedEnd = std::min(runEnd, runStart + static_cast<int>(seedPeriod));
    for (int index = runStart; index < seedEnd; ++index) {
      const float magnitude = std::abs(x[static_cast<size_t>(index)]);
      if (magnitude > best) {
        best = magnitude;
        seed = index;
      }
    }
    marks.push_back(seed);

    const size_t firstMarkOfRun = marks.size() - 1;
    // Walk forward one period at a time, letting correlation correct the
    // prediction. This self-corrects a slightly wrong F0 and, unlike raw peak
    // picking, does not jump an octave when a harmonic is louder than the
    // fundamental.
    int current = seed;
    while (true) {
      const double period = periodAt(request, current);
      const int predicted = current + static_cast<int>(std::lround(period));
      if (predicted >= runEnd)
        break;

      const int searchRadius = std::max(2, static_cast<int>(period * 0.25));
      const int half = std::max(4, static_cast<int>(period * 0.5));

      int bestCandidate = predicted;
      double bestScore = -2.0;
      const int first = std::max(current + 2, predicted - searchRadius);
      const int last = std::min(runEnd - 1, predicted + searchRadius);
      for (int candidate = first; candidate <= last; ++candidate) {
        const double score = normalisedCorrelation(x, current, candidate, half);
        if (score > bestScore) {
          bestScore = score;
          bestCandidate = candidate;
        }
      }

      marks.push_back(bestCandidate);
      current = bestCandidate;
    }
    centreMarksOnEnergy(x, marks, firstMarkOfRun, runStart, runEnd);
  }

  std::sort(marks.begin(), marks.end());
  marks.erase(std::unique(marks.begin(), marks.end()), marks.end());
  return marks;
}

std::vector<float>
PsolaSynthesizer::render(const Request &request,
                         const std::shared_ptr<std::atomic<bool>> &cancelFlag) {
  const int numOutputFrames = request.numOutputFrames;
  const int hopSize = request.hopSize;

  if (numOutputFrames <= 0 || hopSize <= 0 || request.source.empty())
    return {};
  if (static_cast<int>(request.sourceFrame.size()) < numOutputFrames ||
      static_cast<int>(request.pitchRatio.size()) < numOutputFrames)
    return {};

  const int numOutSamples = numOutputFrames * hopSize;
  const int numSourceSamples = static_cast<int>(request.source.size());
  const auto &x = request.source;

  const auto marks = detectPitchMarks(request);
  if (isCancelled(cancelFlag))
    return {};

  // Where each mark sits between samples. A period is rarely a whole number of
  // samples; placing grains on whole samples jitters every pulse by up to half a
  // sample, heard as roughness.
  std::vector<double> fraction(marks.size(), 0.0);
  for (size_t i = 1; i < marks.size(); ++i) {
    const double period = periodAt(request, marks[i]);
    if (marks[i] - marks[i - 1] > 1.5 * period)
      continue; // a new voiced run
    const int half = std::max(4, static_cast<int>(period * 0.5));
    const double before = normalisedCorrelation(x, marks[i - 1], marks[i] - 1, half);
    const double here = normalisedCorrelation(x, marks[i - 1], marks[i], half);
    const double after = normalisedCorrelation(x, marks[i - 1], marks[i] + 1, half);
    const double curve = before - 2.0 * here + after;
    const double step =
        curve < -1.0e-12 ? std::clamp(0.5 * (before - after) / curve, -0.5, 0.5) : 0.0;
    fraction[i] = std::clamp(fraction[i - 1] + step, -1.0, 1.0);
  }

  // Grains straddle their placement point, so both ends need room for one.
  const int pad = static_cast<int>(std::lround(
      2.0 * static_cast<double>(request.sampleRate) / kMinPeriodHz));
  const int paddedLength = numOutSamples + 2 * pad;

  std::vector<float> padded(static_cast<size_t>(paddedLength), 0.0f);
  std::vector<float> envelope(static_cast<size_t>(paddedLength), 0.0f);

  const int unvoicedGrainHalf = std::max(
      8, static_cast<int>(kUnvoicedGrainSeconds * request.sampleRate));

  auto sourcePositionAt = [&](double outputSample) {
    const double outputFrame = outputSample / static_cast<double>(hopSize);
    const double sourceFrame = dspSynthesis::sampleSourceFrame(
        request.sourceFrame, outputFrame, numOutputFrames);
    return sourceFrame * static_cast<double>(hopSize) -
           static_cast<double>(request.sourceStartSample);
  };

  // Nearest pitch mark to a slice position, or -1 when the nearest one is not
  // actually near - the pre-roll before the first, the tail past the last, or
  // a voiced stretch too short to have been marked. Callers fall back to the
  // copy path there rather than stamping one distant pulse repeatedly.
  auto nearestMark = [&](double sourceSample) -> int {
    if (marks.empty())
      return -1;
    const auto upper = std::lower_bound(
        marks.begin(), marks.end(), static_cast<int>(std::lround(sourceSample)));
    int index = static_cast<int>(upper - marks.begin());
    if (index >= static_cast<int>(marks.size()))
      index = static_cast<int>(marks.size()) - 1;
    if (index > 0) {
      const double here =
          std::abs(marks[static_cast<size_t>(index)] - sourceSample);
      const double before =
          std::abs(marks[static_cast<size_t>(index - 1)] - sourceSample);
      if (before < here)
        --index;
    }
    if (std::abs(marks[static_cast<size_t>(index)] - sourceSample) >
        periodAt(request, sourceSample))
      return -1;
    return index;
  };

  auto ratioAt = [&](double outputSample) {
    const double outputFrame = outputSample / static_cast<double>(hopSize);
    return std::clamp(dspSynthesis::samplePitchRatio(request.pitchRatio,
                                                     outputFrame, numOutputFrames),
                      kMinPitchRatio, kMaxPitchRatio);
  };

  // How far the first grain of a voiced run starting at this output position
  // would have to move to land on its pitch mark, in output samples. Zero when
  // there is no such run or no mark near it.
  auto anchorCorrectionAt = [&](double outputSample) -> double {
    const double source = sourcePositionAt(outputSample);
    const double sourceFrameHere =
        frameForSliceSample(source, request.sourceStartSample, hopSize);
    if (!voicedAtFrame(request.sourceVoiced, sourceFrameHere))
      return 0.0;
    const int index = nearestMark(source);
    if (index < 0)
      return 0.0;

    const double delta = 0.5 * static_cast<double>(hopSize);
    const double slope = (sourcePositionAt(outputSample + delta) -
                          sourcePositionAt(outputSample - delta)) /
                         (2.0 * delta);
    if (slope <= 1.0e-3)
      return 0.0;

    // The snap error is in source samples, so divide by the local
    // d(source)/d(output) to land back in output samples.
    return (static_cast<double>(marks[static_cast<size_t>(index)]) - source) / slope;
  };

  // Lay grains along the output timeline. Each one independently asks the time
  // map where it reads from and snaps to the nearest source pitch mark, so a
  // stretch repeats grains and a compression skips them without any special
  // case, and an arbitrary time map needs no extra machinery.
  double outputPosition = -static_cast<double>(pad);
  bool needsAnchor = true;
  const double outputEnd = static_cast<double>(numOutSamples + pad);
  int guard = 0;
  // Pure runaway backstop: the smallest advance the clamp below permits is 4
  // samples, so this is the most grains any valid render can need. Sizing it
  // from a typical advance instead would silently truncate the tail of a
  // high-pitched region into silence.
  const int guardLimit = paddedLength / 4 + 1024;

  while (outputPosition < outputEnd && ++guard < guardLimit) {
    if ((guard & 0xFF) == 0 && isCancelled(cancelFlag))
      return {};

    const double sourcePosition = sourcePositionAt(outputPosition);
    const double frame = frameForSliceSample(sourcePosition,
                                             request.sourceStartSample, hopSize);
    bool voiced = voicedAtFrame(request.sourceVoiced, frame) && !marks.empty();

    int grainCentre = 0;
    int grainHalf = 0;
    double advance = 0.0;
    int index = 0;

    if (voiced) {
      index = nearestMark(sourcePosition);
      if (index < 0)
        voiced = false;
      else
        grainCentre = marks[static_cast<size_t>(index)];
    }

    if (voiced) {

      // Local period from the marks themselves rather than from F0: the marks
      // were correlation-refined, so they are the better estimate by now.
      //
      // But only when they agree with F0 to within an octave either way. The
      // neighbouring mark at the last pulse of a voiced run belongs to the
      // NEXT run, so its "spacing" is the whole breath in between - thousands
      // of samples. Taken literally that builds one enormous grain, smears a
      // single pulse across the gap and over the following note, and advances
      // the output timeline clean past everything in between. Heard as the
      // previous note doubling under the next one at its original pitch.
      const double f0Period = periodAt(request, grainCentre);
      double period = f0Period;
      if (marks.size() >= 2) {
        const int neighbour = index + 1 < static_cast<int>(marks.size()) ? index + 1
                                                                        : index - 1;
        const double spacing = std::abs(
            static_cast<double>(marks[static_cast<size_t>(neighbour)] - grainCentre));
        if (spacing > 1.0 && spacing > 0.5 * f0Period && spacing < 2.0 * f0Period)
          period = std::abs(marks[static_cast<size_t>(neighbour)] + fraction[static_cast<size_t>(neighbour)] - grainCentre - fraction[static_cast<size_t>(index)]);
      }

      const double synthesisPeriod = period / ratioAt(outputPosition);

      // Two analysis periods, always - never the synthesis period. The
      // window's zeros land exactly on the neighbouring pulses, which is what
      // leaves one pulse per grain and is the entire mechanism: emit those
      // pulses at a new spacing and the pitch moves while the waveform inside
      // each pulse, and so the formants, stay untouched.
      //
      // Widening the grain to guarantee overlap when lowering the pitch looks
      // tempting and is wrong. The neighbouring pulses come off the zeros,
      // the envelope division below restores them to full amplitude, and the
      // shift silently vanishes - measured: an octave down came back reading
      // as no shift at all.
      grainHalf = std::max(4, static_cast<int>(std::lround(period)));
      advance = synthesisPeriod;
    } else {
      // No period to be synchronous with: fixed grains straight from the time
      // map. At unity ratio and an identity map this is a plain copy, which is
      // what preserves consonants and breath.
      grainCentre = static_cast<int>(std::lround(sourcePosition));
      grainHalf = unvoicedGrainHalf;
      advance = static_cast<double>(unvoicedGrainHalf);

      // Spend the next voiced run's anchor here instead of at the onset.
      //
      // The anchor shifts the first grain of a run onto its pitch mark. Doing
      // that at the onset jumps the output timeline, and a forward jump
      // vacates a stretch nothing else covers: measured, the output dips to
      // about 0.6 of the source for several milliseconds immediately before
      // the note starts, which is audible as a click - and it lands exactly
      // where the blend mask is ramping between synthesized and original.
      //
      // Grain positions on this path are free, because the copy places its
      // content wherever the time map says regardless of where the grain sits.
      // So absorbing the correction into this advance moves the boundary
      // rather than tearing a hole at it, and the voiced run then starts
      // already aligned with nothing left to jump.
      const double correction = anchorCorrectionAt(outputPosition + advance);
      if (correction != 0.0) {
        // Keep consecutive grains overlapping by at least a quarter so the
        // envelope cannot dip here either; any remainder is small enough for
        // the onset anchor to take without a visible gap.
        const double maxAdvance = 1.5 * static_cast<double>(unvoicedGrainHalf);
        advance = std::clamp(advance + correction, 4.0, maxAdvance);
      }

      // Widen the grain to at least the hop it is about to take. On a copy
      // path the width is free - the content lands where the time map says
      // regardless of how much of it a grain carries - and holding width >=
      // hop keeps consecutive grains at 50% overlap or better, so the
      // overlap-add envelope never dips.
      //
      // Without this, absorbing a correction above stretches the hop past the
      // grain and the two windows meet on their tails instead of their
      // shoulders: measured, the envelope fell to ~0.2, under the floor
      // below, and the output dropped to ~0.6 of the source for a few
      // milliseconds. Which is the click this was supposed to remove.
      grainHalf = std::max(grainHalf, static_cast<int>(std::ceil(advance)));
    }

    const double maxAdvance =
        2.0 * static_cast<double>(request.sampleRate) / kMinPeriodHz;
    advance = std::clamp(advance, 4.0, maxAdvance);

    // Set the phase at the start of each voiced run, then leave it alone.
    //
    // Snapping to the nearest mark moves a grain by up to half a period in the
    // source, and without undoing that at the onset the whole run slides by a
    // sub-period offset - inaudible alone, but this audio is crossfaded
    // against untouched original samples at the region edges, where an offset
    // comb-filters the splice.
    //
    // Only at the onset, though. Grain spacing drifting away from the analysis
    // marks is not an error, it IS the pitch shift; correcting it every grain
    // pins the output timeline to the source and cancels the shift entirely.
    // So: anchor once, then accumulate. At a ratio of 1.0 the accumulation
    // equals the mark spacing, so the alignment holds for free and the pass
    // reduces to a copy.
    double placementPosition = outputPosition;
    if (voiced && needsAnchor) {
      const double delta = 0.5 * static_cast<double>(hopSize);
      const double slope = (sourcePositionAt(outputPosition + delta) -
                            sourcePositionAt(outputPosition - delta)) /
                           (2.0 * delta);
      if (slope > 1.0e-3) {
        // The snap error is in source samples, so divide by the local
        // d(source)/d(output) to land back in output samples.
        const double correction = (static_cast<double>(grainCentre) + fraction[static_cast<size_t>(index)] - sourcePosition) / slope;

        // Only anchor once a grain is actually near a mark. In the pre-roll,
        // before the first mark, the nearest one can be thousands of samples
        // away; consuming the anchor on that leaves the run permanently
        // offset. Inside the marked region the nearest mark is always within
        // half a period, so this fires on the first grain that matters.
        if (std::abs(correction) <= static_cast<double>(grainHalf)) {
          placementPosition = outputPosition + correction;
          needsAnchor = false;
        }
      }
    } else if (!voiced) {
      // Re-anchor at the next voiced onset, so a run following a breath or a
      // consonant still lines up with the original.
      needsAnchor = true;
    }

    // The timeline must move forward. On an upward shift the onset anchor can
    // pull a grain back by more than the step it then takes, landing in the
    // unvoiced stretch again, which re-arms the anchor: the two alternate until
    // the guard runs out and the rest of the render is silent. Stepping on by
    // whole synthesis periods keeps the anchored phase.
    while (placementPosition + advance <= outputPosition)
      placementPosition += advance;

    // Hann grain of length 2 * grainHalf, added at the output position.
    const double placement = placementPosition + pad;
    // unvoiced: read exactly where the time map says
    const double centre = voiced ? grainCentre + fraction[static_cast<size_t>(index)] : sourcePosition;
    // unshifted audio stays a sample-exact copy
    const double placed = std::abs(ratioAt(outputPosition) - 1.0f) < 1.0e-4f
                              ? pad + centre + std::round(placement - pad - centre)
                              : placement;
    // source position = destination + shift, the same for the whole grain
    const FractionalShift shift(centre - placed);

    // Raising the pitch uses some pulses twice. Each is used as it is: mixing
    // the two either side of the read position keeps the voice, which is alike
    // in both, but halves the breath, which is not (4 dB lost at +3 st).
    const int firstDest = static_cast<int>(std::ceil(placed - grainHalf));
    for (int destination = firstDest; destination < placed + grainHalf; ++destination) {
      if (destination < 0 || destination >= paddedLength)
        continue;
      const double offset = destination - placed;
      const double sourceIndex = centre + offset;
      if (sourceIndex < 0 || sourceIndex > numSourceSamples - 1)
        continue;

      const double phase =
          (offset + grainHalf + 0.5) /
          static_cast<double>(2 * grainHalf);
      const float window =
          static_cast<float>(0.5 - 0.5 * std::cos(2.0 * M_PI * phase));

      const float value = shift.read(x, destination);
      padded[static_cast<size_t>(destination)] += value * window;
      envelope[static_cast<size_t>(destination)] += window;
    }

    outputPosition = placementPosition + advance;
  }

  if (isCancelled(cancelFlag))
    return {};

  // Grains overlap by however much the new period differs from the old, so the
  // window sum is not constant. Dividing by it makes the amplitude exact for
  // any ratio - including 1.0, where this reduces to reconstructing the
  // original samples - instead of needing a gain correction afterwards.
  // Lowering the pitch spreads the grains apart, and dividing by the window sum
  // there undoes the window: each grain's faded ends, which still carry the
  // neighbouring pulses, are boosted back to full level, so the old pitch shows
  // through (measured with tools/quality as large harmonic level errors from
  // about a fifth down). So deep downward shifts simply sum the grains and let
  // the local gain match below restore the loudness. The two results are
  // cross-faded from ratio 0.8 (about -4 st) to 0.7 (about -6 st); ratios of
  // 0.8 and above are unchanged.
  constexpr float kMinEnvelope = 0.3f;
  constexpr float kRampStartRatio = 0.8f;
  constexpr float kRampEndRatio = 0.7f;
  std::vector<float> output(static_cast<size_t>(numOutSamples), 0.0f);
  for (int sample = 0; sample < numOutSamples; ++sample) {
    const size_t index = static_cast<size_t>(sample + pad);
    const float weight = envelope[index];
    if (weight <= 0.0f)
      continue;
    const float depth = std::clamp(
        (kRampStartRatio - ratioAt(sample)) / (kRampStartRatio - kRampEndRatio),
        0.0f, 1.0f);
    // Clamp the divisor instead of gating: a hard zero below the floor is a
    // step discontinuity at every seam of an octave-down render.
    const float divided = padded[index] / std::max(weight, kMinEnvelope);
    const float summed = padded[index] / std::max(weight, 1.0f);
    // Cross-fade the two results. An in-between floor is worse than either.
    output[static_cast<size_t>(sample)] = divided + (summed - divided) * depth;
  }

  // Match the source's local loudness.
  //
  // Raising the pitch repeats each grain at closer spacing, and the repeats
  // are offset copies rather than genuinely periodic content, so the parts
  // away from the pulse partially cancel - about 3 dB at an octave. The
  // window-envelope division above cannot see that, because the loss is in
  // the content, not the weighting. Downstream this is crossfaded against
  // untouched original samples, so the levels have to agree locally.
  //
  // At a ratio of 1.0 every gain here computes to exactly 1.0, so the
  // bit-exact reconstruction survives.
  applyLocalGainMatch(output, request, numOutSamples);
  if (matchHarmonics(output, request, numOutSamples, false))
    applyLocalGainMatch(output, request, numOutSamples);
  matchTreble(output, request, numOutSamples, false);
  restoreBreath(output, request, numOutSamples);

  return output;
}

namespace {

struct AsyncTask {
  PsolaSynthesizer::Request request;
  std::function<void(std::vector<float>)> callback;
  std::shared_ptr<std::atomic<bool>> cancelFlag;
};

/// One shared worker for every PSOLA render, matching the phase vocoder's
/// arrangement: renders are already serialised by IncrementalSynthesizer
/// cancelling the previous job, so a single long-lived thread avoids spawning
/// one per keystroke.
class RenderWorker {
public:
  static RenderWorker &get() {
    static RenderWorker instance;
    return instance;
  }

  void post(AsyncTask task) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      queue.push_back(std::move(task));
    }
    condition.notify_one();
  }

private:
  RenderWorker() { thread = std::thread([this]() { run(); }); }

  ~RenderWorker() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      shuttingDown = true;
    }
    condition.notify_all();
    if (thread.joinable())
      thread.join();
  }

  void run() {
    for (;;) {
      AsyncTask task;
      {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [this]() { return shuttingDown || !queue.empty(); });
        if (shuttingDown)
          return;
        task = std::move(queue.front());
        queue.pop_front();
      }

      std::vector<float> result;
      if (!isCancelled(task.cancelFlag))
        result = PsolaSynthesizer::render(task.request, task.cancelFlag);

      if (task.callback)
        task.callback(std::move(result));
    }
  }

  std::mutex mutex;
  std::condition_variable condition;
  std::deque<AsyncTask> queue;
  bool shuttingDown = false;
  std::thread thread;
};

} // namespace

PsolaSynthesizer::PsolaSynthesizer() = default;
PsolaSynthesizer::~PsolaSynthesizer() = default;

void PsolaSynthesizer::renderAsync(
    Request request, std::function<void(std::vector<float>)> callback,
    std::shared_ptr<std::atomic<bool>> cancelFlag) {
  RenderWorker::get().post(
      AsyncTask{std::move(request), std::move(callback), std::move(cancelFlag)});
}
