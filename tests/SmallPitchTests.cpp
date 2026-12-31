// The recording's small pitch movement reaches the curve the vocoder sings: read right from the sound, added to a moved note,
// not to a flattened one, and nothing where there is no pitch or nothing to add.
#include "../Source/Audio/Synthesis/SmallPitch.h"

#include <iostream>

namespace
{
constexpr int kRate = 44100, kHop = 512, kFrames = 300;
constexpr double kPi = 3.14159265358979323846;
int failures = 0;
void check(bool ok, const char* what, double got)
{
    if (!ok) { std::cerr << "FAILED: " << what << " (" << got << ")\n"; ++failures; }
}
double vibrato(double t) { return 30.0 * std::sin(2.0 * kPi * 5.2 * t); }
double small(double t) { return 8.0 * (std::sin(2.0 * kPi * 11.0 * t) + 0.7 * std::sin(2.0 * kPi * 17.3 * t + 1.0)); }

DspSynthesisRequest sung(double hz, double amount)
{
    DspSynthesisRequest r;
    r.sampleRate = kRate; r.hopSize = kHop; r.numOutputFrames = kFrames;
    double phase = 0.0;
    for (int i = 0; i < (kFrames + 16) * kHop; ++i)
    {
        const double t = i / static_cast<double>(kRate);
        phase += hz * std::exp2((vibrato(t) + amount * small(t)) / 1200.0) / kRate;
        double s = 0.0;
        for (int k = 1; k < 20; ++k) s += std::sin(2.0 * kPi * k * phase) / k;
        r.source.push_back(static_cast<float>(0.1 * s));
    }
    for (int i = 0; i < kFrames + 16; ++i)     // the detector: the vibrato without the small movement
    {
        r.sourceF0.push_back(static_cast<float>(hz * std::exp2(vibrato(i * kHop / static_cast<double>(kRate)) / 1200.0)));
        r.sourceVoiced.push_back(1);
    }
    for (int i = 0; i < kFrames; ++i) { r.sourceFrame.push_back(i); r.pitchRatio.push_back(1.0f); }
    return r;
}

/// rms in cents of f0 / want over the middle
double off(const std::vector<float>& f0, const std::vector<double>& want)
{
    double sum = 0.0; int n = 0;
    for (int i = 20; i < kFrames - 20; ++i, ++n) sum += std::pow(1200.0 * std::log2(f0[static_cast<size_t>(i)] / want[static_cast<size_t>(i)]), 2.0);
    return std::sqrt(sum / n);
}
}

int main()
{
    for (const double hz : { 82.0, 180.0, 440.0, 900.0 })
    {
        const auto r = sung(hz, 1.0);
        std::vector<float> moved, flat(kFrames, static_cast<float>(hz));
        std::vector<double> asSung, still, level(kFrames, hz);
        for (int i = 0; i < kFrames; ++i)
        {
            const double t = i * kHop / static_cast<double>(kRate), up = std::exp2(3.0 / 12.0);
            moved.push_back(r.sourceF0[static_cast<size_t>(i)] * static_cast<float>(up));
            still.push_back(hz * up * std::exp2(vibrato(t) / 1200.0));
            asSung.push_back(still.back() * std::exp2(small(t) / 1200.0));
        }
        const double before = off(moved, asSung);
        smallpitch::intoCurve(moved, r);
        check(off(moved, asSung) < 0.45 * before, "a moved note has the movement it was sung with", off(moved, asSung));
        smallpitch::intoCurve(flat, r);
        check(off(flat, level) < 1.0, "a flattened note stays flat", off(flat, level));

        const auto steady = sung(hz, 0.0);
        std::vector<float> same; for (double v : still) same.push_back(static_cast<float>(v));
        smallpitch::intoCurve(same, steady);
        check(off(same, still) < 1.0, "nothing is added to a voice without it", off(same, still));
    }
    auto r = sung(180.0, 1.0);
    std::fill(r.sourceVoiced.begin(), r.sourceVoiced.end(), std::uint8_t{ 0 });
    std::vector<float> f0(kFrames, 200.0f); const auto before = f0;
    smallpitch::intoCurve(f0, r);
    check(f0 == before, "a stretch without pitch is left alone", 0.0);
    std::fill(r.sourceVoiced.begin(), r.sourceVoiced.end(), std::uint8_t{ 1 });
    std::fill(r.source.begin(), r.source.end(), 0.0f);
    smallpitch::intoCurve(f0, r);
    check(f0 == before, "silence is left alone", 0.0);
    r.source.resize(10);
    smallpitch::intoCurve(f0, r);
    check(f0 == before, "a slice too short to read is left alone", 0.0);
    std::cout << (failures ? "SmallPitchTests failed\n" : "SmallPitchTests passed\n");
    return failures ? 1 : 0;
}
