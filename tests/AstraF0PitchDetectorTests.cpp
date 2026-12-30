// AstraF0PitchDetector against the real model: frame grid, pitch, voicing,
// quiet input, very short input and the seam between two inference windows.

#include "../Source/Audio/AstraF0PitchDetector.h"
#include "TestAssert.h"

#include <cmath>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;

double hzAt(double t) { return 220.0 * std::pow(2.0, 0.5 * std::sin(1.3 * t) / 12.0 * 6.0); }

// A vowel-like harmonic tone that glides +-3 semitones around 220 Hz.
std::vector<float> voice(int rate, double seconds, double gain)
{
  std::vector<float> x(static_cast<size_t>(rate * seconds));
  double phase = 0.0;
  for (size_t i = 0; i < x.size(); ++i)
  {
    const double hz = hzAt(static_cast<double>(i) / rate);
    phase += 2.0 * kPi * hz / rate;
    double sum = 0.0;
    for (int k = 1; k <= 16; ++k)
    {
      const double f = k * hz;
      const auto formant = [f](double centre, double width)
      { return 1.0 / (1.0 + std::pow((f - centre) / width, 2.0)); };
      sum += (formant(700, 130) + 0.6 * formant(1200, 150) + 0.2 * formant(2600, 200)) *
             std::sin(k * phase);
    }
    x[i] = static_cast<float>(gain * sum);
  }
  return x;
}

// Share of frames in [from, to) seconds voiced and within 30 cents.
double accuracy(const std::vector<float> &f0, double from, double to)
{
  int good = 0, total = 0;
  for (size_t f = 0; f < f0.size(); ++f)
  {
    const double t = static_cast<double>(f) * AstraF0PitchDetector::FRAME_TIME;
    if (t < from || t >= to)
      continue;
    ++total;
    good += f0[f] > 0.0f && std::abs(1200.0 * std::log2(f0[f] / hzAt(t))) < 30.0;
  }
  return static_cast<double>(good) / total;
}
} // namespace

int main()
{
  AstraF0PitchDetector detector;
  CHECK(detector.extractF0(nullptr, 0, 44100).empty()); // not loaded: no crash
  CHECK(detector.loadModel(juce::File(PITCHNET_MODELS_DIR).getChildFile("astra_f0.onnx")));

  for (const int rate : {16000, 44100, 48000})
  {
    const auto x = voice(rate, 4.0, 0.2);
    const auto f0 = detector.extractF0(x.data(), static_cast<int>(x.size()), rate);
    CHECK(std::abs(static_cast<int>(f0.size()) - 401) <= 1);
    CHECK(accuracy(f0, 0.1, 3.9) > 0.98);
  }

  { // peak near -50 dBFS: a silence gate at -60 dB would punch holes in it
    const auto x = voice(16000, 4.0, 0.002);
    const auto f0 = detector.extractF0(x.data(), static_cast<int>(x.size()), 16000);
    CHECK(accuracy(f0, 0.1, 3.9) > 0.98);
  }

  { // digital silence
    const std::vector<float> x(32000, 0.0f);
    for (const float hz : detector.extractF0(x.data(), 32000, 16000))
      CHECK(hz == 0.0f);
  }

  for (const int samples : {1, 100, 512, 513, 700}) // shorter than the STFT
  {
    const std::vector<float> x(static_cast<size_t>(samples), 0.1f);
    CHECK(static_cast<int>(detector.extractF0(x.data(), samples, 16000).size()) ==
          samples / 160 + 1);
  }

  { // the first window ends at 40 s
    const auto x = voice(16000, 45.0, 0.2);
    const auto f0 = detector.extractF0(x.data(), static_cast<int>(x.size()), 16000);
    CHECK(f0.size() == 4501);
    CHECK(detector.getLastConfidence().size() == f0.size());
    for (size_t f = 0; f < f0.size(); ++f)
      CHECK((f0[f] > 0.0f) == (detector.getLastConfidence()[f] > AstraF0PitchDetector::DEFAULT_THRESHOLD));
    CHECK(accuracy(f0, 39.0, 41.0) > 0.98);
    CHECK(accuracy(f0, 0.1, 44.9) > 0.98);
  }

  std::puts("AstraF0PitchDetectorTests passed");
  return 0;
}
