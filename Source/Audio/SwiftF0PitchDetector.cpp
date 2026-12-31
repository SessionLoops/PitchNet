#include "SwiftF0PitchDetector.h"
#include "../Utils/AppLogger.h"
#include "../Utils/OnnxRuntime.h"
#include "../Utils/OnnxThreading.h"
#include "../Utils/AudioResampler.h"

#include "../Utils/Pieces.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

namespace
{
// Model receptive field: see LOOKAHEAD_FRAMES / LEFT_FRAMES in swift_f0/core.py.
constexpr int kLookaheadFrames = 10;
constexpr int kLeftFrames = 11;
constexpr int kWindowFrames = 1875;
// Digital silence makes the model emit random voiced frames; gate it.
constexpr float kSilencePeak = 1e-3f;
// Low notes (fillLowNotes): highest pitch taken from the octave-up pass, and
// the shortest run of its frames (32 ms each) that counts as a note.
constexpr float kLowNoteTop = 58.0f;
constexpr int kLowNoteFrames = 4;

bool isSilent(const std::vector<float> &signal, int frame)
{
  constexpr int hop = SwiftF0PitchDetector::HOP_SIZE;
  const int len = static_cast<int>(signal.size());
  float peak = 0.0f;
  for (int s = frame * hop; s < std::min(len, (frame + 1) * hop); ++s)
    peak = std::max(peak, std::abs(signal[static_cast<size_t>(s)]));
  return peak < kSilencePeak;
}
} // namespace

SwiftF0PitchDetector::SwiftF0PitchDetector() = default;
SwiftF0PitchDetector::~SwiftF0PitchDetector() = default;

bool SwiftF0PitchDetector::loadModel(const juce::File &modelPath)
{
#ifdef HAVE_ONNXRUNTIME
  lastError.clear();
  loaded = false;
  try
  {
    if (!OnnxRuntime::initialise(&lastError))
      return false;
    onnxEnv = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING,
                                         "SwiftF0PitchDetector");
    Ort::SessionOptions options;
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    // Windows run side by side with a thread each (runWindows), which beats
    // one window on several threads for a model this small.
    options.DisableCpuMemArena();
    OnnxThreading::configure(options, 1);

#ifdef _WIN32
    std::wstring path = modelPath.getFullPathName().toWideCharPointer();
#else
    std::string path = modelPath.getFullPathName().toStdString();
#endif
    onnxSession =
        std::make_unique<Ort::Session>(*onnxEnv, path.c_str(), options);

    loaded = true;
    return true;
  }
  catch (const std::exception &e)
  {
    lastError = juce::String(e.what());
    LOG("SwiftF0 model load failed for " + modelPath.getFullPathName() +
        ": " + lastError);
    return false;
  }
#else
  juce::ignoreUnused(modelPath);
  lastError = "ONNX Runtime is not available";
  return false;
#endif
}

std::vector<float> SwiftF0PitchDetector::resample(const float *audio,
                                                  int numSamples, int srcRate,
                                                  int destRate) const
{
  if (srcRate == destRate)
    return std::vector<float>(audio, audio + numSamples);

  float *channels[1] = {const_cast<float *>(audio)};
  const juce::AudioBuffer<float> input(channels, 1, numSamples);
  auto output = AudioResampler::resample(input, static_cast<double>(srcRate),
                                         static_cast<double>(destRate));
  const float *out = output.getReadPointer(0);
  return std::vector<float>(out, out + output.getNumSamples());
}

#ifdef HAVE_ONNXRUNTIME
bool SwiftF0PitchDetector::runWindow(const float *samples, int numSamples,
                                     float fmin, float fmax,
                                     std::vector<float> &pitch,
                                     std::vector<float> &confidence)
{
  auto memoryInfo =
      Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

  const std::array<int64_t, 2> audioShape{1, numSamples};
  std::array<Ort::Value, 3> inputs{
      Ort::Value::CreateTensor<float>(memoryInfo, const_cast<float *>(samples),
                                      static_cast<size_t>(numSamples),
                                      audioShape.data(), audioShape.size()),
      Ort::Value::CreateTensor<float>(memoryInfo, &fmin, 1, nullptr, 0),
      Ort::Value::CreateTensor<float>(memoryInfo, &fmax, 1, nullptr, 0)};

  const char *inputNames[] = {"audio", "fmin", "fmax"};
  const char *outputNames[] = {"pitch", "confidence"};
  auto outputs = onnxSession->Run(Ort::RunOptions{nullptr}, inputNames,
                                  inputs.data(), inputs.size(), outputNames, 2);

  auto readFloats = [](Ort::Value &value, std::vector<float> &dest)
  {
    auto info = value.GetTensorTypeAndShapeInfo();
    const auto count = info.GetElementCount();
    dest.resize(count);
    // Upstream exports pitch as float64 and confidence as float32; accept
    // either so a re-exported model keeps working.
    if (info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE)
    {
      const double *src = value.GetTensorData<double>();
      for (size_t i = 0; i < count; ++i)
        dest[i] = static_cast<float>(src[i]);
    }
    else
    {
      const float *src = value.GetTensorData<float>();
      std::copy(src, src + count, dest.begin());
    }
  };
  readFloats(outputs[0], pitch);
  readFloats(outputs[1], confidence);
  return pitch.size() == confidence.size();
}

bool SwiftF0PitchDetector::runWindows(const std::vector<float> &signal,
                                      float fmin, float fmax,
                                      std::vector<float> &f0,
                                      std::vector<float> &conf)
{
  const int len = static_cast<int>(signal.size());
  const int n = std::max(1, len / HOP_SIZE);
  f0.assign(static_cast<size_t>(n), 0.0f);
  conf.assign(static_cast<size_t>(n), 0.0f);
  std::atomic<bool> ok{true};
  runPieces(static_cast<size_t>((n + kWindowFrames - 1) / kWindowFrames),
            OnnxThreading::fastCores(OnnxThreading::defaultIntraOpThreads()), [&](size_t window)
  {
    const int start = static_cast<int>(window) * kWindowFrames;
    const int end = std::min(start + kWindowFrames, n);
    const int left = std::max(0, start - kLeftFrames);
    const int from = left * HOP_SIZE;
    const int to = end < n ? std::min(len, (end + kLookaheadFrames) * HOP_SIZE)
                           : len;
    std::vector<float> pitch, confidence;
    if (!runWindow(signal.data() + from, to - from, fmin, fmax, pitch,
                   confidence))
    {
      ok = false;
      return;
    }
    const int produced = static_cast<int>(confidence.size());
    for (int f = start; f < end; ++f)
    {
      const int local = f - left;
      if (local < 0 || local >= produced)
        continue;
      f0[static_cast<size_t>(f)] = pitch[static_cast<size_t>(local)];
      conf[static_cast<size_t>(f)] = confidence[static_cast<size_t>(local)];
    }
  });
  return ok;
}

void SwiftF0PitchDetector::fillBackwards(const std::vector<float> &signal,
                                         float threshold, float fmin,
                                         float fmax, std::vector<float> &f0,
                                         std::vector<float> &conf)
{
  // Padded to whole frames, so that frame k from the end is frame n-1-k.
  const int n = static_cast<int>(f0.size());
  std::vector<float> reversed(signal);
  reversed.resize(static_cast<size_t>(n * HOP_SIZE), 0.0f);
  std::reverse(reversed.begin(), reversed.end());
  std::vector<float> back, backConf;
  if (!runWindows(reversed, fmin, fmax, back, backConf) ||
      static_cast<int>(back.size()) != n)
    return;
  std::reverse(back.begin(), back.end());
  std::reverse(backConf.begin(), backConf.end());

  for (int k = 0; k < n; ++k)
  {
    const auto i = static_cast<size_t>(k);
    if (f0[i] <= 0.0f && backConf[i] >= threshold && std::isfinite(back[i]) &&
        back[i] > 0.0f && !isSilent(signal, k))
    {
      f0[i] = back[i];
      conf[i] = backConf[i];
    }
  }
}

void SwiftF0PitchDetector::fillLowNotes(const float *audio, int numSamples,
                                        int sampleRate, float threshold,
                                        std::vector<float> &f0,
                                        std::vector<float> &conf)
{
  // 8 kHz audio handed over as 16 kHz plays twice as fast: an octave up, and
  // one frame for every two of ours.
  const auto fast = resample(audio, numSamples, sampleRate, SWIFT_SAMPLE_RATE / 2);
  if (static_cast<int>(fast.size()) < kLowNoteFrames * HOP_SIZE)
    return;
  std::vector<float> up, upConf;
  if (!runWindows(fast, F0_MIN, F0_MAX, up, upConf))
    return;

  const int m = static_cast<int>(up.size());
  for (int k = 0; k < m; ++k)
    if (isSilent(fast, k))
      upConf[static_cast<size_t>(k)] = 0.0f;
  auto isLow = [&](int k)
  {
    const auto i = static_cast<size_t>(k);
    return upConf[i] >= threshold && std::isfinite(up[i]) && up[i] > 0.0f &&
           up[i] < 2.0f * kLowNoteTop;
  };
  for (int a = 0; a < m;)
  {
    if (!isLow(a))
    {
      ++a;
      continue;
    }
    int b = a;
    while (b < m && isLow(b))
      ++b;
    if (b - a >= kLowNoteFrames)
      for (int f = 2 * a; f < std::min(2 * b, static_cast<int>(f0.size())); ++f)
      {
        if (f0[static_cast<size_t>(f)] > 0.0f)
          continue;
        const float at = std::clamp(0.5f * (static_cast<float>(f) - 0.5f),
                                    static_cast<float>(a),
                                    static_cast<float>(b - 1));
        const int k = std::min(static_cast<int>(at), b - 1);
        const int next = std::min(k + 1, b - 1);
        const float t = at - static_cast<float>(k);
        f0[static_cast<size_t>(f)] =
            0.5f * (up[static_cast<size_t>(k)] * (1.0f - t) +
                    up[static_cast<size_t>(next)] * t);
        conf[static_cast<size_t>(f)] = upConf[static_cast<size_t>(k)];
      }
    a = b;
  }
}
#endif

std::vector<float> SwiftF0PitchDetector::extractF0(const float *audio,
                                                   int numSamples,
                                                   int sampleRate,
                                                   float threshold, float fmin,
                                                   float fmax, bool lowNotes,
                                                   bool bothWays)
{
  lastConfidence.clear();
#ifdef HAVE_ONNXRUNTIME
  if (!loaded || !onnxSession)
  {
    lastError = "SwiftF0 model is not loaded";
    return {};
  }
  if (audio == nullptr || numSamples <= 0 || sampleRate <= 0)
  {
    lastError = "SwiftF0: empty audio";
    return {};
  }
  lastError.clear();
  fmin = std::max(fmin, F0_MIN);
  fmax = std::min(fmax, F0_MAX);

  try
  {
    const auto signal = resample(audio, numSamples, sampleRate, SWIFT_SAMPLE_RATE);
    const int len = static_cast<int>(signal.size());
    if (len == 0)
    {
      lastError = "SwiftF0: audio too short to resample";
      return {};
    }

    std::vector<float> f0, conf;
    if (!runWindows(signal, fmin, fmax, f0, conf))
    {
      lastError = "SwiftF0: unexpected model output";
      return {};
    }
    const int n = static_cast<int>(f0.size());

    // Silence gate + voicing decision.
    for (int f = 0; f < n; ++f)
    {
      if (isSilent(signal, f))
        conf[static_cast<size_t>(f)] = 0.0f;

      const float p = f0[static_cast<size_t>(f)];
      const bool voiced = conf[static_cast<size_t>(f)] >= threshold &&
                          std::isfinite(p) && p > 0.0f;
      if (!voiced)
        f0[static_cast<size_t>(f)] = 0.0f;
    }

    if (bothWays)
      fillBackwards(signal, threshold, fmin, fmax, f0, conf);

    if (lowNotes)
      fillLowNotes(audio, numSamples, sampleRate, threshold, f0, conf);

    lastConfidence = std::move(conf);
    return f0;
  }
  catch (const std::exception &e)
  {
    lastError = juce::String(e.what());
    LOG("SwiftF0 inference failed: " + lastError);
    return {};
  }
#else
  juce::ignoreUnused(audio, numSamples, sampleRate, threshold, fmin, fmax,
                     lowNotes, bothWays);
  lastError = "ONNX Runtime is not available";
  return {};
#endif
}

void SwiftF0PitchDetector::fillGaps(std::vector<float> &curve, double frameTime,
                                    const std::vector<float> &swiftF0)
{
  const int n = static_cast<int>(swiftF0.size());
  for (size_t k = 0; k < curve.size() && n > 0; ++k)
  {
    if (curve[k] > 0.0f)
      continue;
    const double at = static_cast<double>(k) * frameTime / FRAME_TIME;
    const int i = std::min(static_cast<int>(at), n - 1);
    const int j = std::min(i + 1, n - 1);
    const float t = static_cast<float>(std::min(at - i, 1.0));
    const float a = swiftF0[static_cast<size_t>(i)];
    const float b = swiftF0[static_cast<size_t>(j)];
    // Between two frames of one note; else the nearer frame as it is.
    curve[k] = a > 0.0f && b > 0.0f && std::abs(std::log2(a / b)) < 0.25f
                   ? a * std::pow(b / a, t)
                   : (t < 0.5f ? a : b);
  }
}
