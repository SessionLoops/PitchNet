// Vocal notes and breaths. Tools that also work on a polyphonic take hand it on
// to PolyphonicCommands.cpp.

#include "CommandTools.h"
#include "Commands.h"
#include "SnapTarget.h"

#include "../Undo/GainEditAction.h"
#include "../Undo/NoteStateAction.h"
#include "../Undo/NoteTimingPlan.h"
#include "../Utils/DrawnNoteCentre.h"
#include "../Utils/PitchCurveProcessor.h"

#include <algorithm>
#include <map>
#include <set>

using namespace commandtools;

namespace
{
constexpr double kMaxSmoothMs = 580.0; // 50 frames, as the smoothing handles
constexpr int kMaxCurvePoints = 4000;
} // namespace

Result commands::getNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (host.getCommandProject()->isPolyphonic())
        return getPolyphonicNotes(host, arguments);
    auto& project = *host.getCommandProject();

    NotePage page;
    if (const auto problem = page.read(arguments))
        return *problem;

    const int referenceHz = project.getPitchReferenceHz();
    juce::Array<juce::var> notes;
    juce::int64 matching = 0;
    for (const auto& note : project.getNotes())
    {
        const double start = framesToSeconds(note.getStartFrame());
        const double end = framesToSeconds(note.getEndFrame());
        if (note.isRest() || !page.covers(start, end) || (page.selectedOnly && !note.isSelected()))
            continue;
        if (matching++ < page.offset || notes.size() >= page.limit)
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
        const auto percent = [](float scale) { return rounded(scale * 100.0); };
        if (std::abs(note.getVibrato() - 1.0f) > 0.0005f)
            item.set("vibrato", percent(note.getVibrato()));
        if (std::abs(note.getPitchDrift() - 1.0f) > 0.0005f)
            item.set("drift", percent(note.getPitchDrift()));
        if (std::abs(note.getTiltLeft()) > 0.0005f)
            item.set("slope_left", rounded(note.getTiltLeft()));
        if (std::abs(note.getTiltRight()) > 0.0005f)
            item.set("slope_right", rounded(note.getTiltRight()));
        if (note.getSmoothLeftFrames() != 0)
            item.set("smooth_left_ms", rounded(framesToSeconds(note.getSmoothLeftFrames()) * 1000.0, 10.0));
        if (note.getSmoothRightFrames() != 0)
            item.set("smooth_right_ms", rounded(framesToSeconds(note.getSmoothRightFrames()) * 1000.0, 10.0));
        if (note.getMacroPitchCenter() > 0.05f)
            item.set("correction_strength", rounded(note.getMacroPitchCenter()));
        if (note.hasBakedDeltaPitch())
            item.set("curve_drawn", true);
        if (note.getStartFrame() != note.getSrcStartFrame() || note.getEndFrame() != note.getSrcEndFrame())
            item.set("original_start", rounded(framesToSeconds(note.getSrcStartFrame())))
                .set("original_end", rounded(framesToSeconds(note.getSrcEndFrame())));
        if (note.isSelected())
            item.set("selected", true);
        notes.add(item);
    }

    Object reply;
    reply.set("revision", revision(host)).set("total", matching).set("notes", notes);
    if (page.offset + notes.size() < matching)
        reply.set("next_offset", page.offset + notes.size());
    return Result::success(reply);
}

Result commands::editNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (host.getCommandProject()->isPolyphonic())
        return editPolyphonicNotes(host, arguments);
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

    const juce::StringArray common{"shift", "level_db", "sibilant_balance", "vibrato", "drift", "formant_semitones",
                                  "slope_left", "slope_right", "smooth_left_ms", "smooth_right_ms"};
    juce::StringArray known = common;
    if (edits != nullptr)
        known.addArray({"id", "pitch", "start", "end", "move"});

    std::vector<Note*> levelNotes;
    std::vector<float> oldLevels, newLevels, oldBalances, newBalances;
    std::vector<NoteStateAction::Change> states;
    NoteTimingPlan timing(project);
    bool onlyPitch = true;
    std::set<const Note*> changed;
    for (size_t i = 0; i < wanted.size(); ++i)
    {
        auto* note = wanted[i].first;
        const auto& edit = wanted[i].second;
        const auto fail = [&](const juce::String& why) {
            return Result::failure((edits != nullptr ? "Edit " + juce::String(static_cast<int>(i) + 1)
                                                     : "Note " + juce::String(note->getId()))
                                   + ": " + why + " Nothing was changed.");
        };
        if (const auto unknown = findUnknownField(edit, known))
            return fail(*unknown);
        if (edit.getDynamicObject()->getProperties().size() < (edits != nullptr ? 2 : 1))
            return fail("it changes nothing: say what to change.");

        juce::String problem;
        const auto level = numberIn(edit, "level_db", kMinLevelDb, kMaxLevelDb, problem);
        const auto balance = numberIn(edit, "sibilant_balance", -100.0, 100.0, problem);
        const auto vibrato = numberIn(edit, "vibrato", -1000.0, 1000.0, problem);
        const auto drift = numberIn(edit, "drift", -1000.0, 1000.0, problem);
        const auto formant = numberIn(edit, "formant_semitones", -12.0, 12.0, problem);
        const auto slopeLeft = numberIn(edit, "slope_left", -24.0, 24.0, problem);
        const auto slopeRight = numberIn(edit, "slope_right", -24.0, 24.0, problem);
        const auto smoothLeft = numberIn(edit, "smooth_left_ms", 0.0, kMaxSmoothMs, problem);
        const auto smoothRight = numberIn(edit, "smooth_right_ms", 0.0, kMaxSmoothMs, problem);
        const auto pitch = numberIn(edit, "pitch", MIN_MIDI_NOTE, MAX_MIDI_NOTE, problem);
        const auto shift = numberIn(edit, "shift", -72.0, 72.0, problem);
        const double duration = project.getAudioData().getDuration();
        const auto start = numberIn(edit, "start", 0.0, duration + kTimeTolerance, problem);
        const auto end = numberIn(edit, "end", 0.0, duration + kTimeTolerance, problem);
        const auto move = numberIn(edit, "move", -duration, duration, problem);
        if (problem.isNotEmpty())
            return fail(problem);
        if (pitch && shift)
            return fail("give either pitch or shift, not both.");
        if (move && (start || end))
            return fail("give either move, or start and end, not both.");

        auto state = NoteState::capture(*note);
        if (vibrato)
            state.vibrato = static_cast<float>(*vibrato / 100.0);
        if (drift)
            state.drift = static_cast<float>(*drift / 100.0);
        if (formant)
            state.formant = static_cast<float>(*formant);
        if (smoothLeft)
            state.smoothLeftFrames = frameAt(*smoothLeft / 1000.0);
        if (smoothRight)
            state.smoothRightFrames = frameAt(*smoothRight / 1000.0);
        if (slopeLeft || slopeRight)
            state.setSlopes(slopeLeft ? static_cast<float>(*slopeLeft) : state.slopeLeft,
                            slopeRight ? static_cast<float>(*slopeRight) : state.slopeRight);
        if (pitch || shift)
        {
            const float to = pitch ? static_cast<float>(*pitch) - state.pitchOffset
                                   : state.midi + static_cast<float>(*shift);
            if (differs(to, state.midi))
                state.setMidi(to);
        }
        const auto before = NoteState::capture(*note);
        if (!state.sameSound(before))
        {
            const double target = state.midi + state.pitchOffset;
            if (target < MIN_MIDI_NOTE || target > MAX_MIDI_NOTE)
                return fail("the pitch would be " + juce::String(target, 2) + "; it must be from "
                            + juce::String(MIN_MIDI_NOTE) + " to " + juce::String(MAX_MIDI_NOTE) + ".");
            auto pitchOnly = before;
            pitchOnly.midi = state.midi;
            onlyPitch = onlyPitch && state.sameSound(pitchOnly);
            states.push_back({note, std::move(state)});
            changed.insert(note);
        }

        const float newLevel = level ? static_cast<float>(*level) : note->getVolumeDb();
        const float newBalance = balance ? static_cast<float>(*balance / 100.0) : note->getSibilantBalance();
        if (differs(newLevel, note->getVolumeDb()) || differs(newBalance, note->getSibilantBalance()))
        {
            levelNotes.push_back(note);
            oldLevels.push_back(note->getVolumeDb());
            newLevels.push_back(newLevel);
            oldBalances.push_back(note->getSibilantBalance());
            newBalances.push_back(newBalance);
            changed.insert(note);
        }

        if (start)
            timing.setStart(*note, frameAt(*start));
        if (end)
            timing.setEnd(*note, frameAt(*end));
        if (const int frames = move ? frameAt(*move) : 0; frames != 0)
        {
            timing.setStart(*note, note->getStartFrame() + frames);
            timing.setEnd(*note, note->getEndFrame() + frames);
        }
    }

    std::vector<NoteTimingState> timingBefore, timingAfter;
    if (const auto why = timing.resolve(timingBefore, timingAfter); why.isNotEmpty())
        return Result::failure("The new times are not possible: " + why + " Nothing was changed.");
    for (const auto& state : timingAfter)
        changed.insert(state.note);

    std::vector<std::unique_ptr<UndoableAction>> actions;
    if (!levelNotes.empty())
        actions.push_back(gainedit::noteGains(project, levelNotes, oldLevels, newLevels, oldBalances, newBalances,
                                              host.getLevelsChangedCallback(),
                                              oldLevels == newLevels     ? "Change Sibilant Balance"
                                              : oldBalances == newBalances ? "Change Note Level"
                                                                           : "Change Note Levels"));
    if (!states.empty())
        actions.push_back(std::make_unique<NoteStateAction>(project, states,
                                                            onlyPitch ? "Set Note Pitch" : "Change Note Shape"));
    if (!timingAfter.empty())
        actions.push_back(std::make_unique<TimingAction>(project, timingBefore, timingAfter));
    if (actions.size() == 1)
        host.applyCommandAction(std::move(actions.front()));
    else if (!actions.empty())
        host.applyCommandAction(std::make_unique<CompositeAction>(std::move(actions), "Edit Notes"));
    return changedReply(host, static_cast<int>(changed.size()));
}

//==============================================================================
static std::vector<breathnotes::Placement> getBreathNotes(const Project& project)
{
    std::vector<breathnotes::Placement> breaths;
    for (const auto& placement : breathnotes::place(project, breathnotes::Layout::committed))
        if (placement.drawn && placement.breath)
            breaths.push_back(placement);
    return breaths;
}

Result commands::getBreaths(CommandHost& host, const juce::var&)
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

Result commands::editBreaths(CommandHost& host, const juce::var& arguments)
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
static juce::String whyNotMergeable(const Project& project, const Note& first, const Note& second)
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

Result commands::restructureNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (host.getCommandProject()->isPolyphonic())
        return restructurePolyphonicNotes(host, arguments);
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

//==============================================================================
// The notes a tool is to work on: "ids", or every one with "all": true.
static std::optional<Result> findTargets(CommandHost& host, const juce::var& arguments, std::vector<Note*>& notes)
{
    auto& project = *host.getCommandProject();
    const auto* ids = arguments["ids"].getArray();
    const bool all = static_cast<bool>(arguments["all"]);
    if (all == (ids != nullptr) || (ids != nullptr && ids->isEmpty()))
        return Result::failure("Give either ids, a list of note ids, or \"all\": true for every note.");
    std::map<juce::int64, Note*> byId;
    for (auto& note : project.getNotes())
        if (!note.isRest())
        {
            byId.emplace(note.getId(), &note);
            if (all)
                notes.push_back(&note);
        }
    std::set<juce::int64> seen;
    if (ids != nullptr)
        for (const auto& value : *ids)
        {
            const auto id = wholeNumber(value);
            const auto found = id ? byId.find(*id) : byId.end();
            if (found == byId.end())
                return Result::failure("There is no note with id " + value.toString()
                                       + ". Nothing was changed. Call get_notes again.");
            if (seen.insert(*id).second)
                notes.push_back(found->second);
        }
    return std::nullopt;
}

static Result applyStates(CommandHost& host, std::vector<NoteStateAction::Change> changes, const juce::String& name,
                          Object extra = {})
{
    const int count = static_cast<int>(changes.size());
    if (count > 0)
        host.applyCommandAction(std::make_unique<NoteStateAction>(*host.getCommandProject(), changes, name));
    return Result::success(extra.set("changed", count).set("revision", revision(host)));
}

Result commands::snapNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"ids", "all", "to"}))
        return *problem;
    if (host.getCommandProject()->isPolyphonic())
        return snapPolyphonicNotes(host, arguments);
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    std::vector<Note*> notes;
    if (const auto problem = findTargets(host, arguments, notes))
        return *problem;
    SnapTarget target(host);
    if (const auto problem = target.read(arguments["to"].toString()))
        return *problem;

    std::vector<NoteStateAction::Change> changes;
    juce::Array<juce::var> unmatched;
    for (auto* note : notes)
    {
        const auto snapped = target.find(note->getAdjustedMidiNote(), framesToSeconds(note->getStartFrame()),
                                         framesToSeconds(note->getEndFrame()));
        if (!snapped)
            unmatched.add(note->getId());
        if (!snapped || std::abs(*snapped - note->getAdjustedMidiNote()) <= 0.001f)
            continue;
        auto state = NoteState::capture(*note);
        state.setMidi(*snapped);
        state.pitchOffset = 0.0f;
        changes.push_back({note, std::move(state)});
    }
    Object extra;
    if (!unmatched.isEmpty())
        extra.set("no_reference_note", unmatched);
    return applyStates(host, std::move(changes), "Snap Note Pitch", extra);
}

// The Correct Pitch popup (PianoRollWorkspaceView::showPitchCenterPopup): the
// same rules, from each note's pitch before any earlier correction.
Result commands::correctPitch(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"ids", "all", "strength", "to", "drift_correction"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();
    std::vector<Note*> notes;
    if (const auto problem = findTargets(host, arguments, notes))
        return *problem;
    juce::String problem;
    const auto strength = numberIn(arguments, "strength", 0.0, 100.0, problem);
    const auto driftCorrection = numberIn(arguments, "drift_correction", 0.0, 100.0, problem);
    const auto to = arguments["to"].toString();
    if (problem.isEmpty() && !strength && !driftCorrection)
        problem = "Give strength, drift_correction or both.";
    if (problem.isEmpty() && to.isNotEmpty() && to != "semitone" && to != "scale")
        problem = "to must be \"semitone\" or \"scale\".";
    if (problem.isNotEmpty())
        return Result::failure(problem);

    const auto shown = project.getScaleMode();
    const auto scale = shown == ScaleMode::None || shown == ScaleMode::Chromatic ? project.getPreferredScaleMode()
                                                                                 : shown;
    std::vector<NoteStateAction::Change> changes;
    for (auto* note : notes)
    {
        const auto before = NoteState::capture(*note);
        auto state = before;
        if (driftCorrection)
            state.drift = static_cast<float>(1.0 - *driftCorrection / 100.0);
        if (strength)
        {
            const auto amount = static_cast<float>(*strength);
            const float source = state.uncorrectedMidi;
            const float centre = to == "scale" ? ScaleUtils::snapMidiToScale(source, scale, project.getScaleRootNote(),
                                                                             project.getPitchReferenceHz())
                                               : std::round(source);
            const float deviation = source - centre, allowed = (100.0f - amount) * 0.005f;
            state.correctionStrength = amount;
            state.midi = to == "scale" ? centre + deviation * ((100.0f - amount) / 100.0f)
                         : std::abs(deviation) > allowed ? centre + std::copysign(allowed, deviation)
                                                         : source;
        }
        if (!state.sameSound(before) || differs(state.correctionStrength, before.correctionStrength))
            changes.push_back({note, std::move(state)});
    }
    const int count = static_cast<int>(changes.size());
    if (count > 0)
        host.applyCommandAction(std::make_unique<NoteStateAction>(
            project, changes, "Pitch Macro",
            strength ? std::optional<float>(static_cast<float>(*strength)) : std::nullopt));
    return changedReply(host, count);
}

Result commands::restoreNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"ids", "all", "what"}))
        return *problem;
    if (host.getCommandProject()->isPolyphonic())
        return restorePolyphonicNotes(host, arguments);
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();
    std::vector<Note*> notes;
    if (const auto problem = findTargets(host, arguments, notes))
        return *problem;
    const auto what = arguments["what"].toString();
    const bool everything = what == "everything";
    if (!juce::StringArray{"pitch", "formant", "level", "timing", "everything"}.contains(what))
        return Result::failure("what must be \"pitch\", \"formant\", \"level\", \"timing\" or \"everything\".");

    std::set<const Note*> changed;
    std::vector<std::unique_ptr<UndoableAction>> actions;
    if (everything || what == "level")
    {
        std::vector<Note*> edited;
        std::vector<float> levels, balances;
        for (auto* note : notes)
            if (note->getVolumeDb() != 0.0f || note->getSibilantBalance() != 0.0f)
            {
                edited.push_back(note);
                levels.push_back(note->getVolumeDb());
                balances.push_back(note->getSibilantBalance());
                changed.insert(note);
            }
        const std::vector<float> zeros(edited.size(), 0.0f);
        if (!edited.empty())
            actions.push_back(gainedit::noteGains(project, edited, levels, zeros, balances, zeros,
                                                  host.getLevelsChangedCallback(), "Restore Amplitude"));
    }
    std::vector<NoteStateAction::Change> states;
    for (auto* note : notes)
    {
        const auto before = NoteState::capture(*note);
        auto state = before;
        if (everything || what == "pitch")
            state.restorePitch(*note);
        if (everything || what == "formant")
            state.formant = 0.0f;
        if (state.sameSound(before))
            continue;
        changed.insert(note);
        states.push_back({note, std::move(state)});
    }
    if (!states.empty())
        actions.push_back(std::make_unique<NoteStateAction>(project, states,
                                                            what == "formant" ? "Restore Formant" : "Restore Pitch"));
    if (everything || what == "timing")
    {
        NoteTimingPlan plan(project);
        for (auto* note : notes)
        {
            plan.setStart(*note, note->getSrcStartFrame());
            plan.setEnd(*note, note->getSrcEndFrame());
        }
        std::vector<NoteTimingState> before, after;
        if (const auto why = plan.resolve(before, after); why.isNotEmpty())
            return Result::failure("The timing of these notes alone can't be restored: " + why
                                   + " Restore the notes around them too. Nothing was changed.");
        for (const auto& state : after)
            changed.insert(state.note);
        if (!after.empty())
            actions.push_back(std::make_unique<TimingAction>(project, before, after, "Restore Timing"));
    }
    if (actions.size() == 1)
        host.applyCommandAction(std::move(actions.front()));
    else if (!actions.empty())
        host.applyCommandAction(std::make_unique<CompositeAction>(std::move(actions), "Restore All Edits"));
    return changedReply(host, static_cast<int>(changed.size()));
}

//==============================================================================
// The pitch drawn on screen: every frame, without vibrato of its own.
static std::vector<float> pitchCurve(const AudioData& audio)
{
    std::vector<float> curve(audio.f0.size(), 0.0f);
    for (size_t i = 0; i < curve.size(); ++i)
        curve[i] = (i < audio.basePitch.size() ? audio.basePitch[i] : 0.0f)
                   + (i < audio.deltaPitch.size() ? audio.deltaPitch[i] : 0.0f);
    return curve;
}

static std::vector<bool> noteFrames(const Project& project, size_t frames)
{
    std::vector<bool> inNote(frames, false);
    for (const auto& note : project.getNotes())
        if (!note.isRest())
            for (int f = std::max(0, note.getStartFrame()); f < std::min(note.getEndFrame(), static_cast<int>(frames)); ++f)
                inNote[static_cast<size_t>(f)] = true;
    return inNote;
}

Result commands::getPitchCurve(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    const auto& project = *host.getCommandProject();
    const auto curve = pitchCurve(project.getAudioData());
    const auto inNote = noteFrames(project, curve.size());
    juce::String problem;
    const double duration = framesToSeconds(static_cast<int>(curve.size()));
    const auto from = numberIn(arguments, "from_seconds", 0.0, 1.0e6, problem);
    const auto to = numberIn(arguments, "to_seconds", 0.0, 1.0e6, problem);
    const auto step = numberIn(arguments, "step_ms", 1.0, 1000.0, problem);
    if (problem.isNotEmpty())
        return Result::failure(problem);
    const int first = std::max(0, frameAt(from.value_or(0.0)));
    const int last = std::min(static_cast<int>(curve.size()), frameAt(std::min(to.value_or(duration), duration)));
    const int hop = std::max(1, frameAt(step.value_or(0.0) / 1000.0));
    if ((last - first + hop - 1) / hop > kMaxCurvePoints)
        return Result::failure("That is too much for one reply: at most " + juce::String(kMaxCurvePoints)
                               + " points. Ask for a shorter time, or a longer step_ms.");
    juce::Array<juce::var> values;
    for (int f = first; f < last; f += hop)
        values.add(inNote[static_cast<size_t>(f)] ? juce::var(rounded(curve[static_cast<size_t>(f)], 100.0))
                                                  : juce::var());
    return Result::success(Object().set("revision", revision(host))
                               .set("start", rounded(framesToSeconds(first), 1.0e5))
                               .set("step_seconds", rounded(framesToSeconds(hop), 1.0e6))
                               .set("pitches", values));
}

// The Pitch Drawing Tool (PitchDrawingHandler): the curve through the points
// replaces what is between them, and each note it touches is left without the
// slopes, vibrato and drift settings it was drawn over.
Result commands::drawPitch(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkVocalNotes(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"points"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();
    const auto& audio = project.getAudioData();
    const auto original = pitchCurve(audio);
    const auto inNote = noteFrames(project, original.size());

    const auto* points = arguments["points"].getArray();
    if (points == nullptr || points->size() < 2 || points->size() > kMaxEditsPerCommand)
        return Result::failure("points must be a list of at least two points, each with at_seconds and pitch.");
    std::map<int, float> anchors;
    for (int i = 0; i < points->size(); ++i)
    {
        const auto& point = points->getReference(i);
        const auto fail = [i](const juce::String& why) {
            return Result::failure("Point " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
        };
        if (const auto unknown = findUnknownField(point, {"at_seconds", "pitch"}))
            return fail(*unknown);
        juce::String problem;
        const auto at = numberIn(point, "at_seconds", 0.0, 1.0e6, problem);
        const auto pitch = numberIn(point, "pitch", MIN_MIDI_NOTE, MAX_MIDI_NOTE, problem);
        if (problem.isNotEmpty() || !at || !pitch)
            return fail(problem.isNotEmpty() ? problem : juce::String("give both at_seconds and pitch."));
        const int frame = frameAt(*at);
        if (frame >= static_cast<int>(inNote.size()) || !inNote[static_cast<size_t>(frame)])
            return fail("there is no note at " + juce::String(*at, 3) + " s.");
        anchors[frame] = static_cast<float>(*pitch);
    }
    if (anchors.size() < 2)
        return Result::failure("The points are all at the same time. Nothing was changed.");

    auto drawn = original;
    for (auto left = anchors.begin(), right = std::next(left); right != anchors.end(); ++left, ++right)
        for (int f = left->first; f <= right->first; ++f)
        {
            const float t = static_cast<float>(f - left->first) / static_cast<float>(right->first - left->first);
            const float eased = t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
            drawn[static_cast<size_t>(f)] = juce::jmap(eased, left->second, right->second);
        }

    // The base curve the composition will use under the redrawn notes.
    auto notes = project.getNotes();
    std::vector<NoteStateAction::Change> changes;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        auto& note = notes[i];
        if (note.isRest() || note.getEndFrame() <= anchors.begin()->first
            || note.getStartFrame() > anchors.rbegin()->first)
            continue;
        const auto before = NoteState::capture(note);
        NoteState state;
        state.formant = before.formant;
        state.pitchOffset = before.pitchOffset;
        state.setMidi(drawnNoteCentre(before.midi, original, drawn, audio.voicedMask, note.getStartFrame(),
                                      note.getEndFrame()));
        state.applyTo(note);
        changes.push_back({&project.getNotes()[i], std::move(state)});
    }
    const auto base = PitchCurveProcessor::basePitchForNotes(notes, static_cast<int>(original.size()));
    for (auto& change : changes)
    {
        const int start = change.note->getStartFrame(), length = std::max(0, change.note->getDurationFrames());
        change.after.drawnCurve.assign(static_cast<size_t>(length), 0.0f);
        for (int i = 0; i < length; ++i)
            if (const auto f = static_cast<size_t>(start + i); start + i >= 0 && f < drawn.size() && f < base.size())
                change.after.drawnCurve[static_cast<size_t>(i)] = drawn[f] - base[f];
    }
    return applyStates(host, std::move(changes), "Apply Pitch Drawing");
}
