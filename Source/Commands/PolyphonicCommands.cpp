// The notes and chords of a polyphonic take.

#include "CommandTools.h"
#include "Commands.h"
#include "SnapTarget.h"

#include "../Models/PolyphonicAssignment.h"
#include "../Undo/ChordBoundariesAction.h"
#include "../Undo/PolyphonicAssignmentAction.h"
#include "../Undo/PolyphonicEditAction.h"

#include <algorithm>
#include <map>
#include <set>

using namespace commandtools;

namespace
{
using Edits = Project::PolyphonicEdits;

// As PolyphonicNoteLayer's drags.
constexpr float kMaxSemitones = 36.0f;
constexpr double kMaxStretch = 4.0;
constexpr double kEndMarginSeconds = 0.05;
constexpr double kMinChordSeconds = 0.05;

/** The take's notes with edits on them. A note is named by its index, a copy
 *  by its key in the edits (-2 and below). */
class Notes
{
public:
    Notes(const Project& project, Edits edits)
        : take(project.getPolyphonicTake()), analysis(*take->analysis), edits(std::move(edits)),
          takeSeconds(project.getAudioData().getDuration()) {}
    explicit Notes(const Project& project) : Notes(project, project.getPolyphonicEdits()) {}

    std::shared_ptr<const PolyphonicTake> take;
    const polyphonic::Analysis& analysis;
    Edits edits;

    // The note a key plays, or -1.
    int sourceOf(int key) const
    {
        if (!polyphonic::isCopyKey(key))
            return key >= 0 && key < static_cast<int>(analysis.notes.size()) ? key : -1;
        const auto found = edits.find(key);
        return found != edits.end() ? found->second.copyOf : -1;
    }
    bool isNote(int key) const
    {
        const int source = sourceOf(key);
        return source >= 0 && source < static_cast<int>(analysis.notes.size())
               && analysis.notes[static_cast<size_t>(source)].active;
    }
    const polyphonic::Note& note(int key) const { return analysis.notes[static_cast<size_t>(sourceOf(key))]; }
    polyphonic::NoteEdit edit(int key) const
    {
        const auto found = edits.find(key);
        return found != edits.end() ? found->second : polyphonic::NoteEdit{};
    }
    std::vector<int> all() const
    {
        std::vector<int> keys;
        for (size_t i = 0; i < analysis.notes.size(); ++i)
            if (analysis.notes[i].active)
                keys.push_back(static_cast<int>(i));
        for (const auto& [key, unused] : edits)
            if (polyphonic::isCopyKey(key) && isNote(key))
                keys.push_back(key);
        return keys;
    }

    float pitch(int key) const { return note(key).medianMidi() + edit(key).semitones; }
    double start(int key) const { return played(key, note(key).startFrame); }
    double end(int key) const { return played(key, note(key).endFrame); }

    // Puts the note at these times (its attack keeps its speed, as when its
    // ends are dragged); why not when it can't be.
    juce::String setTimes(int key, double newStart, double newEnd)
    {
        const auto& n = note(key);
        auto changed = edit(key);
        const double oldLength = end(key) - start(key);
        if (differs(newEnd - newStart, oldLength))
        {
            const auto map = polyphonic::stretchMap(analysis, sourceOf(key), changed);
            const double whole = n.endFrame - n.startFrame, span = n.endFrame - map.anchor;
            if (n.f0.empty() || span < 2.0 || whole <= 0.0)
                return "it is too short to change its length.";
            const double frames = (newEnd - newStart) / analysis.frameToSeconds(1.0);
            const double ratio = frames < whole ? frames / whole : (frames - (map.anchor - n.startFrame)) / span;
            if (ratio * whole < 1.0)
                return "it would have no length left.";
            if (ratio > kMaxStretch)
                return "it can be made at most " + juce::String(kMaxStretch, 0) + " times as long.";
            changed.stretch = static_cast<float>(ratio);
        }
        changed.timeOffsetSeconds = newStart - analysis.frameToSeconds(n.startFrame);
        if (std::abs(changed.timeOffsetSeconds) < 1.0e-6)
            changed.timeOffsetSeconds = 0.0;
        if (newStart < -1.0e-6 || newStart > takeSeconds - kEndMarginSeconds)
            return "it would start outside the take (0 to " + juce::String(takeSeconds, 3) + " s).";
        edits[key] = changed;
        return {};
    }

private:
    double played(int key, double frame) const
    {
        const auto e = edit(key);
        return analysis.frameToSeconds(polyphonic::stretchMap(analysis, sourceOf(key), e).outputFrame(frame))
               + e.timeOffsetSeconds;
    }
    double takeSeconds;
};

std::optional<Result> checkPolyphonic(CommandHost& host)
{
    if (const auto problem = checkOpen(host))
        return problem;
    if (!host.getCommandProject()->isPolyphonic())
        return Result::failure("This is a vocal take. This tool works only on polyphonic takes.");
    return std::nullopt;
}

// The note ids in a list, checked; `problem` says what is wrong with it.
std::vector<int> readIds(const Notes& notes, const juce::var& value, bool candidates, juce::String& problem)
{
    std::vector<int> keys;
    if (const auto* list = value.getArray())
        for (const auto& item : *list)
        {
            const auto id = wholeNumber(item);
            const int key = id && std::abs(*id) < 1000000 ? static_cast<int>(*id) : -1;
            const int source = notes.sourceOf(key);
            if (source < 0 || (candidates ? polyphonic::isCopyKey(key) : !notes.isNote(key)))
            {
                problem = "There is no note with id " + item.toString() + ". Nothing was changed. Call get_notes again.";
                return {};
            }
            if (std::find(keys.begin(), keys.end(), key) == keys.end())
                keys.push_back(key);
        }
    return keys;
}

std::optional<Result> findTargets(const juce::var& arguments, const Notes& notes, std::vector<int>& keys)
{
    const auto* ids = arguments["ids"].getArray();
    const bool all = static_cast<bool>(arguments["all"]);
    if (all == (ids != nullptr) || (ids != nullptr && ids->isEmpty()))
        return Result::failure("Give either ids, a list of note ids, or \"all\": true for every note.");
    juce::String problem;
    keys = all ? notes.all() : readIds(notes, arguments["ids"], false, problem);
    if (problem.isNotEmpty())
        return Result::failure(problem);
    return std::nullopt;
}

int countChanges(const Edits& before, const Edits& after)
{
    std::set<int> keys;
    const auto look = [&keys](const Edits& a, const Edits& b) {
        for (const auto& [key, edit] : a)
        {
            const auto other = b.find(key);
            if (other != b.end() ? !(other->second == edit) : !edit.isIdentity())
                keys.insert(key);
        }
    };
    look(before, after);
    look(after, before);
    return static_cast<int>(keys.size());
}

Result applyEdits(CommandHost& host, const Edits& after, const juce::String& name, Object extra = {})
{
    auto& project = *host.getCommandProject();
    const auto before = project.getPolyphonicEdits();
    const int count = countChanges(before, after);
    if (count > 0)
        host.applyCommandAction(std::make_unique<PolyphonicEditAction>(project, before, after, name,
                                                                       host.getPolyphonicEditsChangedCallback()));
    return Result::success(extra.set("changed", count).set("revision", revision(host)));
}

// Changes which notes were detected; its masks and audio are rebuilt after.
void applyDetection(CommandHost& host, PolyphonicAssignmentAction::State after, const juce::String& name)
{
    auto& project = *host.getCommandProject();
    const auto take = project.getPolyphonicTake();
    PolyphonicAssignmentAction::State before{take->analysis->notes, project.getPolyphonicEdits(),
                                             polyphonicassignment::thresholdOf(project), noteLevels(*take)};
    host.applyCommandAction(std::make_unique<PolyphonicAssignmentAction>(project, std::move(before), std::move(after),
                                                                         name, host.getDetectionChangedCallback()));
}
} // namespace

//==============================================================================
Result commands::getPolyphonicNotes(CommandHost& host, const juce::var& arguments)
{
    const auto& project = *host.getCommandProject();
    const Notes notes(project);
    NotePage page;
    if (const auto problem = page.read(arguments))
        return *problem;
    const auto selectedIds = host.getSelectedNoteIds();
    const std::set<juce::int64> selected(selectedIds.begin(), selectedIds.end());

    auto keys = notes.all();
    if (static_cast<bool>(arguments["include_candidates"]))
        for (size_t i = 0; i < notes.analysis.notes.size(); ++i)
            if (!notes.analysis.notes[i].active && !notes.analysis.notes[i].f0.empty())
                keys.push_back(static_cast<int>(i));
    std::stable_sort(keys.begin(), keys.end(), [&notes](int a, int b) { return notes.start(a) < notes.start(b); });

    juce::Array<juce::var> list;
    juce::int64 matching = 0;
    for (const int key : keys)
    {
        if (!page.covers(notes.start(key), notes.end(key)) || (page.selectedOnly && selected.count(key) == 0))
            continue;
        if (matching++ < page.offset || list.size() >= page.limit)
            continue;
        const auto& note = notes.note(key);
        const auto edit = notes.edit(key);
        Object item;
        item.set("id", key)
            .set("start", rounded(notes.start(key)))
            .set("end", rounded(notes.end(key)))
            .set("pitch", rounded(notes.pitch(key)))
            .set("name", pitchName(notes.pitch(key), project.getPitchReferenceHz()))
            .set("original_pitch", rounded(note.medianMidi()));
        if (edit.timeOffsetSeconds != 0.0 || edit.stretch != 1.0f)
            item.set("original_start", rounded(notes.analysis.frameToSeconds(note.startFrame)))
                .set("original_end", rounded(notes.analysis.frameToSeconds(note.endFrame)));
        if (std::abs(edit.gainDb) > 0.001f)
            item.set("level_db", rounded(edit.gainDb));
        if (edit.mute)
            item.set("muted", true);
        if (polyphonic::isCopyKey(key))
            item.set("copy_of", edit.copyOf);
        if (!note.active)
            item.set("candidate", true).set("probability", rounded(note.probability));
        if (selected.count(key) != 0)
            item.set("selected", true);
        list.add(item);
    }
    Object reply;
    reply.set("revision", revision(host)).set("total", matching).set("notes", list);
    if (page.offset + list.size() < matching)
        reply.set("next_offset", page.offset + list.size());
    return Result::success(reply);
}

Result commands::editPolyphonicNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    Notes notes(*host.getCommandProject());
    const auto all = arguments["all"];
    const auto* edits = arguments["edits"].getArray();
    if (all.isVoid() == (edits == nullptr) || (!all.isVoid() && !all.isObject())
        || (edits != nullptr && (edits->isEmpty() || edits->size() > kMaxEditsPerCommand)))
        return Result::failure("Give either edits, a list with one entry for each note, or all, one change for every note.");

    std::vector<std::pair<int, juce::var>> wanted;
    if (edits == nullptr)
        for (const int key : notes.all())
        {
            if (!notes.edit(key).mute || !all["muted"].isVoid())
                wanted.emplace_back(key, all);
        }
    else
        for (const auto& edit : *edits)
            wanted.emplace_back(0, edit);

    juce::StringArray known{"shift", "level_db", "muted"};
    if (edits != nullptr)
        known.addArray({"id", "pitch", "start", "end", "move"});
    std::set<int> seen;
    for (size_t i = 0; i < wanted.size(); ++i)
    {
        auto& [key, edit] = wanted[i];
        const auto fail = [&, index = static_cast<int>(i)](const juce::String& why) {
            return Result::failure((edits != nullptr ? "Edit " + juce::String(index + 1) : juce::String("all")) + ": "
                                   + why + " Nothing was changed.");
        };
        if (edits != nullptr)
        {
            const auto id = wholeNumber(edit["id"]);
            key = id && std::abs(*id) < 1000000 ? static_cast<int>(*id) : -1;
            if (!notes.isNote(key))
                return fail("there is no note with id " + edit["id"].toString() + ". Call get_notes again.");
            if (!seen.insert(key).second)
                return fail("note " + juce::String(key) + " is in the list twice.");
        }
        if (const auto unknown = findUnknownField(edit, known))
            return fail(*unknown + " (On a polyphonic take: pitch, shift, level_db, start, end, move, muted.)");
        if (edit.getDynamicObject()->getProperties().size() < (edits != nullptr ? 2 : 1))
            return fail("it changes nothing: say what to change.");

        juce::String problem;
        const auto pitch = numberIn(edit, "pitch", MIN_MIDI_NOTE, MAX_MIDI_NOTE, problem);
        const auto shift = numberIn(edit, "shift", -2.0 * kMaxSemitones, 2.0 * kMaxSemitones, problem);
        const auto level = numberIn(edit, "level_db", kMinLevelDb, kMaxLevelDb, problem);
        const auto start = numberIn(edit, "start", 0.0, 1.0e6, problem);
        const auto end = numberIn(edit, "end", 0.0, 1.0e6, problem);
        const auto move = numberIn(edit, "move", -1.0e6, 1.0e6, problem);
        if (problem.isNotEmpty())
            return fail(problem);
        if (pitch && shift)
            return fail("give either pitch or shift, not both.");
        if (move && (start || end))
            return fail("give either move, or start and end, not both.");
        if (!edit["muted"].isVoid() && !edit["muted"].isBool())
            return fail("muted must be true or false.");

        auto changed = notes.edit(key);
        if (!edit["muted"].isVoid())
            changed.mute = static_cast<bool>(edit["muted"]);
        else if (changed.mute)
            return fail("note " + juce::String(key) + " is muted. Unmute it first, or in the same edit.");
        if (level)
            changed.gainDb = static_cast<float>(*level);
        if (pitch || shift)
        {
            changed.semitones = pitch ? static_cast<float>(*pitch) - notes.note(key).medianMidi()
                                      : changed.semitones + static_cast<float>(*shift);
            if (std::abs(changed.semitones) > kMaxSemitones)
                return fail("a note can move at most " + juce::String(kMaxSemitones, 0)
                            + " semitones from where it was recorded.");
            if (std::abs(changed.semitones) <= 0.0005f)
                changed.semitones = 0.0f;
        }
        const double oldStart = notes.start(key), oldEnd = notes.end(key);
        notes.edits[key] = changed;
        if (start || end || move)
            if (const auto why = notes.setTimes(key, start.value_or(oldStart + move.value_or(0.0)),
                                                end.value_or(start ? std::max(oldEnd, *start) : oldEnd + move.value_or(0.0)));
                why.isNotEmpty())
                return fail(why);
    }
    return applyEdits(host, notes.edits, "Edit Notes");
}

Result commands::snapPolyphonicNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    Notes notes(*host.getCommandProject());
    std::vector<int> keys;
    if (const auto problem = findTargets(arguments, notes, keys))
        return *problem;
    SnapTarget target(host);
    if (const auto problem = target.read(arguments["to"].toString()))
        return *problem;
    juce::Array<juce::var> unmatched;
    for (const int key : keys)
    {
        auto edit = notes.edit(key);
        if (edit.mute)
            continue;
        const float pitch = notes.pitch(key);
        const auto snapped = target.find(pitch, notes.start(key), notes.end(key));
        if (!snapped)
            unmatched.add(key);
        else if (std::abs(*snapped - pitch) > 1.0e-5f)
        {
            edit.semitones = juce::jlimit(-kMaxSemitones, kMaxSemitones, edit.semitones + *snapped - pitch);
            notes.edits[key] = edit;
        }
    }
    Object extra;
    if (!unmatched.isEmpty())
        extra.set("no_reference_note", unmatched);
    return applyEdits(host, notes.edits, "Snap Note Pitch", extra);
}

Result commands::restorePolyphonicNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    Notes notes(*host.getCommandProject());
    std::vector<int> keys;
    if (const auto problem = findTargets(arguments, notes, keys))
        return *problem;
    const auto what = arguments["what"].toString();
    if (!juce::StringArray{"pitch", "level", "timing", "everything"}.contains(what))
        return Result::failure("On a polyphonic take, what must be \"pitch\", \"level\", \"timing\" or \"everything\".");
    for (const int key : keys)
    {
        const auto found = notes.edits.find(key);
        if (found == notes.edits.end())
            continue;
        auto& edit = found->second;
        if (what == "everything")
            notes.edits.erase(found); // a copy goes
        else if (what == "pitch")
        {
            edit.semitones = 0.0f;
            edit.pitchCurve.clear();
        }
        else if (what == "level")
            edit.gainDb = 0.0f;
        else if (!edit.isCopy()) // a copy's place is where it was put
        {
            edit.timeOffsetSeconds = 0.0;
            edit.stretch = 1.0f;
        }
    }
    return applyEdits(host, notes.edits, "Restore Original");
}

Result commands::copyNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkPolyphonic(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"copies"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    Notes notes(*host.getCommandProject());
    const auto* copies = arguments["copies"].getArray();
    if (copies == nullptr || copies->isEmpty() || copies->size() > kMaxEditsPerCommand)
        return Result::failure("copies must be a list with at least one entry.");
    juce::Array<juce::var> ids;
    for (int i = 0; i < copies->size(); ++i)
    {
        const auto& copy = copies->getReference(i);
        const auto fail = [i](const juce::String& why) {
            return Result::failure("Copy " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
        };
        if (const auto unknown = findUnknownField(copy, {"id", "start", "move", "pitch", "shift", "level_db"}))
            return fail(*unknown);
        const auto id = wholeNumber(copy["id"]);
        const int from = id && std::abs(*id) < 1000000 ? static_cast<int>(*id) : -1;
        if (!notes.isNote(from))
            return fail("there is no note with id " + copy["id"].toString() + ". Call get_notes again.");
        juce::String problem;
        const auto start = numberIn(copy, "start", 0.0, 1.0e6, problem);
        const auto move = numberIn(copy, "move", -1.0e6, 1.0e6, problem);
        const auto pitch = numberIn(copy, "pitch", MIN_MIDI_NOTE, MAX_MIDI_NOTE, problem);
        const auto shift = numberIn(copy, "shift", -2.0 * kMaxSemitones, 2.0 * kMaxSemitones, problem);
        const auto level = numberIn(copy, "level_db", kMinLevelDb, kMaxLevelDb, problem);
        if (problem.isNotEmpty())
            return fail(problem);
        if ((start && move) || (pitch && shift))
            return fail("give start or move, and pitch or shift, not both.");
        if (!start && !move && !pitch && !shift)
            return fail("say where it goes: start, move, pitch or shift. Otherwise it only doubles the note.");

        auto edit = notes.edit(from);
        edit.copyOf = notes.sourceOf(from);
        edit.mute = false;
        if (level)
            edit.gainDb = static_cast<float>(*level);
        edit.semitones = pitch ? static_cast<float>(*pitch) - notes.note(from).medianMidi()
                               : edit.semitones + static_cast<float>(shift.value_or(0.0));
        if (std::abs(edit.semitones) > kMaxSemitones)
            return fail("a note can move at most " + juce::String(kMaxSemitones, 0)
                        + " semitones from where it was recorded.");
        const double at = start.value_or(notes.start(from) + move.value_or(0.0));
        const double length = notes.end(from) - notes.start(from);
        const int key = polyphonic::nextCopyKey(notes.edits);
        notes.edits[key] = edit;
        if (const auto why = notes.setTimes(key, at, at + length); why.isNotEmpty())
            return fail(why);
        ids.add(key);
    }
    return applyEdits(host, notes.edits, ids.size() > 1 ? "Paste Notes" : "Paste Note", Object().set("ids", ids));
}

//==============================================================================
Result commands::restructurePolyphonicNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    const auto& project = *host.getCommandProject();
    if (!polyphonicassignment::canReassign(project))
        return Result::failure("PitchNet is still preparing this take. Try again in a moment.");
    const auto* splits = arguments["splits"].getArray();
    const auto* merges = arguments["merges"].getArray();
    if ((splits == nullptr || splits->isEmpty()) && (merges == nullptr || merges->isEmpty()))
        return Result::failure("Give splits, merges or both, with at least one entry.");

    // Worked out on a take of its own; a merge renumbers the notes after it,
    // so each note is followed by its engine id.
    auto take = project.getPolyphonicTake();
    auto edits = project.getPolyphonicEdits();
    std::vector<std::vector<float>> levels = noteLevels(*take);
    const auto params = take->analysis->params;
    const auto original = take->analysis->notes;
    const auto use = [&](polyphonicassignment::Separation separation) {
        edits = std::move(separation.edits);
        levels = separation.levels;
        PolyphonicRestore next;
        next.params = params;
        next.notes = std::move(separation.notes);
        next.levels = std::move(separation.levels);
        take = makeRestoringTake(next, take->analysis->numSamples);
    };
    const auto indexOf = [&take](int engineId) {
        const auto& notes = take->analysis->notes;
        for (size_t i = 0; i < notes.size(); ++i)
            if (notes[i].id == engineId)
                return static_cast<int>(i);
        return -1;
    };
    std::set<int> engineIds;
    for (const auto& note : original)
        engineIds.insert(note.id);
    if (engineIds.size() != original.size())
        return Result::failure("The notes of this take can't be told apart; analyse it again first.");

    std::set<int> seen;
    const auto findNote = [&](const juce::var& value) {
        const auto id = wholeNumber(value);
        return id && *id >= 0 && *id < static_cast<juce::int64>(original.size())
                       && original[static_cast<size_t>(*id)].active
                   ? static_cast<int>(*id) : -1;
    };
    int count = 0;
    for (int i = 0; splits != nullptr && i < splits->size(); ++i)
    {
        const auto& split = splits->getReference(i);
        const auto fail = [i](const juce::String& why) {
            return Result::failure("Split " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
        };
        if (const auto unknown = findUnknownField(split, {"id", "at_seconds"}))
            return fail(*unknown);
        const int id = findNote(split["id"]);
        if (id < 0)
            return fail("there is no note with that id that can be split. Call get_notes again.");
        if (!seen.insert(id).second)
            return fail("note " + juce::String(id) + " is in the call twice.");
        const auto* times = split["at_seconds"].getArray();
        if (times == nullptr || times->isEmpty())
            return fail("at_seconds must be a list with at least one time.");
        // Times are as heard, so with the note's own move and stretch.
        const auto edit = project.getPolyphonicEdits().count(id) ? project.getPolyphonicEdits().at(id)
                                                                 : polyphonic::NoteEdit{};
        const auto map = polyphonic::stretchMap(*project.getPolyphonicTake()->analysis, id, edit);
        std::vector<int> frames;
        for (const auto& time : *times)
        {
            const auto value = number(time);
            if (!value)
                return fail("at_seconds must hold numbers.");
            const double frame = (*value - edit.timeOffsetSeconds) / take->analysis->frameToSeconds(1.0);
            frames.push_back(static_cast<int>(std::lround(map.sourceFrame(frame))));
        }
        std::sort(frames.rbegin(), frames.rend()); // from the right: the note keeps its place
        for (const int frame : frames)
        {
            const int index = indexOf(original[static_cast<size_t>(id)].id);
            if (!polyphonicassignment::canSplit(*take->analysis, index, frame))
                return fail("each part must be at least "
                            + juce::String(juce::roundToInt(params.minNoteSeconds * 1000.0)) + " ms long.");
            use(polyphonicassignment::split(*take, edits, index, frame));
        }
        ++count;
    }
    for (int i = 0; merges != nullptr && i < merges->size(); ++i)
    {
        const auto fail = [i](const juce::String& why) {
            return Result::failure("Merge " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
        };
        const auto* list = merges->getReference(i).getArray();
        if (list == nullptr || list->size() < 2)
            return fail("give a list of two or more note ids.");
        std::vector<int> ids;
        for (const auto& value : *list)
        {
            const int id = findNote(value);
            if (id < 0)
                return fail("there is no note with id " + value.toString() + ". Call get_notes again.");
            if (!seen.insert(id).second)
                return fail("note " + juce::String(id) + " is in the call twice.");
            ids.push_back(id);
        }
        std::sort(ids.begin(), ids.end(), [&](int a, int b) {
            return original[static_cast<size_t>(a)].startFrame < original[static_cast<size_t>(b)].startFrame;
        });
        for (size_t n = 1; n < ids.size(); ++n)
        {
            const int first = indexOf(original[static_cast<size_t>(ids[0])].id);
            const int second = indexOf(original[static_cast<size_t>(ids[n])].id);
            if (polyphonicassignment::mergePartner(*take->analysis, second) != first)
                return fail("notes " + juce::String(ids[n - 1]) + " and " + juce::String(ids[n])
                            + " don't run on from one to the other.");
            use(polyphonicassignment::merge(*take, edits, first, second));
        }
        ++count;
    }

    applyDetection(host, {take->analysis->notes, std::move(edits), polyphonicassignment::thresholdOf(project), levels},
                   merges == nullptr || merges->isEmpty()   ? "Split Notes"
                   : splits == nullptr || splits->isEmpty() ? "Merge Notes"
                                                            : "Split and Merge Notes");
    return Result::success(Object().set("changed", static_cast<int>(seen.size())).set("revision", revision(host))
                               .set("note", "Notes were renumbered: call get_notes for their new ids."));
}

Result commands::editDetection(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkPolyphonic(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"activate", "deactivate", "replace", "harmonics", "threshold"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();
    if (!polyphonicassignment::canReassign(project))
        return Result::failure("PitchNet is still preparing this take. Try again in a moment.");
    const Notes current(project);
    const auto& before = current.analysis.notes;
    auto notes = before;

    juce::String problem;
    const auto threshold = numberIn(arguments, "threshold", 0.0, 1.0, problem);
    const auto activate = readIds(current, arguments["activate"], true, problem);
    const auto deactivate = readIds(current, arguments["deactivate"], true, problem);
    const bool byHand = !arguments["activate"].isVoid() || !arguments["deactivate"].isVoid()
                        || !arguments["replace"].isVoid() || !arguments["harmonics"].isVoid();
    if (problem.isEmpty() && threshold.has_value() == byHand)
        problem = "Give either threshold, which decides every note again, or activate, deactivate, replace and harmonics.";
    std::set<int> seen;
    for (const auto* list : {&activate, &deactivate})
        for (const int key : *list)
            if (problem.isEmpty() && !seen.insert(key).second)
                problem = "Note " + juce::String(key) + " is in the call twice. Nothing was changed.";
    if (problem.isNotEmpty())
        return Result::failure(problem);

    const auto turn = [&notes](int key, bool on) {
        auto& note = notes[static_cast<size_t>(key)];
        note.active = on;
        if (on)
            note.parent = -1;
    };
    if (threshold)
        notes = polyphonicassignment::notesAtThreshold(std::move(notes), static_cast<float>(*threshold));
    for (const int key : activate)
    {
        if (notes[static_cast<size_t>(key)].f0.empty())
            return Result::failure("Note " + juce::String(key) + " can't be activated. Nothing was changed.");
        turn(key, true);
    }
    for (const int key : deactivate)
        turn(key, false);
    if (const auto* list = arguments["replace"].getArray())
        for (const auto& item : *list)
        {
            const auto keys = readIds(current, juce::Array<juce::var>{item["id"], item["with"]}, true, problem);
            if (keys.size() != 2 || !notes[static_cast<size_t>(keys[0])].active || notes[static_cast<size_t>(keys[1])].active
                || notes[static_cast<size_t>(keys[1])].f0.empty() || !seen.insert(keys[0]).second || !seen.insert(keys[1]).second)
                return Result::failure(problem.isNotEmpty() ? problem
                                                            : juce::String("replace needs id, a note, and with, a candidate. Nothing was changed."));
            turn(keys[1], true);
            turn(keys[0], false);
            notes[static_cast<size_t>(keys[0])].parent = keys[1];
        }
    if (const auto* list = arguments["harmonics"].getArray())
        for (const auto& item : *list)
        {
            const auto keys = readIds(current, juce::Array<juce::var>{item["id"]}, true, problem);
            const auto by = number(item["multiply_by"]), divide = number(item["divide_by"]);
            const auto factor = by ? by : divide;
            if (keys.size() != 1 || !notes[static_cast<size_t>(keys[0])].active || by.has_value() == divide.has_value()
                || (*factor != 2.0 && *factor != 3.0 && *factor != 4.0) || !seen.insert(keys[0]).second)
                return Result::failure(problem.isNotEmpty() ? problem
                                                            : juce::String("harmonics needs id, a note, and multiply_by or divide_by, 2, 3 or 4. Nothing was changed."));
            auto& note = notes[static_cast<size_t>(keys[0])];
            for (auto& f : note.f0)
                f *= static_cast<float>(by ? *factor : 1.0 / *factor);
            const float midi = note.medianMidi();
            if (midi < MIN_MIDI_NOTE || midi > MAX_MIDI_NOTE)
                return Result::failure("Note " + juce::String(keys[0]) + " would be out of range. Nothing was changed.");
        }

    int count = 0;
    for (size_t i = 0; i < notes.size(); ++i)
        count += polyphonicassignment::noteChanged(before[i], notes[i]) ? 1 : 0;
    const float oldThreshold = polyphonicassignment::thresholdOf(project);
    const float newThreshold = threshold ? static_cast<float>(*threshold) : oldThreshold;
    if (count > 0 || newThreshold != oldThreshold)
    {
        auto edits = polyphonicassignment::editsFor(before, notes, project.getPolyphonicEdits());
        auto levels = noteLevels(*current.take); // same frames, same notes
        levels.resize(notes.size());
        applyDetection(host, {std::move(notes), std::move(edits), newThreshold, std::move(levels)},
                       threshold ? "Note Assignment Threshold" : "Change Detected Notes");
    }
    return changedReply(host, count);
}

//==============================================================================
Result commands::getChords(CommandHost& host, const juce::var&)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    const auto chords = host.getCommandChords();
    if (!host.getCommandProject()->isPolyphonic() && !chords.fromHost)
        return Result::failure("This is a vocal take, which has no chords. They are read from polyphonic takes.");
    const auto time = [](double seconds) { return std::isfinite(seconds) ? juce::var(rounded(seconds)) : juce::var(); };
    juce::Array<juce::var> list;
    for (const auto& span : chords.shown)
    {
        Object item;
        item.set("start", time(span.startSeconds)).set("end", time(span.endSeconds));
        item.set("chord", span.name.empty() ? juce::var() : juce::var(juce::String::fromUTF8(span.name.c_str())));
        if (!span.chord.isNone())
        {
            juce::Array<juce::var> tones;
            for (int i = 0; i < 12; ++i)
                if ((span.chord.intervals >> i) & 1u)
                    tones.add(juce::String::fromUTF8(
                        polyphonic::pitchClassName((span.chord.root + i) % 12, chords.flats).c_str()));
            item.set("tones", tones);
        }
        list.add(item);
    }
    return Result::success(Object().set("revision", revision(host)).set("read_only", chords.fromHost).set("chords", list));
}

Result commands::editChords(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkPolyphonic(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"changes", "split_at", "merge_at", "move_edges", "detect_again"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto& project = *host.getCommandProject();
    const auto chords = host.getCommandChords();
    if (chords.fromHost)
        return Result::failure("These are the chords of the DAW's chord track. They can only be changed there.");

    const auto* changes = arguments["changes"].getArray();
    const bool redetect = static_cast<bool>(arguments["detect_again"]);
    const bool layout = !arguments["split_at"].isVoid() || !arguments["merge_at"].isVoid()
                        || !arguments["move_edges"].isVoid();
    if ((changes != nullptr ? 1 : 0) + (redetect ? 1 : 0) + (layout ? 1 : 0) != 1)
        return Result::failure("Give one of: changes; split_at, merge_at and move_edges; or detect_again.");

    if (changes != nullptr)
    {
        const auto& analysis = *project.getPolyphonicTake()->analysis;
        auto edits = project.getPolyphonicEdits();
        juce::Array<juce::var> results;
        std::set<const polyphonic::ChordSpan*> seen;
        for (int i = 0; i < changes->size(); ++i)
        {
            const auto& change = changes->getReference(i);
            const auto fail = [i](const juce::String& why) {
                return Result::failure("Change " + juce::String(i + 1) + ": " + why + " Nothing was changed.");
            };
            if (const auto unknown = findUnknownField(change, {"at_seconds", "chord"}))
                return fail(*unknown);
            const auto at = number(change["at_seconds"]);
            const auto shown = std::find_if(chords.shown.begin(), chords.shown.end(), [&](const auto& span) {
                return at && *at + kTimeTolerance >= span.startSeconds && *at + kTimeTolerance < span.endSeconds;
            });
            if (shown == chords.shown.end())
                return fail("there is no chord at that time. Call get_chords.");
            if (!seen.insert(&*shown).second)
                return fail("that chord is in the list twice.");
            const auto to = polyphonic::parseChord(change["chord"].toString().toStdString());
            if (!to)
                return fail("\"" + change["chord"].toString() + "\" is not a chord name PitchNet can read.");
            int moved = 0;
            std::uint16_t missing = 0;
            for (const auto& span : chords.detected)
            {
                const double s = std::max(shown->startSeconds, span.startSeconds);
                const double e = std::min(shown->endSeconds, span.endSeconds);
                if (!(e > s))
                    continue;
                const auto retuned = polyphonic::retuneToChord(analysis, edits, s, e, span.chord, *to);
                edits = retuned.edits;
                moved += retuned.movedNotes;
                missing = static_cast<std::uint16_t>(missing | retuned.missing);
            }
            Object result;
            result.set("chord", juce::String::fromUTF8(polyphonic::chordName(*to, chords.flats).c_str()))
                .set("moved_notes", moved);
            juce::Array<juce::var> tones;
            for (int t = 0; t < 12; ++t)
                if ((missing >> t) & 1u)
                    tones.add(juce::String::fromUTF8(
                        polyphonic::pitchClassName((to->root + t) % 12, chords.flats).c_str()));
            if (!tones.isEmpty())
                result.set("missing_tones", tones);
            results.add(result);
        }
        if (results.isEmpty())
            return Result::failure("changes must be a list with at least one entry.");
        return applyEdits(host, edits, "Change Chords", Object().set("chords", results));
    }

    auto boundaries = redetect ? std::vector<double>{} : chords.boundaries;
    const auto nearest = [&boundaries](double seconds) {
        const auto found = std::min_element(boundaries.begin(), boundaries.end(), [seconds](double a, double b) {
            return std::abs(a - seconds) < std::abs(b - seconds);
        });
        return found != boundaries.end() && std::abs(*found - seconds) <= 0.02 ? found : boundaries.end();
    };
    const auto readTimes = [&](const char* field, const std::function<juce::String(double)>& use) -> juce::String {
        if (const auto* list = arguments[field].getArray())
            for (const auto& value : *list)
            {
                const auto at = number(value);
                const auto why = at ? use(*at) : juce::String("must hold times in seconds.");
                if (why.isNotEmpty())
                    return juce::String(field) + ": " + why + " Nothing was changed.";
            }
        return {};
    };
    auto problem = readTimes("split_at", [&](double at) -> juce::String {
        const auto after = std::upper_bound(boundaries.begin(), boundaries.end(), at);
        if (after == boundaries.begin() || after == boundaries.end() || at - *std::prev(after) < 0.02 || *after - at < 0.02)
            return juce::String(at, 3) + " s is not inside a chord.";
        boundaries.insert(after, at);
        return {};
    });
    if (problem.isEmpty())
        problem = readTimes("merge_at", [&](double at) -> juce::String {
            const auto found = nearest(at);
            if (found == boundaries.end() || found == boundaries.begin() || std::next(found) == boundaries.end())
                return "no two chords meet at " + juce::String(at, 3) + " s.";
            boundaries.erase(found);
            return {};
        });
    if (const auto* moves = arguments["move_edges"].getArray(); problem.isEmpty() && moves != nullptr)
        for (const auto& move : *moves)
        {
            const auto from = number(move["from"]), to = number(move["to"]);
            const auto found = from ? nearest(*from) : boundaries.end();
            if (!to || found == boundaries.end())
                return Result::failure("move_edges: from must be where a chord starts or ends, and to the new time. Nothing was changed.");
            if (*to < 0.0 || (found != boundaries.begin() && *to < *std::prev(found) + kMinChordSeconds)
                || (std::next(found) != boundaries.end() && *to > *std::next(found) - kMinChordSeconds))
                return Result::failure("move_edges: " + juce::String(*to, 3)
                                       + " s would leave a chord next to it no length. Nothing was changed.");
            *found = *to;
        }
    if (problem.isNotEmpty())
        return Result::failure(problem);
    const auto before = project.getChordBoundaries();
    const bool changed = boundaries != before && !(boundaries == chords.boundaries && !redetect);
    if (changed)
        host.applyCommandAction(std::make_unique<ChordBoundariesAction>(
            project, before, std::move(boundaries), redetect ? "Detect Chords Again" : "Change Chord Track",
            host.getPolyphonicEditsChangedCallback()));
    return changedReply(host, changed ? 1 : 0);
}
