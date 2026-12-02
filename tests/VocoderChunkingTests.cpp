// A long vocoder render is made in chunks, and each chunk starts its harmonic
// oscillator at its own phase. Joining two chunks inside a vowel with a plain
// crossfade blended two out-of-phase copies of it: a 3-8 dB dip (#39).
// vocoderchunk::renderChunked puts joins on unvoiced frames where it can and
// lines the chunks up in phase where it can't.

#include "../Source/Audio/VocoderChunking.h"
#include "TestAssert.h"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace
{
constexpr int kRate = 44100;
constexpr int kHop = 512;
constexpr double kPi = 3.14159265358979323846;

// Stand-in for the vocoder: a harmonic tone on voiced frames and noise on
// unvoiced ones, each chunk starting at its own random phase.
struct FakeVocoder
{
    const std::vector<float> &f0;
    const std::vector<uint8_t> &voiced;
    std::mt19937 rng = std::mt19937{7};
    std::vector<std::pair<size_t, size_t>> calls = {};

    std::vector<float> operator()(size_t start, size_t end)
    {
        calls.emplace_back(start, end);
        std::uniform_real_distribution<double> phaseDist(0.0, 2.0 * kPi);
        std::normal_distribution<double> noise(0.0, 0.02);
        double phase = phaseDist(rng);
        std::vector<float> out((end - start) * kHop);
        for (size_t n = 0; n < out.size(); ++n)
        {
            const size_t frame = start + n / kHop;
            phase += 2.0 * kPi * f0[frame] / kRate;
            double v = 0.0;
            if (voiced[frame])
                for (int h = 1; h <= 5; ++h)
                    v += std::sin(h * phase + 0.7 * h) / h;
            else
                v = noise(rng) * 10.0;
            out[n] = static_cast<float>(0.3 * v);
        }
        return out;
    }
};

// Over four periods of 180 Hz, so the level does not depend on phase.
double rms(const std::vector<float> &x, size_t centre, size_t half = 490)
{
    double sum = 0.0;
    for (size_t i = centre - half; i < centre + half; ++i)
        sum += double(x[i]) * x[i];
    return std::sqrt(sum / (2 * half));
}

// Worst level of `out` against a single-chunk render's level, over voiced
// frames away from the edges.
double worstVoicedDipDb(const std::vector<float> &out,
                        const std::vector<uint8_t> &voiced)
{
    std::vector<float> f0Flat(voiced.size(), 180.0f);
    FakeVocoder whole{f0Flat, voiced};
    const auto reference = whole(0, voiced.size());
    double worst = 0.0;
    for (size_t c = 4 * kHop; c + 4 * kHop < out.size(); c += 110)
    {
        const size_t frame = c / kHop;
        if (!voiced[frame - 2] || !voiced[frame + 2])
            continue;
        worst = std::min(worst, 20.0 * std::log10(rms(out, c) / rms(reference, c)));
    }
    return worst;
}

void sustainedVowelJoinsDoNotDip()
{
    const size_t frames = 400;
    std::vector<float> f0(frames, 180.0f);
    std::vector<uint8_t> voiced(frames, 1);
    FakeVocoder vocoder{f0, voiced};
    const auto out = vocoderchunk::renderChunked(
        frames, 96, kHop, kRate, f0, voiced, {},
        [&](size_t s, size_t e) { return vocoder(s, e); });
    CHECK(out.size() == frames * kHop);
    CHECK(vocoder.calls.size() > 3);
    const double dip = worstVoicedDipDb(out, voiced);
    std::printf("sustained vowel, 96-frame chunks: worst level %.2f dB\n", dip);
    CHECK(dip > -0.5);
}

void joinsLandOnUnvoicedFrames()
{
    const size_t frames = 400;
    std::vector<float> f0(frames, 200.0f);
    std::vector<uint8_t> voiced(frames, 1);
    for (size_t i = 70; i < 76; ++i) voiced[i] = 0;   // a consonant
    for (size_t i = 150; i < 158; ++i) voiced[i] = 0; // a breath
    FakeVocoder vocoder{f0, voiced};
    const auto out = vocoderchunk::renderChunked(
        frames, 96, kHop, kRate, f0, voiced, {},
        [&](size_t s, size_t e) { return vocoder(s, e); });
    CHECK(out.size() == frames * kHop);
    // The second chunk starts kLeadFrames before the first join.
    const size_t firstJoin = vocoder.calls[1].first + vocoderchunk::kLeadFrames;
    const size_t secondJoin = vocoder.calls[2].first + vocoderchunk::kLeadFrames;
    std::printf("joins at frames %zu and %zu\n", firstJoin, secondJoin);
    CHECK(firstJoin >= 70 && firstJoin < 76);
    CHECK(secondJoin >= 150 && secondJoin < 158);
}

void shortInputRendersOnce()
{
    std::vector<float> f0(50, 180.0f);
    std::vector<uint8_t> voiced(50, 1);
    FakeVocoder vocoder{f0, voiced};
    const auto out = vocoderchunk::renderChunked(
        50, 96, kHop, kRate, f0, voiced, {},
        [&](size_t s, size_t e) { return vocoder(s, e); });
    CHECK(out.size() == 50 * kHop);
    CHECK(vocoder.calls.size() == 1);
}

void failedChunkFailsTheRender()
{
    std::vector<float> f0(300, 180.0f);
    std::vector<uint8_t> voiced(300, 1);
    FakeVocoder vocoder{f0, voiced};
    int count = 0;
    const auto out = vocoderchunk::renderChunked(
        300, 96, kHop, kRate, f0, voiced, {},
        [&](size_t s, size_t e) {
            return ++count == 2 ? std::vector<float>{} : vocoder(s, e);
        });
    CHECK(out.empty());
}

void quietestFrameWithoutHint()
{
    // No voiced hint: the join goes to the quietest frame in the window.
    std::vector<float> energy(200, 1.0f);
    energy[80] = -5.0f;
    const size_t join = vocoderchunk::chooseJoinFrame(0, 96, 96, {}, energy);
    CHECK(join == 80);
}
} // namespace

int main()
{
    sustainedVowelJoinsDoNotDip();
    joinsLandOnUnvoicedFrames();
    shortInputRendersOnce();
    failedChunkFailsTheRender();
    quietestFrameWithoutHint();
    std::printf("VocoderChunkingTests passed\n");
    return 0;
}
