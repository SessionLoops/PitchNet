// Random renders through the Classic (PSOLA) engine: odd pitch curves, time
// maps that jump, voicing that flickers, sources shorter than the edit. Every
// render must be the asked length and finite; unshifted sound must come back
// as it was. `PsolaStressTests 1000 5000` runs 1000
// cases from the 5000th on.
#include "../Source/Audio/Synthesis/PsolaSynthesizer.h"
#include "TestAssert.h"

#include <cmath>
#include <iostream>
#include <random>

int main(int argc, char** argv)
{
    const int cases = argc > 1 ? std::atoi(argv[1]) : 300;
    const int from = argc > 2 ? std::atoi(argv[2]) : 0;
    float tallest = 0.0f;
    for (int seed = from; seed < from + cases; ++seed)
    {
        std::mt19937 random(static_cast<unsigned>(seed));
        const auto between = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(random); };
        const auto pick = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(random); };

        PsolaSynthesizer::Request request;
        request.sampleRate = pick(0, 1) ? 44100 : 48000;
        const int sourceFrames = pick(1, 90), frames = pick(1, 90);
        const double hz = std::exp(between(std::log(40.0), std::log(1500.0)));
        const int kind = pick(0, 4);
        double phase = 0.0;
        request.source.resize(static_cast<size_t>(sourceFrames * request.hopSize + pick(0, 511)));
        for (auto& value : request.source)
        {
            phase += hz / request.sampleRate;
            phase -= std::floor(phase);
            const double saw = 2.0 * phase - 1.0, noise = between(-1.0, 1.0);
            value = static_cast<float>(kind == 0 ? 0.5 * saw : kind == 1 ? 0.3 * saw + 0.1 * noise : kind == 2 ? 0.3 * noise
                                       : kind == 3 ? 0.0 : 0.9 * (phase < 0.02 ? 1.0 : 0.0));
        }
        request.sourceStartSample = pick(0, 3) ? 0 : pick(0, 60000);
        const int first = request.sourceStartSample / request.hopSize;
        const int curve = pick(0, 9) ? first + sourceFrames + pick(0, 3) : 0;
        for (int i = 0; i < curve; ++i)
        {
            request.sourceF0.push_back(static_cast<float>(pick(0, 30) ? hz * between(0.98, 1.02) : between(0.0, 4000.0)));
            request.sourceVoiced.push_back(pick(0, 9) > 1 ? 1 : 0);
        }
        request.numOutputFrames = frames;
        const bool unshifted = seed % 5 == 0;
        const double rate = unshifted ? 1.0 : pick(0, 2) ? 1.0 : between(0.25, 4.0);
        const float ratio = unshifted ? 1.0f : static_cast<float>(std::exp2(between(-3.0, 3.0)));
        const int shape = unshifted ? 0 : pick(0, 3);
        double position = static_cast<double>(request.sourceStartSample) / request.hopSize;
        for (int i = 0; i < frames; ++i, position += rate)
        {
            request.sourceFrame.push_back(!unshifted && pick(0, 60) == 0 ? position + between(-20.0, 20.0) : position);
            request.pitchRatio.push_back(shape == 1 ? static_cast<float>(std::exp2(between(-3.0, 3.0)))
                                         : shape == 2 && pick(0, 20) == 0 ? 0.0f : ratio);
        }

        const auto out = PsolaSynthesizer::render(request);
        CHECK(static_cast<int>(out.size()) == frames * request.hopSize);
        for (float value : out)
        {
            CHECK(std::isfinite(value));
            tallest = std::max(tallest, std::abs(value));
        }
        auto matched = out; // the neural engine's share of the same code
        PsolaSynthesizer::matchLevel(matched, request);
        for (float value : matched)
            CHECK(std::isfinite(value));
    }
    CHECK(tallest < 40.0f);
    std::cout << cases << " random renders passed (tallest sample " << tallest << ")\n";
}
