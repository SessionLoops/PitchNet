// Pitch edits and note splits must not leave pitch steps at note boundaries
// (#38).
//
// A slope, drift or delta-offset change used to stop dead at the note edge,
// and a split re-centred each half's curve by a constant while the base pitch
// under it is smoothed across the split. Both left a one-frame jump of up to a
// couple of semitones, which the vocoder plays as a click.

#include "../Source/Models/Project.h"
#include "../Source/UI/PianoRoll/NoteSplitter.h"
#include "../Source/Undo/PitchUndoManager.h"
#include "../Source/Utils/Constants.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/PitchToolOperations.h"
#include "TestAssert.h"
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
constexpr int kFrames = 120;

// A sung line: holds near 57, glides to 60 around frame 60, holds, with a
// light wobble so no frame sits exactly on its note.
float sungMidi(int i)
{
    const float glide = i < 50 ? 0.0f : (i < 70 ? (i - 50) / 20.0f : 1.0f);
    return 57.0f + 3.0f * glide + 0.15f * std::sin(i * 0.5f);
}

void setUp(Project& project, const std::vector<Note>& notes)
{
    for (const auto& note : notes)
        project.addNote(note);

    auto& audio = project.getAudioData();
    audio.melSpectrogram.assign(kFrames, std::vector<float>(1, 0.0f));
    audio.voicedMask.assign(kFrames, true);
    audio.denseF0.resize(kFrames);
    for (int i = 0; i < kFrames; ++i)
        audio.denseF0[static_cast<size_t>(i)] = midiToFreq(sungMidi(i));
    audio.f0 = audio.denseF0;
    PitchCurveProcessor::rebuildCurvesFromSource(project, audio.denseF0);
}

std::vector<float> composedMidi(const Project& project)
{
    std::vector<float> midi;
    for (const float hz : project.getAudioData().f0)
        midi.push_back(freqToMidi(hz));
    return midi;
}

float largestStep(const std::vector<float>& midi, int from, int to)
{
    float largest = 0.0f;
    for (int i = std::max(1, from); i < to && i < static_cast<int>(midi.size()); ++i)
        largest = std::max(largest, std::abs(midi[static_cast<size_t>(i)]
                                             - midi[static_cast<size_t>(i - 1)]));
    return largest;
}

float largestDifferenceCents(const std::vector<float>& a, const std::vector<float>& b)
{
    float largest = 0.0f;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i)
        largest = std::max(largest, 100.0f * std::abs(a[i] - b[i]));
    return largest;
}

Note* noteStartingAt(Project& project, int frame)
{
    for (auto& note : project.getNotes())
        if (note.getStartFrame() == frame)
            return &note;
    return nullptr;
}
} // namespace

int main()
{
    // The blend itself: the edge lands on its target, the interior is kept.
    {
        std::vector<float> change(20, 2.0f);
        PitchToolOperations::blendEditEdges(change, {true, 0.0f}, {}, 4);
        CHECK(std::abs(change.front()) < 1.0e-6f);
        CHECK(std::abs(change[10] - 2.0f) < 1.0e-6f);
        CHECK(std::abs(change.back() - 2.0f) < 1.0e-6f);
        CHECK(PitchToolOperations::editMeetingPoint(0.0f, 2.0f) == 0.0f);
        CHECK(std::abs(PitchToolOperations::editMeetingPoint(1.0f, 2.0f) - 1.5f) < 1.0e-6f);
    }

    // Slopes and drift on one of two adjacent notes.
    {
        Project project;
        setUp(project, {Note(0, 60, 57.0f), Note(60, kFrames, 60.0f)});
        const auto before = composedMidi(project);
        const float unedited = largestStep(before, 1, kFrames);

        auto* first = noteStartingAt(project, 0);
        const float firstMidi = first->getMidiNote();

        for (const float slope : {2.0f, -2.0f})
        {
            // Reference: moving the whole note by the slope's height. Its
            // transition into the neighbour is the base curve's.
            first->setMidiNote(firstMidi + slope);
            PitchCurveProcessor::rebuildBaseFromNotes(project);
            const float moveStep = largestStep(composedMidi(project), 50, 70);

            // Slope as the handle applies it: the blob rises by the slope's
            // mean, which the base takes off again (PitchToolController).
            first->setTiltRight(slope);
            first->setMidiNote(firstMidi + slope / 2.0f);
            PitchCurveProcessor::rebuildBaseFromNotes(project);
            const auto after = composedMidi(project);
            const float step = largestStep(after, 50, 70);
            std::cout << "right slope " << slope << " st: largest step " << step
                      << " st (moving the note " << slope << " st: " << moveStep
                      << ", unedited " << unedited << ")\n";
            CHECK(step < moveStep + 0.1f); // was a 2-semitone jump in one frame

            // Away from the edge the slope is untouched.
            const int frame = 30;
            const float expected = slope * frame / 59.0f;
            CHECK(std::abs((after[frame] - before[frame]) - expected) < 0.02f);

            // A partial rebuild of the edited note (drag preview) composes
            // the same curve as the full rebuild, neighbour included.
            PitchCurveProcessor::rebuildBaseFromNotesForDrag(project, {first});
            CHECK(largestDifferenceCents(composedMidi(project), after) < 0.01f);
            PitchCurveProcessor::rebuildDeltaForNotes(project, {first});
            CHECK(largestDifferenceCents(composedMidi(project), after) < 0.01f);
        }
        first->setTiltRight(0.0f);
        first->setMidiNote(firstMidi);

        noteStartingAt(project, 60)->setPitchDrift(0.0f);
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        const float driftStep = largestStep(composedMidi(project), 50, 70);
        std::cout << "pitch drift 0%: largest step " << driftStep << " st\n";
        CHECK(driftStep < unedited + 0.35f);
    }

    // Splitting a note mid-glide, then merging it back, leaves the sound
    // alone - including the next note, whose base transition the split moves.
    {
        Project project;
        setUp(project, {Note(0, 100, 58.5f), Note(100, kFrames, 60.0f)});
        PitchUndoManager undo;
        NoteSplitter splitter;
        splitter.setProject(&project);
        splitter.setUndoManager(&undo);

        const auto before = composedMidi(project);
        CHECK(splitter.splitNoteAtFrame(noteStartingAt(project, 0), 60));
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        const auto split = composedMidi(project);
        const float splitCents = largestDifferenceCents(split, before);
        std::cout << "split mid-glide: composed pitch moved by up to " << splitCents
                  << " cents\n";
        CHECK(splitCents < 1.0f); // was a 2-semitone spike at the split

        // Moving the new right half is as smooth as moving a note that was
        // analysed as two notes from the start.
        noteStartingAt(project, 60)->setMidiNote(noteStartingAt(project, 60)->getMidiNote() + 2.0f);
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        const float movedStep = largestStep(composedMidi(project), 50, 70);
        float analysedStep = 0.0f;
        {
            Project analysed;
            setUp(analysed, {Note(0, 60, noteStartingAt(project, 0)->getMidiNote()),
                             Note(60, 100, noteStartingAt(project, 60)->getMidiNote() - 2.0f),
                             Note(100, kFrames, 60.0f)});
            noteStartingAt(analysed, 60)->setMidiNote(noteStartingAt(analysed, 60)->getMidiNote() + 2.0f);
            PitchCurveProcessor::rebuildBaseFromNotes(analysed);
            analysedStep = largestStep(composedMidi(analysed), 50, 70);
        }
        std::cout << "split then move +2 st: largest step " << movedStep
                  << " st (analysed as two notes: " << analysedStep << ")\n";
        CHECK(movedStep < analysedStep + 0.02f);
        noteStartingAt(project, 60)->setMidiNote(noteStartingAt(project, 60)->getMidiNote() - 2.0f);
        PitchCurveProcessor::rebuildBaseFromNotes(project);

        CHECK(splitter.mergeNotes(noteStartingAt(project, 0), noteStartingAt(project, 60)));
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        CHECK(largestDifferenceCents(composedMidi(project), before) < 1.0f);

        // Undo the merge, then the split: the neighbour comes back too.
        // (undo() reports whether resynthesis is needed, not success.)
        CHECK(undo.canUndo());
        undo.undo();
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        CHECK(largestDifferenceCents(composedMidi(project), split) < 1.0f);
        CHECK(undo.canUndo());
        undo.undo();
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        CHECK(project.getNotes().size() == 2);
        CHECK(largestDifferenceCents(composedMidi(project), before) < 0.01f);

        // Redo the split: same result as the first time.
        CHECK(undo.canRedo());
        undo.redo();
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        CHECK(largestDifferenceCents(composedMidi(project), split) < 0.01f);
    }

    // A sloped note split in two keeps its ramp: each half gets its stretch.
    {
        Project project;
        setUp(project, {Note(0, kFrames, 58.5f)});
        noteStartingAt(project, 0)->setTiltLeft(-1.0f);
        noteStartingAt(project, 0)->setTiltRight(1.5f);
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        const auto before = composedMidi(project);

        NoteSplitter splitter;
        splitter.setProject(&project);
        CHECK(splitter.splitNoteAtFrame(noteStartingAt(project, 0), 60));
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        const float cents = largestDifferenceCents(composedMidi(project), before);
        std::cout << "split sloped note: composed pitch moved by up to " << cents << " cents\n";
        // The halves' edits meet halfway between their edge frames, one frame
        // of ramp (about 2 cents here) apart.
        CHECK(cents < 3.0f);
    }

    std::cout << "PitchCurveEdgeTests passed\n";
    return 0;
}
