#include "CommandRunner.h"
#include "Commands.h"

#include "../Models/Project.h"

#include <map>

//==============================================================================
const CommandRunner::Command* CommandRunner::findCommand(const juce::String& name)
{
    using namespace commands;
    static const std::map<juce::String, Command> all{
        // {function, may run while the editor is busy, what it starts}
        {"get_state", {getState, true, nullptr}},
        {"get_notes", {getNotes, false, nullptr}},
        {"edit_notes", {editNotes, false, "render"}},
        {"restructure_notes", {restructureNotes, false, "render"}},
        {"snap_notes", {snapNotes, false, "render"}},
        {"correct_pitch", {correctPitch, false, "render"}},
        {"restore_notes", {restoreNotes, false, "render"}},
        {"get_pitch_curve", {getPitchCurve, false, nullptr}},
        {"draw_pitch", {drawPitch, false, "render"}},
        {"get_breaths", {getBreaths, false, nullptr}},
        {"edit_breaths", {editBreaths, false, "render"}},
        {"copy_notes", {copyNotes, false, "render"}},
        {"edit_detection", {editDetection, false, "render"}},
        {"get_chords", {getChords, false, nullptr}},
        {"edit_chords", {editChords, false, "render"}},
        {"set_project", {setProject, false, nullptr}},
        {"get_midi_reference", {getMidiReference, false, nullptr}},
        {"set_midi_reference", {setMidiReference, false, nullptr}},
        {"analyze_as", {analyzeAs, false, "analysis"}},
        {"list_clips", {listClips, false, nullptr}},
        {"open_clip", {openClip, false, "analysis"}},
        {"open_file", {openFile, false, "analysis"}},
        {"save_project", {saveProject, false, "file"}},
        {"export_file", {exportFile, false, "file"}},
        {"playback", {playback, false, nullptr}},
        {"select_notes", {selectNotes, false, nullptr}},
        {"history", {changeHistory, false, "render"}},
    };
    const auto found = all.find(name);
    return found != all.end() ? &found->second : nullptr;
}

void CommandRunner::run(const juce::String& name, const juce::var& arguments, Reply reply)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto* command = findCommand(name);
    if (command == nullptr)
        return reply(Result::failure("This version of PitchNet has no command \"" + name + "\"."));
    if (command->anyTime)
        return reply(command->execute(host, arguments));

    jobs.push_back({command, arguments, std::move(reply), juce::Time::getMillisecondCounter(), false, {}});
    if (!isTimerRunning())
        startTimer(15);
}

void CommandRunner::timerCallback()
{
    while (!jobs.empty() && advance(jobs.front()))
    {
        const auto job = std::move(jobs.front());
        jobs.pop_front();
        job.reply(job.result);
    }
    if (jobs.empty())
        stopTimer();
}

bool CommandRunner::advance(Job& job)
{
    const auto now = juce::Time::getMillisecondCounter();
    const auto waited = static_cast<int>(now - job.started);
    const auto busy = host.getCommandBusyReason();
    if (!job.executed)
    {
        if (busy.isNotEmpty())
        {
            if (waited < editorTimeoutMs)
                return false;
            job.result = Result::failure("PitchNet is busy: " + busy
                                         + ". Nothing was changed. Try again later.");
            return true;
        }
        job.result = job.command->execute(host, job.arguments);
        if (!job.result.ok || job.command->finishes == nullptr)
            return true;
        if (juce::String(job.command->finishes) == "file" &&
            host.getCommandBusyReason().isEmpty())
        {
            if (const auto error = host.getLastFileOperationError(); error.isNotEmpty())
                job.result = Result::failure(error);
            return true;
        }
        job.executed = true;
        job.started = now;
        return false; // the render, if any, has started by the next look
    }

    if (busy.isNotEmpty() && waited < renderTimeoutMs)
        return false;
    if (juce::String(job.command->finishes) == "file")
    {
        if (busy.isNotEmpty())
            job.result = Result::failure("PitchNet is still busy: " + busy + ".");
        else if (const auto error = host.getLastFileOperationError(); error.isNotEmpty())
            job.result = Result::failure(error);
        return true;
    }
    bool done = host.didLastRenderSucceed();
    if (juce::String(job.command->finishes) == "analysis")
    {
        const auto* project = host.getCommandProject();
        done = project != nullptr && project->getAudioData().waveform.getNumSamples() > 0;
    }
    job.result.value.getDynamicObject()->setProperty(
        job.command->finishes, busy.isNotEmpty() ? "still running" : done ? "done" : "failed");
    return true;
}
