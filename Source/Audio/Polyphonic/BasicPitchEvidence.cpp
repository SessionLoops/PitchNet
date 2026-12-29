// Polyphonic engine - Basic Pitch note evidence (ONNX Runtime). Port of basic_pitch.inference's windowing:
// 2 s windows, 30 overlapping frames, half of the overlap dropped on each side when unwrapping.

#include "BasicPitchEvidence.h"

#include <algorithm>
#include <cmath>
#include <thread>

#ifdef HAVE_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#include "../../Utils/OnnxThreading.h"
#endif

namespace polyphonic
{

struct BasicPitchEvidence::Impl
{
#ifdef HAVE_ONNXRUNTIME
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    bool noteNet = false;              // NoteNet (audio -> note, onset) rather than Basic Pitch
#endif
};

BasicPitchEvidence::BasicPitchEvidence() : impl(std::make_unique<Impl>()) {}
BasicPitchEvidence::~BasicPitchEvidence() = default;

bool BasicPitchEvidence::isLoaded() const
{
#ifdef HAVE_ONNXRUNTIME
    return impl->session != nullptr;
#else
    return false;
#endif
}

bool BasicPitchEvidence::load(const std::filesystem::path& modelPath)
{
    error.clear();
#ifdef HAVE_ONNXRUNTIME
    try
    {
        impl->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "PitchNet-BasicPitch");
        Ort::SessionOptions options;
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        // Half the cores (at least two, at most eight): it runs alongside the
        // analysis, which takes the other half meanwhile.
        // NoteNet is most of an analysis's wait: every fast core but one.
        const bool large = std::filesystem::file_size(modelPath) > 1000000;
        OnnxThreading::configure(options, large ? OnnxThreading::fastCores(OnnxThreading::defaultIntraOpThreads()) : OnnxThreading::defaultIntraOpThreads());
        impl->session = std::make_unique<Ort::Session>(*impl->env, modelPath.c_str(), options);
        Ort::AllocatorWithDefaultOptions allocator;
        impl->noteNet = std::string(impl->session->GetInputNameAllocated(0, allocator).get()) == "audio";
        return true;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        impl->session.reset();
        return false;
    }
#else
    (void) modelPath;
    error = "ONNX Runtime is not available";
    return false;
#endif
}

std::vector<float> BasicPitchEvidence::resample(const float* x, int numSamples, double fromRate, double toRate)
{
    if (numSamples <= 0 || fromRate <= 0 || toRate <= 0)
        return {};
    if (fromRate == toRate)
        return std::vector<float>(x, x + numSamples);
    constexpr double pi = 3.14159265358979323846;
    const double ratio = toRate / fromRate;
    const double fc = 0.5 * std::min(1.0, ratio) * 0.94;       // cutoff, cycles per input sample
    const int zeroCrossings = 24;
    const double half = zeroCrossings / (2.0 * fc);            // kernel half length, input samples
    const int phases = 1024;
    const int taps = static_cast<int>(std::ceil(half));
    // kernel table over [0, half] at `phases` points per input sample
    const double beta = 8.6;
    auto bessel0 = [](double v) {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 50; ++k)
        {
            term *= (v / (2.0 * k)) * (v / (2.0 * k));
            sum += term;
            if (term < 1e-12 * sum)
                break;
        }
        return sum;
    };
    const double i0b = bessel0(beta);
    std::vector<float> table(static_cast<size_t>((taps + 1) * phases + 2), 0.0f);
    for (size_t i = 0; i < table.size(); ++i)
    {
        const double d = static_cast<double>(i) / phases;
        if (d > half)
            break;
        const double r = d / half;
        const double win = bessel0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
        const double arg = 2.0 * fc * d;
        const double sinc = arg == 0.0 ? 1.0 : std::sin(pi * arg) / (pi * arg);
        table[i] = static_cast<float>(2.0 * fc * sinc * win);
    }
    auto kernel = [&](double d) {
        d = std::fabs(d) * phases;
        const size_t i = static_cast<size_t>(d);
        if (i + 1 >= table.size())
            return 0.0f;
        const float u = static_cast<float>(d - static_cast<double>(i));
        return table[i] * (1.0f - u) + table[i + 1] * u;
    };
    const int outLen = static_cast<int>(std::ceil(numSamples * ratio));
    std::vector<float> y(static_cast<size_t>(outLen));
    if (const double every = fromRate / toRate; every == std::floor(every))
    {
        // a whole step (44.1 to 22.05 kHz): the same taps for every sample
        const int step = static_cast<int>(every);
        std::vector<float> h(static_cast<size_t>(2 * taps + 2));       // k = t - taps .. t + taps + 1
        for (int i = 0; i < static_cast<int>(h.size()); ++i)
            h[static_cast<size_t>(i)] = kernel(taps - i);
        const int n = static_cast<int>(h.size());
        for (int j = 0; j < outLen; ++j)
        {
            const int from = j * step - taps, lo = std::max(0, -from), hi = std::min(n, numSamples - from);
            double sum[4] = {};
            int i = lo;
            for (; i + 4 <= hi; i += 4)
                for (int v = 0; v < 4; ++v)
                    sum[v] += static_cast<double>(x[from + i + v]) * h[static_cast<size_t>(i + v)];
            for (; i < hi; ++i)
                sum[0] += static_cast<double>(x[from + i]) * h[static_cast<size_t>(i)];
            y[static_cast<size_t>(j)] = static_cast<float>(sum[0] + sum[1] + sum[2] + sum[3]);
        }
        return y;
    }
    for (int j = 0; j < outLen; ++j)
    {
        const double t = j / ratio;
        const int k0 = static_cast<int>(std::floor(t)) - taps, k1 = static_cast<int>(std::floor(t)) + taps + 1;
        double s = 0.0;
        for (int k = std::max(0, k0); k <= std::min(numSamples - 1, k1); ++k)
            s += static_cast<double>(x[k]) * kernel(t - k);
        y[static_cast<size_t>(j)] = static_cast<float>(s);
    }
    return y;
}

std::vector<float> BasicPitchEvidence::frameTimesForSamples(int numSamples)
{
    std::vector<float> times;
    if (numSamples <= 0)
        return times;
    constexpr int winHop = kWindowSamples - kOverlapFrames * kHop;
    constexpr int keep = kWindowFrames - kOverlapFrames;
    // The left padding and the discarded left overlap are both 15 hops, so they cancel.
    // A window advances 36164 samples, not 142 * 256: timestamp each retained frame
    // from its own window rather than assuming an integer frame rate after concatenation.
    for (int64_t start = 0; start < numSamples; start += winHop)
        for (int j = 0; j < keep; ++j)
        {
            const int64_t sample = start + static_cast<int64_t>(j) * kHop;
            if (sample >= numSamples)
                break;
            times.push_back(static_cast<float>(static_cast<double>(sample) / kSampleRate));
        }
    return times;
}

NoteEvidence BasicPitchEvidence::compute(const float* mono, int numSamples, double sampleRate, const std::atomic<bool>* cancel)
{
    error.clear();
    NoteEvidence ev;
#ifdef HAVE_ONNXRUNTIME
    if (!impl->session || mono == nullptr || numSamples <= 0)
        return ev;
    try
    {
        auto audio = resample(mono, numSamples, sampleRate, kSampleRate);
        const int nOrig = static_cast<int>(audio.size());
        const int overlap = kOverlapFrames * kHop;
        audio.insert(audio.begin(), static_cast<size_t>(overlap / 2), 0.0f);
        const int winHop = kWindowSamples - overlap;
        std::vector<int> starts;
        for (int i = 0; i < nOrig; i += winHop)
            starts.push_back(i);
        const int keep = kWindowFrames - kOverlapFrames;        // frames kept per window
        std::vector<float> note, onset;
        note.reserve(static_cast<size_t>(starts.size()) * keep * 88);

        const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const char* inputNames[] = {impl->noteNet ? "audio" : "serving_default_input_2:0"};
        const char* outputNames[] = {impl->noteNet ? "note" : "StatefulPartitionedCall:1", "onset"};   // Basic Pitch's onsets are not used
        const size_t numOutputs = impl->noteNet ? 2 : 1;
        constexpr int batch = 8;
        std::vector<float> input;
        for (size_t w0 = 0; w0 < starts.size(); w0 += batch)
        {
            if (cancel && cancel->load())
                return {};
            const int nb = static_cast<int>(std::min<size_t>(batch, starts.size() - w0));
            input.assign(static_cast<size_t>(nb) * kWindowSamples, 0.0f);
            for (int b = 0; b < nb; ++b)
            {
                const int s = starts[w0 + static_cast<size_t>(b)];
                const int n = std::min(kWindowSamples, static_cast<int>(audio.size()) - s);
                std::copy(audio.begin() + s, audio.begin() + s + n, input.begin() + static_cast<std::ptrdiff_t>(b) * kWindowSamples);
            }
            const int64_t shape[] = {nb, kWindowSamples, 1};
            auto tensor = Ort::Value::CreateTensor<float>(memory, input.data(), input.size(), shape, 3);
            auto outputs = impl->session->Run(Ort::RunOptions{nullptr}, inputNames, &tensor, 1, outputNames, numOutputs);
            const size_t expected = static_cast<size_t>(nb) * kWindowFrames * 88;
            if (outputs.size() != numOutputs || outputs[0].GetTensorTypeAndShapeInfo().GetElementCount() != expected
                || (impl->noteNet && outputs[1].GetTensorTypeAndShapeInfo().GetElementCount() != expected))
            {
                error = "unexpected output shape";
                return {};
            }
            const float* yn = outputs[0].GetTensorData<float>();
            const float* yo = impl->noteNet ? outputs[1].GetTensorData<float>() : nullptr;
            for (int b = 0; b < nb; ++b)
                for (int f = kOverlapFrames / 2; f < kWindowFrames - kOverlapFrames / 2; ++f)
                {
                    const size_t off = (static_cast<size_t>(b) * kWindowFrames + static_cast<size_t>(f)) * 88;
                    note.insert(note.end(), yn + off, yn + off + 88);
                    if (yo != nullptr)
                        onset.insert(onset.end(), yo + off, yo + off + 88);
                }
        }
        ev.frameTimes = frameTimesForSamples(nOrig);
        note.resize(ev.frameTimes.size() * 88);
        ev.note = std::move(note);
        if (!onset.empty())
        {
            onset.resize(ev.note.size());
            ev.onset = std::move(onset);
        }
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return {};
    }
#else
    (void) mono;
    (void) numSamples;
    (void) sampleRate;
    (void) cancel;
    error = "ONNX Runtime is not available";
#endif
    return ev;
}

} // namespace polyphonic
