#pragma once

#include "UndoableAction.h"
#include "NoteRef.h"
#include "../Models/Note.h"
#include "../Models/Project.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/TransformParams.h"
#include <vector>
#include <functional>
#include <limits>

/**
 * Undo action for pitch tool operations (tilt, modulation, smooth).
 * Stores transformation parameters, not full pitch curves.
 */
class PitchToolAction : public UndoableAction
{
public:
    PitchToolAction(
        Project *project,
        const std::vector<Note *> &affectedNotes,
        const std::vector<TransformParams> &oldParams,
        const std::vector<TransformParams> &newParams,
        std::function<void(int, int)> onRangeChanged = nullptr)
        : project(project),
          noteRefs(affectedNotes),
          oldParams(oldParams),
          newParams(newParams),
          onRangeChanged(std::move(onRangeChanged)) {}

    void undo() override
    {
        applyParams(oldParams);
    }

    void redo() override
    {
        applyParams(newParams);
    }

    juce::String getName() const override { return "Apply Pitch Tool"; }

private:
    void applyParams(const std::vector<TransformParams> &params)
    {
        if (project == nullptr)
            return;
        // Notes that no longer exist are dropped with their parameters.
        std::vector<Note *> notes;
        const auto found = noteRefs.get(*project);
        for (size_t i = 0; i < found.size(); ++i)
        {
            if (found[i] == nullptr)
                continue;
            notes.push_back(found[i]);
            if (i < params.size())
            {
                params[i].applyToNote(*found[i]);
                found[i]->markDirty();
                found[i]->markSynthDirty();
            }
        }

        if (project)
        {
            PitchCurveProcessor::rebuildBaseFromNotes(*project);

            if (!notes.empty())
            {
                int minFrame = std::numeric_limits<int>::max();
                int maxFrame = std::numeric_limits<int>::min();
                for (const auto *note : notes)
                {
                    minFrame = std::min(minFrame, note->getStartFrame());
                    maxFrame = std::max(maxFrame, note->getEndFrame());
                }
                project->markNoteEditDirtyRange(minFrame, maxFrame);
            }
        }

        if (onRangeChanged && !notes.empty())
        {
            int minFrame = notes[0]->getStartFrame();
            int maxFrame = notes[0]->getEndFrame();
            for (const auto *note : notes)
            {
                minFrame = std::min(minFrame, note->getStartFrame());
                maxFrame = std::max(maxFrame, note->getEndFrame());
            }
            onRangeChanged(minFrame, maxFrame);
        }
    }

    Project *project;
    NoteRefs noteRefs;
    std::vector<TransformParams> oldParams;
    std::vector<TransformParams> newParams;
    std::function<void(int, int)> onRangeChanged;
};
