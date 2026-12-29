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

/** Levels (dB) drawn to their average: what each changes by. Notes under it only come up (`quietUp` 0..1 of the way), notes over
 *  it only come down (`loudDown`), as in Melodyne's leveling macro. */
inline std::vector<float> levelChanges(const std::vector<float>& levels, float quietUp, float loudDown)
{
    double sum = 0.0;
    for (float v : levels)
        sum += v;
    const float mean = levels.empty() ? 0.0f : static_cast<float>(sum / static_cast<double>(levels.size()));
    std::vector<float> change;
    for (float v : levels)
        change.push_back((mean - v) * (v < mean ? quietUp : loudDown));
    return change;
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
    const size_t n = spans.size();
    if (n == 0)
        return out;
    // the least a note keeps, and what lies between it and the next (nothing when they are joined)
    const auto shortest = [&](size_t i) { return std::max(1, std::min(least, spans[i].end - spans[i].start)); };
    const auto joined = [&](size_t i) { return i + 1 < n && spans[i + 1].start <= spans[i].end; };
    const auto gap = [&](size_t i) {
        return joined(i) ? 0 : std::min(spans[i + 1].start - spans[i].end, spans[i].tail + spans[i + 1].lead + 1);
    };
    const int lastEnd = std::max(spans[n - 1].end, numFrames - spans[n - 1].tail);
    std::vector<int> latest(n);                              // the latest start that leaves room for all that follow
    latest[n - 1] = std::max(spans[n - 1].start, lastEnd - shortest(n - 1));
    for (size_t i = n - 1; i-- > 0;)
        latest[i] = std::max(spans[i].start, latest[i + 1] - gap(i) - shortest(i));
    for (size_t i = 0; i < n; ++i)
    {
        const int earliest = i == 0 ? std::min(spans[0].start, spans[0].lead)
                                    : out[i - 1].start + std::min(shortest(i - 1) + gap(i - 1), spans[i].start - spans[i - 1].start);
        const int wanted = spans[i].start + (spans[i].moves ? static_cast<int>(std::lround(move[i])) : 0);
        out[i].start = std::max(earliest, std::min(wanted, latest[i]));
    }
    for (size_t i = 0; i < n; ++i)
    {
        const int kept = out[i].start + spans[i].end - spans[i].start;
        out[i].end = i + 1 == n ? std::min(kept, lastEnd) : joined(i) ? out[i + 1].start : std::min(kept, out[i + 1].start - gap(i));
    }
    return out;
}
} // namespace CorrectionMacros
