#pragma once

#include "UndoableAction.h"
#include "../Models/Project.h"

#include <functional>
#include <utility>

/** A project's key, tuning reference, tempo and MIDI reference. */
struct ProjectSettings
{
    MacroParameters shared;
    bool useProjectKey = true;
    int keyRoot = 0;
    ScaleMode keyMode = ScaleMode::Major;

    static ProjectSettings capture(const Project& project)
    {
        return {*project.getMacroParameters(), project.getUseProjectKey(), project.getRegionKeyRoot(),
                project.getRegionKeyMode()};
    }

    // Only what differs between the two, so settings the user has changed
    // since stay.
    static void change(Project& project, const ProjectSettings& from, const ProjectSettings& to)
    {
        auto& now = *project.getMacroParameters();
        const auto& a = from.shared;
        const auto& b = to.shared;
        const auto set = [](auto& field, const auto& was, const auto& is) {
            if (was != is)
                field = is;
        };
        set(now.scaleMode, a.scaleMode, b.scaleMode);
        set(now.projectKeyRoot, a.projectKeyRoot, b.projectKeyRoot);
        set(now.projectKeyMode, a.projectKeyMode, b.projectKeyMode);
        set(now.projectKeyInitialized, a.projectKeyInitialized, b.projectKeyInitialized);
        set(now.pitchReferenceHz, a.pitchReferenceHz, b.pitchReferenceHz);
        set(now.timelineTempoBpm, a.timelineTempoBpm, b.timelineTempoBpm);
        set(now.timelineBeatNumerator, a.timelineBeatNumerator, b.timelineBeatNumerator);
        set(now.timelineBeatDenominator, a.timelineBeatDenominator, b.timelineBeatDenominator);
        set(now.timelineBeatOriginSeconds, a.timelineBeatOriginSeconds, b.timelineBeatOriginSeconds);
        set(now.midiReference.guide, a.midiReference.guide, b.midiReference.guide);
        set(now.midiReference.selectedTrack, a.midiReference.selectedTrack, b.midiReference.selectedTrack);
        set(now.midiReference.visible, a.midiReference.visible, b.midiReference.visible);
        set(now.midiReference.alignToSongStart, a.midiReference.alignToSongStart,
            b.midiReference.alignToSongStart);
        if (from.useProjectKey != to.useProjectKey || from.keyRoot != to.keyRoot || from.keyMode != to.keyMode)
        {
            // Setting the take's own key also switches to it, so the switch is last.
            project.setScaleRootNote(to.keyRoot);
            project.setPreferredScaleMode(to.keyMode);
            project.setUseProjectKey(to.useProjectKey);
        }
        project.setModified(true);
    }
};

/** Changes project settings as an undo step. No audio depends on them. */
class ProjectSettingsAction final : public UndoableAction
{
public:
    ProjectSettingsAction(Project& project, const std::function<void(Project&)>& change, juce::String name,
                          std::function<void()> changed)
        : project(project), name(std::move(name)), changed(std::move(changed)),
          before(ProjectSettings::capture(project))
    {
        change(project);
        after = ProjectSettings::capture(project);
        ProjectSettings::change(project, after, before);
    }

    void undo() override { apply(after, before); }
    void redo() override { apply(before, after); }
    juce::String getName() const override { return name; }
    bool requiresAudioResynthesis() const override { return false; }

private:
    void apply(const ProjectSettings& from, const ProjectSettings& to)
    {
        ProjectSettings::change(project, from, to);
        if (changed)
            changed();
    }

    Project& project;
    juce::String name;
    std::function<void()> changed;
    ProjectSettings before, after;
};
