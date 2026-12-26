#pragma once

#include "UndoableAction.h"

#include <memory>
#include <utility>
#include <vector>

/** Several actions as one undo step: made in order, undone in reverse. */
class CompositeAction : public UndoableAction
{
public:
    CompositeAction(std::vector<std::unique_ptr<UndoableAction>> actions, juce::String name)
        : actions(std::move(actions)), name(std::move(name)) {}

    void undo() override
    {
        for (auto action = actions.rbegin(); action != actions.rend(); ++action)
            (*action)->undo();
    }
    void redo() override
    {
        for (auto& action : actions)
            action->redo();
    }
    juce::String getName() const override { return name; }
    bool requiresAudioResynthesis() const override
    {
        for (const auto& action : actions)
            if (action->requiresAudioResynthesis())
                return true;
        return false;
    }

private:
    std::vector<std::unique_ptr<UndoableAction>> actions;
    juce::String name;
};
