#pragma once

#include "../Models/Project.h"
#include "ScaleUtils.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

/** The arithmetic of the toolbar's pitch and timing macros, for vocal notes and polyphonic takes alike. */
namespace CorrectionMacros
{
struct PitchCorrection
{
    float centre = 0.0f;       // 0..100 %: how far each note's centre goes to its target
    bool centreEdited = false;
    bool snapToScale = false;
    float drift = 0.0f;        // 0..100 %: how much of the wandering inside each note goes
    bool driftEdited = false;
};

/** Cents a scale degree (0..11 semitones above the root) lies from equal temperament. */
inline float scaleTuningCents(ScaleTuning tuning, int degree)
{
    static constexpr float just[12] = {0.0f, 11.7f, 3.9f, 15.6f, -13.7f, -2.0f, -9.8f, 2.0f, 13.7f, -15.6f, 17.6f, -11.7f};
    static constexpr float pythagorean[12] = {0.0f, -9.8f, 3.9f, -5.9f, 7.8f, -2.0f, 11.7f, 2.0f, -7.8f, 5.9f, -3.9f, 9.8f};
    static constexpr float meantone[12] = {0.0f, -24.0f, -6.8f, 10.3f, -13.7f, 3.4f, -20.5f, -3.4f, -27.4f, -10.3f, 6.8f, -17.1f};
    const size_t d = static_cast<size_t>(((degree % 12) + 12) % 12);
    switch (tuning)
    {
        case ScaleTuning::Just: return just[d];
        case ScaleTuning::Pythagorean: return pythagorean[d];
        case ScaleTuning::Meantone: return meantone[d];
        case ScaleTuning::Equal: break;
    }
    return 0.0f;
}

/** Where a note at `midi` belongs: the nearest semitone (or note of the scale) of the master tuning, in the scale's tuning. */
inline float pitchTarget(float midi, bool snapToScale, const Project& project)
{
    const int hz = project.getPitchReferenceHz();
    const float target = snapToScale
        ? ScaleUtils::snapMidiToScale(midi, project.getPreferredScaleMode(), project.getScaleRootNote(), hz)
        : ScaleUtils::snapMidiToSemitone(midi, hz);
    const int key = static_cast<int>(std::lround(target - ScaleUtils::getReferenceOffsetSemitones(hz)));
    return target + scaleTuningCents(project.getScaleTuning(), key - std::max(0, project.getScaleRootNote())) / 100.0f;
}

/** The A4 (Hz) the take was played to: what most of its sounding time agrees on; the present one when it can't tell. */
inline int detectReferenceHz(const Project& project)
{
    double x = 0.0, y = 0.0, total = 0.0;
    const auto add = [&](float midi, double weight) {
        const double turn = 2.0 * 3.14159265358979323846 * (midi - std::floor(midi));
        x += weight * std::cos(turn);
        y += weight * std::sin(turn);
        total += weight;
    };
    if (const auto take = project.getPolyphonicTake(); take && take->hasAnalysis())
    {
        for (const auto& note : take->analysis->notes)
            if (note.active)
                add(note.medianMidi(), note.numFrames());
    }
    else
        for (const auto& note : project.getNotes())
            if (!note.isRest())
                add(note.getLastNonMacroMidiNote(), note.getEndFrame() - note.getStartFrame());
    // notes spread evenly over the semitone say nothing about a tuning
    if (total <= 0.0 || std::hypot(x, y) < 0.35 * total)
        return project.getPitchReferenceHz();
    const double semitones = std::atan2(y, x) / (2.0 * 3.14159265358979323846);
    return juce::jlimit(420, 450, static_cast<int>(std::lround(440.0 * std::pow(2.0, semitones / 12.0))));
}

/** Starts drawn to a grid: what each moves by. Notes that begin within `together` seconds of one another are one stroke and
 *  move as one, so a strum keeps its spread. `starts` may be in any order. */
inline std::vector<double> quantizeStarts(const std::vector<double>& starts, const std::function<double(double)>& toGrid,
                                          double amount, double together = 0.05)
{
    std::vector<size_t> order(starts.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return starts[a] < starts[b]; });
    std::vector<double> move(starts.size(), 0.0);
    for (size_t i = 0; i < order.size();)
    {
        const double first = starts[order[i]], by = (toGrid(first) - first) * amount;
        size_t j = i;
        for (; j < order.size() && starts[order[j]] - first <= together; ++j)
            move[order[j]] = by;
        i = j;
    }
    return move;
}

/** One vocal note's place, in frames, for quantizeSpans. */
struct Span
{
    int start = 0, end = 0;
    bool moves = true;
    int lead = 0, tail = 0;    // sound with no pitch attached before a region's first note and after its last
};

/** Vocal notes' starts drawn to a grid (by `move`, frames). Joined notes stay joined, the one before stretching or shrinking;
 *  others keep their length. No note crosses another or gets shorter than `least` frames. Spans in time order. */
inline std::vector<Span> quantizeSpans(const std::vector<Span>& spans, const std::vector<double>& move, int numFrames, int least = 4)
{
    auto out = spans;
    for (size_t i = 0; i < out.size(); ++i)
    {
        const bool joined = i > 0 && spans[i].start <= spans[i - 1].end;
        int start = spans[i].start + (spans[i].moves ? static_cast<int>(std::lround(move[i])) : 0);
        if (i == 0)
            start = std::max(start, std::min(spans[0].start, spans[0].lead));
        else if (joined)
        {
            start = std::max(start, out[i - 1].start + std::min(least, spans[i].start - spans[i - 1].start));
            out[i - 1].end = start;
        }
        else
        {
            const int room = out[i - 1].tail + spans[i].lead + 1;
            const int shortest = out[i - 1].start + std::min(least, spans[i - 1].end - spans[i - 1].start);
            start = std::max(start, shortest + std::min(room, spans[i].start - spans[i - 1].end));
            out[i - 1].end = std::clamp(out[i - 1].end, shortest, std::max(shortest, start - std::min(room, spans[i].start - spans[i - 1].end)));
        }
        const bool endJoins = i + 1 < spans.size() && spans[i + 1].start <= spans[i].end;
        out[i].start = std::min(start, numFrames - spans[i].tail - least);
        // a note that is joined to the next gets its end from it; the rest take theirs along
        out[i].end = endJoins ? spans[i].end : out[i].start + std::max(least, spans[i].end - spans[i].start);
        out[i].end = std::min(out[i].end, std::max(spans[i].end, numFrames - spans[i].tail));
    }
    return out;
}
} // namespace CorrectionMacros
