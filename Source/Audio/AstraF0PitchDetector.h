#pragma once

#include "../JuceHeader.h"
#include <memory>
#include <vector>

#ifdef HAVE_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#endif

/**
 * AstraF0 vocal pitch detector (https://github.com/KdaiP/AstraF0, MIT).
 *
 * A 4.7 MB CPU model. tools/astraf0/export_onnx.py builds astra_f0.onnx with
 * the mel front end and the pitch decoder inside the graph, so this class only
 * resamples, windows and applies the voicing threshold:
 *   - mono audio at 16 kHz, one frame per 160 samples (10 ms), centred on
 *     sample 160 * i
 *   - long audio is processed in windows with 296 frames of context on both
 *     sides (the network's receptive field), as upstream does
 *   - a frame is voiced when its confidence > 0.06 (upstream default)
 *
 * Unlike SwiftF0 it needs no silence gate: it calls neither digital silence
 * nor hiss voiced, and a gate would drop quiet singing.
 */
class AstraF0PitchDetector
{
public:
  static constexpr int ASTRA_SAMPLE_RATE = 16000;
  static constexpr int HOP_SIZE = 160;
  static constexpr float DEFAULT_THRESHOLD = 0.06f;

  // Seconds per output frame.
  static constexpr double FRAME_TIME =
      static_cast<double>(HOP_SIZE) / static_cast<double>(ASTRA_SAMPLE_RATE);

  AstraF0PitchDetector();
  ~AstraF0PitchDetector();

  /** Load astra_f0.onnx. Always uses the CPU execution provider. */
  bool loadModel(const juce::File &modelPath);

  bool isLoaded() const { return loaded; }
  juce::String getLastError() const { return lastError; }

  /**
   * Extract F0 (Hz, 0 for unvoiced) at FRAME_TIME spacing.
   * Audio is resampled to 16 kHz internally.
   */
  std::vector<float> extractF0(const float *audio, int numSamples,
                               int sampleRate,
                               float threshold = DEFAULT_THRESHOLD);

  /** Confidence (0-1) of every frame of the last extractF0() call. */
  const std::vector<float> &getLastConfidence() const { return lastConfidence; }

private:
  bool loaded = false;
  juce::String lastError;
  std::vector<float> lastConfidence;

#ifdef HAVE_ONNXRUNTIME
  std::unique_ptr<Ort::Env> onnxEnv;
  std::unique_ptr<Ort::Session> onnxSession;
#endif
};
