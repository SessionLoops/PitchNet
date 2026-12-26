#include "CommandRunner.h"

#include "../Models/Project.h"
#include "../Undo/DragActions.h"
#include "../Undo/GainEditAction.h"
#include "../Utils/Constants.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/ScaleUtils.h"

#include <algorithm>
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
constexpr float kMinLevelDb = -60.0f; // as the level handles
constexpr float kMaxLevelDb = 24.0f;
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
        if (std::abs(note.getSibilantBalance()) > 0.0005f)
            item.set("sibilant_balance", rounded(note.getSibilantBalance() * 100.0));
        if (projectgain::hasHatchedFrames(project.getAudioData(), note))
            item.set("has_sibilants", true);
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

// "x is not something ... can change" for a field this version would otherwise
// quietly ignore.
std::optional<juce::String> findUnknownField(const juce::var& object, const juce::StringArray& known)
{
    if (const auto* properties = object.getDynamicObject())
        for (const auto& property : properties->getProperties())
            if (!known.contains(property.name.toString()))
                return "\"" + property.name.toString() + "\" is not something this tool can change.";
    return std::nullopt;
}

// A number in [low, high]; nothing when the field is absent, and `problem` set
// when it is there but no good.
std::optional<double> numberIn(const juce::var& object, const char* field, double low, double high,
                               juce::String& problem)
{
    const auto value = object[field];
    if (value.isVoid())
        return std::nullopt;
    const auto result = number(value);
    if (result && *result >= low && *result <= high)
        return result;
    problem = juce::String(field) + " must be a number from " + juce::String(low) + " to " + juce::String(high) + ".";
    return std::nullopt;
}

Result editNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();

    const auto all = arguments["all"];
    const auto* edits = arguments["edits"].getArray();
    if (all.isVoid() == (edits == nullptr))
        return Result::failure("Give either edits, a list with one entry for each note, or all, one change for every note.");
    if (!all.isVoid() && !all.isObject())
        return Result::failure("all must be an object, such as {\"sibilant_balance\": -50}.");
    if (edits != nullptr && edits->isEmpty())
        return Result::failure("edits must be a list with at least one edit.");
    if (edits != nullptr && edits->size() > kMaxEditsPerCommand)
        return Result::failure("Too many edits: at most " + juce::String(kMaxEditsPerCommand)
                               + " in one call.");

    // All or nothing: every edit is checked before any note is touched.
    std::vector<std::pair<Note*, juce::var>> wanted;
    if (edits == nullptr)
    {
        for (auto& note : project.getNotes())
            if (!note.isRest())
                wanted.emplace_back(&note, all);
    }
    else
    {
        std::map<juce::int64, Note*> byId;
        for (auto& note : project.getNotes())
            if (!note.isRest())
                byId.emplace(note.getId(), &note);
        std::set<juce::int64> seen;
        for (int i = 0; i < edits->size(); ++i)
        {
            const auto& edit = edits->getReference(i);
            const auto fail = [i](const juce::String& why) {
                return Result::failure("Edit " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
            };
            const auto id = wholeNumber(edit["id"]);
            if (!id)
                return fail("id must be a note id from get_notes.");
            const auto found = byId.find(*id);
            if (found == byId.end())
                return fail("there is no note with id " + juce::String(*id) + ". Call get_notes again.");
            if (!seen.insert(*id).second)
                return fail("note " + juce::String(*id) + " is in the list twice.");
            wanted.emplace_back(found->second, edit);
        }
    }

    std::vector<Note*> pitchNotes, levelNotes;
    std::set<const Note*> changed;
    std::vector<float> oldMidis, newMidis, oldLevels, newLevels, oldBalances, newBalances;
    int startFrame = std::numeric_limits<int>::max();
    int endFrame = std::numeric_limits<int>::min();
    for (size_t i = 0; i < wanted.size(); ++i)
    {
        auto* note = wanted[i].first;
        const auto& edit = wanted[i].second;
        const auto fail = [&](const juce::String& why) {
            return Result::failure((edits != nullptr ? "Edit " + juce::String(static_cast<int>(i) + 1)
                                                     : "Note " + juce::String(note->getId()))
                                   + ": " + why + " Nothing was changed.");
        };
        const auto unknown = findUnknownField(
            edit, edits != nullptr ? juce::StringArray{"id", "pitch", "shift", "level_db", "sibilant_balance"}
                                   : juce::StringArray{"shift", "level_db", "sibilant_balance"});
        if (unknown)
            return fail(*unknown);

        const bool hasPitch = !edit["pitch"].isVoid(), hasShift = !edit["shift"].isVoid();
        if (hasPitch && hasShift)
            return fail("give either pitch or shift, not both.");
        juce::String problem;
        const auto level = numberIn(edit, "level_db", kMinLevelDb, kMaxLevelDb, problem);
        const auto balance = numberIn(edit, "sibilant_balance", -100.0, 100.0, problem);
        if (problem.isNotEmpty())
            return fail(problem);
        if (!hasPitch && !hasShift && !level && !balance)
            return fail("it changes nothing: give pitch or shift, level_db or sibilant_balance.");

        if (hasPitch || hasShift)
        {
            const auto value = number(edit[hasPitch ? "pitch" : "shift"]);
            if (!value)
                return fail(juce::String(hasPitch ? "pitch" : "shift") + " must be a number.");
            const double target = hasPitch ? *value : note->getAdjustedMidiNote() + *value;
            if (target < MIN_MIDI_NOTE || target > MAX_MIDI_NOTE)
                return fail("the pitch would be " + juce::String(target, 2) + "; it must be from "
                            + juce::String(MIN_MIDI_NOTE) + " to " + juce::String(MAX_MIDI_NOTE) + ".");
            const float newMidi = static_cast<float>(target) - note->getPitchOffset();
            if (std::abs(newMidi - note->getMidiNote()) > 0.0005f)
            {
                pitchNotes.push_back(note);
                oldMidis.push_back(note->getMidiNote());
                newMidis.push_back(newMidi);
                startFrame = std::min(startFrame, note->getStartFrame());
                endFrame = std::max(endFrame, note->getEndFrame());
                changed.insert(note);
            }
        }
        const float newLevel = level ? static_cast<float>(*level) : note->getVolumeDb();
        const float newBalance = balance ? static_cast<float>(*balance / 100.0) : note->getSibilantBalance();
        if (std::abs(newLevel - note->getVolumeDb()) > 0.0005f
            || std::abs(newBalance - note->getSibilantBalance()) > 0.0005f)
        {
            levelNotes.push_back(note);
            oldLevels.push_back(note->getVolumeDb());
            newLevels.push_back(newLevel);
            oldBalances.push_back(note->getSibilantBalance());
            newBalances.push_back(newBalance);
            changed.insert(note);
        }
    }

    std::vector<std::unique_ptr<UndoableAction>> actions;
    if (!levelNotes.empty())
        actions.push_back(gainedit::noteGains(project, levelNotes, oldLevels, newLevels, oldBalances, newBalances,
                                              host.getLevelsChangedCallback(),
                                              oldLevels == newLevels     ? "Change Sibilant Balance"
                                              : oldBalances == newBalances ? "Change Note Level"
                                                                           : "Change Note Levels"));
    if (!pitchNotes.empty())
        // The same step as moving notes with the arrow keys.
        actions.push_back(std::make_unique<MultiNoteMidiNudgeAction>(
            project, pitchNotes, std::move(oldMidis), std::move(newMidis),
            [&project, startFrame, endFrame](const std::vector<Note*>&) {
                PitchCurveProcessor::rebuildBaseFromNotes(project);
                project.markNoteEditDirtyRange(startFrame, endFrame);
            },
            "Set Note Pitch"));
    if (actions.size() == 1)
        host.applyCommandAction(std::move(actions.front()));
    else if (!actions.empty())
        host.applyCommandAction(std::make_unique<CompositeAction>(std::move(actions), "Edit Notes"));

    return Result::success(Object().set("changed", static_cast<int>(changed.size())).set("revision", revision(host)));
}

//==============================================================================
std::vector<breathnotes::Placement> getBreathNotes(const Project& project)
{
    std::vector<breathnotes::Placement> breaths;
    for (const auto& placement : breathnotes::place(project, breathnotes::Layout::committed))
        if (placement.drawn && placement.breath)
            breaths.push_back(placement);
    return breaths;
}

Result getBreaths(CommandHost& host, const juce::var&)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    const auto& project = *host.getCommandProject();
    juce::Array<juce::var> breaths;
    for (const auto& breath : getBreathNotes(project))
    {
        Object item;
        item.set("id", breath.key())
            .set("start", rounded(framesToSeconds(breath.left)))
            .set("end", rounded(framesToSeconds(breath.right)))
            .set("level_db", rounded(breathnotes::gainDb(project.getAudioData(), breath)));
        if (breath.anchor != nullptr)
            item.set("note_id", breath.anchor->getId());
        breaths.add(item);
    }
    return Result::success(Object().set("revision", revision(host)).set("breaths", breaths));
}

Result editBreaths(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();

    const auto* edits = arguments["edits"].getArray();
    juce::String problem;
    const auto allLevel = numberIn(arguments, "all_level_db", kMinLevelDb, kMaxLevelDb, problem);
    if (problem.isNotEmpty())
        return Result::failure(problem);
    if (allLevel.has_value() == (edits != nullptr))
        return Result::failure("Give either edits, a list with one entry for each breath, or all_level_db, one level for every breath.");

    std::vector<gainedit::BreathChange> changes;
    const auto add = [&](const breathnotes::Placement& breath, float level) {
        const float before = breathnotes::gainDb(project.getAudioData(), breath);
        if (std::abs(level - before) <= 0.0005f)
            return;
        changes.push_back({std::max(0, static_cast<int>(std::floor(breath.left - breath.shift + 0.5f))),
                           static_cast<int>(std::floor(breath.right - breath.shift + 0.5f)),
                           static_cast<int>(std::lround(breath.left * HOP_SIZE)),
                           static_cast<int>(std::lround(breath.right * HOP_SIZE)), before, level});
    };
    const auto breaths = getBreathNotes(project);
    if (allLevel)
        for (const auto& breath : breaths)
            add(breath, static_cast<float>(*allLevel));
    else
    {
        if (edits->isEmpty())
            return Result::failure("edits must be a list with at least one edit.");
        std::set<juce::int64> seen;
        for (int i = 0; i < edits->size(); ++i)
        {
            const auto& edit = edits->getReference(i);
            const auto fail = [i](const juce::String& why) {
                return Result::failure("Edit " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
            };
            if (const auto unknown = findUnknownField(edit, {"id", "level_db"}))
                return fail(*unknown);
            const auto id = wholeNumber(edit["id"]);
            const auto breath = std::find_if(breaths.begin(), breaths.end(), [&](const auto& candidate) {
                return id && candidate.key() == *id;
            });
            if (breath == breaths.end())
                return fail("there is no breath with that id. Call get_breaths again.");
            if (!seen.insert(*id).second)
                return fail("breath " + juce::String(*id) + " is in the list twice.");
            const auto level = numberIn(edit, "level_db", kMinLevelDb, kMaxLevelDb, problem);
            if (!level)
                return fail(problem.isNotEmpty() ? problem : juce::String("level_db is missing."));
            add(*breath, static_cast<float>(*level));
        }
    }

    const int changed = static_cast<int>(changes.size());
    if (changed > 0)
        host.applyCommandAction(gainedit::breathGains(project, std::move(changes),
                                                      host.getLevelsChangedCallback(), "Change Breath Level"));
    return Result::success(Object().set("changed", changed).set("revision", revision(host)));
}

//==============================================================================
// Why two notes can't be joined; empty when they can. The same rule as the
// Note Separation Tool: only where the recording runs on across the boundary.
juce::String whyNotMergeable(const Project& project, const Note& first, const Note& second)
{
    if (first.getEndFrame() != second.getStartFrame())
        return "they do not touch";
    if (first.getSrcEndFrame() != second.getSrcStartFrame())
        return "the recording does not run on from one to the other";
    const auto& chunks = project.getAudioData().segmentChunkRanges;
    const auto chunkOf = [&chunks](const Note& note) {
        const int middle = note.getSrcStartFrame() + std::max(0, note.getSrcDurationFrames()) / 2;
        for (size_t i = 0; i < chunks.size(); ++i)
            if (middle >= chunks[i].first && middle < chunks[i].second)
                return static_cast<int>(i);
        return -1;
    };
    if (!chunks.empty() && (chunkOf(first) < 0 || chunkOf(first) != chunkOf(second)))
        return "they are in different parts of the recording";
    return {};
}

Result restructureNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();
    auto* history = host.getCommandHistory();

    const auto* splits = arguments["splits"].getArray();
    const auto* merges = arguments["merges"].getArray();
    const int splitCount = splits != nullptr ? splits->size() : 0;
    const int mergeCount = merges != nullptr ? merges->size() : 0;
    if (splitCount + mergeCount == 0 || history == nullptr)
        return Result::failure("Give splits, merges or both, with at least one entry.");
    if (splitCount + mergeCount > kMaxEditsPerCommand)
        return Result::failure("Too many changes in one call.");

    struct Split { juce::int64 id; std::vector<int> frames; };
    std::vector<Split> plannedSplits;
    std::vector<std::vector<juce::int64>> plannedMerges;
    std::set<juce::int64> seen;
    const auto findNote = [&](const juce::var& value) -> Note* {
        const auto id = wholeNumber(value);
        auto* note = id ? project.findNoteById(*id) : nullptr;
        return note != nullptr && !note->isRest() ? note : nullptr;
    };
    const auto seconds = [](int frame) { return juce::String(rounded(framesToSeconds(frame))); };

    for (int i = 0; i < splitCount; ++i)
    {
        const auto& split = splits->getReference(i);
        const auto fail = [i](const juce::String& why) {
            return Result::failure("Split " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
        };
        if (const auto unknown = findUnknownField(split, {"id", "at_seconds"}))
            return fail(*unknown);
        const auto* note = findNote(split["id"]);
        if (note == nullptr)
            return fail("there is no note with that id. Call get_notes again.");
        if (!seen.insert(note->getId()).second)
            return fail("note " + juce::String(note->getId()) + " is in the call twice.");
        const auto* times = split["at_seconds"].getArray();
        if (times == nullptr || times->isEmpty())
            return fail("at_seconds must be a list with at least one time.");
        Split planned{note->getId(), {}};
        for (const auto& time : *times)
        {
            const auto value = number(time);
            const double frame = value ? std::round(*value * SAMPLE_RATE / HOP_SIZE) : -1.0;
            if (frame <= note->getStartFrame() || frame >= note->getEndFrame())
                return fail("the time must be inside the note, between " + seconds(note->getStartFrame())
                            + " and " + seconds(note->getEndFrame()) + " seconds.");
            planned.frames.push_back(static_cast<int>(frame));
        }
        std::sort(planned.frames.begin(), planned.frames.end());
        planned.frames.erase(std::unique(planned.frames.begin(), planned.frames.end()), planned.frames.end());
        plannedSplits.push_back(std::move(planned));
    }
    for (int i = 0; i < mergeCount; ++i)
    {
        const auto fail = [i](const juce::String& why) {
            return Result::failure("Merge " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
        };
        const auto* list = merges->getReference(i).getArray();
        if (list == nullptr || list->size() < 2)
            return fail("give a list of two or more note ids.");
        std::vector<const Note*> notes;
        for (const auto& value : *list)
        {
            const auto* note = findNote(value);
            if (note == nullptr)
                return fail("there is no note with id " + value.toString() + ". Call get_notes again.");
            if (!seen.insert(note->getId()).second)
                return fail("note " + juce::String(note->getId()) + " is in the call twice.");
            notes.push_back(note);
        }
        std::sort(notes.begin(), notes.end(),
                  [](const Note* a, const Note* b) { return a->getStartFrame() < b->getStartFrame(); });
        std::vector<juce::int64> planned{notes.front()->getId()};
        for (size_t n = 1; n < notes.size(); ++n)
        {
            if (const auto why = whyNotMergeable(project, *notes[n - 1], *notes[n]); why.isNotEmpty())
                return fail("notes " + juce::String(notes[n - 1]->getId()) + " and "
                            + juce::String(notes[n]->getId()) + " can't be merged: " + why + ".");
            planned.push_back(notes[n]->getId());
        }
        plannedMerges.push_back(std::move(planned));
    }

    // Notes move in memory with every split and merge, so each step looks its
    // notes up again.
    bool complete = true;
    juce::Array<juce::var> splitResults, mergeResults;
    history->beginGroup();
    for (const auto& split : plannedSplits)
    {
        // From the right, so the note keeps its id and the rest still holds.
        for (auto frame = split.frames.rbegin(); frame != split.frames.rend(); ++frame)
        {
            auto* note = project.findNoteById(split.id);
            complete = complete && note != nullptr && host.splitNoteFromCommand(*note, *frame);
        }
        juce::Array<juce::var> parts{split.id};
        for (const int frame : split.frames)
            for (const auto& note : project.getNotes())
                if (!note.isRest() && note.getStartFrame() == frame)
                    parts.add(note.getId());
        splitResults.add(Object().set("id", split.id).set("parts", parts));
    }
    for (const auto& merge : plannedMerges)
    {
        for (size_t n = 1; n < merge.size(); ++n)
        {
            auto* first = project.findNoteById(merge.front());
            auto* second = project.findNoteById(merge[n]);
            complete = complete && first != nullptr && second != nullptr
                       && host.mergeNotesFromCommand(*first, *second);
        }
        mergeResults.add(merge.front());
    }
    history->endGroup(plannedMerges.empty()   ? "Split Notes"
                      : plannedSplits.empty() ? "Merge Notes"
                                              : "Split and Merge Notes");
    if (!complete)
    {
        // Everything was checked above, so this is a fault of ours; leave no
        // half-made change behind.
        jassertfalse;
        host.undoFromCommand();
        return Result::failure("PitchNet could not split or merge these notes. The change was undone.");
    }

    Object reply;
    reply.set("changed", static_cast<int>(seen.size())).set("revision", revision(host));
    if (!splitResults.isEmpty())
        reply.set("splits", splitResults);
    if (!mergeResults.isEmpty())
        reply.set("merged_ids", mergeResults);
    return Result::success(reply);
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
        {"get_breaths", {getBreaths, false, false}},
        {"edit_breaths", {editBreaths, false, true}},
        {"restructure_notes", {restructureNotes, false, true}},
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
