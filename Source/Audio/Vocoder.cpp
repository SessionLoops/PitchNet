#include "Vocoder.h"
#include "VocoderChunking.h"
#include "../Utils/AppLogger.h"
#include "../Utils/Constants.h"
#include "../Utils/OnnxRuntime.h"
#include "../Utils/OnnxThreading.h"
#include "../Utils/PlatformPaths.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <thread>

#if __APPLE__
#include <cerrno>
#include <signal.h>
#include <unistd.h>
#endif

namespace
{
#ifdef HAVE_ONNXRUNTIME
  Ort::SessionOptions createCpuFallbackSessionOptions();
#endif

  constexpr float kMelMinClamp = -15.0f;
  constexpr float kMelMaxClamp = 5.0f;
  constexpr float kF0MinValid = 20.0f;
  constexpr float kF0MaxValid = 2000.0f;

  // Prefer a longer request to reduce chunk boundaries. Core ML requests that
  // cannot run at this size are retried at the conservative fallback below.
  constexpr size_t kMaxChunkFrames = 1024;
  constexpr size_t kCoreMLFallbackChunkFrames = 512;

  // DirectML compiles its shaders for each input shape it sees, at 0.2-1.4 s
  // a time, and every edit renders a different number of frames (#40). On
  // DirectML a request is padded up to the next of these lengths so only a
  // handful of shapes are ever compiled; the output is trimmed back.
  constexpr size_t kDirectMLFrameBuckets[] = {128, 256, 512, kMaxChunkFrames};

  size_t directMLBucketFrames(size_t numFrames)
  {
    for (const auto bucket : kDirectMLFrameBuckets)
      if (numFrames <= bucket)
        return bucket;
    return numFrames;
  }

  bool isVerboseInferLogEnabled()
  {
    static const bool enabled = []()
    {
      const auto value =
          juce::SystemStats::getEnvironmentVariable("PITCHNET_VOCODER_TRACE",
                                                    {})
              .trim()
              .toLowerCase();
      return value == "1" || value == "true" || value == "yes";
    }();
    return enabled;
  }

#if __APPLE__
  // ===== Core ML GPU crash guard =====
  // A Metal assertion (MTLReportFailure) inside a Core ML GPU render aborts
  // the whole process, so no error ever reaches the CPU fallback. Instead each
  // render that may use the GPU leaves an in-flight marker named after this
  // process for its duration. A marker whose process is gone means that
  // process died mid-render; that is written down as a crash record for this
  // app + OS version, and Auto stops using the GPU until either changes.
  constexpr const char *kGpuRenderMarkerPrefix = "coreml-gpu-render-";
  constexpr const char *kGpuCrashRecordName = "coreml-gpu-crash.txt";

  juce::File getCoreMLGuardDirectory()
  {
    return PlatformPaths::getConfigDirectory().getChildFile("VocoderGuard");
  }

  juce::String currentBuildKey()
  {
#if defined(JUCE_APPLICATION_VERSION_STRING)
    const juce::String version = JUCE_APPLICATION_VERSION_STRING;
#elif defined(JucePlugin_VersionString)
    const juce::String version = JucePlugin_VersionString;
#else
    const juce::String version = "unknown";
#endif
    return version + " | " + juce::SystemStats::getOperatingSystemName();
  }

  bool unitsMayUseGpu(CoreMLVocoderBackend::ComputeUnits units)
  {
    using Units = CoreMLVocoderBackend::ComputeUnits;
    return units == Units::All || units == Units::CPUAndGPU;
  }

  // Removes markers left by processes that no longer exist. Returns true if
  // any were found, i.e. a GPU render (or GPU load) never finished.
  bool collectAbandonedGpuRenderMarkers()
  {
    const auto dir = getCoreMLGuardDirectory();
    if (!dir.isDirectory())
      return false;

    const auto self = static_cast<int>(getpid());
    bool found = false;
    for (const auto &entry : juce::RangedDirectoryIterator(
             dir, false, juce::String(kGpuRenderMarkerPrefix) + "*",
             juce::File::findFiles))
    {
      const auto file = entry.getFile();
      const int pid = file.getFileName()
                          .fromFirstOccurrenceOf(kGpuRenderMarkerPrefix, false, false)
                          .upToFirstOccurrenceOf("-", false, false)
                          .getIntValue();
      if (pid <= 0 || pid == self)
        continue;
      // Another live process (a second DAW, the standalone) may be rendering.
      if (kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH)
        continue;
      found = true;
      file.deleteFile();
    }
    return found;
  }

  bool hasGpuCrashRecordForThisBuild()
  {
    const auto record = getCoreMLGuardDirectory().getChildFile(kGpuCrashRecordName);
    return record.existsAsFile() &&
           record.loadFileAsString().trim() == currentBuildKey();
  }

  void writeGpuCrashRecord()
  {
    const auto dir = getCoreMLGuardDirectory();
    dir.createDirectory();
    dir.getChildFile(kGpuCrashRecordName).replaceWithText(currentBuildKey());
  }

  // Holds an in-flight marker for as long as it lives, when active.
  class GpuRenderMarker
  {
  public:
    explicit GpuRenderMarker(bool active)
    {
      if (!active)
        return;
      static std::atomic<int> counter{0};
      const auto dir = getCoreMLGuardDirectory();
      if (!dir.createDirectory())
        return;
      marker = dir.getChildFile(juce::String(kGpuRenderMarkerPrefix) +
                                juce::String(static_cast<int>(getpid())) + "-" +
                                juce::String(counter.fetch_add(1)));
      if (!marker.create())
        marker = juce::File();
    }
    ~GpuRenderMarker()
    {
      if (marker != juce::File())
        marker.deleteFile();
    }
    GpuRenderMarker(const GpuRenderMarker &) = delete;
    GpuRenderMarker &operator=(const GpuRenderMarker &) = delete;

  private:
    juce::File marker;
  };
#endif
} // namespace

const char *Vocoder::appleComputeModeToString(AppleComputeMode mode)
{
  switch (mode)
  {
  case AppleComputeMode::NeuralEngine:
    return "neuralEngine";
  case AppleComputeMode::GPU:
    return "gpu";
  case AppleComputeMode::CPU:
    return "cpu";
  case AppleComputeMode::Auto:
  default:
    return "auto";
  }
}

Vocoder::AppleComputeMode
Vocoder::stringToAppleComputeMode(const juce::String &str)
{
  if (str == "neuralEngine")
    return AppleComputeMode::NeuralEngine;
  if (str == "gpu")
    return AppleComputeMode::GPU;
  if (str == "cpu")
    return AppleComputeMode::CPU;
  return AppleComputeMode::Auto;
}

bool Vocoder::setAppleComputeMode(AppleComputeMode mode)
{
  const auto previous = appleComputeMode.exchange(mode);
  if (previous != mode)
    log(std::string("Apple compute mode set to: ") +
        appleComputeModeToString(mode));
  return previous != mode;
}

Vocoder::Vocoder()
{
#if PITCHNET_LOGGING_ENABLED
  // Open log file in platform-appropriate logs directory
  auto logPath = PlatformPaths::getLogFile("vocoder_" +
                                           AppLogger::getSessionId() + ".txt");
  logFile = std::make_unique<std::ofstream>(
      logPath.getFullPathName().toStdString(), std::ios::app);

  if (logFile && logFile->is_open())
  {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    *logFile << "\n========== Vocoder Session Started at " << std::ctime(&time)
             << " ==========\n";
    logFile->flush();
  }
#endif

#ifdef HAVE_ONNXRUNTIME
  // Initialize ONNX Runtime environment
  try
  {
    // Without the runtime every ONNX call would go through a null pointer, so
    // the vocoder stays unloaded and the editor falls back to Classic.
    juce::String runtimeError;
    if (!OnnxRuntime::initialise(&runtimeError))
      log("ONNX Runtime unavailable: " + runtimeError.toStdString());
    else
      onnxEnv =
          std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "PitchNet");
    if (onnxEnv)
    {
      allocator = std::make_unique<Ort::AllocatorWithDefaultOptions>();
      log("ONNX Runtime initialized successfully");
    }
  }
  catch (const Ort::Exception &e)
  {
    log("Failed to initialize ONNX Runtime: " + std::string(e.what()));
  }
#endif

  // Start async worker thread for inferAsync()
  asyncWorker = std::thread([this]()
                            {
    for (;;) {
      AsyncTask task;
      {
        std::unique_lock<std::mutex> lock(asyncMutex);
        asyncCondition.wait(lock, [this]() {
          return isShuttingDown.load() || !asyncQueue.empty();
        });

        if (isShuttingDown.load() && asyncQueue.empty())
          return;

        task = std::move(asyncQueue.front());
        asyncQueue.pop_front();
      }

      // Skip work if shutting down
      if (isShuttingDown.load()) {
        if (activeAsyncTasks.fetch_sub(1) == 1) {
          std::lock_guard<std::mutex> lock(asyncMutex);
          asyncCondition.notify_all();
        }
        continue;
      }

      // If canceled, still invoke callback (with empty result) so callers can
      // clear state and potentially schedule a rerun.
      if (task.cancelFlag && task.cancelFlag->load()) {
        // Mark task done
        if (activeAsyncTasks.fetch_sub(1) == 1) {
          std::lock_guard<std::mutex> lock(asyncMutex);
          asyncCondition.notify_all();
        }

        auto cb = std::move(task.callback);
        juce::MessageManager::callAsync([cb]() mutable {
          if (cb)
            cb({});
        });
        continue;
      }

      auto result = infer(task.mel, task.f0, task.cancelFlag.get(), task.voiced);

      // Mark task done
      if (activeAsyncTasks.fetch_sub(1) == 1) {
        std::lock_guard<std::mutex> lock(asyncMutex);
        asyncCondition.notify_all();
      }

      // If shutting down, skip callback
      if (isShuttingDown.load())
        continue;

      // Call callback on message thread
      auto cb = std::move(task.callback);
      juce::MessageManager::callAsync(
          [cb = std::move(cb), result = std::move(result)]() mutable {
        if (cb)
          cb(std::move(result));
      });
    } });
}

void Vocoder::requestShutdown()
{
  // Serialize with enqueue so no request can be accepted after shutdown.
  {
    std::lock_guard<std::mutex> lock(asyncMutex);
    isShuttingDown.store(true);
  }
  asyncCondition.notify_all();
}

Vocoder::~Vocoder()
{
  requestShutdown();

  if (asyncWorker.joinable())
    asyncWorker.join();

#ifdef HAVE_ONNXRUNTIME
  onnxSession.reset();
  onnxEnv.reset();
#endif
#if __APPLE__
  coreMLBackend.reset();
#endif
  if (logFile && logFile->is_open())
  {
    log("Vocoder session ended");
    logFile->close();
  }
}

void Vocoder::log(const std::string &message)
{
#if PITCHNET_LOGGING_ENABLED
#if JUCE_DEBUG
  DBG("[Vocoder] " + juce::String(message));
#endif

  if (logFile && logFile->is_open())
  {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  now.time_since_epoch()) %
              1000;

    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &time);
#else
    localtime_r(&time, &tm_buf);
#endif

    *logFile << std::put_time(&tm_buf, "%H:%M:%S") << "." << std::setfill('0')
             << std::setw(3) << ms.count() << " | " << message << "\n";
    logFile->flush();
  }
#else
  (void)message;
#endif
}

void Vocoder::logError(const std::string &message)
{
  log(message);

  std::lock_guard<std::mutex> lock(errorLogMutex);
  if (!errorLogFile)
  {
    auto path = PlatformPaths::getLogFile("vocoder_errors.txt");
    // Keep the file small: start over once it passes 512 KB.
    const bool truncate = path.getSize() > 512 * 1024;
    errorLogFile = std::make_unique<std::ofstream>(
        path.getFullPathName().toStdString(),
        truncate ? std::ios::trunc : std::ios::app);
    if (errorLogFile->is_open())
    {
      auto now = std::chrono::system_clock::to_time_t(
          std::chrono::system_clock::now());
      *errorLogFile << "\n==== PitchNet vocoder " << std::ctime(&now)
                    << "OS: "
                    << juce::SystemStats::getOperatingSystemName().toStdString()
                    << " | CPU: " << juce::SystemStats::getCpuModel().toStdString()
                    << " | RAM: " << juce::SystemStats::getMemorySizeInMegabytes()
                    << " MB\n";
    }
  }
  if (errorLogFile && errorLogFile->is_open())
  {
    auto now = std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now());
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &now);
#else
    localtime_r(&now, &tm_buf);
#endif
    *errorLogFile << std::put_time(&tm_buf, "%H:%M:%S") << " | " << message
                  << "\n";
    errorLogFile->flush();
  }
}

bool Vocoder::isOnnxRuntimeAvailable()
{
#ifdef HAVE_ONNXRUNTIME
  return true;
#else
  return false;
#endif
}

juce::File
Vocoder::resolvePreferredModelFile(const juce::File &requestedModelPath) const
{
#if __APPLE__
  const auto siblingCoreML =
      requestedModelPath.getSiblingFile("pc_nsf_hifigan.mlmodelc");
  if (siblingCoreML.isDirectory())
    return siblingCoreML;
#endif
  return requestedModelPath;
}

void Vocoder::loadModelAhead(const juce::File &modelPath)
{
#if __APPLE__
  const auto bundle = resolvePreferredModelFile(modelPath);
  if (loaded || !bundle.isDirectory())
    return;
  const auto units = resolveCoreMLComputeUnits();
  std::thread([bundle, units] {
    std::string error;
    CoreMLVocoderBackend().load(bundle, units, error);
  }).detach();
#else
  juce::ignoreUnused(modelPath);
#endif
}

bool Vocoder::loadModel(const juce::File &modelPath)
{
  const auto preferredModelPath = resolvePreferredModelFile(modelPath);
#if __APPLE__
  if (preferredModelPath.hasFileExtension("mlmodelc") ||
      preferredModelPath.isDirectory())
  {
    if (!loadCoreMLWithFallback(preferredModelPath,
                                resolveCoreMLComputeUnits()))
    {
      logError("Vocoder: Core ML model could not be loaded on any compute "
               "unit: " + preferredModelPath.getFullPathName().toStdString());
      return false;
    }

    // 8 GB Macs (MacBook Neo, base Airs) share that memory with the GPU and
    // the DAW; 1024-frame mixed-precision renders can fail there, so start smaller.
    const int ramMB = juce::SystemStats::getMemorySizeInMegabytes();
    coreMLPreferredChunkFrames =
        (ramMB > 0 && ramMB <= 8192) ? kCoreMLFallbackChunkFrames
                                     : kMaxChunkFrames;
    log("Vocoder: Core ML chunk size " +
        std::to_string(coreMLPreferredChunkFrames) + " frames (RAM " +
        std::to_string(ramMB) + " MB)");

#ifdef HAVE_ONNXRUNTIME
    onnxSession.reset();
    ioBinding.reset();
    inputNames.clear();
    outputNames.clear();
    inputNameStrings.clear();
    outputNameStrings.clear();
#endif
    modelFile = modelPath;
    coreMLModelFile = preferredModelPath;
    usingCoreMLModel = true;
    loaded = true;
    log("Vocoder: Core ML model loaded successfully from: " +
        preferredModelPath.getFullPathName().toStdString());
    return true;
  }
#endif

#ifdef HAVE_ONNXRUNTIME
  if (!onnxEnv)
  {
    log("ONNX Runtime not initialized");
    return false;
  }

  if (!preferredModelPath.existsAsFile())
  {
    log("Vocoder: Model file not found: " +
        preferredModelPath.getFullPathName().toStdString());
    return false;
  }

  try
  {
    // Validate ONNX environment
    if (!onnxEnv)
    {
      log("ONNX Runtime environment is null");
      return false;
    }

    // Serialize with the pitch detectors' DirectML loads (see OnnxRuntime.h).
    std::unique_lock<std::mutex> directMLLock(OnnxRuntime::getDirectMLSessionMutex(),
                                              std::defer_lock);
    if (executionDevice == "DirectML")
      directMLLock.lock();

    // Create session with current settings
    log("Creating session options...");
    Ort::SessionOptions sessionOptions = createSessionOptions();

    // Create session
    bool usedCpuFallback = false;
#ifdef _WIN32
    // Safely convert path to wide string
    juce::String pathStr = preferredModelPath.getFullPathName();
    if (pathStr.isEmpty())
    {
      log("Model path is empty");
      return false;
    }

    // Convert to wide string safely
    const wchar_t *pathWChar = pathStr.toWideCharPointer();
    if (pathWChar == nullptr)
    {
      log("Failed to convert model path to wide string");
      return false;
    }
    std::wstring modelPathW(pathWChar);

    // Validate path length (Windows MAX_PATH is 260, but extended paths can be
    // longer)
    if (modelPathW.length() == 0 || modelPathW.length() > 32767)
    {
      log("Invalid model path length: " + std::to_string(modelPathW.length()));
      return false;
    }

    log("Loading model from: " + pathStr.toStdString());
    log("Path length: " + std::to_string(modelPathW.length()) + " characters");

    try
    {
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathW.c_str(),
                                                   sessionOptions);
    }
    catch (const Ort::Exception &e)
    {
      if (executionDevice == "CPU")
        throw;

      logError("Failed to create vocoder session with " + executionDevice.toStdString() +
          ": " + std::string(e.what()));
      log("Retrying vocoder session with CPU");

      auto cpuOptions = createCpuFallbackSessionOptions();
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathW.c_str(),
                                                   cpuOptions);
      usedCpuFallback = true;
    }
#else
    std::string modelPathStr = preferredModelPath.getFullPathName().toStdString();
    if (modelPathStr.empty())
    {
      log("Model path is empty");
      return false;
    }
    log("Loading model from: " + modelPathStr);
    try
    {
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathStr.c_str(),
                                                   sessionOptions);
    }
    catch (const Ort::Exception &e)
    {
      if (executionDevice == "CPU")
        throw;

      logError("Failed to create vocoder session with " + executionDevice.toStdString() +
          ": " + std::string(e.what()));
      log("Retrying vocoder session with CPU");

      auto cpuOptions = createCpuFallbackSessionOptions();
      onnxSession = std::make_unique<Ort::Session>(*onnxEnv, modelPathStr.c_str(),
                                                   cpuOptions);
      usedCpuFallback = true;
    }
#endif

    cpuFallbackOnLoad.store(usedCpuFallback);
    if (usedCpuFallback)
      logError("Vocoder loaded on CPU after " + executionDevice.toStdString() +
               " failed; AI synthesis will fall back to classic");
    ioBinding.reset();
    if (executionDevice != "CPU" && !usedCpuFallback)
    {
      try
      {
        ioBinding = std::make_unique<Ort::IoBinding>(*onnxSession);
      }
      catch (const Ort::Exception &e)
      {
        log("Failed to create IO binding (falling back to standard Run API): " +
            std::string(e.what()));
      }
    }

    // Get input names
    size_t numInputs = onnxSession->GetInputCount();
    inputNameStrings.clear();
    inputNames.clear();

    for (size_t i = 0; i < numInputs; ++i)
    {
      auto namePtr = onnxSession->GetInputNameAllocated(i, *allocator);
      inputNameStrings.push_back(namePtr.get());
    }
    for (auto &name : inputNameStrings)
    {
      inputNames.push_back(name.c_str());
    }

    // Get output names
    size_t numOutputs = onnxSession->GetOutputCount();
    outputNameStrings.clear();
    outputNames.clear();

    for (size_t i = 0; i < numOutputs; ++i)
    {
      auto namePtr = onnxSession->GetOutputNameAllocated(i, *allocator);
      outputNameStrings.push_back(namePtr.get());
    }
    for (auto &name : outputNameStrings)
    {
      outputNames.push_back(name.c_str());
    }

    // Pre-size scratch containers used by infer() hot path.
    melShapeScratch.resize(3);
    f0ShapeScratch.resize(2);
    inputTensorScratch.reserve(2);
    outputTensorScratch.clear();
    outputTensorScratch.reserve(outputNames.size());
    for (size_t i = 0; i < outputNames.size(); ++i)
    {
      outputTensorScratch.emplace_back(nullptr);
    }

    log("Vocoder: ONNX model loaded successfully");
    log("  Input names: " +
        std::string(inputNames.size() > 0 ? inputNames[0] : "none"));
    log("  Output names: " +
        std::string(outputNames.size() > 0 ? outputNames[0] : "none"));

    modelFile = preferredModelPath;
#if __APPLE__
    usingCoreMLModel = false;
    coreMLBackend.reset();
#endif
    loaded = true;
    return true;
  }
  catch (const Ort::Exception &e)
  {
    logError("Failed to load ONNX vocoder model: " + std::string(e.what()));
    loaded = false;
    return false;
  }
#else
  // Without ONNX Runtime, try to load config from same directory
  auto configPath = modelPath.getParentDirectory().getChildFile("config.json");
  if (configPath.existsAsFile())
  {
    auto configText = configPath.loadFileAsString();
    auto config = juce::JSON::parse(configText);

    if (config.isObject())
    {
      auto configObj = config.getDynamicObject();
      if (configObj)
      {
        sampleRate = configObj->getProperty("sampling_rate");
        hopSize = configObj->getProperty("hop_size");
        numMels = configObj->getProperty("num_mels");
        pitchControllable = configObj->getProperty("pc_aug");
      }
    }
  }

  log("Vocoder: ONNX Runtime is not available; model inference is disabled");
  loaded = false;
  return false;
#endif
}

std::vector<float> Vocoder::infer(const std::vector<std::vector<float>> &mel,
                                  const std::vector<float> &f0,
                                  const std::atomic<bool> *cancelFlag,
                                  const std::vector<uint8_t> &voiced)
{
  if (!loaded || mel.empty() || f0.empty())
    return {};

  // Lock to ensure thread-safe access to ONNX session
  std::lock_guard<std::mutex> lock(inferenceMutex);

  activeCancelFlag = cancelFlag;
  struct CancelFlagReset
  {
    const std::atomic<bool> *&flag;
    ~CancelFlagReset() { flag = nullptr; }
  } cancelFlagReset{activeCancelFlag};

  if (renderCancelled())
    return {};
  unrecoverableRenderFailure.store(false);

  const size_t numFrames = std::min(mel.size(), f0.size());
  if (numFrames == 0)
    return {};
#if __APPLE__
  if (usingCoreMLModel && coreMLBackend)
  {
    const bool verboseInferLog = isVerboseInferLogEnabled();
    const auto startTotal = std::chrono::high_resolution_clock::now();
    using Units = CoreMLVocoderBackend::ComputeUnits;
    auto renderWithChunkFallback = [&]() {
      auto result = inferCoreMLAllChunksLocked(mel, f0, numFrames,
                                               coreMLPreferredChunkFrames,
                                               voiced);
      if (result.empty() && !renderCancelled() &&
          numFrames > kCoreMLFallbackChunkFrames &&
          coreMLPreferredChunkFrames > kCoreMLFallbackChunkFrames)
      {
        logError("Core ML render failed at " +
                 std::to_string(coreMLPreferredChunkFrames) +
                 "-frame chunks; retrying at " +
                 std::to_string(kCoreMLFallbackChunkFrames));
        result = inferCoreMLAllChunksLocked(mel, f0, numFrames,
                                            kCoreMLFallbackChunkFrames, voiced);
        if (!result.empty())
          coreMLPreferredChunkFrames = kCoreMLFallbackChunkFrames;
      }
      return result;
    };

    // Covers the CPU retry below too; a marker left by a CPU-only render
    // costs nothing, and the units are only known per load.
    GpuRenderMarker gpuMarker(unitsMayUseGpu(coreMLBackend->getComputeUnits()));
    auto waveform = renderWithChunkFallback();

    // GPU/ANE paths can fail outright or "succeed" with NaN/silent output
    // (seen as silent AI resynthesis on low-end Apple silicon). Fall back to
    // the CPU for the rest of the session rather than returning silence.
    if (waveform.empty() && !renderCancelled() && coreMLBackend &&
        coreMLBackend->getComputeUnits() != Units::CPUOnly)
    {
      logError(std::string("Core ML render failed on ") +
               CoreMLVocoderBackend::toString(coreMLBackend->getComputeUnits()) +
               "; switching vocoder to CPUOnly for this session");
      if (loadCoreMLWithFallback(coreMLModelFile, Units::CPUOnly))
        waveform = renderWithChunkFallback();
    }

    if (waveform.empty())
    {
      if (!renderCancelled())
      {
        logError("Core ML vocoder render failed (" + std::to_string(numFrames) +
                 " frames) on every compute unit");
        unrecoverableRenderFailure.store(true);
      }
      return {};
    }

    if (verboseInferLog)
    {
      const auto endTotal = std::chrono::high_resolution_clock::now();
      const auto totalMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(endTotal -
                                                                startTotal)
              .count();
      log("Core ML vocoder infer [" + std::to_string(numFrames) +
          " frames] total=" + std::to_string(totalMs) + "ms");
    }

    return waveform;
  }
#endif

#ifdef HAVE_ONNXRUNTIME
  auto waveform = inferOnnxLocked(mel, f0, numFrames, voiced);

  // A GPU session can pass creation and still fail at render time (DirectML
  // device removal, out of memory, driver faults) or return NaN/silence.
  // No CPU retry: a CPU vocoder render is far too slow to be usable, so flag
  // the failure and let the editor switch this session to classic (PSOLA).
  if (waveform.empty() && !renderCancelled())
  {
    logError("ONNX vocoder render failed (" + std::to_string(numFrames) +
             " frames) on " + executionDevice.toStdString() +
             "; falling back to classic synthesis");
    unrecoverableRenderFailure.store(true);
  }
  return waveform;
#else
  log("ONNX Runtime is not available");
  return {};
#endif
}

#ifdef HAVE_ONNXRUNTIME
std::vector<float>
Vocoder::inferOnnxLocked(const std::vector<std::vector<float>> &mel,
                         const std::vector<float> &f0, size_t numFrames,
                         const std::vector<uint8_t> &voiced)
{
  if (!onnxSession || inputNames.empty() || outputNames.empty())
  {
    logError("ONNX vocoder session not available");
    return {};
  }
  const bool verboseInferLog = isVerboseInferLogEnabled();
  const auto startTotal = std::chrono::high_resolution_clock::now();

  try
  {
    // -----------------------------------------------------------
    // Short input: single-pass inference (no chunking overhead)
    // -----------------------------------------------------------
    if (numFrames <= kMaxChunkFrames)
    {
      auto result = inferChunkLocked(mel, f0, numFrames);
      if (result.empty())
      {
        logError("ONNX single-chunk inference failed");
        return {};
      }
      if (verboseInferLog)
      {
        const auto endTotal = std::chrono::high_resolution_clock::now();
        const auto totalMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(endTotal -
                                                                  startTotal)
                .count();
        log("Vocoder infer [" + std::to_string(numFrames) +
            " frames] total=" + std::to_string(totalMs) + "ms");
      }
      return result;
    }

    // -----------------------------------------------------------
    // Long input: chunked inference, joined on unvoiced frames where it can
    // and phase-aligned where it can't (VocoderChunking.h, #39)
    // -----------------------------------------------------------
    size_t numChunks = 0;
    const auto chunkLog = [&](size_t start, size_t end, size_t samples) {
      if (verboseInferLog)
        log("  chunk " + std::to_string(numChunks) + " frames [" +
            std::to_string(start) + ".." + std::to_string(end) + ") -> " +
            std::to_string(samples) + " samples");
    };
    auto waveform = vocoderchunk::renderChunked(
        numFrames, kMaxChunkFrames, hopSize, sampleRate, f0, voiced,
        vocoderchunk::melEnergy(mel, numFrames),
        [&](size_t start, size_t end) {
          std::vector<std::vector<float>> chunkMel(
              mel.begin() + static_cast<ptrdiff_t>(start),
              mel.begin() + static_cast<ptrdiff_t>(end));
          std::vector<float> chunkF0(
              f0.begin() + static_cast<ptrdiff_t>(start),
              f0.begin() + static_cast<ptrdiff_t>(end));
          auto chunkWav = inferChunkLocked(chunkMel, chunkF0, end - start);
          if (chunkWav.empty())
            logError("ONNX chunk " + std::to_string(numChunks) +
                     " inference failed");
          chunkLog(start, end, chunkWav.size());
          ++numChunks;
          return chunkWav;
        },
        [&]() { return renderCancelled(); });
    if (waveform.empty())
      return {};

    log("Chunked inference: " + std::to_string(numFrames) + " frames -> " +
        std::to_string(numChunks) + " chunks (max " +
        std::to_string(kMaxChunkFrames) + " frames)");

    for (auto &s : waveform)
      s = std::clamp(s, -1.0f, 1.0f);

    if (verboseInferLog)
    {
      const auto endTotal = std::chrono::high_resolution_clock::now();
      const auto totalMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(endTotal -
                                                                startTotal)
              .count();
      log("Vocoder chunked infer [" + std::to_string(numFrames) +
          " frames, " + std::to_string(numChunks) + " chunks] total=" +
          std::to_string(totalMs) + "ms");
    }

    return waveform;
  }
  catch (const Ort::Exception &e)
  {
    logError("ONNX inference failed: " + std::string(e.what()));
    return {};
  }
}
#endif

#ifdef HAVE_ONNXRUNTIME
std::vector<float>
Vocoder::inferChunkLocked(const std::vector<std::vector<float>> &mel,
                          const std::vector<float> &f0, size_t numFrames)
{
  // Caller must hold inferenceMutex and have verified onnxSession is valid.
  const auto startPrep = std::chrono::high_resolution_clock::now();
  const bool verboseInferLog = isVerboseInferLogEnabled();

  if (numFrames == 0)
    return {};

  // On DirectML, run at a fixed length (see kDirectMLFrameBuckets). The pad
  // repeats the last frame rather than going silent, so the frames that are
  // kept see the sound carrying on, as at any other chunk boundary; the
  // padded audio is cut off below.
  const size_t modelFrames = executionDevice == "DirectML"
                                 ? directMLBucketFrames(numFrames)
                                 : numFrames;

  // Prepare mel input: [batch=1, num_mels, frames]
  melShapeScratch[0] = 1;
  melShapeScratch[1] = static_cast<int64_t>(numMels);
  melShapeScratch[2] = static_cast<int64_t>(modelFrames);

  const size_t melElementCount =
      static_cast<size_t>(numMels) * modelFrames;
  melScratch.resize(melElementCount);

  for (size_t frame = 0; frame < modelFrames; ++frame)
  {
    const auto &sourceFrame = mel[std::min(frame, numFrames - 1)];
    const int melCount =
        juce::jmin(numMels, static_cast<int>(sourceFrame.size()));
    size_t dstIndex = frame;
    int m = 0;
    for (; m < melCount; ++m, dstIndex += modelFrames)
    {
      melScratch[dstIndex] = std::clamp(
          sourceFrame[static_cast<size_t>(m)], kMelMinClamp, kMelMaxClamp);
    }
    for (; m < numMels; ++m, dstIndex += modelFrames)
    {
      melScratch[dstIndex] = 0.0f;
    }
  }

  // Prepare f0 input: [batch=1, frames]
  f0ShapeScratch[0] = 1;
  f0ShapeScratch[1] = static_cast<int64_t>(modelFrames);

  f0Scratch.resize(modelFrames);
  for (size_t i = 0; i < modelFrames; ++i)
  {
    const float freq = f0[std::min(i, numFrames - 1)];
    f0Scratch[i] =
        (freq > 0.0f) ? std::clamp(freq, kF0MinValid, kF0MaxValid) : 0.0f;
  }

  static const auto cpuMemoryInfo =
      Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

  inputTensorScratch.clear();
  inputTensorScratch.emplace_back(Ort::Value::CreateTensor<float>(
      cpuMemoryInfo, melScratch.data(), melScratch.size(),
      melShapeScratch.data(), melShapeScratch.size()));
  inputTensorScratch.emplace_back(Ort::Value::CreateTensor<float>(
      cpuMemoryInfo, f0Scratch.data(), f0Scratch.size(),
      f0ShapeScratch.data(), f0ShapeScratch.size()));

  const auto startInfer = std::chrono::high_resolution_clock::now();

  Ort::Value *outputTensor = nullptr;
  std::vector<Ort::Value> ioBoundOutputs;
  static const Ort::RunOptions runOptions{nullptr};

  bool ranWithIoBinding = false;
  const bool canUseIoBinding =
      ioBinding && executionDevice != "CPU" &&
      inputTensorScratch.size() == inputNames.size() &&
      outputNames.size() == 1;

  if (canUseIoBinding)
  {
    try
    {
      ioBinding->ClearBoundInputs();
      ioBinding->ClearBoundOutputs();
      for (size_t i = 0; i < inputNames.size(); ++i)
      {
        ioBinding->BindInput(inputNames[i], inputTensorScratch[i]);
      }
      ioBinding->BindOutput(outputNames.front(), cpuMemoryInfo);
      onnxSession->Run(runOptions, *ioBinding);
      ioBoundOutputs = ioBinding->GetOutputValues();
      if (!ioBoundOutputs.empty())
      {
        outputTensor = &ioBoundOutputs.front();
        ranWithIoBinding = true;
      }
    }
    catch (const Ort::Exception &e)
    {
      if (verboseInferLog)
      {
        log("IO binding run failed; fallback to standard run path: " +
            std::string(e.what()));
      }
    }
  }

  if (!ranWithIoBinding)
  {
    if (outputTensorScratch.size() != outputNames.size())
    {
      outputTensorScratch.clear();
      outputTensorScratch.reserve(outputNames.size());
      for (size_t i = 0; i < outputNames.size(); ++i)
      {
        outputTensorScratch.emplace_back(nullptr);
      }
    }
    for (auto &outputValue : outputTensorScratch)
    {
      outputValue = Ort::Value{nullptr};
    }

    onnxSession->Run(runOptions, inputNames.data(),
                     inputTensorScratch.data(),
                     inputTensorScratch.size(), outputNames.data(),
                     outputTensorScratch.data(),
                     outputTensorScratch.size());

    if (!outputTensorScratch.empty())
    {
      outputTensor = &outputTensorScratch.front();
    }
  }

  const auto endInfer = std::chrono::high_resolution_clock::now();

  if (outputTensor == nullptr || !outputTensor->HasValue())
  {
    log("ONNX inference returned no output");
    return {};
  }

  auto typeInfo = outputTensor->GetTensorTypeAndShapeInfo();
  const size_t modelOutputSize = typeInfo.GetElementCount();
  // Drop the audio rendered from the padding, if any.
  const size_t outputSize =
      modelFrames > numFrames
          ? std::min(modelOutputSize, numFrames * static_cast<size_t>(hopSize))
          : modelOutputSize;

  if (verboseInferLog)
  {
    const size_t expectedSamples =
        modelFrames * static_cast<size_t>(hopSize);
    if (modelOutputSize != expectedSamples)
    {
      log("WARNING: Output length mismatch! Expected " +
          std::to_string(expectedSamples) + " samples (" +
          std::to_string(modelFrames) + " frames * " +
          std::to_string(hopSize) + " hop), but got " +
          std::to_string(modelOutputSize) + " samples");
    }
    const auto prepMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(startInfer -
                                                              startPrep)
            .count();
    const auto inferMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(endInfer -
                                                              startInfer)
            .count();
    log("  chunk prep=" + std::to_string(prepMs) +
        "ms infer=" + std::to_string(inferMs) + "ms");
  }

  if (outputSize == 0)
  {
    logError("ONNX inference returned an empty audio buffer");
    return {};
  }

  // Copy output (float32, or float16 from a half-precision export).
  std::vector<float> waveform(outputSize);
  if (typeInfo.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16)
  {
    const auto *halfData = outputTensor->GetTensorData<Ort::Float16_t>();
    for (size_t i = 0; i < outputSize; ++i)
      waveform[i] = halfData[i].ToFloat();
  }
  else
  {
    const float *outputData = outputTensor->GetTensorData<float>();
    std::copy_n(outputData, outputSize, waveform.begin());
  }

  // Validate before clamping: std::clamp lets NaN through, and NaN/Inf or an
  // all-zero result for voiced input would otherwise reach the mixer as
  // silence with no error.
  size_t nonFinite = 0;
  float peak = 0.0f;
  for (auto &sample : waveform)
  {
    if (!std::isfinite(sample))
    {
      ++nonFinite;
      sample = 0.0f;
      continue;
    }
    peak = std::max(peak, std::abs(sample));
    sample = std::clamp(sample, -1.0f, 1.0f);
  }
  if (nonFinite > 0)
  {
    logError("ONNX inference produced " + std::to_string(nonFinite) +
             " non-finite samples (" + executionDevice.toStdString() + ")");
    return {};
  }
  const bool hasVoicedInput =
      std::any_of(f0.begin(), f0.begin() + static_cast<ptrdiff_t>(numFrames),
                  [](float hz) { return hz > 0.0f; });
  if (hasVoicedInput && peak < 1.0e-6f)
  {
    logError("ONNX inference produced silent output for voiced input (" +
             executionDevice.toStdString() + ")");
    return {};
  }

  return waveform;
}
#endif

#if __APPLE__
CoreMLVocoderBackend::ComputeUnits Vocoder::resolveCoreMLComputeUnits()
{
  using Units = CoreMLVocoderBackend::ComputeUnits;

  if (collectAbandonedGpuRenderMarkers())
  {
    writeGpuCrashRecord();
    logError("Vocoder: an earlier Core ML GPU render did not finish (the "
             "process crashed); Auto will avoid the GPU on " +
             currentBuildKey().toStdString());
  }

  const auto mode = appleComputeMode.load();
  autoAvoidingGpu.store(false);
  switch (mode)
  {
  case AppleComputeMode::NeuralEngine:
    return Units::CPUAndNeuralEngine;
  case AppleComputeMode::GPU:
    return Units::CPUAndGPU;
  case AppleComputeMode::CPU:
    return Units::CPUOnly;
  case AppleComputeMode::Auto:
  default:
    break;
  }

  if (hasGpuCrashRecordForThisBuild())
  {
    autoAvoidingGpu.store(true);
    log("Vocoder: Auto uses CPU + Neural Engine after a GPU crash on this "
        "app/OS version");
    return Units::CPUAndNeuralEngine;
  }
  return Units::All;
}

bool Vocoder::loadCoreMLWithFallback(
    const juce::File &bundle, CoreMLVocoderBackend::ComputeUnits firstUnits)
{
  using Units = CoreMLVocoderBackend::ComputeUnits;
  std::vector<Units> chain{firstUnits};
  if (firstUnits != Units::CPUOnly)
    chain.push_back(Units::CPUOnly);

  for (auto units : chain)
  {
    auto backend = std::make_unique<CoreMLVocoderBackend>();
    std::string error;
    bool loadedOk = false;
    {
      GpuRenderMarker gpuMarker(unitsMayUseGpu(units));
      loadedOk = backend->load(bundle, units, error);
    }
    if (loadedOk)
    {
      coreMLBackend = std::move(backend);
      usingCoreMLModel = true;
      loaded = true;
      if (units != firstUnits)
        logError(std::string("Core ML vocoder loaded on fallback compute unit ") +
                 CoreMLVocoderBackend::toString(units));
      else
        log(std::string("Core ML vocoder loaded on ") +
            CoreMLVocoderBackend::toString(units));
      return true;
    }
    logError(error);
  }

  coreMLBackend.reset();
  usingCoreMLModel = false;
  loaded = false;
  return false;
}

std::vector<float>
Vocoder::inferCoreMLAllChunksLocked(const std::vector<std::vector<float>> &mel,
                                    const std::vector<float> &f0,
                                    size_t numFrames, size_t maxChunkFrames,
                                    const std::vector<uint8_t> &voiced)
{
  if (numFrames <= maxChunkFrames) {
    auto result = inferCoreMLChunkLocked(mel, f0, numFrames);
    if (result.empty())
      log("Core ML single-chunk inference failed at " +
          std::to_string(maxChunkFrames) + " frames");
    return result;
  }

  // Joined on unvoiced frames where it can and phase-aligned where it
  // can't (VocoderChunking.h, #39).
  size_t numChunks = 0;
  auto waveform = vocoderchunk::renderChunked(
      numFrames, maxChunkFrames, hopSize, sampleRate, f0, voiced,
      vocoderchunk::melEnergy(mel, numFrames),
      [&](size_t start, size_t end) {
        std::vector<std::vector<float>> chunkMel(
            mel.begin() + static_cast<ptrdiff_t>(start),
            mel.begin() + static_cast<ptrdiff_t>(end));
        std::vector<float> chunkF0(
            f0.begin() + static_cast<ptrdiff_t>(start),
            f0.begin() + static_cast<ptrdiff_t>(end));
        auto chunkWav = inferCoreMLChunkLocked(chunkMel, chunkF0, end - start);
        if (chunkWav.empty())
          log("Core ML chunk " + std::to_string(numChunks) +
              " inference failed at " + std::to_string(maxChunkFrames) +
              " frames");
        ++numChunks;
        return chunkWav;
      },
      [&]() { return renderCancelled(); });
  if (waveform.empty())
    return {};

  log("Core ML chunked inference: " + std::to_string(numFrames) +
      " frames -> " + std::to_string(numChunks) + " chunks (max " +
      std::to_string(maxChunkFrames) + ")");
  for (auto &sample : waveform)
    sample = std::clamp(sample, -1.0f, 1.0f);
  return waveform;
}
#endif

#if __APPLE__
std::vector<float>
Vocoder::inferCoreMLChunkLocked(const std::vector<std::vector<float>> &mel,
                                const std::vector<float> &f0,
                                size_t numFrames)
{
  // The bundled Core ML model accepts 2..2048 frames. A chunked render can
  // leave a one-frame tail, so repeat its last frame for inference and trim
  // the generated tail afterwards.
  constexpr size_t kCoreMLMinimumFrames = 2;
  const size_t inputFrames = std::max(numFrames, kCoreMLMinimumFrames);
  if (inputFrames != numFrames)
    log("Core ML input padded from " + std::to_string(numFrames) + " to " +
        std::to_string(inputFrames) + " frames");

  std::vector<float> melInput(static_cast<size_t>(numMels) * inputFrames);
  for (size_t frame = 0; frame < inputFrames; ++frame)
  {
    const auto &sourceFrame = mel[std::min(frame, numFrames - 1)];
    const int melCount =
        juce::jmin(numMels, static_cast<int>(sourceFrame.size()));
    size_t dstIndex = frame;
    int m = 0;
    for (; m < melCount; ++m, dstIndex += inputFrames)
    {
      melInput[dstIndex] = std::clamp(
          sourceFrame[static_cast<size_t>(m)], kMelMinClamp, kMelMaxClamp);
    }
    for (; m < numMels; ++m, dstIndex += inputFrames)
      melInput[dstIndex] = 0.0f;
  }

  std::vector<float> f0Input(inputFrames);
  for (size_t i = 0; i < inputFrames; ++i)
  {
    const float freq = f0[std::min(i, numFrames - 1)];
    f0Input[i] =
        (freq > 0.0f) ? std::clamp(freq, kF0MinValid, kF0MaxValid) : 0.0f;
  }

  std::string error;
  auto waveform = coreMLBackend->infer(melInput, f0Input, inputFrames, numMels,
                                       hopSize, error);
  if (waveform.empty() && !error.empty())
    logError(error);
  const size_t requestedSamples = numFrames * static_cast<size_t>(hopSize);
  if (waveform.size() > requestedSamples)
    waveform.resize(requestedSamples);
  return waveform;
}
#endif

std::vector<float>
Vocoder::inferWithPitchShift(const std::vector<std::vector<float>> &mel,
                             const std::vector<float> &f0,
                             float pitchShiftSemitones)
{
  if (pitchShiftSemitones == 0.0f)
    return infer(mel, f0);

  // Shift F0
  float ratio = std::pow(2.0f, pitchShiftSemitones / 12.0f);
  std::vector<float> shiftedF0 = f0;

  for (auto &freq : shiftedF0)
  {
    if (freq > 0.0f)
      freq *= ratio;
  }

  return infer(mel, shiftedF0);
}

void Vocoder::inferAsync(std::vector<std::vector<float>> mel,
                         std::vector<float> f0,
                         std::function<void(std::vector<float>)> callback,
                         std::shared_ptr<std::atomic<bool>> cancelFlag,
                         std::vector<uint8_t> voiced)
{
  // Check if shutting down
  if (isShuttingDown.load())
  {
    log("inferAsync: Vocoder is shutting down, skipping request");
    return;
  }

  {
    std::lock_guard<std::mutex> lock(asyncMutex);
    if (isShuttingDown.load())
      return;
    activeAsyncTasks.fetch_add(1);
    asyncQueue.emplace_back(
        AsyncTask{std::move(mel), std::move(f0), std::move(callback),
                  std::move(cancelFlag), std::move(voiced)});
    asyncCondition.notify_one();
  }
}

void Vocoder::setExecutionDevice(const juce::String &device)
{
  if (executionDevice != device)
  {
    executionDevice = device;
    log("Execution device set to: " + device.toStdString());
  }
}

void Vocoder::setExecutionDeviceId(int deviceId)
{
  if (deviceId < 0)
    deviceId = 0;
  if (executionDeviceId != deviceId)
  {
    executionDeviceId = deviceId;
    log("Execution device ID set to: " + std::to_string(deviceId));
  }
}

bool Vocoder::reloadModel()
{
  if (!modelFile.exists())
  {
    log("Cannot reload: no model file set");
    return false;
  }

  // Lock to prevent reload during inference
  std::lock_guard<std::mutex> lock(inferenceMutex);

  log("Reloading model with new settings...");

#ifdef HAVE_ONNXRUNTIME
  // Release existing session
  onnxSession.reset();
  ioBinding.reset();
  inputNames.clear();
  outputNames.clear();
  inputNameStrings.clear();
  outputNameStrings.clear();
  inputTensorScratch.clear();
  outputTensorScratch.clear();
  loaded = false;
#endif
#if __APPLE__
  coreMLBackend.reset();
  usingCoreMLModel = false;
#endif

  return loadModel(modelFile);
}

#ifdef HAVE_ONNXRUNTIME
namespace {
Ort::SessionOptions createCpuFallbackSessionOptions() {
  Ort::SessionOptions sessionOptions;
  sessionOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
  sessionOptions.EnableMemPattern();
  sessionOptions.EnableCpuMemArena();

  OnnxThreading::configure(sessionOptions,
                           OnnxThreading::defaultIntraOpThreads());
  return sessionOptions;
}
} // namespace

Ort::SessionOptions Vocoder::createSessionOptions()
{
  Ort::SessionOptions sessionOptions;

  // Enable all optimizations
  sessionOptions.SetGraphOptimizationLevel(
      GraphOptimizationLevel::ORT_ENABLE_ALL);

  // Enable memory pattern optimization
  sessionOptions.EnableMemPattern();

  // Enable CPU memory arena
  sessionOptions.EnableCpuMemArena();

  // GPU-backed providers generally run best with minimal ORT CPU thread pools.
  OnnxThreading::configure(sessionOptions,
                           executionDevice != "CPU"
                               ? 1
                               : OnnxThreading::defaultIntraOpThreads());

  log("Creating session with device: " + executionDevice.toStdString());

  // Add execution provider based on device selection
#ifdef USE_CUDA
  if (executionDevice == "CUDA")
  {
    try
    {
      OrtCUDAProviderOptions cudaOptions{};
      cudaOptions.device_id = executionDeviceId;
      sessionOptions.AppendExecutionProvider_CUDA(cudaOptions);
      log("CUDA execution provider added (device " +
          std::to_string(executionDeviceId) + ")");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add CUDA provider: " + std::string(e.what()));
      log("Falling back to CPU");
    }
  }
  else
#endif
#ifdef USE_DIRECTML
      if (executionDevice == "DirectML")
  {
    try
    {
      const OrtApi &ortApi = Ort::GetApi();
      const OrtDmlApi *ortDmlApi = nullptr;
      Ort::ThrowOnError(ortApi.GetExecutionProviderApi(
          "DML", ORT_API_VERSION, reinterpret_cast<const void **>(&ortDmlApi)));

      sessionOptions.DisableMemPattern();
      sessionOptions.SetExecutionMode(ORT_SEQUENTIAL);

      Ort::ThrowOnError(ortDmlApi->SessionOptionsAppendExecutionProvider_DML(
          sessionOptions, executionDeviceId));
      log("DirectML execution provider added (device " +
          std::to_string(executionDeviceId) + ")");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add DirectML provider: " + std::string(e.what()));
      log("Falling back to CPU");
    }
  }
  else
#endif
      if (executionDevice == "CoreML")
  {
    try
    {
      sessionOptions.AppendExecutionProvider("CoreML",
                                             {{"MLComputeUnits", "ALL"}});
      log("CoreML execution provider added");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add CoreML provider: " + std::string(e.what()));
      log("Falling back to CPU");
    }
  }
#ifdef USE_TENSORRT
  else if (executionDevice == "TensorRT")
  {
    try
    {
      OrtTensorRTProviderOptions trtOptions{};
      sessionOptions.AppendExecutionProvider_TensorRT(trtOptions);
      log("TensorRT execution provider added");
    }
    catch (const Ort::Exception &e)
    {
      log("Failed to add TensorRT provider: " + std::string(e.what()));
      log("Falling back to CPU");
    }
  }
#endif
  // CPU is the default fallback

  return sessionOptions;
}
#endif
