// Undo after a split or merge, through the whole editor window: the notes are
// edited with the mouse and the Correct Pitch popup, and undone with the
// app's own Undo command. The window is drawn after every step, because the
// hovered note and the Separation Tool's guide are kept between mouse events
// and used to point at the note list from before the split.

#include "../Source/Audio/EditorController.h"
#include "../Source/UI/Commands.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/UI/PianoRollComponent.h"
#include "../Source/UI/PianoRollWorkspaceView.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "TestAssert.h"
#include <cmath>
#include <functional>
#include <iostream>

namespace
{
constexpr int kNotes = 6;
constexpr int kLength = 40;
constexpr int kFrames = kNotes * kLength;

float pitchOf(int index) { return 62.3f + static_cast<float>(index % 3); }

std::unique_ptr<Project> makeProject()
{
    auto project = std::make_unique<Project>();
    for (int i = 0; i < kNotes; ++i)
    {
        Note note(i * kLength, (i + 1) * kLength, pitchOf(i));
        note.setOriginalDeltaPitch(std::vector<float>(kLength, 0.0f));
        project->addNote(note);
    }
    auto& audio = project->getAudioData();
    audio.sampleRate = SAMPLE_RATE;
    audio.melSpectrogram.assign(kFrames, std::vector<float>(NUM_MELS, -5.0f));
    audio.voicedMask.assign(kFrames, true);
    audio.vadMask.assign(kFrames, true);
    audio.breathSibilance.assign(kFrames, 0);
    audio.denseF0.resize(kFrames);
    for (int i = 0; i < kFrames; ++i)
        audio.denseF0[static_cast<size_t>(i)] = midiToFreq(pitchOf(i / kLength));
    audio.f0 = audio.denseF0;
    audio.waveform.setSize(1, kFrames * HOP_SIZE);
    for (int i = 0; i < audio.waveform.getNumSamples(); ++i)
        audio.waveform.setSample(0, i, 0.3f * std::sin(0.03f * static_cast<float>(i)));
    audio.originalWaveform.makeCopyOf(audio.waveform);
    PitchCurveProcessor::rebuildCurvesFromSource(*project, audio.denseF0);
    // As after an analysis: no spare room, so the next insert moves every note.
    project->getNotes().shrink_to_fit();
    return project;
}

template <typename Type>
Type* findChild(juce::Component& parent)
{
    for (auto* child : parent.getChildren())
    {
        if (auto* found = dynamic_cast<Type*>(child))
            return found;
        if (auto* found = findChild<Type>(*child))
            return found;
    }
    return nullptr;
}

struct Editor
{
    // As the plug-in holds them: the window takes a project directly.
    EditorController controller{false};
    PitchUndoManager history{100};
    MainComponent main{false};
    PianoRollComponent* roll = nullptr;

    Editor()
    {
        main.bindBackendController(&controller);
        main.bindUndoManager(&history);
        main.setSize(1300, 760);
        main.exchangeProject(makeProject());
        roll = findChild<PianoRollComponent>(main);
        CHECK(roll != nullptr);
        settle(); // the window fits a new project to its size first
        roll->setPixelsPerSecond(200.0f);
        roll->setPixelsPerSemitone(24.0f);
        roll->setScrollX(0.0);
        roll->setScrollY((MAX_MIDI_NOTE - 72) * roll->getPixelsPerSemitone());
        settle();
    }

    Project& project() { return *main.getProject(); }

    Note& note(int startFrame)
    {
        for (auto& candidate : project().getNotes())
            if (candidate.getStartFrame() == startFrame)
                return candidate;
        CHECK(false);
        std::abort();
    }

    // Draws the window and lets renders and other callbacks land.
    void settle()
    {
        main.createComponentSnapshot(main.getLocalBounds());
        juce::MessageManager::getInstance()->runDispatchLoopUntil(60);
        main.createComponentSnapshot(main.getLocalBounds());
    }

    juce::Point<float> at(int frame, float midi) const
    {
        const float rowTop = static_cast<float>(MAX_MIDI_NOTE) - midi;
        const juce::Point<float> point{static_cast<float>(PianoRollComponent::pianoKeysWidth)
                    + framesToSeconds(frame) * roll->getPixelsPerSecond()
                    - static_cast<float>(roll->getScrollX()),
                static_cast<float>(roll->getHeaderHeight())
                    + (rowTop + 0.5f) * roll->getPixelsPerSemitone()
                    - static_cast<float>(roll->getScrollY())};
        CHECK(roll->getLocalBounds().toFloat().contains(point)); // in view
        return point;
    }

    juce::MouseEvent event(juce::Point<float> point, juce::Point<float> down, int modifiers) const
    {
        const auto now = juce::Time::getCurrentTime();
        return {juce::Desktop::getInstance().getMainMouseSource(), point,
                juce::ModifierKeys(modifiers), 1.0f, 0, 0, 0, 0,
                roll, roll, now, down, now, 1, point != down};
    }

    void hover(juce::Point<float> point)
    {
        roll->mouseMove(event(point, point, 0));
        settle();
    }

    void drag(juce::Point<float> from, juce::Point<float> to)
    {
        constexpr int left = juce::ModifierKeys::leftButtonModifier;
        hover(from);
        roll->mouseDown(event(from, from, left));
        if (from != to)
        {
            roll->mouseDrag(event(from + (to - from) * 0.5f, from, left));
            roll->mouseDrag(event(to, from, left));
        }
        roll->mouseUp(event(to, from, left));
        settle();
    }
    void click(juce::Point<float> point) { drag(point, point); }

    void command(juce::CommandID id)
    {
        CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(id)));
        settle();
    }
    void undo() { command(CommandIDs::undo); }
    void redo() { command(CommandIDs::redo); }

    // The tools are off while an edit renders: wait for it, as a user must.
    void tool(juce::CommandID id, EditMode mode)
    {
        for (int i = 0; i < 1000 && roll->getEditMode() != mode; ++i)
            command(id);
        CHECK(roll->getEditMode() == mode);
    }

    void split(int startFrame, int frame)
    {
        tool(CommandIDs::activateSplitTool, EditMode::Split);
        const auto edge = at(frame, note(startFrame).getAdjustedMidiNote());
        const auto next = at(frame + 1, note(startFrame).getAdjustedMidiNote());
        click((edge + next) * 0.5f); // the middle of the frame
        tool(CommandIDs::activateMainTool, EditMode::Select);
        CHECK(note(frame).getEndFrame() > frame);
    }

    void merge(int boundary)
    {
        const auto before = project().getNotes().size();
        tool(CommandIDs::activateSplitTool, EditMode::Split);
        click(at(boundary, note(boundary).getAdjustedMidiNote()));
        tool(CommandIDs::activateMainTool, EditMode::Select);
        CHECK(project().getNotes().size() == before - 1);
    }

    void correctPitch()
    {
        auto* view = findChild<PianoRollWorkspaceView>(main);
        CHECK(view != nullptr);
        view->showPitchCenterPopup();
        juce::Component* popup = nullptr;
        for (auto* child : view->getChildren())
        {
            int sliders = 0, buttons = 0;
            for (auto* control : child->getChildren())
            {
                sliders += dynamic_cast<juce::Slider*>(control) != nullptr;
                buttons += dynamic_cast<juce::TextButton*>(control) != nullptr;
            }
            if (sliders == 2 && buttons == 2)
                popup = child;
        }
        CHECK(popup != nullptr);
        for (auto* child : popup->getChildren())
            if (auto* slider = dynamic_cast<juce::Slider*>(child))
            {
                slider->onDragStart();
                slider->setValue(100.0, juce::sendNotificationSync);
                slider->onDragEnd();
                break;
            }
        settle();
        for (auto* child : popup->getChildren())
            if (auto* button = dynamic_cast<juce::TextButton*>(child))
                if (button->getButtonText() == TR("dialog.ok"))
                {
                    button->onClick();
                    break;
                }
        settle();
    }

    // Every note's id, place and pitch.
    std::vector<std::tuple<juce::int64, int, int, float>> notes()
    {
        std::vector<std::tuple<juce::int64, int, int, float>> all;
        for (const auto& n : project().getNotes())
            all.push_back({n.getId(), n.getStartFrame(), n.getEndFrame(), n.getMidiNote()});
        return all;
    }
};

// Edits, changes the note list, then undoes and redoes both, twice.
void roundTrip(const char* name, const std::function<void(Editor&)>& edit,
               const std::function<void(Editor&)>& prepare,
               const std::function<void(Editor&)>& restructure)
{
    Editor editor;
    prepare(editor);
    const auto original = editor.notes();
    edit(editor);
    const auto edited = editor.notes();
    CHECK(edited != original);
    editor.project().getNotes().shrink_to_fit(); // see makeProject()
    editor.roll->noteListChanged();
    restructure(editor);
    const auto restructured = editor.notes();
    CHECK(restructured.size() != edited.size());
    // The mouse rests on a note while the keyboard undoes.
    editor.hover(editor.at(5 * kLength + 10, editor.note(5 * kLength).getAdjustedMidiNote()));
    for (int round = 0; round < 2; ++round)
    {
        editor.undo();
        CHECK(editor.notes() == edited);
        editor.undo();
        CHECK(editor.notes() == original);
        editor.redo();
        CHECK(editor.notes() == edited);
        editor.redo();
        CHECK(editor.notes() == restructured);
    }
    std::cout << "  " << name << "\n" << std::flush;
}

const auto dragPitch = [](Editor& editor) {
    const int target = 4 * kLength;
    const float midi = editor.note(target).getAdjustedMidiNote();
    const float before = editor.note(target).getMidiNote();
    editor.drag(editor.at(target + 20, midi), editor.at(target + 20, midi + 2.0f));
    CHECK(editor.note(target).getMidiNote() > before + 1.0f);
};
const auto correct = [](Editor& editor) {
    editor.correctPitch();
    CHECK(std::abs(editor.note(4 * kLength).getMidiNote() - 63.0f) < 0.001f);
};
const auto nothing = [](Editor&) {};
const auto splitFirst = [](Editor& editor) { editor.split(kLength, kLength + 20); };
const auto splitOther = [](Editor& editor) { editor.split(kLength, kLength + 20); };
const auto mergeFirst = [](Editor& editor) { editor.merge(kLength + 20); };

// Notes of two clips dragged together in Track mode, then one clip split.
void testTrackDrag()
{
    auto first = makeProject(), second = makeProject();
    PianoRollComponent roll;
    PitchUndoManager history;
    roll.setSize(1200, 600);
    roll.setProject(first.get());
    roll.setUndoManager(&history);
    roll.setTrackViewMode(true);
    roll.setPixelsPerSecond(100.0f);
    roll.setScrollX(0.0);
    roll.setScrollY((MAX_MIDI_NOTE - 70) * roll.getPixelsPerSemitone());
    const double length = framesToSeconds(kFrames);
    auto regions = std::make_shared<std::vector<MainViewRegionPreview>>(2);
    for (int i = 0; i < 2; ++i)
    {
        auto& region = (*regions)[static_cast<size_t>(i)];
        auto& project = i == 0 ? first : second;
        region.key = i == 0 ? "a" : "b";
        region.active = i == 0;
        region.sourceProject = project.get();
        region.project = std::make_shared<Project>(*project);
        region.startSeconds = i * length;
        region.endSeconds = (i + 1) * length;
        region.projectHostOffsetSeconds = i * length;
    }
    roll.setRegionPreviews(regions);
    roll.getTrackEditTargets = [&] {
        return std::vector<TrackPitchMacroTarget>{
            {first.get(), {{0, kFrames}}, [] { return true; }, [](bool) {}, {}},
            {second.get(), {{0, kFrames}}, [] { return true; }, [](bool) {}, {}}};
    };
    for (auto* project : {first.get(), second.get()})
        project->getNotes()[4].setSelected(true);

    const auto event = [&](juce::Point<float> point) {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent{juce::Desktop::getInstance().getMainMouseSource(), point,
                                juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                                1.0f, 0, 0, 0, 0, &roll, &roll, now, point, now, 1, true};
    };
    const float h = roll.getPixelsPerSemitone();
    const juce::Point<float> from{
        static_cast<float>(PianoRollComponent::pianoKeysWidth)
            + framesToSeconds(4 * kLength + 20) * roll.getPixelsPerSecond(),
        static_cast<float>(roll.getHeaderHeight())
            + (static_cast<float>(MAX_MIDI_NOTE) - pitchOf(4) + 0.5f) * h
            - static_cast<float>(roll.getScrollY())};
    CHECK(roll.beginTrackGesture(event(from)));
    roll.updateTrackGesture(event(from.translated(0.0f, -2.0f * h)));
    roll.finishTrackGesture();
    CHECK(history.getUndoName() == "Drag Track Notes");
    const float moved = first->getNotes()[4].getMidiNote();
    CHECK(moved > pitchOf(4) + 1.0f && second->getNotes()[4].getMidiNote() == moved);

    NoteSplitter splitter;
    splitter.setProject(second.get());
    splitter.setUndoManager(&history);
    for (auto* project : {first.get(), second.get()})
        project->getNotes().shrink_to_fit();
    CHECK(splitter.splitNoteAtFrame(&second->getNotes()[1], kLength + 20));
    for (int round = 0; round < 2; ++round)
    {
        history.undo();
        history.undo();
        CHECK(first->getNotes()[4].getMidiNote() == pitchOf(4));
        CHECK(second->getNotes()[4].getMidiNote() == pitchOf(4));
        history.redo();
        CHECK(first->getNotes()[4].getMidiNote() == moved);
        CHECK(second->getNotes()[4].getMidiNote() == moved);
        history.redo();
        CHECK(second->getNotes().size() == kNotes + 1);
        CHECK(second->getNotes()[5].getMidiNote() == moved); // one place later now
    }
    std::cout << "  Drag across two clips, then split\n" << std::flush;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    AppFont::initialize();
    TimecodeFont::initialize();
    Localization::getInstance().setLanguage("en");
    roundTrip("Pitch drag, then split", dragPitch, nothing, splitOther);
    roundTrip("Pitch drag, then merge", dragPitch, splitFirst, mergeFirst);
    roundTrip("Correct Pitch, then split", correct, nothing, splitOther);
    roundTrip("Correct Pitch, then merge", correct, splitFirst, mergeFirst);
    testTrackDrag();
    TimecodeFont::shutdown();
    AppFont::shutdown();
    std::cout << "Note undo UI tests passed\n";
}
