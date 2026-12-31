// Polyphonic engine - ShareNet (ONNX Runtime): how much of each bin around a note's partials is the note's.

#include "ShareNet.h"

#include <algorithm>
#include <cmath>

#ifdef HAVE_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#endif

namespace polyphonic
{

std::vector<float> ShareNet::features(const SharePatch& s)
{
    constexpr int W = SharePatch::kWidth;
    const size_t grid = static_cast<size_t>(s.frames) * static_cast<size_t>(s.harmonics);
    std::vector<float> x(grid * kChannels, 0.0f);
    float top = 1e-9f;
    for (float v : s.mix)
        top = std::max(top, v);
    auto ratio = [](float a, float b) { return std::clamp(std::log((a + 1e-9f) / (b + 1e-9f)), -8.0f, 4.0f) * 0.25f; };
    for (size_t g = 0; g < grid; ++g)
    {
        for (int o = 0; o < W; ++o)
        {
            const size_t i = g * W + static_cast<size_t>(o);
            const bool there = s.mix[i] >= 0.0f;
            const float mix = there ? s.mix[i] : 0.0f;
            const size_t c = static_cast<size_t>(o);
            x[c * grid + g] = there ? ratio(s.self[i], mix) : -2.0f;
            x[(c + W) * grid + g] = there ? ratio(s.others[i], mix) : -2.0f;
            x[(c + 2 * W) * grid + g] = there ? ratio(s.noise[i], mix) : -2.0f;
            x[(c + 3 * W) * grid + g] = there ? ratio(mix, top) : -2.0f;
        }
        const int t = s.firstFrame + static_cast<int>(g / static_cast<size_t>(s.harmonics)), h = static_cast<int>(g % static_cast<size_t>(s.harmonics));
        const size_t c = 4 * W;
        x[c * grid + g] = s.offset[g];
        x[(c + 1) * grid + g] = static_cast<float>(h) / 40.0f;
        x[(c + 2) * grid + g] = 1.0f / static_cast<float>(1 + h);
        x[(c + 3) * grid + g] = (s.midi - 60.0f) / 24.0f;
        x[(c + 4) * grid + g] = std::clamp(static_cast<float>(t - s.startFrame) / 12.0f, -1.0f, 1.0f);
        x[(c + 5) * grid + g] = std::clamp(static_cast<float>(s.endFrame - t) / 12.0f, -1.0f, 1.0f);
    }
    return x;
}

std::shared_ptr<const ShareRefiner> ShareNet::load(const std::filesystem::path& path, std::string* error)
{
#ifdef HAVE_ONNXRUNTIME
    struct Model
    {
        Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "PitchNet-ShareNet"};
        std::unique_ptr<Ort::Session> session;
    };
    try
    {
        auto model = std::make_shared<Model>();
        Ort::SessionOptions options;
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.DisableCpuMemArena();
        options.SetIntraOpNumThreads(1);      // the sound model already solves its blocks on all cores
        model->session = std::make_unique<Ort::Session>(model->env, path.c_str(), options);
        return std::make_shared<const ShareRefiner>([model](const SharePatch& patch, std::vector<float>& share) {
            constexpr int W = SharePatch::kWidth;
            try
            {
                auto x = features(patch);
                const int64_t shape[] = {1, kChannels, patch.frames, patch.harmonics};
                const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
                auto in = Ort::Value::CreateTensor<float>(memory, x.data(), x.size(), shape, 4);
                const char* inputs[] = {"patch"};
                const char* outputs[] = {"share"};
                auto out = model->session->Run(Ort::RunOptions{nullptr}, inputs, &in, 1, outputs, 1);
                if (out.size() != 1 || out[0].GetTensorTypeAndShapeInfo().GetElementCount() != patch.cells())
                    return false;
                const float* y = out[0].GetTensorData<float>();
                const size_t grid = static_cast<size_t>(patch.frames) * static_cast<size_t>(patch.harmonics);
                share.resize(patch.cells());
                for (size_t g = 0; g < grid; ++g)
                    for (int o = 0; o < W; ++o)
                        share[g * W + static_cast<size_t>(o)] = y[static_cast<size_t>(o) * grid + g];
                return true;
            }
            catch (const std::exception&)
            {
                return false;                  // the model's own shares stand
            }
        });
    }
    catch (const std::exception& e)
    {
        if (error != nullptr)
            *error = e.what();
        return {};
    }
#else
    (void) path;
    if (error != nullptr)
        *error = "ONNX Runtime is not available";
    return {};
#endif
}

} // namespace polyphonic
