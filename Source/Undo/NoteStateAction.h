#pragma once

#include "NoteRef.h"
#include "UndoableAction.h"
#include "../Models/Project.h"
#include "../Utils/PitchCurveProcessor.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

/** Everything about a vocal note's pitch and voice that can be edited; not its
 *  level or its timing, which have actions of their own. */
struct NoteState
{
    float midi = 0.0f;
    float uncorrectedMidi = 0.0f;    // Note::getLastNonMacroMidiNote
    float correctionStrength = 0.0f; // Note::getMacroPitchCenter
    float pitchOffset = 0.0f;
    float slopeLeft = 0.0f;
    float slopeRight = 0.0f;
    float vibrato = 1.0f;
    float drift = 1.0f;
    int smoothLeftFrames = 0;
    int smoothRightFrames = 0;
    float formant = 0.0f;
    float deltaScale = 1.0f;
    float deltaOffset = 0.0f;
    std::vector<float> drawnCurve; // Note::getBakedDeltaPitch

    static NoteState capture(const Note& note)
    {
        NoteState s;
        s.midi = note.getMidiNote();
        s.uncorrectedMidi = note.getLastNonMacroMidiNote();
        s.correctionStrength = note.getMacroPitchCenter();
        s.pitchOffset = note.getPitchOffset();
        s.slopeLeft = note.getTiltLeft();
        s.slopeRight = note.getTiltRight();
        s.vibrato = note.getVibrato();
        s.drift = note.getPitchDrift();
        s.smoothLeftFrames = note.getSmoothLeftFrames();
        s.smoothRightFrames = note.getSmoothRightFrames();
        s.formant = note.getFormantShift();
        s.deltaScale = note.getDeltaScale();
        s.deltaOffset = note.getDeltaOffset();
        s.drawnCurve = note.getBakedDeltaPitch();
        return s;
    }

    /** A new pitch set by hand: what Correct Pitch starts from the next time. */
    void setMidi(float value)
    {
        midi = value;
        uncorrectedMidi = value;
        correctionStrength = 0.0f;
    }

    /** The slopes move a note by their mean, as their handles do. */
    void setSlopes(float left, float right)
    {
        const float shift = (left + right - slopeLeft - slopeRight) / 2.0f;
        slopeLeft = left;
        slopeRight = right;
        if (shift != 0.0f)
            setMidi(midi + shift);
    }

    /** The pitch and its curve as analysis found them. */
    void restorePitch(const Note& note)
    {
        const float keepFormant = formant;
        *this = {};
        formant = keepFormant;
        setMidi(note.getOriginalMidiNote());
    }

    void applyTo(Note& note) const
    {
        note.setMidiNote(midi);
        note.setLastNonMacroMidiNote(uncorrectedMidi);
        note.setMacroPitchCenter(correctionStrength);
        note.setPitchOffset(pitchOffset);
        note.setTiltLeft(slopeLeft);
        note.setTiltRight(slopeRight);
        note.setVibrato(vibrato);
        note.setPitchDrift(drift);
        note.setSmoothLeftFrames(smoothLeftFrames);
        note.setSmoothRightFrames(smoothRightFrames);
        note.setFormantShift(formant);
        note.setDeltaScale(deltaScale);
        note.setDeltaOffset(deltaOffset);
        note.setBakedDeltaPitch(drawnCurve);
    }

    bool sameSound(const NoteState& o) const
    {
        const auto same = [](float a, float b) { return std::abs(a - b) <= 0.0005f; };
        return same(midi, o.midi) && same(pitchOffset, o.pitchOffset) && same(slopeLeft, o.slopeLeft)
               && same(slopeRight, o.slopeRight) && same(vibrato, o.vibrato) && same(drift, o.drift)
               && smoothLeftFrames == o.smoothLeftFrames && smoothRightFrames == o.smoothRightFrames
               && same(formant, o.formant) && same(deltaScale, o.deltaScale)
               && same(deltaOffset, o.deltaOffset) && drawnCurve == o.drawnCurve;
    }
};

/** Puts notes from one NoteState into another, and marks what has to render. */
class NoteStateAction final : public UndoableAction
{
public:
    struct Change
    {
        Note* note;
        NoteState after;
    };

    // correctionAmount: the project's own Correct Pitch strength, when the edit
    // sets it too.
    NoteStateAction(Project& project, const std::vector<Change>& changes, juce::String name,
                    std::optional<float> correctionAmount = std::nullopt)
        : project(project), name(std::move(name)), amountBefore(project.getPitchCenter()),
          amountAfter(correctionAmount.value_or(amountBefore))
    {
        std::vector<Note*> notes;
        for (const auto& change : changes)
        {
            notes.push_back(change.note);
            before.push_back(NoteState::capture(*change.note));
            after.push_back(change.after);
        }
        refs = NoteRefs(notes);
    }

    void undo() override { apply(before, after, amountBefore); }
    void redo() override { apply(after, before, amountAfter); }
    juce::String getName() const override { return name; }

private:
    void apply(const std::vector<NoteState>& states, const std::vector<NoteState>& others, float amount)
    {
        int first = std::numeric_limits<int>::max(), last = -1;
        const auto notes = refs.get(project);
        for (size_t i = 0; i < notes.size(); ++i)
        {
            if (notes[i] == nullptr)
                continue;
            states[i].applyTo(*notes[i]);
            if (states[i].sameSound(others[i]))
                continue; // only what Correct Pitch remembers about it
            notes[i]->markDirty();
            notes[i]->markSynthDirty();
            first = std::min(first, notes[i]->getStartFrame());
            last = std::max(last, notes[i]->getEndFrame());
        }
        project.setPitchCenter(amount);
        project.setModified(true);
        PitchCurveProcessor::rebuildBaseFromNotes(project);
        if (first <= last)
            project.markNoteEditDirtyRange(first, last);
    }

    Project& project;
    juce::String name;
    float amountBefore, amountAfter;
    NoteRefs refs;
    std::vector<NoteState> before, after;
};
