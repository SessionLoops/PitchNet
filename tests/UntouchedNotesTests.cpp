// AI Resynthesis: notes nobody edited keep the recording, joined without a dip to a render whose
// harmonics have quite different phases; and a hard start the vocoder softened comes back.
#include "../Source/Audio/Synthesis/PsolaSynthesizer.h"
#include "../Source/Audio/Synthesis/UntouchedRestore.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
constexpr int kRate = 44100, kHop = 512;
constexpr double kPi = 3.14159265358979323846;
int failures = 0;
void check(bool ok, const char* what) { if (!ok) { std::cerr << "FAILED: " << what << "\n"; ++failures; } }

double powerDb(const std::vector<float>& x, int a, int n)
{
    double p = 1.0e-12; for (int i = a; i < a + n; ++i) p += x[(size_t)i] * (double)x[(size_t)i]; return 10.0 * std::log10(p / n);
}

/// One phrase, 180 Hz, with one or two notes moved up 4 semitones in the render.
void neighbours(bool two)
{
    const int frames = 240, samples = frames * kHop + 100; // the take ends inside a frame
    std::vector<float> recording((size_t)samples), render((size_t)samples), f0((size_t)frames, 180.0f);
    std::vector<std::uint8_t> edited((size_t)frames, 0), voiced((size_t)frames, 1);
    for (int f = 0; f < 5; ++f) voiced[(size_t)f] = 0;
    for (int f = 80; f < 120; ++f) edited[(size_t)f] = 1;
    if (two) for (int f = 160; f < 180; ++f) edited[(size_t)f] = 1;
    double phase = 0.3;
    for (int i = 0; i < samples; ++i)
    {
        const int f = std::min(frames - 1, i / kHop);
        phase += 180.0 * (edited[(size_t)f] ? 1.26 : 1.0) / kRate;
        double a = 0, b = 0;
        for (int h = 1; h < 20; ++h) { a += std::sin(2 * kPi * h * 180.0 * i / kRate) / h; b += std::sin(2 * kPi * h * phase + 1.3 * h * h) / h; }
        recording[(size_t)i] = (float)(voiced[(size_t)f] * 0.1 * a); render[(size_t)i] = (float)(voiced[(size_t)f] * 0.1 * b);
    }
    auto out = render;
    const auto r = untouched::restore(out, recording, edited, voiced, f0, kHop, kRate);
    check(r.rendered == 0 && r.restored == (two ? 3 : 2), "every neighbour gets the recording back");
    double low = 0, high = 0; const int period10 = kRate * 10 / 180; // ten periods
    for (int a = 8 * kHop; a + period10 < samples; a += 200) { const double d = powerDb(out, a, period10) - powerDb(recording, a, period10); low = std::min(low, d); high = std::max(high, d); }
    std::cout << (two ? "two edits" : "one edit") << ": level " << low << " to +" << high << " dB\n";
    check(low > -0.7 && high < 0.7, "no dip or bump at the joins");
    auto isRecording = [&](int first, int last) {
        for (int lag = -300; lag <= 300; ++lag) { bool same = true; for (int i = first; i < last && same; ++i) same = out[(size_t)i] == recording[(size_t)(i - lag)]; if (same) return true; }
        return false;
    };
    check(isRecording(20 * kHop, 60 * kHop), "the note before is the recording, sample for sample");
    check(isRecording(205 * kHop, frames * kHop - 400), "the note after is the recording, sample for sample");
    for (int i = 80 * kHop + 600; i < 119 * kHop - 600; ++i) if (out[(size_t)i] != render[(size_t)i]) { check(false, "the edited note is the render"); break; }
}

void hardStart()
{
    const int frames = 80, start = 40 * kHop + 100;
    PsolaSynthesizer::Request r; r.sampleRate = kRate; r.hopSize = kHop; r.numOutputFrames = frames;
    std::vector<float> render((size_t)(frames * kHop), 0.0f); r.source.assign(render.size(), 0.0f);
    for (int i = start; i < frames * kHop; ++i)
    {
        const double t = (i - start) / (double)kRate, late = std::clamp((t - 0.010) / 0.012, 0.0, 1.0);
        for (int h = 1; h < 12; ++h) { r.source[(size_t)i] += (float)(0.05 / h * std::sin(2 * kPi * 200 * h * t)); render[(size_t)i] += (float)(late * 0.05 / h * std::sin(2 * kPi * 252 * h * t + h)); }
    }
    for (int f = 0; f < frames; ++f) { r.sourceFrame.push_back(f); r.pitchRatio.push_back(1.26f); r.sourceF0.push_back(200.0f); r.sourceVoiced.push_back(f >= 40); }
    const double before = powerDb(render, start, 330) - powerDb(r.source, start, 330);
    PsolaSynthesizer::matchLevel(render, r);
    const double after = powerDb(render, start, 330) - powerDb(r.source, start, 330);
    std::cout << "hard start: " << before << " dB, then " << after << " dB\n";
    check(before < -20.0 && std::abs(after) < 3.0, "a hard start comes back");
    check(powerDb(render, start - 1000, 800) < -60.0, "nothing sounds before it");
}
}

int main()
{
    neighbours(false); neighbours(true); hardStart();
    return failures == 0 ? 0 : 1;
}
