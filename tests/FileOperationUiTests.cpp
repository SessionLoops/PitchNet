// UI tests for asynchronous project file operations:
// - piano roll keys are ignored while a save is running
// - savedProjectSnapshot reflects the copy written to disk, not later live edits
// - getCommandBusyReason() reports file I/O instead of rendering
// - a save requested while a render is running is queued rather than dropped
#include "../Source/Audio/EditorController.h"
#include "../Source/Models/ProjectSerializer.h"
#include "../Source/UI/Commands.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/UI/PianoRollComponent.h"
#include "../Source/Undo/PitchUndoManager.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "TestAssert.h"

#include <atomic>
#include <cmath>
#include <functional>
#include <iostream>

namespace
{
std::unique_ptr<Project> makeProject(int numFrames = 240)
{
    auto project = std::make_unique<Project>();
    project->setName("FileOp Test");

    Note n0(10, 90, 60.0f);
    n0.setOriginalDeltaPitch(std::vector<float>(80, 0.0f));
    project->addNote(n0);

    Note n1(100, 180, 64.0f);
    n1.setOriginalDeltaPitch(std::vector<float>(80, 0.0f));
    project->addNote(n1);

    auto& audio = project->getAudioData();
    audio.sampleRate = SAMPLE_RATE;
    audio.melSpectrogram.assign(static_cast<size_t>(numFrames),
                                std::vector<float>(NUM_MELS, -5.0f));
    audio.voicedMask.assign(static_cast<size_t>(numFrames), true);
    audio.vadMask.assign(static_cast<size_t>(numFrames), true);
    audio.breathSibilance.assign(static_cast<size_t>(numFrames), 0);
    audio.denseF0.assign(static_cast<size_t>(numFrames), midiToFreq(60.0f));
    for (int f = 100; f < numFrames; ++f)
        audio.denseF0[static_cast<size_t>(f)] = midiToFreq(64.0f);
    audio.f0 = audio.denseF0;

    const int numSamples = numFrames * HOP_SIZE;
    audio.waveform.setSize(1, numSamples);
    for (int i = 0; i < numSamples; ++i)
        audio.waveform.setSample(0, i, 0.25f * std::sin(0.04f * static_cast<float>(i)));
    audio.originalWaveform.makeCopyOf(audio.waveform);
    PitchCurveProcessor::rebuildCurvesFromSource(*project, audio.denseF0);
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

void waitUntil(const std::function<bool()>& condition, int timeoutSeconds = 30)
{
    const auto deadline =
        juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutSeconds * 1000);
    while (!condition())
    {
        CHECK(juce::Time::getMillisecondCounter() < deadline);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(15);
    }
}

void testKeysBlockedAndSnapshotIsolatedDuringSave(const juce::File& folder)
{
    EditorController controller{false};
    PitchUndoManager history{100};
    MainComponent main{false};
    main.bindBackendController(&controller);
    main.bindUndoManager(&history);
    main.setSize(1200, 720);
    main.exchangeProject(makeProject());
    waitUntil([&] { return !controller.isInferenceBusy(); });
    CHECK(!controller.isInferenceBusy());

    auto* roll = findChild<PianoRollComponent>(main);
    CHECK(roll != nullptr);

    const auto file = folder.getChildFile("snapshot_isolation.pitchnet");
    auto* project = main.getProject();
    CHECK(project != nullptr);
    project->setProjectFilePath(file);
    project->getNotes()[0].setSelected(true);

    // Start async save; completion runs via callAsync, so while we have not
    // spun the message loop yet, the file operation is deterministically active.
    CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(CommandIDs::saveProject)));
    CHECK(main.isFileOperationActive());

    const auto busyReason = main.getCommandBusyReason();
    CHECK(busyReason.containsIgnoreCase("saving"));
    CHECK(!busyReason.containsIgnoreCase("rendering"));

    // Pressing Up on the piano roll during save must be swallowed without editing.
    CHECK(roll->keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    CHECK(std::abs(project->getNotes()[0].getMidiNote() - 60.0f) < 1e-4f);

    // Simulate a live edit occurring while the background save writes its snapshot.
    project->getNotes()[1].setMidiNote(67.0f);

    waitUntil([&] { return !main.isFileOperationActive(); });
    CHECK(file.existsAsFile());

    // The file on disk must have the snapshot values, and the live edit must
    // still count as unsaved.
    Project reloaded;
    CHECK(ProjectSerializer::loadFromFile(reloaded, file));
    CHECK(reloaded.getNotes().size() == 2);
    CHECK(std::abs(reloaded.getNotes()[0].getMidiNote() - 60.0f) < 1e-4f);
    CHECK(std::abs(reloaded.getNotes()[1].getMidiNote() - 64.0f) < 1e-4f);
    CHECK(main.hasUnsavedEdits());

    // Saving again without concurrent edits clears the unsaved state.
    CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(CommandIDs::saveProject)));
    waitUntil([&] { return !main.isFileOperationActive(); });
    CHECK(!main.hasUnsavedEdits());

    // Keys work again once the file operation has finished.
    CHECK(roll->keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    CHECK(std::abs(project->getNotes()[0].getMidiNote() - 61.0f) < 1e-4f);
}

void testSaveQueuedDuringActiveRender(const juce::File& folder)
{
    EditorController controller{false};
    PitchUndoManager history{100};
    MainComponent main{false};
    main.bindBackendController(&controller);
    main.bindUndoManager(&history);
    main.setSize(1200, 720);
    main.exchangeProject(makeProject());
    waitUntil([&] { return !controller.isInferenceBusy(); });
    controller.setSynthesisEngineType(SynthesisEngineType::Psola);

    const auto file = folder.getChildFile("queued_during_render.pitchnet");
    auto* project = main.getProject();
    CHECK(project != nullptr);
    project->setProjectFilePath(file);

    // Edit a note and start an asynchronous PSOLA render.
    project->getNotes()[0].setMidiNote(65.0f);
    project->getNotes()[0].setDirty(true);
    project->getNotes()[0].setSynthDirty(true);
    PitchCurveProcessor::rebuildBaseFromNotes(*project);
    PitchCurveProcessor::composeF0InPlace(*project, false);

    std::atomic<bool> pendingRerun{false};
    bool renderCompleted = false;
    controller.resynthesizeIncrementalAsync(
        *project, {},
        [&renderCompleted](bool) { renderCompleted = true; },
        pendingRerun, false);
    CHECK(controller.isInferenceBusy());

    // Save immediately while the render is in flight: must queue, not drop.
    CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(CommandIDs::saveProject)));
    CHECK(main.isFileOperationActive());

    waitUntil([&] { return renderCompleted && !main.isFileOperationActive(); });
    CHECK(file.existsAsFile());
    CHECK(!main.hasUnsavedEdits());

    Project reloaded;
    CHECK(ProjectSerializer::loadFromFile(reloaded, file));
    CHECK(reloaded.getNotes().size() == 2);
    CHECK(std::abs(reloaded.getNotes()[0].getMidiNote() - 65.0f) < 1e-4f);
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    AppFont::initialize();
    TimecodeFont::initialize();
    Localization::getInstance().setLanguage("en");

    const auto folder = juce::File::createTempFile("pitchnet-fileop-test");
    CHECK(folder.createDirectory());

    testKeysBlockedAndSnapshotIsolatedDuringSave(folder);
    testSaveQueuedDuringActiveRender(folder);

    CHECK(folder.deleteRecursively());
    TimecodeFont::shutdown();
    AppFont::shutdown();
    std::cout << "File operation UI tests passed\n";
    return 0;
}
