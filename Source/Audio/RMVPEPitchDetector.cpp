#include "RMVPEPitchDetector.h"
#include "../Utils/AppLogger.h"
#include "../Utils/OnnxRuntime.h"
#include "../Utils/OnnxThreading.h"
#include "../Utils/AudioResampler.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <chrono>
#include <cmath>
#include <thread>

RMVPEPitchDetector::RMVPEPitchDetector()
{
  initMelFilterbank();
  initHannWindow();
}

RMVPEPitchDetector::~RMVPEPitchDetector() = default;

#ifdef HAVE_ONNXRUNTIME
namespace {
Ort::SessionOptions createCpuFallbackSessionOptions()
{
  Ort::SessionOptions sessionOptions;
  sessionOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
  // Pieces run side by side with a thread each (extractF0). Without the arena
  // their memory goes back when they end.
  sessionOptions.DisableCpuMemArena();
  OnnxThreading::configure(sessionOptions, 1);
  return sessionOptions;
}
} // namespace
#endif

void RMVPEPitchDetector::unload()
{
  loaded = false;
#ifdef HAVE_ONNXRUNTIME
  onnxSession.reset();
#endif
}

bool RMVPEPitchDetector::loadModel(const juce::File &modelPath,
                                   GPUProvider provider, int deviceId)
{
#ifdef HAVE_ONNXRUNTIME
  lastError.clear();
  try
  {
    // Initialize ONNX Runtime
    if (!OnnxRuntime::initialise(&lastError))
      return false;
    onnxEnv = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING,
                                         "RMVPEPitchDetector");

#ifdef __APPLE__
    // Core ML takes this model slower than the processor does.
    if (provider == GPUProvider::CoreML)
      provider = GPUProvider::CPU;
#endif
    piecesAtOnce = 1;
    Ort::SessionOptions sessionOptions;
    sessionOptions.SetGraphOptimizationLevel(
        GraphOptimizationLevel::ORT_ENABLE_ALL);

    if (provider == GPUProvider::CPU)
    {
      sessionOptions = createCpuFallbackSessionOptions();
      piecesAtOnce = OnnxThreading::fastCores(OnnxThreading::defaultIntraOpThreads());
    }
    else
    {
      sessionOptions.EnableCpuMemArena();
      OnnxThreading::configure(sessionOptions, 1);
    }

    // Configure execution provider based on GPU settings
#if defined(_WIN32) && defined(USE_DIRECTML)
    if (provider == GPUProvider::DirectML)
    {
      try
      {
        const OrtApi &ortApi = Ort::GetApi();
        const OrtDmlApi *ortDmlApi = nullptr;
        Ort::ThrowOnError(ortApi.GetExecutionProviderApi(
            "DML", ORT_API_VERSION,
            reinterpret_cast<const void **>(&ortDmlApi)));

        sessionOptions.DisableMemPattern();
        sessionOptions.SetExecutionMode(ORT_SEQUENTIAL);

        Ort::ThrowOnError(ortDmlApi->SessionOptionsAppendExecutionProvider_DML(
            sessionOptions, deviceId));
      }
      catch (const Ort::Exception &e)
      {
      }
    }
    else
#endif
#ifdef USE_CUDA
        if (provider == GPUProvider::CUDA)
    {
      try
      {
        OrtCUDAProviderOptions cudaOptions;
        cudaOptions.device_id = deviceId;
        cudaOptions.cudnn_conv_algo_search = OrtCudnnConvAlgoSearchDefault;
        cudaOptions.arena_extend_strategy = 1;
        sessionOptions.AppendExecutionProvider_CUDA(cudaOptions);
      }
      catch (const Ort::Exception &e)
      {
      }
    }
    else
#endif
        if (provider == GPUProvider::CoreML)
    {
      try
      {
        sessionOptions.AppendExecutionProvider("CoreML",
                                               {{"MLComputeUnits", "ALL"}});
      }
      catch (const Ort::Exception &e)
      {
      }
    }
    else
    {
      if (provider != GPUProvider::CPU)
      {
      }
    }

#ifdef _WIN32
    std::wstring modelPathW = modelPath.getFullPathName().toWideCharPointer();
    try
    {
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathW.c_str(),
                                                   sessionOptions);
    }
    catch (const Ort::Exception &e)
    {
      if (provider == GPUProvider::CPU)
        throw;

      LOG("RMVPE session creation failed with requested provider: " +
          juce::String(e.what()) + "; retrying with CPU");
      auto cpuOptions = createCpuFallbackSessionOptions();
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathW.c_str(),
                                                   cpuOptions);
    }
#else
    std::string modelPathStr = modelPath.getFullPathName().toStdString();
    try
    {
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathStr.c_str(),
                                                   sessionOptions);
    }
    catch (const Ort::Exception &e)
    {
      if (provider == GPUProvider::CPU)
        throw;

      LOG("RMVPE session creation failed with requested provider: " +
          juce::String(e.what()) + "; retrying with CPU");
      auto cpuOptions = createCpuFallbackSessionOptions();
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathStr.c_str(),
                                                   cpuOptions);
    }
#endif

    allocator = std::make_unique<Ort::AllocatorWithDefaultOptions>();

    // Get input/output names
    size_t numInputs = onnxSession->GetInputCount();
    size_t numOutputs = onnxSession->GetOutputCount();

    inputNameStrings.clear();
    outputNameStrings.clear();
    inputNames.clear();
    outputNames.clear();

    for (size_t i = 0; i < numInputs; ++i)
    {
      auto namePtr = onnxSession->GetInputNameAllocated(i, *allocator);
      inputNameStrings.push_back(namePtr.get());
    }

    for (size_t i = 0; i < numOutputs; ++i)
    {
      auto namePtr = onnxSession->GetOutputNameAllocated(i, *allocator);
      outputNameStrings.push_back(namePtr.get());
    }

    for (const auto &name : inputNameStrings)
      inputNames.push_back(name.c_str());
    for (const auto &name : outputNameStrings)
      outputNames.push_back(name.c_str());

    usesMelInput = false;
    melInputChannelsFirst = true;
    if (numInputs > 0)
    {
      auto inputTypeInfo = onnxSession->GetInputTypeInfo(0);
      auto inputTensorInfo = inputTypeInfo.GetTensorTypeAndShapeInfo();
      auto inputShape = inputTensorInfo.GetShape();
      if (inputShape.size() == 3)
      {
        usesMelInput = true;
        melInputChannelsFirst =
            inputShape[1] == N_MELS || inputShape[2] != N_MELS;
      }
    }

    loaded = true;
    return true;
  }
  catch (const Ort::Exception &e)
  {
    lastError = juce::String(e.what());
    LOG("RMVPE model load failed for " + modelPath.getFullPathName() + ": " +
        lastError);
    loaded = false;
    return false;
  }
  catch (const std::exception &e)
  {
    lastError = juce::String(e.what());
    LOG("RMVPE model load failed for " + modelPath.getFullPathName() + ": " +
        lastError);
    loaded = false;
    return false;
  }
#else
  lastError = "ONNX Runtime is not available";
  return false;
#endif
}

void RMVPEPitchDetector::initMelFilterbank()
{
  const int numBins = WINDOW_LENGTH / 2 + 1;
  melFilterbank.assign(N_MELS, std::vector<float>(numBins, 0.0f));

  auto hzToMel = [](float hz) -> float
  {
    return 2595.0f * std::log10(1.0f + hz / 700.0f);
  };

  auto melToHz = [](float mel) -> float
  {
    return 700.0f * (std::pow(10.0f, mel / 2595.0f) - 1.0f);
  };

  const float melMin = hzToMel(static_cast<float>(MEL_FMIN));
  const float melMax = hzToMel(static_cast<float>(MEL_FMAX));

  std::vector<float> melPoints(N_MELS + 2);
  std::vector<float> hzPoints(N_MELS + 2);
  for (int i = 0; i <= N_MELS + 1; ++i)
  {
    melPoints[i] = melMin + (melMax - melMin) * i / (N_MELS + 1);
    hzPoints[i] = melToHz(melPoints[i]);
  }

  for (int m = 0; m < N_MELS; ++m)
  {
    const float fLow = hzPoints[m];
    const float fCenter = hzPoints[m + 1];
    const float fHigh = hzPoints[m + 2];

    for (int k = 0; k < numBins; ++k)
    {
      const float freq = static_cast<float>(k) * SAMPLE_RATE / WINDOW_LENGTH;
      if (freq >= fLow && freq < fCenter)
        melFilterbank[m][k] = (freq - fLow) / (fCenter - fLow);
      else if (freq >= fCenter && freq <= fHigh)
        melFilterbank[m][k] = (fHigh - freq) / (fHigh - fCenter);
    }
  }
}

void RMVPEPitchDetector::initHannWindow()
{
  hannWindow.resize(WINDOW_LENGTH);
  for (int i = 0; i < WINDOW_LENGTH; ++i)
  {
    hannWindow[i] =
        0.5f * (1.0f - std::cos(2.0f * juce::MathConstants<float>::pi * i /
                                (WINDOW_LENGTH - 1)));
  }
}

std::vector<float> RMVPEPitchDetector::resampleTo16k(const float *audio,
                                                     int numSamples,
                                                     int srcRate)
{
  if (srcRate == SAMPLE_RATE)
    return std::vector<float>(audio, audio + numSamples);

  float *channels[1] = {const_cast<float *>(audio)};
  const juce::AudioBuffer<float> input(channels, 1, numSamples);
  const auto output = AudioResampler::resample(
      input, static_cast<double>(srcRate), static_cast<double>(SAMPLE_RATE));
  const float *out = output.getReadPointer(0);
  return std::vector<float>(out, out + output.getNumSamples());
}

std::vector<std::vector<float>>
RMVPEPitchDetector::extractMel(const std::vector<float> &audio)
{
  constexpr int frameMultiple = 32;
  const int numBins = WINDOW_LENGTH / 2 + 1;
  const int numFrames =
      std::max(1, static_cast<int>(audio.size()) / HOP_SIZE + 1);
  const int alignedFrames =
      ((numFrames + frameMultiple - 1) / frameMultiple) * frameMultiple;

  std::vector<std::vector<float>> mel(alignedFrames,
                                      std::vector<float>(N_MELS, 0.0f));
  std::vector<float> fftBuffer(WINDOW_LENGTH * 2, 0.0f);
  std::vector<float> mag(numBins, 0.0f);
  juce::dsp::FFT fft(static_cast<int>(std::log2(WINDOW_LENGTH)));

  const int padLeft = WINDOW_LENGTH / 2;
  for (int frame = 0; frame < numFrames; ++frame)
  {
    const int start = frame * HOP_SIZE - padLeft;

    std::fill(fftBuffer.begin(), fftBuffer.end(), 0.0f);
    for (int i = 0; i < WINDOW_LENGTH; ++i)
    {
      const int srcIdx = start + i;
      if (srcIdx >= 0 && srcIdx < static_cast<int>(audio.size()))
        fftBuffer[i] = audio[static_cast<size_t>(srcIdx)] * hannWindow[i];
    }

    fft.performRealOnlyForwardTransform(fftBuffer.data());

    for (int k = 0; k < numBins; ++k)
    {
      const float real = fftBuffer[k * 2];
      const float imag = fftBuffer[k * 2 + 1];
      mag[k] = std::sqrt(real * real + imag * imag + 1e-9f);
    }

    for (int m = 0; m < N_MELS; ++m)
    {
      float sum = 0.0f;
      for (int k = 0; k < numBins; ++k)
        sum += mag[k] * melFilterbank[m][k];

      mel[frame][m] = std::log(std::max(sum, 1e-5f));
    }
  }

  return mel;
}

std::vector<float> RMVPEPitchDetector::decodeF0(const float *hidden,
                                                int numFrames,
                                                float threshold)
{
  // Decode hidden states to F0 values
  // This matches the Python decode function in export.py
  std::vector<float> f0(numFrames, 0.0f);

  for (int t = 0; t < numFrames; ++t)
  {
    const float *frame = hidden + t * N_CLASS;

    // Find max value and index
    int center = 0;
    float maxVal = frame[0];
    for (int i = 1; i < N_CLASS; ++i)
    {
      if (frame[i] > maxVal)
      {
        maxVal = frame[i];
        center = i;
      }
    }

    // Check threshold (unvoiced detection)
    if (maxVal < threshold)
    {
      f0[t] = 0.0f;
      continue;
    }

    // Local weighted average around center (±4 bins)
    int start = std::max(0, center - 4);
    int end = std::min(N_CLASS, center + 5);

    float weightedSum = 0.0f;
    float weightSum = 0.0f;

    for (int i = start; i < end; ++i)
    {
      // idx_cents = idx * 20 + RMVPE_CONST
      float idxCents = i * 20.0f + RMVPE_CONST;
      weightedSum += frame[i] * idxCents;
      weightSum += frame[i];
    }

    if (weightSum > 0.0f)
    {
      float cents = weightedSum / weightSum;
      // f0 = 10 * 2^(cents/1200)
      f0[t] = 10.0f * std::pow(2.0f, cents / 1200.0f);
    }
    else
    {
      f0[t] = 0.0f;
    }
  }

  return f0;
}

std::vector<float> RMVPEPitchDetector::extractF0(const float *audio,
                                                 int numSamples, int sampleRate,
                                                 float threshold,
                                                 const std::vector<char> &wanted)
{
#ifdef HAVE_ONNXRUNTIME
  lastError.clear();
  if (!loaded)
  {
    lastError = "RMVPE model is not loaded";
    return {};
  }

  try
  {
    const auto audio16k = resampleTo16k(audio, numSamples, sampleRate);
    const int total = static_cast<int>(audio16k.size());
    if (total <= 0)
    {
      lastError = "RMVPE received an empty audio buffer";
      return {};
    }
    const int frames = total / HOP_SIZE + 1;

    // The model hears this much on each side of the frames that are used.
    constexpr int kContext = 100; // 1 s
    constexpr int kPiece = 800;   // 8 s
    struct Piece { int from, to; };
    std::vector<Piece> pieces;
    const auto isWanted = [&](int f)
    { return wanted.empty() || (f < static_cast<int>(wanted.size()) && wanted[static_cast<size_t>(f)] != 0); };
    for (int f = 0; f < frames; ++f)
    {
      if (!isWanted(f))
        continue;
      // Reading on is cheaper than another piece with its own context.
      if (!pieces.empty() && f - pieces.back().to < 2 * kContext &&
          f - pieces.back().from < kPiece)
        pieces.back().to = f + 1;
      else
        pieces.push_back({f, f + 1});
    }

    std::vector<float> f0(static_cast<size_t>(frames), 0.0f);
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    std::mutex errorMutex;
    const auto work = [&]
    {
      try
      {
        for (size_t i; !failed.load() && (i = next.fetch_add(1)) < pieces.size();)
        {
          const auto piece = pieces[i];
          const int first = std::max(0, piece.from - kContext);
          const int end = std::min(frames, piece.to + kContext);
          const int start = first * HOP_SIZE;
          const int length = std::min(total, (end - 1) * HOP_SIZE) - start;
          std::vector<float> sound(static_cast<size_t>(std::max(length, WINDOW_LENGTH)), 0.0f);
          std::copy(audio16k.begin() + start, audio16k.begin() + start + length, sound.begin());
          juce::String error;
          const auto part = extractF0Chunk(sound.data(), static_cast<int>(sound.size()), threshold, error);
          if (part.empty())
          {
            failed = true;
            const std::lock_guard<std::mutex> lock(errorMutex);
            lastError = error;
            return;
          }
          for (int f = piece.from; f < piece.to; ++f)
            if (isWanted(f) && f - first < static_cast<int>(part.size()))
              f0[static_cast<size_t>(f)] = part[static_cast<size_t>(f - first)];
        }
      }
      catch (const std::exception &e) // Ort::Exception too
      {
        failed = true;
        const std::lock_guard<std::mutex> lock(errorMutex);
        lastError = juce::String(e.what());
      }
    };
    std::vector<std::thread> others;
    for (size_t i = 1; i < std::min(pieces.size(), static_cast<size_t>(std::max(1, piecesAtOnce))); ++i)
      others.emplace_back(work);
    work();
    for (auto &t : others)
      t.join();
    if (failed)
    {
      LOG("RMVPE inference failed: " + lastError);
      return {};
    }
    return f0;
  }
  catch (const std::exception &e)
  {
    lastError = juce::String(e.what());
    LOG("RMVPE inference failed: " + lastError);
    return {};
  }
#else
  lastError = "ONNX Runtime is not available";
  return {};
#endif
}

std::vector<float> RMVPEPitchDetector::extractF0Chunk(const float *audio16k,
                                                      int numSamples,
                                                      float threshold,
                                                      juce::String &error)
{
#ifdef HAVE_ONNXRUNTIME
  if (!onnxSession || numSamples <= 0)
  {
    error = "RMVPE received an invalid session or empty audio buffer";
    return {};
  }

  // Several pieces run at once: nothing here is shared.
  std::array<int64_t, 2> waveformShape{1, numSamples};
  std::array<int64_t, 3> melShape{1, N_MELS, 0};
  std::array<int64_t, 1> thresholdShape{1};
  std::array<float, 1> thresholdValue{threshold};
  std::vector<float> melInput, latent;
  std::vector<Ort::Value> inputs;

  static const auto memoryInfo = Ort::MemoryInfo::CreateCpu(
      OrtAllocatorType::OrtArenaAllocator, OrtMemType::OrtMemTypeDefault);
  static const Ort::RunOptions runOptions{nullptr};

  std::vector<std::vector<float>> mel;
  if (usesMelInput)
  {
    mel = extractMel(std::vector<float>(audio16k, audio16k + numSamples));
    if (mel.empty())
    {
      error = "RMVPE mel extraction produced no frames";
      return {};
    }

    const int numFrames = static_cast<int>(mel.size());
    melInput.resize(static_cast<size_t>(numFrames) * N_MELS);
    if (melInputChannelsFirst)
    {
      melShape = {1, N_MELS, numFrames};
      for (int m = 0; m < N_MELS; ++m)
      {
        for (int t = 0; t < numFrames; ++t)
          melInput[static_cast<size_t>(m) * numFrames + t] = mel[t][m];
      }
    }
    else
    {
      melShape = {1, numFrames, N_MELS};
      for (int t = 0; t < numFrames; ++t)
      {
        for (int m = 0; m < N_MELS; ++m)
          melInput[static_cast<size_t>(t) * N_MELS + m] = mel[t][m];
      }
    }

    inputs.emplace_back(Ort::Value::CreateTensor<float>(
        memoryInfo, melInput.data(), melInput.size(),
        melShape.data(), melShape.size()));
  }
  else
  {
    inputs.emplace_back(Ort::Value::CreateTensor<float>(
        memoryInfo, const_cast<float *>(audio16k), static_cast<size_t>(numSamples),
        waveformShape.data(), waveformShape.size()));
  }

  if (inputNames.size() > inputs.size())
  {
    inputs.emplace_back(Ort::Value::CreateTensor<float>(
        memoryInfo, thresholdValue.data(), thresholdValue.size(),
        thresholdShape.data(), thresholdShape.size()));
  }

  auto t0 = std::chrono::high_resolution_clock::now();
  auto outputTensors = onnxSession->Run(
      runOptions, inputNames.data(), inputs.data(),
      inputs.size(), outputNames.data(), outputNames.size());
  auto t1 = std::chrono::high_resolution_clock::now();
  LOG("RMVPE chunk inference: " + juce::String(std::chrono::duration<double, std::milli>(t1 - t0).count(), 1) + " ms" + " (" + juce::String(numSamples) + " samples)");

  float *f0Data = outputTensors[0].GetTensorMutableData<float>();
  auto outputInfo = outputTensors[0].GetTensorTypeAndShapeInfo();
  auto f0Shape = outputInfo.GetShape();
  const auto outputCount = outputInfo.GetElementCount();

  if (f0Shape.size() == 2 && f0Shape[1] > 0)
  {
    int numFrames = static_cast<int>(f0Shape[1]);
    return std::vector<float>(f0Data, f0Data + numFrames);
  }

  if (f0Shape.size() == 3)
  {
    if (f0Shape[2] == N_CLASS)
    {
      int numFrames = static_cast<int>(f0Shape[1]);
      return decodeF0(f0Data, numFrames, threshold);
    }

    if (f0Shape[1] == N_CLASS)
    {
      int numFrames = static_cast<int>(f0Shape[2]);
      latent.resize(static_cast<size_t>(numFrames) * N_CLASS);
      for (int t = 0; t < numFrames; ++t)
      {
        for (int c = 0; c < N_CLASS; ++c)
          latent[static_cast<size_t>(t) * N_CLASS + c] =
              f0Data[static_cast<size_t>(c) * numFrames + t];
      }
      return decodeF0(latent.data(), numFrames, threshold);
    }
  }

  if (outputCount > 0 && outputCount % N_CLASS == 0)
  {
    int numFrames = static_cast<int>(outputCount / N_CLASS);
    return decodeF0(f0Data, numFrames, threshold);
  }

  error = "RMVPE returned an unexpected output tensor";
  return {};
#else
  error = "ONNX Runtime is not available";
  return {};
#endif
}

int RMVPEPitchDetector::getNumFrames(int numSamples, int sampleRate) const
{
  // Convert to 16kHz sample count
  int samples16k = static_cast<int>(
      numSamples * static_cast<double>(SAMPLE_RATE) / sampleRate);
  // n_frames = T // hop_length + 1
  return samples16k / HOP_SIZE + 1;
}

float RMVPEPitchDetector::getTimeForFrame(int frameIndex) const
{
  return static_cast<float>(frameIndex * HOP_SIZE) / SAMPLE_RATE;
}

int RMVPEPitchDetector::getHopSizeForSampleRate(int sampleRate) const
{
  return static_cast<int>(HOP_SIZE * static_cast<double>(sampleRate) /
                          SAMPLE_RATE);
}
