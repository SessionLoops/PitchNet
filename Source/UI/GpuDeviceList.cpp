#include "GpuDeviceList.h"
#include "../Utils/OnnxRuntime.h"

#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#ifdef HAVE_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#endif

#ifdef _WIN32
#include <dxgi1_2.h>
#include <windows.h>
#endif

namespace
{
#ifdef _WIN32
struct DxgiAdapter
{
  juce::String name;
  SIZE_T dedicatedVideoMemory = 0;
};

// Hardware adapters in DXGI order, which is the order DirectML numbers its
// device ids in. The software rasterizer is left out; DXGI always lists it
// last, so leaving it out does not shift the ids of the others.
std::vector<DxgiAdapter> enumerateDxgiAdapters()
{
  std::vector<DxgiAdapter> adapters;
  IDXGIFactory1 *factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                reinterpret_cast<void **>(&factory))) ||
      factory == nullptr)
  {
    return adapters;
  }

  for (UINT i = 0;; ++i)
  {
    IDXGIAdapter1 *adapter = nullptr;
    const auto hr = factory->EnumAdapters1(i, &adapter);
    if (hr == DXGI_ERROR_NOT_FOUND)
      break;
    if (FAILED(hr) || adapter == nullptr)
      continue;

    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter->GetDesc1(&desc)))
    {
      if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0)
      {
        adapters.push_back({juce::String(desc.Description),
                            desc.DedicatedVideoMemory});
      }
    }
    adapter->Release();
  }

  factory->Release();
  return adapters;
}

// Adapters do not come and go while the app runs, so enumerate once.
const std::vector<DxgiAdapter> &getDxgiAdapters()
{
  static const std::vector<DxgiAdapter> adapters = enumerateDxgiAdapters();
  return adapters;
}

juce::StringArray getDxgiAdapterNames()
{
  juce::StringArray names;
  for (const auto &adapter : getDxgiAdapters())
    names.add(adapter.name);
  return names;
}

#ifdef USE_DIRECTML
// The adapter with the most dedicated video memory: the discrete GPU on a
// machine that also has integrated graphics, whichever one drives the
// display. Ties keep the earlier adapter. -1 when DXGI reported none.
int getLargestDxgiAdapterIndex()
{
  const auto &adapters = getDxgiAdapters();
  int best = -1;
  for (int i = 0; i < static_cast<int>(adapters.size()); ++i)
    if (best < 0 || adapters[(size_t)i].dedicatedVideoMemory >
                        adapters[(size_t)best].dedicatedVideoMemory)
      best = i;
  return best;
}
#endif // USE_DIRECTML
#endif

// The provider enumerators below only have a caller when ONNX Runtime is in
// the build; without it there are no execution providers to enumerate and they
// would compile to unused functions.
#ifdef HAVE_ONNXRUNTIME

juce::StringArray enumerateCudaDevices()
{
  juce::StringArray names;

#if defined(USE_CUDA) && defined(_WIN32)
  const char *cudaDllNames[] = {
      "cudart64_12.dll", // CUDA 12.x
      "cudart64_11.dll", // CUDA 11.x
      "cudart64_10.dll", // CUDA 10.x
      "cudart64.dll"     // Generic
  };

  HMODULE cudaLib = nullptr;
  for (const char *dllName : cudaDllNames)
  {
    cudaLib = LoadLibraryA(dllName);
    if (cudaLib)
      break;
  }

  if (cudaLib)
  {
    typedef int (*cudaGetDeviceCountFunc)(int *);
    typedef int (*cudaGetDevicePropertiesFunc)(void *, int);

    auto cudaGetDeviceCount =
        (cudaGetDeviceCountFunc)GetProcAddress(cudaLib, "cudaGetDeviceCount");

    if (cudaGetDeviceCount)
    {
      int deviceCount = 0;
      if (cudaGetDeviceCount(&deviceCount) == 0 && deviceCount > 0)
      {
        auto cudaGetDeviceProperties =
            (cudaGetDevicePropertiesFunc)GetProcAddress(
                cudaLib, "cudaGetDeviceProperties");

        for (int deviceId = 0; deviceId < deviceCount; ++deviceId)
        {
          juce::String deviceName = "GPU " + juce::String(deviceId);

          if (cudaGetDeviceProperties)
          {
            // cudaDeviceProp is large (~1KB) and we build without the CUDA
            // headers, so over-allocate. The name sits at the start of it.
            char propBuffer[2048];
            memset(propBuffer, 0, sizeof(propBuffer));

            if (cudaGetDeviceProperties(propBuffer, deviceId) == 0)
            {
              char *name = propBuffer;
              if (name[0] != '\0')
                deviceName = juce::String(name);
            }
          }

          names.add(deviceName + " (CUDA)");
        }
      }
    }
    FreeLibrary(cudaLib);
  }

  if (names.isEmpty())
  {
    // No CUDA runtime to ask, but DXGI still knows what hardware is present.
    for (const auto &name : getDxgiAdapterNames())
      names.add(name + " (DXGI)");
  }
#endif

  if (names.isEmpty())
    names.add("GPU 0 (CUDA)");

  return names;
}

juce::StringArray enumerateDirectMLDevices()
{
  juce::StringArray names;

#if defined(USE_DIRECTML) && defined(_WIN32)
  for (const auto &name : getDxgiAdapterNames())
    names.add(name + " (DirectML)");

  if (names.isEmpty())
  {
    // DirectML with no adapter list to go on: offer a small fixed range so a
    // machine we could not enumerate is still usable.
    for (int deviceId = 0; deviceId < 4; ++deviceId)
      names.add("GPU " + juce::String(deviceId) + " (DirectML)");
  }
#else
  // DirectML is not compiled in but the provider was reported as present.
  names.add("GPU 0 (DirectML)");
#endif

  return names;
}

#endif // HAVE_ONNXRUNTIME

juce::StringArray enumerateDevices(const juce::String &providerName)
{
#ifndef HAVE_ONNXRUNTIME
  juce::ignoreUnused(providerName);
  return {};
#else
  if (providerName == "CUDA")
    return enumerateCudaDevices();

  if (providerName == "DirectML")
    return enumerateDirectMLDevices();

  // CPU, and providers that pick their own device (CoreML, TensorRT): nothing
  // for the user to choose between.
  return {};
#endif
}

// Enumeration touches DXGI and the CUDA runtime, so do it once per provider.
// Adapters are fixed for the life of the process in every case that matters,
// and this is called from the message thread and from model reloads alike.
juce::StringArray getCachedDeviceNames(const juce::String &providerName)
{
  static std::mutex cacheMutex;
  static std::map<juce::String, juce::StringArray> cache;

  const std::lock_guard<std::mutex> lock(cacheMutex);
  const auto entry = cache.find(providerName);
  if (entry != cache.end())
    return entry->second;

  auto names = enumerateDevices(providerName);
  cache[providerName] = names;
  return names;
}
} // namespace

namespace GpuDeviceList
{
juce::StringArray getDeviceNames(const juce::String &providerName)
{
  return getCachedDeviceNames(providerName);
}

int getDefaultDeviceIndex(const juce::String &providerName)
{
  if (providerName != "DirectML")
    return 0;

#if defined(_WIN32) && defined(USE_DIRECTML)
  // DirectML's ids follow DXGI order, which puts the adapter driving the
  // primary display first. Neither first nor last is reliably the GPU to
  // compute on - with the monitor on the discrete card, last is the
  // integrated one - so pick by dedicated video memory instead.
  const int largest = getLargestDxgiAdapterIndex();
  if (largest >= 0 && largest < getCachedDeviceNames(providerName).size())
    return largest;
#endif
  return 0;
}

bool hasDeviceChoice(const juce::String &providerName)
{
  return getCachedDeviceNames(providerName).size() > 1;
}

juce::StringArray getDisplayAdapterNames()
{
#ifdef _WIN32
  return getDxgiAdapterNames();
#else
  return {};
#endif
}

bool hasGpuInference()
{
#if JUCE_MAC
  return true;
#elif JUCE_LINUX && defined(USE_CUDA) && defined(HAVE_ONNXRUNTIME)
  // A provider in the ORT package alone does not imply a usable CUDA device.
  // Probe once: CUDA initialization and provider loading can be expensive.
  static const bool available = [] {
    try
    {
      bool hasCudaProvider = false;
      for (const auto &provider : Ort::GetAvailableProviders())
        hasCudaProvider |= provider == "CUDAExecutionProvider";
      if (!hasCudaProvider)
        return false;

      // Use the stable driver API without requiring CUDA headers at build time.
      juce::DynamicLibrary driver;
      if (!driver.open("libcuda.so.1"))
        return false;
      using Init = int (*)(unsigned int);
      using GetDeviceCount = int (*)(int *);
      const auto init = reinterpret_cast<Init>(driver.getFunction("cuInit"));
      const auto getDeviceCount = reinterpret_cast<GetDeviceCount>(
          driver.getFunction("cuDeviceGetCount"));
      int deviceCount = 0;
      if (!init || !getDeviceCount || init(0) != 0 ||
          getDeviceCount(&deviceCount) != 0 || deviceCount < 1)
        return false;

      // Loading the provider also checks its CUDA/cuDNN shared dependencies.
      Ort::SessionOptions options;
      OrtCUDAProviderOptions cudaOptions{};
      cudaOptions.device_id = 0;
      options.AppendExecutionProvider_CUDA(cudaOptions);
      return true;
    }
    catch (const std::exception &e)
    {
      juce::Logger::writeToLog(juce::String("CUDA availability check failed: ") +
                               e.what());
      return false;
    }
  }();
  return available;
#elif defined(_WIN32) && defined(USE_DIRECTML) && defined(HAVE_ONNXRUNTIME)
  if (!OnnxRuntime::isAvailable())
    return false;
  try
  {
    for (const auto &provider : Ort::GetAvailableProviders())
      if (provider == "DmlExecutionProvider")
        return !getDxgiAdapterNames().isEmpty();
  }
  catch (const std::exception &)
  {
  }
  return false;
#else
  return false;
#endif
}
} // namespace GpuDeviceList
