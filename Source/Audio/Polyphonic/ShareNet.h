#pragma once

#include "PolyEngine.h"

#include <filesystem>
#include <memory>
#include <string>

namespace polyphonic
{

/**
 * Learned shares for the sound model (Params::refiner). Where two notes' partials meet, the harmonic model has to
 * guess how loud each one is from a few seconds' average; ShareNet looks at the note's whole pattern of partials
 * over time, beside what the other notes are modelled to have there, and says how much of each bin is the note's.
 * Trained by tools/polyphonic/research/train_sharenet.py on recorded instruments with known stems.
 *
 * Needs ONNX Runtime (HAVE_ONNXRUNTIME). Safe to use from several threads at once, as the sound model does.
 */
class ShareNet
{
public:
    /** Null when it cannot be loaded (`error` says why); otherwise a refiner that keeps the model alive. */
    static std::shared_ptr<const ShareRefiner> load(const std::filesystem::path& model, std::string* error = nullptr);

    /** The network's input for a patch, [kChannels][frames][harmonics]; exposed for training. */
    static constexpr int kChannels = 4 * SharePatch::kWidth + 6;
    static std::vector<float> features(const SharePatch& patch);
};

} // namespace polyphonic
