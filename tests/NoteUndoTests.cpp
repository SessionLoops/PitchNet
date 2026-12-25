// Undo steps must find their notes again after the note list changed.
//
// Splitting or merging notes inserts into or removes from the project's note
// vector, which moves the other notes in memory. Undo steps used to keep Note
// pointers from before that, so undoing an older edit after a split wrote
// through a pointer to freed memory. They now keep note ids (NoteRef).

#include "../Source/Models/Project.h"
#include "../Source/Models/ProjectRegionMerge.h"
#include "../Source/Models/ProjectSerializer.h"
#include "../Source/UI/PianoRoll/NoteSplitter.h"
#include "../Source/Undo/AmplitudeAction.h"
#include "../Source/Undo/DragActions.h"
#include "../Source/Undo/GainEditAction.h"
#include "../Source/Undo/NoteActions.h"
#include "../Source/Undo/PitchDrawingAction.h"
#include "../Source/Undo/PitchToolAction.h"
#include "../Source/Undo/PitchUndoManager.h"
#include "../Source/Undo/TimingAction.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "TestAssert.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <set>
#include <vector>

namespace
{
constexpr int kNotes = 8;
constexpr int kLength = 40;
constexpr int kFrames = kNotes * kLength;

void setUp(Project& project)
{
    for (int i = 0; i < kNotes; ++i)
    {
        Note note(i * kLength, (i + 1) * kLength, 60.0f + static_cast<float>(i));
        note.setOriginalDeltaPitch(std::vector<float>(kLength, 0.0f));
        note.setDeltaPitch(note.getOriginalDeltaPitch());
        project.addNote(note);
    }
    auto& audio = project.getAudioData();
    audio.melSpectrogram.assign(kFrames, std::vector<float>(1, 0.0f));
    audio.voicedMask.assign(kFrames, true);
    audio.denseF0.resize(kFrames);
    for (int i = 0; i < kFrames; ++i)
        audio.denseF0[static_cast<size_t>(i)] =
            midiToFreq(60.0f + static_cast<float>(i / kLength));
    audio.f0 = audio.denseF0;
    audio.waveform.setSize(1, kFrames * HOP_SIZE);
    for (int i = 0; i < audio.waveform.getNumSamples(); ++i)
        audio.waveform.setSample(0, i, 0.5f);
    PitchCurveProcessor::rebuildCurvesFromSource(project, audio.denseF0);
    // As after an analysis: no spare room, so the next insert moves every note.
    project.getNotes().shrink_to_fit();
}

Note& noteAt(Project& project, int startFrame)
{
    for (auto& note : project.getNotes())
        if (note.getStartFrame() == startFrame)
            return note;
    CHECK(false);
    std::abort();
}

// An edit of note 5, then a split of note 1, then undo and redo of both.
template <typename Edit, typename Value>
void editSplitUndo(const char* name, Edit edit, Value value)
{
    Project project;
    setUp(project);
    PitchUndoManager history;
    NoteSplitter splitter;
    splitter.setProject(&project);
    splitter.setUndoManager(&history);

    const int target = 5 * kLength;
    const auto before = value(noteAt(project, target));
    const auto neighbour = value(noteAt(project, 4 * kLength));
    edit(project, history, &noteAt(project, target));
    const auto after = value(noteAt(project, target));
    CHECK(before != after);

    CHECK(splitter.splitNoteAtFrame(&noteAt(project, kLength), kLength + 20));
    CHECK(project.getNotes().size() == kNotes + 1);

    for (int round = 0; round < 3; ++round)
    {
        history.undo();
        CHECK(project.getNotes().size() == kNotes);
        history.undo();
        CHECK(value(noteAt(project, target)) == before);
        CHECK(value(noteAt(project, 4 * kLength)) == neighbour);
        history.redo();
        CHECK(value(noteAt(project, target)) == after);
        CHECK(value(noteAt(project, 4 * kLength)) == neighbour);
        history.redo();
        CHECK(project.getNotes().size() == kNotes + 1);
        CHECK(value(noteAt(project, target)) == after);
    }
    std::cout << "  " << name << " survives a split\n";
}

void testUndoAfterSplit()
{
    editSplitUndo("Sibilant balance",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = gainedit::noteGains(project, {note}, {0.0f}, {0.0f},
                                              {0.0f}, {-0.5f}, nullptr, "Balance");
            action->redo();
            history.addAction(std::move(action));
        },
        [](const Note& note) { return note.getSibilantBalance(); });

    editSplitUndo("Amplitude",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = std::make_unique<AmplitudeAction>(
                project, std::vector<Note*>{note}, std::vector<float>{0.0f},
                std::vector<float>{-6.0f}, nullptr);
            action->redo();
            history.addAction(std::move(action));
        },
        [](const Note& note) { return note.getVolumeDb(); });

    editSplitUndo("Pitch tool",
        [](Project& project, PitchUndoManager& history, Note* note) {
            const auto before = TransformParams::fromNote(*note);
            auto after = before;
            after.vibrato = 0.25f;
            auto action = std::make_unique<PitchToolAction>(
                &project, std::vector<Note*>{note},
                std::vector<TransformParams>{before},
                std::vector<TransformParams>{after});
            action->redo();
            history.addAction(std::move(action));
        },
        [](const Note& note) { return note.getVibrato(); });

    editSplitUndo("Timing",
        [](Project& project, PitchUndoManager& history, Note* note) {
            const auto before = NoteTimingState::capture(*note);
            auto after = before;
            after.endFrame -= 6;
            auto action = std::make_unique<TimingAction>(
                project, std::vector<NoteTimingState>{before},
                std::vector<NoteTimingState>{after});
            action->redo();
            history.addAction(std::move(action));
        },
        [](const Note& note) { return note.getEndFrame(); });

    editSplitUndo("Pitch drawing",
        [](Project& project, PitchUndoManager& history, Note* note) {
            const auto params = TransformParams::fromNote(*note);
            auto action = std::make_unique<PitchDrawingAction>(
                &project,
                std::vector<PitchDrawingNoteState>{{note, params, {}}},
                std::vector<PitchDrawingNoteState>{
                    {note, params, std::vector<float>(kLength, 0.5f)}});
            action->redo();
            history.addAction(std::move(action));
        },
        [](const Note& note) { return note.getBakedDeltaPitch(); });

    const auto midi = [](const Note& note) { return note.getMidiNote(); };
    editSplitUndo("Pitch drag",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = std::make_unique<NotePitchDragAction>(
                project, note, &project.getAudioData().f0, 65.0f, 67.0f,
                std::vector<F0FrameEdit>{});
            action->redo();
            history.addAction(std::move(action));
        }, midi);
    editSplitUndo("Pitch drag of several notes",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = std::make_unique<MultiNotePitchDragAction>(
                project, std::vector<Note*>{note}, &project.getAudioData().f0,
                std::vector<float>{65.0f}, 2.0f, std::vector<F0FrameEdit>{});
            action->redo();
            history.addAction(std::move(action));
        }, midi);
    editSplitUndo("Nudge",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = std::make_unique<MultiNoteMidiNudgeAction>(
                project, std::vector<Note*>{note}, std::vector<float>{65.0f},
                std::vector<float>{66.0f});
            action->redo();
            history.addAction(std::move(action));
        }, midi);
    editSplitUndo("Snap",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = std::make_unique<NoteSnapToSemitoneAction>(
                project, note, 65.0f, 0.0f, 64.0f);
            action->redo();
            history.addAction(std::move(action));
        }, midi);
    editSplitUndo("Snap of several notes",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = std::make_unique<MultiNoteSnapToSemitoneAction>(
                project, std::vector<Note*>{note}, std::vector<float>{65.0f},
                std::vector<float>{0.0f}, std::vector<float>{64.0f});
            action->redo();
            history.addAction(std::move(action));
        }, midi);
    editSplitUndo("Slope reset",
        [](Project& project, PitchUndoManager& history, Note* note) {
            note->setTiltLeft(2.0f);
            auto action = std::make_unique<TiltResetAction>(
                project, std::vector<Note*>{note}, TiltResetAction::TiltSide::Left,
                std::vector<float>{2.0f}, std::vector<float>{65.0f});
            action->redo();
            history.addAction(std::move(action));
        }, midi);

    // The callback gets the notes as they are now, not as they were.
    editSplitUndo("Drift toggle",
        [](Project& project, PitchUndoManager& history, Note* note) {
            auto action = std::make_unique<MultiNoteFloatPropertyAction>(
                project, std::vector<Note*>{note}, std::vector<float>{1.0f},
                std::vector<float>{0.0f}, &Note::setPitchDrift, "Drift",
                [&project](const std::vector<Note*>& notes) {
                    CHECK(notes.size() == 1);
                    CHECK(notes[0] == &noteAt(project, 5 * kLength));
                });
            action->redo();
            history.addAction(std::move(action));
        },
        [](const Note& note) { return note.getPitchDrift(); });
}

std::set<juce::int64> idsOf(const Project& project)
{
    std::set<juce::int64> ids;
    for (const auto& note : project.getNotes())
    {
        CHECK(note.getId() > 0);
        ids.insert(note.getId());
    }
    CHECK(ids.size() == project.getNotes().size()); // no two alike
    return ids;
}

// Which note is which through a split, a merge, undo and redo.
void testIdentity()
{
    Project project;
    setUp(project);
    PitchUndoManager history;
    NoteSplitter splitter;
    splitter.setProject(&project);
    splitter.setUndoManager(&history);

    const auto original = idsOf(project);
    const auto left = noteAt(project, kLength).getId();
    CHECK(splitter.splitNoteAtFrame(&noteAt(project, kLength), kLength + 20));
    const auto split = idsOf(project);
    CHECK(noteAt(project, kLength).getId() == left);
    const auto right = noteAt(project, kLength + 20).getId();
    CHECK(original.count(right) == 0);

    CHECK(splitter.mergeNotes(&noteAt(project, kLength), &noteAt(project, kLength + 20)));
    CHECK(idsOf(project) == original);
    CHECK(project.findNoteById(right) == nullptr);

    history.undo();
    CHECK(idsOf(project) == split && noteAt(project, kLength + 20).getId() == right);
    history.undo();
    CHECK(idsOf(project) == original);
    history.redo();
    CHECK(idsOf(project) == split && noteAt(project, kLength + 20).getId() == right);
    history.redo();
    CHECK(idsOf(project) == original);
}

// An edit of the part a split made, undone and redone past the split itself.
void testEditOfSplitPart()
{
    Project project;
    setUp(project);
    PitchUndoManager history;
    NoteSplitter splitter;
    splitter.setProject(&project);
    splitter.setUndoManager(&history);

    const int part = kLength + 20;
    CHECK(splitter.splitNoteAtFrame(&noteAt(project, kLength), part));
    auto action = std::make_unique<MultiNoteMidiNudgeAction>(
        project, std::vector<Note*>{&noteAt(project, part)},
        std::vector<float>{noteAt(project, part).getMidiNote()},
        std::vector<float>{70.0f});
    action->redo();
    history.addAction(std::move(action));

    history.undo();
    history.undo();
    CHECK(project.getNotes().size() == kNotes);
    history.redo();
    history.redo();
    CHECK(noteAt(project, part).getMidiNote() == 70.0f);
    CHECK(noteAt(project, 2 * kLength).getMidiNote() == 62.0f);
}

// A step whose note is gone does nothing, to it or to any other.
void testMissingNote()
{
    Project project;
    setUp(project);
    auto& note = noteAt(project, 5 * kLength);
    MultiNoteMidiNudgeAction nudge(project, {&note}, {65.0f}, {70.0f});
    PitchToolAction tool(&project, {&note}, {TransformParams::fromNote(note)},
                         {TransformParams::fromNote(note)});
    const auto state = NoteTimingState::capture(note);
    TimingAction timing(project, {state}, {state});
    CHECK(project.removeNoteById(note.getId()));

    project.clearF0DirtyRange();
    nudge.redo();
    nudge.undo();
    tool.undo();
    timing.undo();
    project.markNoteEditDirtyRange(std::numeric_limits<int>::max(),
                                   std::numeric_limits<int>::min());
    CHECK(!project.hasF0DirtyRange()); // nothing to render
    CHECK(project.getNotes().size() == kNotes - 1);
    for (const auto& other : project.getNotes())
        CHECK(other.getMidiNote()
              == 60.0f + static_cast<float>(other.getStartFrame() / kLength));
}

void testSaving()
{
    Project project;
    setUp(project);
    const auto ids = idsOf(project);

    Project fromJson;
    CHECK(ProjectSerializer::fromJson(fromJson, ProjectSerializer::toJson(project)));
    CHECK(idsOf(fromJson) == ids);

    // Through text, as a file stores it.
    Project fromText;
    CHECK(ProjectSerializer::fromJson(
        fromText, juce::JSON::parse(juce::JSON::toString(ProjectSerializer::toJson(project)))));
    CHECK(idsOf(fromText) == ids);

    juce::MemoryBlock archive;
    CHECK(ProjectSerializer::toBinaryArchive(project, archive));
    Project fromArchive;
    CHECK(ProjectSerializer::fromBinaryArchive(fromArchive, archive.getData(), archive.getSize()));
    CHECK(idsOf(fromArchive) == ids);

    // A project saved in another session can hold ids above any given out in
    // this one: new notes must not collide with them.
    Note saved;
    const auto high = saved.getId() + 1000;
    saved.setId(high);
    CHECK(Note().getId() > high);

    // A project saved before notes had ids: every note gets one.
    auto old = ProjectSerializer::toJson(project);
    for (auto& note : *old.getProperty("notes", {}).getArray())
        note.getDynamicObject()->removeProperty("id");
    Project fromOld;
    CHECK(ProjectSerializer::fromJson(fromOld, old));
    CHECK(fromOld.getNotes().size() == kNotes);
    idsOf(fromOld);

    // A damaged file that repeats an id.
    auto damaged = ProjectSerializer::toJson(project);
    for (auto& note : *damaged.getProperty("notes", {}).getArray())
        note.getDynamicObject()->setProperty("id", 7);
    Project fromDamaged;
    CHECK(ProjectSerializer::fromJson(fromDamaged, damaged));
    CHECK(fromDamaged.getNotes().size() == kNotes);
    idsOf(fromDamaged);
}

// Two clips cut from one recording both hold the note the cut runs through.
void testMergingClips()
{
    Project a;
    setUp(a);
    const Project b = a;
    CHECK(idsOf(a) == idsOf(b));
    const double end = framesToSeconds(kFrames);
    const double cut = framesToSeconds(kLength * 3 + 20);
    const auto merged = mergeProjectPlaybackParts({{&a, 0.0, cut}, {&b, cut, end}}, 0.0, end);
    CHECK(merged != nullptr);
    CHECK(merged->getNotes().size() == kNotes + 1);
    idsOf(*merged);
}
} // namespace

int main()
{
    testUndoAfterSplit();
    testIdentity();
    testEditOfSplitPart();
    testMissingNote();
    testSaving();
    testMergingClips();
    std::cout << "Note undo tests passed\n";
}
