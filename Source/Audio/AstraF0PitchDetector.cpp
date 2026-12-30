#include "AstraF0PitchDetector.h"
#include "../Utils/AppLogger.h"
#include "../Utils/AudioResampler.h"
#include "../Utils/OnnxThreading.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <thread>

namespace
{
constexpr int kContextFrames = 296;
constexpr int kWindowFrames = 4000;
// The graph reflect-pads by 512 samples, which needs at least one more.
constexpr int kMinSamples = 513;
} // namespace

AstraF0PitchDetector::AstraF0PitchDetector() = default;
AstraF0PitchDetector::~AstraF0PitchDetector() = default;

bool AstraF0PitchDetector::loadModel(const juce::File &modelPath)
{
#ifdef HAVE_ONNXRUNTIME
  lastError.clear();
  loaded = false;
  try
  {
    onnxEnv = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING,
                                         "AstraF0PitchDetector");
    Ort::SessionOptions options;
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    const int threads = static_cast<int>(
        std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u));
    // Pools sleep between calls; analysis is bursty.
    OnnxThreading::configure(options, threads);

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
    LOG("AstraF0 model load failed for " + modelPath.getFullPathName() +
        ": " + lastError);
    return false;
  }
#else
  juce::ignoreUnused(modelPath);
  lastError = "ONNX Runtime is not available";
  return false;
#endif
}

std::vector<float> AstraF0PitchDetector::extractF0(const float *audio,
                                                   int numSamples,
                                                   int sampleRate,
                                                   float threshold)
{
  lastConfidence.clear();
#ifdef HAVE_ONNXRUNTIME
  if (!loaded || !onnxSession)
  {
    lastError = "AstraF0 model is not loaded";
    return {};
  }
  if (audio == nullptr || numSamples <= 0 || sampleRate <= 0)
  {
    lastError = "AstraF0: empty audio";
    return {};
  }
  lastError.clear();

  try
  {
    std::vector<float> signal;
    if (sampleRate == ASTRA_SAMPLE_RATE)
    {
      signal.assign(audio, audio + numSamples);
    }
    else
    {
      float *channels[1] = {const_cast<float *>(audio)};
      const juce::AudioBuffer<float> input(channels, 1, numSamples);
      const auto output =
          AudioResampler::resample(input, static_cast<double>(sampleRate),
                                   static_cast<double>(ASTRA_SAMPLE_RATE));
      const float *out = output.getReadPointer(0);
      signal.assign(out, out + output.getNumSamples());
    }
    if (signal.empty())
    {
      lastError = "AstraF0: audio too short to resample";
      return {};
    }

    const int n = static_cast<int>(signal.size()) / HOP_SIZE + 1;
    // Room for the last window however short its tail is.
    if (static_cast<int>(signal.size()) < kMinSamples)
      signal.resize(kMinSamples, 0.0f);
    const int len = static_cast<int>(signal.size());

    const auto memoryInfo =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const char *inputNames[] = {"audio"};
    const char *outputNames[] = {"pitch", "confidence"};
    std::vector<float> f0(static_cast<size_t>(n), 0.0f);
    std::vector<float> frameConfidence(static_cast<size_t>(n), 0.0f);

    for (int start = 0; start < n; start += kWindowFrames)
    {
      const int end = std::min(start + kWindowFrames, n);
      const int left = std::max(0, start - kContextFrames);
      const int from = left * HOP_SIZE;
      const int to = std::min(len, (end + kContextFrames) * HOP_SIZE);

      const std::array<int64_t, 2> shape{1, to - from};
      auto input = Ort::Value::CreateTensor<float>(
          memoryInfo, signal.data() + from, static_cast<size_t>(to - from),
          shape.data(), shape.size());
      const auto outputs =
          onnxSession->Run(Ort::RunOptions{nullptr}, inputNames, &input, 1,
                           outputNames, 2);

      const int produced = static_cast<int>(
          outputs[0].GetTensorTypeAndShapeInfo().GetElementCount());
      if (produced < end - left ||
          outputs[1].GetTensorTypeAndShapeInfo().GetElementCount() !=
              static_cast<size_t>(produced))
      {
        lastError = "AstraF0: unexpected model output";
        return {};
      }
      const float *pitch = outputs[0].GetTensorData<float>();
      const float *confidence = outputs[1].GetTensorData<float>();
      for (int f = start; f < end; ++f)
      {
        const float hz = pitch[f - left];
        frameConfidence[static_cast<size_t>(f)] = confidence[f - left];
        if (confidence[f - left] > threshold && std::isfinite(hz) && hz > 0.0f)
          f0[static_cast<size_t>(f)] = hz;
      }
    }
    lastConfidence = std::move(frameConfidence);
    return f0;
  }
  catch (const std::exception &e)
  {
    lastError = juce::String(e.what());
    LOG("AstraF0 inference failed: " + lastError);
    return {};
  }
#else
  juce::ignoreUnused(audio, numSamples, sampleRate, threshold);
  lastError = "ONNX Runtime is not available";
  return {};
#endif
}
