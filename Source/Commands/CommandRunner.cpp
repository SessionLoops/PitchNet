#include "CommandRunner.h"

#include "../Models/Project.h"
#include "../Undo/DragActions.h"
#include "../Utils/Constants.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/ScaleUtils.h"

#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>

using Result = CommandRunner::Result;

namespace
{
constexpr int kMaxNotesPerReply = 500;
constexpr int kDefaultNotesPerReply = 200;
constexpr int kMaxEditsPerCommand = 5000;
constexpr int kMaxHistorySteps = 50;
// Times are given rounded to a millisecond; asking for a note's own start and
// end must not catch its neighbours.
constexpr double kTimeTolerance = 0.001;

struct Object
{
    juce::DynamicObject::Ptr object = new juce::DynamicObject();
    Object& set(const char* key, const juce::var& value)
    {
        object->setProperty(key, value);
        return *this;
    }
    operator juce::var() const { return juce::var(object.get()); }
};

double rounded(double value, double scale = 1000.0)
{
    return std::round(value * scale) / scale;
}

std::optional<double> number(const juce::var& value)
{
    if (!value.isInt() && !value.isInt64() && !value.isDouble())
        return std::nullopt;
    const auto result = static_cast<double>(value);
    return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
}

std::optional<juce::int64> wholeNumber(const juce::var& value)
{
    const auto result = number(value);
    if (!result || *result != std::floor(*result) || std::abs(*result) > 9.0e15)
        return std::nullopt;
    return static_cast<juce::int64>(value);
}

// The note a pitch is nearest to in the project's tuning, as PitchNet shows
// it: "A3", or "A3 +12c" when it is off by some cents.
juce::String pitchName(double midi, int referenceHz)
{
    const double tuned = midi - ScaleUtils::getReferenceOffsetSemitones(referenceHz);
    const int nearest = static_cast<int>(std::round(tuned));
    const int cents = static_cast<int>(std::round((tuned - nearest) * 100.0));
    auto name = juce::MidiMessage::getMidiNoteName(nearest, true, true, 4);
    if (cents != 0)
        name << (cents > 0 ? " +" : " ") << cents << "c";
    return name;
}

juce::String scaleName(ScaleMode mode)
{
    switch (mode)
    {
        case ScaleMode::None: return "none";
        case ScaleMode::Chromatic: return "chromatic";
        case ScaleMode::Major: return "major";
        case ScaleMode::Minor: return "minor";
        case ScaleMode::Dorian: return "dorian";
        case ScaleMode::Phrygian: return "phrygian";
        case ScaleMode::Lydian: return "lydian";
        case ScaleMode::Mixolydian: return "mixolydian";
        case ScaleMode::Locrian: return "locrian";
        case ScaleMode::Blues: return "blues";
        case ScaleMode::HarmonicMinor: return "harmonic minor";
        case ScaleMode::MelodicMinor: return "melodic minor";
        case ScaleMode::MajorPentatonic: return "major pentatonic";
        case ScaleMode::MinorPentatonic: return "minor pentatonic";
        case ScaleMode::PhrygianDominant: return "phrygian dominant";
        case ScaleMode::WholeTone: return "whole tone";
    }
    return {};
}

juce::int64 revision(CommandHost& host)
{
    const auto* history = host.getCommandHistory();
    return history != nullptr ? history->getRevision() : 0;
}

// Refuses an edit that was planned from notes that have changed since.
std::optional<Result> checkRevision(CommandHost& host, const juce::var& arguments)
{
    const auto expected = arguments["expected_revision"];
    if (expected.isVoid())
        return std::nullopt;
    if (wholeNumber(expected) == revision(host))
        return std::nullopt;
    return Result::failure("The project has changed since revision " + expected.toString()
                           + " (it is now at " + juce::String(revision(host))
                           + "). Nothing was changed. Call get_notes again and plan the edit from those notes.");
}

// The open project if it has vocal notes; otherwise why it can't be used.
std::optional<Result> checkVocalNotes(CommandHost& host)
{
    auto* project = host.getCommandProject();
    if (project == nullptr || project->getAudioData().waveform.getNumSamples() == 0)
        return Result::failure("No recording is open in PitchNet. Ask the user to open one.");
    if (project->isPolyphonic())
        return Result::failure("This is a polyphonic take. AI access works only with vocal takes so far.");
    return std::nullopt;
}

//==============================================================================
Result getState(CommandHost& host, const juce::var&)
{
    Object state;
    const auto busy = host.getCommandBusyReason();
    state.set("status", busy.isEmpty() ? "ready" : "busy");
    if (busy.isNotEmpty())
        state.set("busy_reason", busy);

    auto* project = host.getCommandProject();
    const bool open = project != nullptr && project->getAudioData().waveform.getNumSamples() > 0;
    state.set("recording_open", open);
    if (open)
    {
        if (project->getFilePath() != juce::File{})
            state.set("audio_file", project->getFilePath().getFileName());
        if (project->getProjectFilePath() != juce::File{})
            state.set("project_file", project->getProjectFilePath().getFileName());
        state.set("type", project->isPolyphonic() ? "polyphonic" : "vocal");
        state.set("duration_seconds", rounded(project->getAudioData().getDuration()));
        if (!project->isPolyphonic())
        {
            int count = 0, selected = 0;
            for (const auto& note : project->getNotes())
                if (!note.isRest())
                {
                    ++count;
                    selected += note.isSelected() ? 1 : 0;
                }
            state.set("note_count", count).set("selected_note_count", selected);
        }
        const int root = project->getScaleRootNote();
        if (root >= 0)
            state.set("key", juce::MidiMessage::getMidiNoteName(root, true, false, 4)
                                 + " " + scaleName(project->getPreferredScaleMode()));
        state.set("reference_hz", project->getPitchReferenceHz());
        state.set("tempo_bpm", rounded(project->getTimelineTempoBpm()));
    }

    state.set("revision", revision(host));
    if (const auto* history = host.getCommandHistory())
    {
        if (history->canUndo())
            state.set("undo", history->getUndoName());
        if (history->canRedo())
            state.set("redo", history->getRedoName());
    }
    return Result::success(state);
}

Result getNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    auto& project = *host.getCommandProject();

    double from = -std::numeric_limits<double>::infinity();
    double to = std::numeric_limits<double>::infinity();
    juce::int64 offset = 0, limit = kDefaultNotesPerReply;
    if (const auto value = arguments["from_seconds"]; !value.isVoid())
    {
        const auto seconds = number(value);
        if (!seconds)
            return Result::failure("from_seconds must be a number.");
        from = *seconds;
    }
    if (const auto value = arguments["to_seconds"]; !value.isVoid())
    {
        const auto seconds = number(value);
        if (!seconds)
            return Result::failure("to_seconds must be a number.");
        to = *seconds;
    }
    if (const auto value = arguments["offset"]; !value.isVoid())
    {
        const auto whole = wholeNumber(value);
        if (!whole || *whole < 0)
            return Result::failure("offset must be a whole number, 0 or more.");
        offset = *whole;
    }
    if (const auto value = arguments["limit"]; !value.isVoid())
    {
        const auto whole = wholeNumber(value);
        if (!whole || *whole < 1 || *whole > kMaxNotesPerReply)
            return Result::failure("limit must be a whole number from 1 to "
                                   + juce::String(kMaxNotesPerReply) + ".");
        limit = *whole;
    }
    const bool selectedOnly = static_cast<bool>(arguments["selected_only"]);

    const int referenceHz = project.getPitchReferenceHz();
    juce::Array<juce::var> notes;
    juce::int64 matching = 0;
    for (const auto& note : project.getNotes())
    {
        const double start = framesToSeconds(note.getStartFrame());
        const double end = framesToSeconds(note.getEndFrame());
        if (note.isRest() || end <= from + kTimeTolerance || start >= to - kTimeTolerance || (selectedOnly && !note.isSelected()))
            continue;
        if (matching++ < offset || notes.size() >= limit)
            continue;

        const double pitch = note.getAdjustedMidiNote();
        Object item;
        item.set("id", note.getId())
            .set("start", rounded(start))
            .set("end", rounded(end))
            .set("pitch", rounded(pitch))
            .set("name", pitchName(pitch, referenceHz))
            .set("original_pitch", rounded(note.getOriginalMidiNote()));
        // Left out while unedited, which most notes are.
        if (std::abs(note.getVolumeDb()) > 0.001f)
            item.set("level_db", rounded(note.getVolumeDb()));
        if (std::abs(note.getFormantShift()) > 0.001f)
            item.set("formant_semitones", rounded(note.getFormantShift()));
        if (note.isSelected())
            item.set("selected", true);
        notes.add(item);
    }

    Object reply;
    reply.set("revision", revision(host)).set("total", matching).set("notes", notes);
    if (offset + notes.size() < matching)
        reply.set("next_offset", offset + notes.size());
    return Result::success(reply);
}

Result editNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();

    const auto* edits = arguments["edits"].getArray();
    if (edits == nullptr || edits->isEmpty())
        return Result::failure("edits must be a list with at least one edit.");
    if (edits->size() > kMaxEditsPerCommand)
        return Result::failure("Too many edits: at most " + juce::String(kMaxEditsPerCommand)
                               + " in one call.");

    // All or nothing: every edit is checked before any note is touched.
    std::map<juce::int64, Note*> byId;
    for (auto& note : project.getNotes())
        if (!note.isRest())
            byId.emplace(note.getId(), &note);

    std::set<juce::int64> seen;
    std::vector<Note*> notes;
    std::vector<float> oldMidis, newMidis;
    int startFrame = std::numeric_limits<int>::max();
    int endFrame = std::numeric_limits<int>::min();
    for (int i = 0; i < edits->size(); ++i)
    {
        const auto& edit = edits->getReference(i);
        const auto fail = [i](const juce::String& why) {
            return Result::failure("Edit " + juce::String(i + 1) + ": " + why
                                   + " Nothing was changed.");
        };
        const auto id = wholeNumber(edit["id"]);
        if (!id)
            return fail("id must be a note id from get_notes.");
        const auto found = byId.find(*id);
        if (found == byId.end())
            return fail("there is no note with id " + juce::String(*id)
                        + ". Call get_notes again.");
        if (!seen.insert(*id).second)
            return fail("note " + juce::String(*id) + " is in the list twice.");
        // An unknown field is a request this version would quietly ignore.
        if (const auto* object = edit.getDynamicObject())
            for (const auto& property : object->getProperties())
                if (property.name != juce::Identifier("id") && property.name != juce::Identifier("pitch")
                    && property.name != juce::Identifier("shift"))
                    return fail("\"" + property.name.toString() + "\" is not something edit_notes can change.");

        const bool hasPitch = !edit["pitch"].isVoid(), hasShift = !edit["shift"].isVoid();
        if (hasPitch == hasShift)
            return fail("give either pitch or shift.");
        const auto value = number(edit[hasPitch ? "pitch" : "shift"]);
        if (!value)
            return fail(juce::String(hasPitch ? "pitch" : "shift") + " must be a number.");

        auto* note = found->second;
        const double target = hasPitch ? *value : note->getAdjustedMidiNote() + *value;
        if (target < MIN_MIDI_NOTE || target > MAX_MIDI_NOTE)
            return fail("the pitch would be " + juce::String(target, 2) + "; it must be from "
                        + juce::String(MIN_MIDI_NOTE) + " to " + juce::String(MAX_MIDI_NOTE) + ".");

        const float newMidi = static_cast<float>(target) - note->getPitchOffset();
        if (std::abs(newMidi - note->getMidiNote()) <= 0.0005f)
            continue; // already there
        notes.push_back(note);
        oldMidis.push_back(note->getMidiNote());
        newMidis.push_back(newMidi);
        startFrame = std::min(startFrame, note->getStartFrame());
        endFrame = std::max(endFrame, note->getEndFrame());
    }

    const int changed = static_cast<int>(notes.size());
    if (changed > 0)
        // The same step as moving notes with the arrow keys.
        host.applyCommandAction(std::make_unique<MultiNoteMidiNudgeAction>(
            project, notes, std::move(oldMidis), std::move(newMidis),
            [&project, startFrame, endFrame](const std::vector<Note*>&) {
                PitchCurveProcessor::rebuildBaseFromNotes(project);
                project.markNoteEditDirtyRange(startFrame, endFrame);
            },
            "Set Note Pitch"));

    return Result::success(Object().set("changed", changed).set("revision", revision(host)));
}

Result changeHistory(CommandHost& host, const juce::var& arguments)
{
    const auto action = arguments["action"].toString();
    if (action != "undo" && action != "redo")
        return Result::failure("action must be \"undo\" or \"redo\".");
    juce::int64 steps = 1;
    if (const auto value = arguments["steps"]; !value.isVoid())
    {
        const auto whole = wholeNumber(value);
        if (!whole || *whole < 1 || *whole > kMaxHistorySteps)
            return Result::failure("steps must be a whole number from 1 to "
                                   + juce::String(kMaxHistorySteps) + ".");
        steps = *whole;
    }
    if (const auto problem = checkRevision(host, arguments))
        return *problem;

    auto* history = host.getCommandHistory();
    const bool undo = action == "undo";
    juce::Array<juce::var> done;
    while (history != nullptr && done.size() < steps
           && (undo ? history->canUndo() : history->canRedo()))
    {
        done.add(undo ? history->getUndoName() : history->getRedoName());
        if (undo)
            host.undoFromCommand();
        else
            host.redoFromCommand();
    }
    if (done.isEmpty())
        return Result::failure("There is nothing to " + action + ".");
    return Result::success(Object().set(undo ? "undone" : "redone", done)
                                   .set("revision", revision(host)));
}
} // namespace

//==============================================================================
const CommandRunner::Command* CommandRunner::findCommand(const juce::String& name)
{
    static const std::map<juce::String, Command> commands{
        {"get_state", {getState, true, false}},
        {"get_notes", {getNotes, false, false}},
        {"edit_notes", {editNotes, false, true}},
        {"history", {changeHistory, false, true}},
    };
    const auto found = commands.find(name);
    return found != commands.end() ? &found->second : nullptr;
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
        if (!job.result.ok || !job.command->renders)
            return true;
        job.executed = true;
        job.started = now;
        return false; // the render, if any, has started by the next look
    }

    if (busy.isNotEmpty() && waited < renderTimeoutMs)
        return false;
    job.result.value.getDynamicObject()->setProperty(
        "render", busy.isNotEmpty() ? "still running" : host.didLastRenderSucceed() ? "done" : "failed");
    return true;
}
