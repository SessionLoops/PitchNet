// UI tests for asynchronous project file operations:
// - piano roll keys are ignored while a save is running
// - savedProjectSnapshot reflects the copy written to disk, not later live edits
// - getCommandBusyReason() reports file I/O instead of rendering
// - a save requested while a render is running is queued rather than dropped
#include "../Source/Audio/EditorController.h"
#include "../Source/Audio/Polyphonic/PolyEngine.h"
#include "../Source/Mcp/AppConnection.h"
#include "../Source/Models/ProjectSerializer.h"
#include "../Source/UI/Commands.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/UI/PianoRollComponent.h"
#include "../Source/Undo/PitchUndoManager.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "AiCalls.h"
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

void waitUntil(const std::function<bool()>& condition, int timeoutSeconds = 30)
{
    const auto deadline =
        juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutSeconds * 1000);
    while (!condition())
    {
        CHECK(juce::Time::getMillisecondCounter() < deadline);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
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
    auto* popup = findChild<ProgressPopup>(main);
    CHECK(popup != nullptr && popup->isVisible());
    CHECK(popup->getTitle() == TR("progress.rendering"));

    waitUntil([&] { return renderCompleted && !main.isFileOperationActive(); });
    CHECK(file.existsAsFile());
    CHECK(!main.hasUnsavedEdits());

    Project reloaded;
    CHECK(ProjectSerializer::loadFromFile(reloaded, file));
    CHECK(reloaded.getNotes().size() == 2);
    CHECK(std::abs(reloaded.getNotes()[0].getMidiNote() - 65.0f) < 1e-4f);
}

std::unique_ptr<Project> makePolyphonicRestoringProject()
{
    constexpr double kRate = SAMPLE_RATE;
    constexpr int numSamples = static_cast<int>(kRate * 1.5);
    std::vector<float> mono(static_cast<size_t>(numSamples), 0.0f);
    for (int i = 0; i < numSamples; ++i)
    {
        const double t = static_cast<double>(i) / kRate;
        const double env = std::min({1.0, t / 0.05, (1.5 - t) / 0.05});
        mono[static_cast<size_t>(i)] = static_cast<float>(
            0.2 * env * (std::sin(2.0 * juce::MathConstants<double>::pi * 261.63 * t) +
                         std::sin(2.0 * juce::MathConstants<double>::pi * 329.63 * t)));
    }

    auto params = polyphonic::Params::forSampleRate(kRate);
    params.detectionMode = polyphonic::DetectionMode::Harmonic;
    const auto analysis = polyphonic::analyze(mono.data(), numSamples, params);

    auto project = std::make_unique<Project>();
    project->setName("Poly Restore Test");
    auto& audio = project->getAudioData();
    audio.sampleRate = SAMPLE_RATE;
    audio.waveform.setSize(1, numSamples);
    audio.waveform.copyFrom(0, 0, mono.data(), numSamples);
    audio.originalWaveform.makeCopyOf(audio.waveform);

    auto take = std::make_shared<PolyphonicTake>();
    take->analysis = std::make_shared<const polyphonic::Analysis>(analysis);
    take->source.makeCopyOf(audio.waveform);
    take->sourceRate = kRate;
    project->setPolyphonicTake(take);

    auto restore = std::make_shared<PolyphonicRestore>();
    restore->params = analysis.params;
    restore->notes = analysis.notes;
    restore->levels = noteLevelsFromMasks(analysis);
    project->setPendingPolyphonicRestore(restore);
    return project;
}

void testSaveQueuedDuringPolyphonicRestore(const juce::File& folder)
{
    EditorController controller{false};
    PitchUndoManager history{100};
    MainComponent main{false};
    main.bindBackendController(&controller);
    main.bindUndoManager(&history);
    main.setSize(1200, 720);
    main.exchangeProject(makePolyphonicRestoringProject());
    waitUntil([&] { return !controller.isInferenceBusy(); });

    const auto file = folder.getChildFile("queued_during_poly_restore.pitchnet");
    auto* project = main.getProject();
    CHECK(project != nullptr);
    project->setProjectFilePath(file);

    bool restoreDone = false;
    controller.restorePolyphonicAsync([&restoreDone](std::shared_ptr<const PolyphonicTake>) {
        restoreDone = true;
    });
    CHECK(controller.isLoading());

    // Save while polyphonic masks are rebuilding must queue rather than drop.
    CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(CommandIDs::saveProject)));
    CHECK(main.isFileOperationActive());
    CHECK(main.getCommandBusyReason().containsIgnoreCase("saving"));
    auto* popup = findChild<ProgressPopup>(main);
    CHECK(popup != nullptr && popup->isVisible());
    CHECK(popup->getTitle() == TR("progress.preparing_project"));

    waitUntil([&] { return restoreDone && !main.isFileOperationActive(); });
    CHECK(file.existsAsFile());
    CHECK(!main.hasUnsavedEdits());
}

void testQuitDuringQueuedAudioLoadDoesNotLeak(const juce::File& folder)
{
    const auto sourceWav = folder.getChildFile("poly_source.wav");
    const auto projectFile = folder.getChildFile("poly_saved.pitchnet");
    const auto dummyWav = folder.getChildFile("dummy.wav");
    {
        auto project = makePolyphonicRestoringProject();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out(sourceWav.createOutputStream());
        auto writer = wav.createWriterFor(
            out, juce::AudioFormatWriterOptions{}
                     .withSampleRate(SAMPLE_RATE)
                     .withNumChannels(1)
                     .withBitsPerSample(32));
        CHECK(writer != nullptr);
        CHECK(writer->writeFromAudioSampleBuffer(
            project->getAudioData().waveform, 0,
            project->getAudioData().waveform.getNumSamples()));
        writer.reset();

        project->setFilePath(sourceWav);
        CHECK(ProjectSerializer::saveToFile(*project, projectFile));
        CHECK(dummyWav.replaceWithText("not-needed"));
    }

    MainComponent main{true};
    main.setSize(1200, 720);
    main.openFileFromPath(projectFile);
    waitUntil([&] {
        auto* p = main.getProject();
        return p != nullptr && p->getProjectFilePath() == projectFile &&
               !main.isFileOperationActive();
    });

    // Opening the saved polyphonic project triggers restorePolyphonicTake in the
    // background, so an audio load requested right away queues behind it.
    main.openFileFromPath(dummyWav);
    CHECK(main.isFileOperationActive());

    int closeCount = 0;
    main.requestClose([&closeCount] { ++closeCount; });
    waitUntil([&] { return !main.isFileOperationActive(); });
    CHECK(closeCount == 1);

    // A subsequent save must not re-trigger the already-handled close.
    CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(CommandIDs::saveProject)));
    waitUntil([&] { return !main.isFileOperationActive(); });
    CHECK(closeCount == 1);
}

void testAiSaveAndExportRunAsynchronously(const juce::File& folder)
{
    const auto initialFile = folder.getChildFile("ai_initial.pitchnet");
    const auto savedFile = folder.getChildFile("ai_saved.pitchnet");
    const auto oggFile = folder.getChildFile("ai_exported.ogg");
    const auto midiFile = folder.getChildFile("ai_exported.mid");
    {
        auto project = makeProject(500);
        CHECK(ProjectSerializer::saveToFile(*project, initialFile));
    }

    AppConnection::setFolder(folder.getChildFile("ai"));
    auto window = std::make_unique<MainComponent>(true);
    auto& main = *window;
    main.setSize(1200, 720);
    const bool wasOn = AppConnection::findSessions().size() == 1;
    if (!wasOn)
        toggleAiAccess(main);

    main.openFileFromPath(initialFile);
    waitUntil([&] {
        auto* p = main.getProject();
        return p != nullptr && p->getProjectFilePath() == initialFile &&
               !main.isFileOperationActive();
    });

    const auto quoted = [](const juce::File& f) {
        return juce::JSON::toString(juce::var(f.getFullPathName()));
    };

    // AI save_project must run off the message thread (file op visible while pending).
    {
        Call saveCall("save_project", "{\"path\":" + quoted(savedFile) + "}");
        bool observedAsync = false;
        while (!saveCall.isDone())
        {
            if (main.isFileOperationActive())
                observedAsync = true;
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
        }
        const auto result = saveCall.get();
        CHECK(!result.isError);
        CHECK(observedAsync);
        CHECK(juce::JSON::parse(result.text)["saved"].toString() == savedFile.getFullPathName());
        CHECK(savedFile.existsAsFile());
        CHECK(main.getProject()->getProjectFilePath() == savedFile);
        CHECK(!main.hasUnsavedEdits());
    }

    // AI export_file for audio must also run asynchronously off the message thread.
    {
        Call exportCall("export_file", "{\"path\":" + quoted(oggFile) + "}");
        bool observedAsync = false;
        while (!exportCall.isDone())
        {
            if (main.isFileOperationActive())
                observedAsync = true;
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
        }
        const auto result = exportCall.get();
        CHECK(!result.isError);
        CHECK(observedAsync);
        CHECK(juce::JSON::parse(result.text)["exported"].toString() == oggFile.getFullPathName());
        CHECK(oggFile.existsAsFile() && oggFile.getSize() > 0);
    }

    // Synchronous MIDI export still replies cleanly.
    {
        const auto result = ok("export_file", "{\"path\":" + quoted(midiFile) + "}");
        CHECK(result["exported"].toString() == midiFile.getFullPathName());
        CHECK(midiFile.existsAsFile() && midiFile.getSize() > 0);
    }

    if (!wasOn)
        toggleAiAccess(main);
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
    testSaveQueuedDuringPolyphonicRestore(folder);
    testQuitDuringQueuedAudioLoadDoesNotLeak(folder);
    testAiSaveAndExportRunAsynchronously(folder);

    CHECK(folder.deleteRecursively());
    TimecodeFont::shutdown();
    AppFont::shutdown();
    std::cout << "File operation UI tests passed\n";
    return 0;
}
