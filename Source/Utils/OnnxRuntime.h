#pragma once

#include "../JuceHeader.h"

#include <mutex>

/**
 * Initialises the ONNX Runtime C++ API for this plug-in instance.
 *
 * On macOS a host may already have a different ONNX Runtime loaded, and Windows
 * has its own, often older, copy in System32. This resolves the API entry point
 * from PitchNet's bundled copy explicitly, so neither can be picked up instead.
 */
namespace OnnxRuntime
{
bool initialise(juce::String *errorMessage = nullptr);

// False when the bundled runtime could not be loaded. No Ort:: object may be
// created then: the API pointer behind them all is null.
inline bool isAvailable() { return initialise(); }

// ONNX Runtime DirectML 1.18/1.19 can crash inside the GPU driver when
// sessions are created concurrently. Every DirectML session creation (pitch
// detectors and vocoder) must hold this lock.
inline std::mutex &getDirectMLSessionMutex()
{
  static std::mutex mutex;
  return mutex;
}
}
