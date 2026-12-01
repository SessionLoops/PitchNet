// Where a note's blob goes after a pitch curve is drawn over it (#38).
//
// The blob's pitch comes from the note detector. Re-centring it on the plain
// mean of the curve dropped a note whose curve falls away at the end as soon
// as a drawing touched it - even a single point placed at the pitch the curve
// already had.

#include "../Source/Utils/DrawnNoteCentre.h"
#include "TestAssert.h"
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
constexpr int kFrames = 100;
constexpr int kStart = 20;
constexpr int kEnd = 80;

// Holds 61 for most of the note, then falls away to 58 over the last fifth.
std::vector<float> fallingNote()
{
    std::vector<float> curve(kFrames, 61.0f);
    for (int i = 68; i < kEnd; ++i)
        curve[static_cast<size_t>(i)] = 61.0f - 3.0f * static_cast<float>(i - 68) / 11.0f;
    return curve;
}

double meanOver(const std::vector<float>& curve)
{
    double sum = 0.0;
    for (int i = kStart; i < kEnd; ++i)
        sum += curve[static_cast<size_t>(i)];
    return sum / (kEnd - kStart);
}
} // namespace

int main()
{
    const auto before = fallingNote();
    const float detected = 61.0f;  // the detector hears the held part
    const std::vector<bool> allVoiced;

    // One point drawn at the pitch already there: the curve is unchanged, so
    // the blob must not move. Re-centring on the mean dropped it.
    {
        auto drawn = before;
        drawn[50] = before[50];
        const float centre = drawnNoteCentre(detected, before, drawn, allVoiced, kStart, kEnd);
        std::printf("unchanged curve: %.3f (detector %.3f, plain mean %.3f)\n",
                    centre, detected, meanOver(before));
        CHECK(std::abs(centre - detected) < 1.0e-5f);
        CHECK(meanOver(before) < detected - 0.2);  // the old behaviour's drop
    }

    // A single point moved slightly: the blob barely moves.
    {
        auto drawn = before;
        drawn[50] += 0.5f;
        const float centre = drawnNoteCentre(detected, before, drawn, allVoiced, kStart, kEnd);
        std::printf("one point +0.5 st: %.3f\n", centre);
        CHECK(std::abs(centre - detected) < 0.05f);
    }

    // The whole note redrawn flat: the blob sits on what was drawn.
    {
        std::vector<float> drawn = before;
        for (int i = kStart; i < kEnd; ++i)
            drawn[static_cast<size_t>(i)] = 62.0f;
        const float centre = drawnNoteCentre(detected, before, drawn, allVoiced, kStart, kEnd);
        std::printf("whole note redrawn at 62: %.3f\n", centre);
        CHECK(std::abs(centre - 62.0f) < 1.0e-5f);
    }

    // Half the note redrawn flat at 62: in between, and closer to the drawing
    // than the untouched note was.
    {
        auto drawn = before;
        for (int i = kStart; i < 50; ++i)
            drawn[static_cast<size_t>(i)] = 62.0f;
        const float centre = drawnNoteCentre(detected, before, drawn, allVoiced, kStart, kEnd);
        std::printf("half redrawn at 62: %.3f\n", centre);
        CHECK(centre > detected && centre < 62.0f);
    }

    // Only voiced frames count; a note with none keeps its pitch.
    {
        auto drawn = before;
        for (int i = kStart; i < kEnd; ++i)
            drawn[static_cast<size_t>(i)] = 40.0f;
        std::vector<bool> unvoiced(kFrames, false);
        CHECK(drawnNoteCentre(detected, before, drawn, unvoiced, kStart, kEnd) == detected);
    }

    std::printf("DrawnNoteCentreTests passed\n");
    return 0;
}
