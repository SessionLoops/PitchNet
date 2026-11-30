// A re-rendered note is crossfaded into the existing audio at each commit
// edge. The vocoder's cycles do not line up with the recording's, so the fade
// can blend two out-of-phase copies of the same vowel: they cancel and the
// pitch wobbles - the "bumps" at the edges of an edited note in #38.
// commitphase::findAlignment delays the render so the cycles line up.

#include "../Source/Audio/Synthesis/CommitPhaseAlign.h"
#include "TestAssert.h"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace
{
constexpr int kRate = 44100;
constexpr int kFadeHalf = 512;
constexpr double kPi = 3.14159265358979323846;

// A voiced-ish tone: fundamental plus a few harmonics, optionally delayed.
std::vector<float> voice(int samples, double hz, double delaySeconds)
{
    std::vector<float> out(static_cast<size_t>(samples));
    for (int n = 0; n < samples; ++n)
    {
        const double t = n / double(kRate) - delaySeconds;
        double v = 0.0;
        for (int h = 1; h <= 5; ++h)
            v += std::sin(2.0 * kPi * hz * h * t + 0.7 * h) / h;
        out[static_cast<size_t>(n)] = static_cast<float>(0.3 * v);
    }
    return out;
}

float smoothstep(float t)
{
    t = std::min(1.0f, std::max(0.0f, t));
    return t * t * (3.0f - 2.0f * t);
}

// The commit's edge fade (render fading in at `edge`), and the worst level
// dip it causes relative to a fade between matching signals, in dB.
float worstDipAtEdge(const std::vector<float>& existing,
                     const std::vector<float>& rendered, int edge)
{
    std::vector<float> out(existing.size());
    for (size_t n = 0; n < existing.size(); ++n)
    {
        const float w = smoothstep((float(n) - (edge - kFadeHalf)) / (2.0f * kFadeHalf));
        out[n] = existing[n] + w * (rendered[n] - existing[n]);
    }
    auto rms = [](const std::vector<float>& x, int c) {
        double s = 0.0;
        for (int n = c - 200; n < c + 200; ++n)
            s += double(x[static_cast<size_t>(n)]) * x[static_cast<size_t>(n)];
        return std::sqrt(s / 400.0);
    };
    float worst = 0.0f;
    for (int c = edge - kFadeHalf + 200; c < edge + kFadeHalf - 200; c += 50)
    {
        const double expected = rms(existing, c); // both sides have this level
        worst = std::min(worst, float(20.0 * std::log10(rms(out, c) / expected)));
    }
    return worst;
}
std::vector<float> aligned(const std::vector<float>& existing,
                           const std::vector<float>& rendered, int left, int right,
                           commitphase::Alignment* out = nullptr)
{
    const int n = static_cast<int>(rendered.size());
    const auto a = commitphase::findAlignment(existing.data(), rendered.data(), n,
                                              left, right, kFadeHalf);
    if (out)
        *out = a;
    std::vector<float> result = rendered;
    commitphase::writeAligned(rendered, a, left < 0 ? 0 : left, right < 0 ? n : right,
                              0, n, result);
    return result;
}

// Fade the render out at `edge` (the right end of a commit).
float worstDipAtRightEdge(const std::vector<float>& existing,
                          const std::vector<float>& rendered, int edge)
{
    std::vector<float> flippedE(existing.rbegin(), existing.rend());
    std::vector<float> flippedR(rendered.rbegin(), rendered.rend());
    return worstDipAtEdge(flippedE, flippedR, static_cast<int>(existing.size()) - edge);
}
} // namespace

int main()
{
    const int samples = kRate;     // 1 s
    const int left = kRate / 4;    // commit edges
    const int right = 3 * kRate / 4;

    // The render is the same vowel, half a period out of phase: the fade
    // cancels. Alignment lines the cycles up again at both edges.
    for (const double hz : {110.0, 220.0, 330.0})
    {
        const auto existing = voice(samples, hz, 0.0);
        const auto rendered = voice(samples, hz, 0.5 / hz);
        commitphase::Alignment a;
        const auto fixedRender = aligned(existing, rendered, left, right, &a);
        const float before = worstDipAtEdge(existing, rendered, left);
        const float afterL = worstDipAtEdge(existing, fixedRender, left);
        const float afterR = worstDipAtRightEdge(existing, fixedRender, right);
        std::printf("%.0f Hz, render half a period out: dip %.1f dB -> %.2f / %.2f dB (delay %.0f / %.0f samples)\n",
                    hz, before, afterL, afterR, a.left, a.right);
        CHECK(before < -4.0f); // the bump: up to ~10 dB on a real take
        CHECK(afterL > -0.5f);
        CHECK(afterR > -0.5f);
        CHECK(std::abs(a.left) <= commitphase::kMaxLagSamples);
    }

    // An edited note: the render sings a little sharper than the recording
    // inside the commit, so the two edges need different delays. The render is
    // stretched across the body to meet both, by no more than 3 cents.
    {
        const int body = right - left;
        std::vector<float> existing = voice(samples, 220.0, 0.0);
        std::vector<float> rendered(samples);
        // Same vowel, 220 Hz outside the body; +12 cents (plus a phase offset)
        // across it, so the phase drifts between the edges.
        double phase = 1.3;
        for (int n = 0; n < samples; ++n)
        {
            const double hz = (n >= left && n < right) ? 220.0 * std::pow(2.0, 12.0 / 1200.0) : 220.0;
            phase += 2.0 * kPi * hz / kRate;
            double v = 0.0;
            for (int h = 1; h <= 5; ++h)
                v += std::sin(h * phase + 0.7 * h) / h;
            rendered[static_cast<size_t>(n)] = static_cast<float>(0.3 * v);
        }
        commitphase::Alignment a;
        const auto fixedRender = aligned(existing, rendered, left, right, &a);
        const double stretchCents = 1200.0 * std::log2(1.0 + std::abs(a.right - a.left) / body);
        const float beforeL = worstDipAtEdge(existing, rendered, left);
        const float beforeR = worstDipAtRightEdge(existing, rendered, right);
        const float afterL = worstDipAtEdge(existing, fixedRender, left);
        const float afterR = worstDipAtRightEdge(existing, fixedRender, right);
        std::printf("edited note: dips %.1f / %.1f dB -> %.2f / %.2f dB, stretch %.2f cents\n",
                    beforeL, beforeR, afterL, afterR, stretchCents);
        CHECK(stretchCents <= commitphase::kMaxStretchCents + 1.0e-6);
        CHECK(afterL > -1.5f);
        CHECK(afterR > -1.5f);
        CHECK(std::min(afterL, afterR) > std::min(beforeL, beforeR));
    }

    // Classic mode's case: PSOLA starts in phase with the recording, so the
    // left edge is already lined up; inside the edited note its cycles are
    // spaced differently (that is the pitch shift), so it arrives at the right
    // edge out of phase. The left edge must stay put while the right one is
    // fixed - shifting the whole render would break the edge that was fine.
    {
        std::vector<float> existing = voice(samples, 220.0, 0.0);
        std::vector<float> rendered(samples);
        double phase = 0.0;
        const double startPhase = 0.0;
        for (int n = 0; n < samples; ++n)
        {
            const double hz = (n >= left && n < right) ? 220.0 * std::pow(2.0, 18.0 / 1200.0) : 220.0;
            phase += 2.0 * kPi * hz / kRate;
            double v = 0.0;
            for (int h = 1; h <= 5; ++h)
                v += std::sin(h * (phase + startPhase) + 0.7 * h) / h;
            rendered[static_cast<size_t>(n)] = static_cast<float>(0.3 * v);
        }
        // Make the left edge exactly in phase: the reference uses the same
        // accumulated phase up to `left`.
        double refPhase = 0.0;
        for (int n = 0; n < samples; ++n)
        {
            refPhase += 2.0 * kPi * 220.0 / kRate;
            double v = 0.0;
            for (int h = 1; h <= 5; ++h)
                v += std::sin(h * refPhase + 0.7 * h) / h;
            existing[static_cast<size_t>(n)] = static_cast<float>(0.3 * v);
        }
        commitphase::Alignment a;
        const auto fixedRender = aligned(existing, rendered, left, right, &a);
        const float beforeL = worstDipAtEdge(existing, rendered, left);
        const float afterL = worstDipAtEdge(existing, fixedRender, left);
        const float beforeR = worstDipAtRightEdge(existing, rendered, right);
        const float afterR = worstDipAtRightEdge(existing, fixedRender, right);
        std::printf("left edge in phase: dips %.2f / %.1f dB -> %.2f / %.2f dB (delay %.1f / %.1f)\n",
                    beforeL, beforeR, afterL, afterR, a.left, a.right);
        CHECK(std::abs(a.left) < 1.0);   // the edge that was fine is left alone
        CHECK(afterL > -0.5f);
        CHECK(beforeR < -0.8f);   // out of phase at the right edge
        CHECK(afterR > beforeR + 0.5f);
        CHECK(afterR > -1.5f);
    }

    // Classic mode commits through to the end of the voiced run, so its right
    // edge lands in the decaying tail: still faintly periodic, but 40 dB down.
    // It must not drag the in-phase left edge out of place.
    {
        const auto existing = voice(samples, 220.0, 0.0);
        auto rendered = voice(samples, 220.0, 0.5 / 220.0);   // out of phase everywhere...
        auto quietExisting = existing;
        for (int n = right - 4 * kFadeHalf; n < samples; ++n)  // ...but the right edge is a quiet tail
        {
            quietExisting[static_cast<size_t>(n)] *= 0.01f;
            rendered[static_cast<size_t>(n)] *= 0.01f;
        }
        // The left edge is in phase in the render below; only the quiet tail is not.
        std::vector<float> render2 = quietExisting;
        for (int n = right - 4 * kFadeHalf; n < samples; ++n)
            render2[static_cast<size_t>(n)] = rendered[static_cast<size_t>(n)];
        const auto a = commitphase::findAlignment(quietExisting.data(), render2.data(),
                                                  samples, left, right, kFadeHalf);
        std::printf("quiet right edge: delay %.1f / %.1f\n", a.left, a.right);
        CHECK(a.isIdentity());
    }

    // Already aligned: nothing moves.
    {
        const auto existing = voice(samples, 220.0, 0.0);
        CHECK(commitphase::findAlignment(existing.data(), existing.data(),
                                         samples, left, right, kFadeHalf).isIdentity());
    }

    // Noise (a breath or consonant at the edge) has nothing to line up.
    {
        std::mt19937 rng(38);
        std::normal_distribution<float> noise(0.0f, 0.1f);
        std::vector<float> a(samples), b(samples);
        for (int n = 0; n < samples; ++n)
        {
            a[static_cast<size_t>(n)] = noise(rng);
            b[static_cast<size_t>(n)] = noise(rng);
        }
        CHECK(commitphase::findAlignment(a.data(), b.data(), samples, left,
                                         right, kFadeHalf).isIdentity());
    }

    // Only one edge fades (a commit at the start of the take): the whole render
    // is shifted to meet it.
    {
        const auto existing = voice(samples, 220.0, 0.0);
        const auto rendered = voice(samples, 220.0, 0.5 / 220.0);
        commitphase::Alignment a;
        const auto fixedRender = aligned(existing, rendered, -1, right, &a);
        CHECK(a.left == a.right);
        CHECK(worstDipAtRightEdge(existing, fixedRender, right) > -0.5f);
        CHECK(commitphase::findAlignment(existing.data(), rendered.data(),
                                         samples, -1, -1, kFadeHalf).isIdentity());
    }

    std::printf("CommitPhaseAlignTests passed\n");
    return 0;
}
