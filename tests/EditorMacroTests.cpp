// The toolbar's pitch and timing macros, on polyphonic takes and vocal notes, the formant of polyphonic notes, master and
// scale tuning, and the edit keys, through the editor window. PITCHNET_SNAPSHOTS=<folder> keeps pictures of the window.
#include "../Source/UI/Dialogs/QuantizeTimeDialog.h"
#include "../Source/Audio/EditorController.h"
#include "../Source/Models/ProjectSerializer.h"
#include "../Source/UI/Commands.h"
#include "../Source/UI/Dialogs/QuantizePitchDialog.h"
#include "../Source/UI/Dialogs/QuantizeTimeDialog.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/UI/PianoRollComponent.h"
#include "../Source/UI/PianoRollWorkspaceView.h"
#include "../Source/UI/ToolbarComponent.h"
#include "../Source/Utils/CorrectionMacros.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "TestAssert.h"

#include <cmath>
#include <iostream>

using namespace CorrectionMacros;

namespace
{
constexpr double kRate = 44100.0;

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

void arithmetic()
{
    // levels: to the average from each side
    const auto even = levelChanges({-30.0f, -10.0f, -20.0f}, 1.0f, 0.5f);
    CHECK(std::abs(even[0] - 10.0f) < 1e-4f && std::abs(even[1] + 5.0f) < 1e-4f && std::abs(even[2]) < 1e-4f);
    // another track's hits: the nearest, or none
    CHECK(TimeGrid::nearestHit({1.0, 1.2}, 1.12) == 1.2 && TimeGrid::nearestHit({1.0, 1.2}, 1.06) == 1.0);
    CHECK(TimeGrid::nearestHit({1.0}, 1.5) == 1.5 && TimeGrid::nearestHit({}, 2.0) == 2.0 && TimeGrid::nearestHit({1.0}, 0.95) == 1.0);
    // the grid: a strum keeps its spread, half strength goes half way
    const auto beat = [](double t) { return std::round(t / 0.5) * 0.5; };
    const auto move = quantizeStarts({1.08, 0.52, 0.53, 0.55, 2.0}, beat, 1.0);
    CHECK(std::abs(move[1] + 0.02) < 1e-9 && move[1] == move[2] && move[2] == move[3]);
    CHECK(std::abs(move[0] + 0.08) < 1e-9 && move[4] == 0.0);
    CHECK(std::abs(quantizeStarts({1.08}, beat, 0.5)[0] + 0.04) < 1e-9);
    // vocal notes: joined ones stay joined, others keep their length, none crosses another, regions keep their edges
    const std::vector<Span> spans{{10, 50, true, 10, 0}, {50, 100, true, 0, 0}, {130, 180, true, 0, 0}, {184, 240, true, 0, 5}};
    const auto a = quantizeSpans(spans, {-30.0, 8.0, -4.0, -30.0}, 250);
    CHECK(a[0].start == 10);                                // the sound before it reaches the start of the file
    CHECK(a[0].end == 58 && a[1].start == 58);
    CHECK(a[2].start == 126 && a[2].end < a[3].start && a[3].start >= a[2].start + 4);
    CHECK(a[3].end - a[3].start == 56);
    for (size_t i = 0; i + 1 < a.size(); ++i)
        CHECK(a[i].start < a[i].end && a[i].end <= a[i + 1].start);
    const auto none = quantizeSpans(spans, {0.0, 0.0, 0.0, 0.0}, 250);
    for (size_t i = 0; i < spans.size(); ++i)
        CHECK(none[i].start == spans[i].start && none[i].end == spans[i].end);
    juce::Random random(3);
    for (int round = 0; round < 2000; ++round)
    {
        std::vector<Span> s;
        std::vector<double> m;
        int at = random.nextInt(20);
        for (int k = 0; k < 8; ++k)
        {
            const int length = 1 + random.nextInt(40);
            s.push_back({at, at + length, random.nextInt(4) > 0, 0, 0});
            m.push_back(random.nextDouble() * 80.0 - 40.0);
            at += length + (random.nextBool() ? 0 : random.nextInt(20));
        }
        const auto q = quantizeSpans(s, m, at + 5);
        for (size_t i = 0; i < q.size(); ++i)
        {
            CHECK(q[i].start >= 0 && q[i].end > q[i].start);
            CHECK(i + 1 == q.size() || q[i].end <= q[i + 1].start);
        }
    }
    // tunings: every scale degree within a quarter tone, the root itself unmoved
    for (auto tuning : {ScaleTuning::Equal, ScaleTuning::Just, ScaleTuning::Pythagorean, ScaleTuning::Meantone})
    {
        CHECK(scaleTuningCents(tuning, 0) == 0.0f && scaleTuningCents(tuning, -12) == 0.0f);
        for (int d = 0; d < 12; ++d)
            CHECK(std::abs(scaleTuningCents(tuning, d)) < 50.0f);
    }
    CHECK(std::abs(scaleTuningCents(ScaleTuning::Just, 4) - (1200.0 * std::log2(5.0 / 4.0) - 400.0)) < 0.06);
    CHECK(std::abs(scaleTuningCents(ScaleTuning::Pythagorean, 7) - (1200.0 * std::log2(1.5) - 700.0)) < 0.06);
}

/** Three chords, 25 cents sharp and one string flat, off the beat by up to 60 ms. */
std::unique_ptr<Project> polyphonicProject()
{
    auto project = std::make_unique<Project>();
    const int n = static_cast<int>(4.0 * kRate);
    std::vector<float> mono(static_cast<size_t>(n), 0.0f);
    polyphonic::NoteEvidence evidence;
    struct Tone { double midi, at; };
    std::vector<Tone> tones;
    const double chords[3][3] = {{48.25, 55.25, 63.95}, {53.25, 57.25, 60.25}, {55.25, 59.25, 62.25}};
    const double at[3] = {0.55, 1.56, 2.46};
    for (int c = 0; c < 3; ++c)
        for (int k = 0; k < 3; ++k)
            tones.push_back({chords[c][k], at[c] + 0.01 * k});
    for (const auto& tone : tones)
        for (int h = 1; h <= 10; ++h)
            for (int i = 0; i < static_cast<int>(0.8 * kRate); ++i)
            {
                const double t = i / kRate, f = h * 440.0 * std::pow(2.0, (tone.midi - 69.0) / 12.0);
                mono[static_cast<size_t>(tone.at * kRate) + static_cast<size_t>(i)] +=
                    static_cast<float>(0.12 / h * std::min(1.0, t / 0.004) * std::min(1.0, (0.8 - t) / 0.02) * std::exp(-t * (1.0 + 0.3 * h))
                                       * std::sin(2.0 * juce::MathConstants<double>::pi * f * t));
            }
    for (int f = 0; f < 345; ++f)
    {
        const double t = f * 256.0 / 22050.0;
        evidence.frameTimes.push_back(static_cast<float>(t));
        for (int key = 21; key < 109; ++key)
        {
            float note = 0.02f, onset = 0.02f;
            for (const auto& tone : tones)
                if (std::lround(tone.midi) == key && t >= tone.at && t < tone.at + 0.79)
                {
                    note = 0.95f;
                    onset = t < tone.at + 0.013 ? 0.9f : onset;
                }
            evidence.note.push_back(note);
            evidence.onset.push_back(onset);
        }
    }
    auto params = polyphonic::Params::forSampleRate(kRate);
    params.detectionMode = polyphonic::DetectionMode::Learned;
    auto take = std::make_shared<PolyphonicTake>();
    take->analysis = std::make_shared<const polyphonic::Analysis>(polyphonic::analyze(mono.data(), n, params, &evidence));
    take->sourceRate = kRate;
    take->source.setSize(1, n);
    take->source.copyFrom(0, 0, mono.data(), n);
    auto& audio = project->getAudioData();
    audio.sampleRate = SAMPLE_RATE;
    audio.waveform.makeCopyOf(take->source);
    audio.originalWaveform.makeCopyOf(take->source);
    project->setPolyphonicTake(take);
    return project;
}

std::unique_ptr<Project> vocalProject()
{
    auto project = std::make_unique<Project>();
    const int starts[] = {20, 63, 110, 170}, ends[] = {63, 100, 160, 220};
    constexpr int frames = 260;
    auto& audio = project->getAudioData();
    audio.sampleRate = SAMPLE_RATE;
    audio.melSpectrogram.assign(frames, std::vector<float>(NUM_MELS, -5.0f));
    audio.voicedMask.assign(frames, true);
    audio.vadMask.assign(frames, true);
    audio.breathSibilance.assign(frames, 0);
    audio.denseF0.assign(frames, midiToFreq(62.0f));
    audio.f0 = audio.denseF0;
    for (int i = 0; i < 4; ++i)
    {
        Note note(starts[i], ends[i], 62.0f);
        note.setOriginalDeltaPitch(std::vector<float>(static_cast<size_t>(ends[i] - starts[i]), 0.0f));
        project->addNote(note);
    }
    audio.waveform.setSize(1, frames * HOP_SIZE);
    for (int i = 0; i < audio.waveform.getNumSamples(); ++i)
        audio.waveform.setSample(0, i, 0.3f * std::sin(0.03f * static_cast<float>(i)));
    audio.originalWaveform.makeCopyOf(audio.waveform);
    PitchCurveProcessor::rebuildCurvesFromSource(*project, audio.denseF0);
    return project;
}

struct Editor
{
    EditorController controller{false};
    PitchUndoManager history{100};
    MainComponent main{false};
    PianoRollComponent* roll = nullptr;
    PianoRollWorkspaceView* view = nullptr;
    ToolbarComponent* toolbar = nullptr;

    explicit Editor(std::unique_ptr<Project> project, int width = 1300)
    {
        main.bindBackendController(&controller);
        main.bindUndoManager(&history);
        main.setSize(width, 620);
        main.exchangeProject(std::move(project));
        roll = findChild<PianoRollComponent>(main);
        view = findChild<PianoRollWorkspaceView>(main);
        toolbar = findChild<ToolbarComponent>(main);
        CHECK(roll != nullptr && view != nullptr && toolbar != nullptr);
        settle();
    }

    void settle(const juce::String& name = {})
    {
        main.createComponentSnapshot(main.getLocalBounds());
        juce::MessageManager::getInstance()->runDispatchLoopUntil(80);
        const auto image = main.createComponentSnapshot(main.getLocalBounds());
        const auto folder = juce::SystemStats::getEnvironmentVariable("PITCHNET_SNAPSHOTS", {});
        if (name.isNotEmpty() && folder.isNotEmpty())
        {
            juce::File file = juce::File(folder).getChildFile(name.replaceCharacter(' ', '_') + ".png");
            file.deleteFile();
            juce::FileOutputStream out(file);
            juce::PNGImageFormat().writeImageToStream(image, out);
        }
    }

    void command(juce::CommandID id)
    {
        juce::ApplicationCommandTarget::InvocationInfo info(id);
        CHECK(main.perform(info));
        settle();
    }

    void press(const char* text)
    {
        std::function<juce::TextButton*(juce::Component&)> find = [&](juce::Component& parent) -> juce::TextButton* {
            for (auto* child : parent.getChildren())
            {
                if (auto* button = dynamic_cast<juce::TextButton*>(child); button && button->isVisible() && button->getButtonText() == TR(text))
                    return button;
                if (auto* found = find(*child))
                    return found;
            }
            return nullptr;
        };
        auto* button = find(*view);
        CHECK(button != nullptr);
        button->onClick();
        settle();
    }

    std::vector<juce::Slider*> popupSliders()
    {
        std::vector<juce::Slider*> found;
        for (auto* child : view->getChildren())
            for (auto* inner : child->getChildren())
                if (auto* slider = dynamic_cast<juce::Slider*>(inner); slider && ((slider->getMaximum() == 100.0 && slider->getTextValueSuffix() == " %") || slider->getTextValueSuffix() == " ms"))
                    found.push_back(slider);
        return found;
    }
};

void polyphonicMacros()
{
    Editor editor(polyphonicProject());
    auto& project = *editor.main.getProject();
    auto& layer = editor.roll->getPolyphonicLayer();
    const auto& notes = project.getPolyphonicTake()->analysis->notes;
    int active = 0;
    for (const auto& note : notes)
        active += note.active;
    CHECK(active == 9);
    const auto played = [&](int key) {
        const auto& edits = project.getPolyphonicEdits();
        const auto it = edits.find(key);
        return notes[static_cast<size_t>(key)].medianMidi() + (it != edits.end() ? it->second.semitones : 0.0f);
    };
    // most of it is 25 cents sharp: the master tuning found is that of the recording
    const int hz = detectReferenceHz(project);
    std::cout << "tuning found: " << hz << " Hz\n";
    CHECK(hz >= 444 && hz <= 447);

    editor.settle("1 chords");
    // Command-A, then the pitch macro: every note in tune, one undo step
    editor.command(CommandIDs::selectAll);
    CHECK(static_cast<int>(layer.getSelection().size()) == active);
    editor.view->showPitchCenterPopup();
    auto sliders = editor.popupSliders();
    CHECK(sliders.size() == 2);
    sliders[0]->setValue(100.0, juce::sendNotificationSync);
    editor.settle("2 pitch macro");
    CHECK(project.getPolyphonicEdits().empty()); // only drawn so far
    editor.press("dialog.ok");
    for (int i = 0; i < static_cast<int>(notes.size()); ++i)
        if (notes[static_cast<size_t>(i)].active)
        {
            const float midi = played(i);
            CHECK(std::abs(midi - std::round(midi)) < 0.01f);
        }
    editor.settle("3 in tune");
    editor.command(CommandIDs::undo);
    editor.settle();
    CHECK(project.getPolyphonicEdits().empty());
    editor.command(CommandIDs::redo);
    CHECK(project.getPolyphonicEdits().size() == static_cast<size_t>(active));
    editor.command(CommandIDs::undo);
    // at the recording's own tuning only the flat string moves far
    editor.roll->setPitchReferenceHz(hz);
    layer.commitPitchCorrection({100.0f, true, false, 0.0f, false});
    int far = 0;
    for (const auto& [key, edit] : project.getPolyphonicEdits())
        far += std::abs(edit.semitones) > 0.1f;
    CHECK(far == 1);
    editor.command(CommandIDs::undo);
    editor.roll->setPitchReferenceHz(440);
    // just intonation in C: E a little flat of equal
    project.setProjectKey(0, ScaleMode::Major);
    project.setScaleTuning(ScaleTuning::Just);
    CHECK(std::abs(pitchTarget(64.2f, false, project) - 63.863f) < 0.001f);
    CHECK(std::abs(pitchTarget(48.2f, true, project) - 48.0f) < 0.001f);
    project.setScaleTuning(ScaleTuning::Equal);
    // Cancel leaves nothing behind
    editor.view->showPitchCenterPopup();
    sliders = editor.popupSliders();
    sliders[0]->setValue(50.0, juce::sendNotificationSync);
    editor.press("dialog.cancel");
    CHECK(project.getPolyphonicEdits().empty());

    // the timing macro: strokes on the beat (120 bpm, quarters), strums still strums
    editor.view->showTimeQuantizePopup();
    sliders = editor.popupSliders();
    CHECK(sliders.size() == 1);
    sliders[0]->setValue(100.0, juce::sendNotificationSync);
    editor.settle("4 time macro");
    CHECK(project.getPolyphonicEdits().empty());
    editor.press("dialog.ok");
    std::vector<double> before, after;
    for (int i = 0; i < static_cast<int>(notes.size()); ++i)
        if (notes[static_cast<size_t>(i)].active)
        {
            const double start = project.getPolyphonicTake()->analysis->frameToSeconds(notes[static_cast<size_t>(i)].startFrame);
            const auto it = project.getPolyphonicEdits().find(i);
            before.push_back(start);
            after.push_back(start + (it != project.getPolyphonicEdits().end() ? it->second.timeOffsetSeconds : 0.0));
        }
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    const double grid = editor.roll->getGridQuarterNotes() * 0.5;
    for (size_t stroke = 0; stroke < 3; ++stroke)
    {
        const double first = after[stroke * 3];
        CHECK(std::abs(first - std::round(first / grid) * grid) < 1.0e-3);
        CHECK(std::abs((after[stroke * 3 + 2] - first) - (before[stroke * 3 + 2] - before[stroke * 3])) < 1.0e-6);
    }
    editor.command(CommandIDs::undo);
    CHECK(project.getPolyphonicEdits().empty());

    // the leveling macro: one note made quiet comes back up to the rest, loud ones stay where they are
    const auto quietNote = project.getPolyphonicTake()->analysis->notes[0].active ? 0 : 1;
    layer.select(quietNote, false);
    layer.setSelectionGainDb(-12.0f);
    editor.command(CommandIDs::selectAll);
    editor.view->showLevelingPopup();
    sliders = editor.popupSliders();
    CHECK(sliders.size() == 2);
    sliders[0]->setValue(100.0, juce::sendNotificationSync);
    editor.settle("8 leveling macro");
    CHECK(project.getPolyphonicEdits().at(quietNote).gainDb == -12.0f);
    editor.press("dialog.ok");
    CHECK(project.getPolyphonicEdits().at(quietNote).gainDb > -6.0f && project.getPolyphonicEdits().at(quietNote).gainDb < 3.0f);
    for (const auto& [key, edit] : project.getPolyphonicEdits())
        CHECK(key == quietNote || edit.gainDb >= 0.0f);
    editor.command(CommandIDs::undo);
    editor.command(CommandIDs::undo);
    CHECK(project.getPolyphonicEdits().empty());

    // fades and attack: seen while the popup is open, one undo step, kept in the project file
    layer.select(quietNote, false);
    editor.view->showNoteShapePopup();
    sliders = editor.popupSliders();
    CHECK(sliders.size() == 3);
    sliders[0]->setValue(100.0, juce::sendNotificationSync);
    sliders[1]->setValue(400.0, juce::sendNotificationSync);
    sliders[2]->setValue(50.0, juce::sendNotificationSync);
    editor.settle("9 fades");
    CHECK(project.getPolyphonicEdits().empty());
    editor.press("dialog.ok");
    CHECK(project.getPolyphonicEdits().size() == 1);
    {
        const auto shape = project.getPolyphonicEdits().at(quietNote).shape;
        CHECK(std::abs(shape.fadeIn - 0.1f) < 0.002f && std::abs(shape.fadeOut - 0.4f) < 0.002f && shape.attack == 0.5f);
        Project again;
        CHECK(ProjectSerializer::fromJson(again, ProjectSerializer::toJson(project)));
        CHECK(again.getPolyphonicEdits().empty() || again.getPolyphonicEdits().at(quietNote).shape == shape);
    }
    editor.command(CommandIDs::undo);
    CHECK(project.getPolyphonicEdits().empty());

    // the formant: set, read back, saved, restored on its own
    layer.setSelectionFormant(-3.0f);
    CHECK(layer.getSelectionFormant() == -3.0f);
    CHECK(layer.selectionHasEdits(PolyphonicNoteLayer::RestoreAspect::formant) && !layer.selectionHasEdits(PolyphonicNoteLayer::RestoreAspect::pitch));
    editor.settle("5 formant");
    project.setScaleTuning(ScaleTuning::Meantone);
    Project loaded;
    ProjectSerializer::fromJson(loaded, ProjectSerializer::toJson(project));
    CHECK(loaded.getScaleTuning() == ScaleTuning::Meantone);
    CHECK(loaded.getPolyphonicEdits().begin()->second.formant == -3.0f);
    project.setScaleTuning(ScaleTuning::Equal);
    layer.restoreSelection(PolyphonicNoteLayer::RestoreAspect::formant);
    CHECK(project.getPolyphonicEdits().empty());
    // the up key: a semitone; with Shift an octave down
    CHECK(editor.roll->keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    CHECK(project.getPolyphonicEdits().begin()->second.semitones == 1.0f);
    CHECK(editor.roll->keyPressed(juce::KeyPress(juce::KeyPress::downKey, juce::ModifierKeys::shiftModifier, 0)));
    CHECK(project.getPolyphonicEdits().begin()->second.semitones == -11.0f);
}

void vocalTiming()
{
    Editor editor(vocalProject());
    auto& project = *editor.main.getProject();
    std::vector<std::pair<int, int>> before;
    for (const auto& note : project.getNotes())
        before.push_back({note.getStartFrame(), note.getEndFrame()});
    editor.roll->setTimelineGridDivision(TimelineGridDivision::Sixteenth);
    editor.view->showTimeQuantizePopup();
    editor.popupSliders()[0]->setValue(100.0, juce::sendNotificationSync);
    editor.settle("6 vocal time macro");
    for (size_t i = 0; i < before.size(); ++i)
        CHECK(project.getNotes()[i].getStartFrame() == before[i].first);
    editor.press("dialog.ok");
    const double grid = editor.roll->getGridQuarterNotes() * 0.5;
    bool moved = false;
    for (size_t i = 0; i < before.size(); ++i)
    {
        const double start = framesToSeconds(project.getNotes()[i].getStartFrame());
        CHECK(std::abs(start - std::round(start / grid) * grid) < 0.012);
        moved = moved || project.getNotes()[i].getStartFrame() != before[i].first;
    }
    CHECK(moved);
    CHECK(project.getNotes()[0].getEndFrame() == project.getNotes()[1].getStartFrame());
    editor.command(CommandIDs::undo);
    editor.settle();
    for (size_t i = 0; i < before.size(); ++i)
        CHECK(project.getNotes()[i].getStartFrame() == before[i].first && project.getNotes()[i].getEndFrame() == before[i].second);
}

void vocalLeveling()
{
    auto made = vocalProject();
    auto& wave = made->getAudioData().originalWaveform;
    wave.applyGain(110 * HOP_SIZE, 50 * HOP_SIZE, 0.25f); // the third note 12 dB down
    made->getAudioData().waveform.makeCopyOf(wave);
    Editor editor(std::move(made));
    auto& project = *editor.main.getProject();
    editor.view->showLevelingPopup();
    auto sliders = editor.popupSliders();
    sliders[0]->setValue(100.0, juce::sendNotificationSync);
    sliders[1]->setValue(100.0, juce::sendNotificationSync);
    editor.press("dialog.cancel");
    for (const auto& note : project.getNotes())
        CHECK(note.getVolumeDb() == 0.0f);
    editor.view->showLevelingPopup();
    sliders = editor.popupSliders();
    sliders[0]->setValue(100.0, juce::sendNotificationSync);
    editor.press("dialog.ok");
    CHECK(std::abs(project.getNotes()[2].getVolumeDb() - 9.0f) < 0.6f);
    CHECK(project.getNotes()[0].getVolumeDb() == 0.0f && project.getNotes()[3].getVolumeDb() == 0.0f);
    editor.command(CommandIDs::undo);
    CHECK(project.getNotes()[2].getVolumeDb() == 0.0f);
}

/** Drums in the percussive mode: hits quantized to another track's, everything else as for chords, no pitch correction. */
void drums()
{
    const int n = static_cast<int>(4.0 * kRate);
    std::vector<float> mono(static_cast<size_t>(n), 0.0f);
    const double at[] = {0.52, 1.03, 1.48, 2.04, 2.51, 3.01};
    juce::Random random(4);
    for (int k = 0; k < 6; ++k)
        for (int i = static_cast<int>(at[k] * kRate); i < n; ++i)
        {
            const double t = i / kRate - at[k];
            mono[static_cast<size_t>(i)] += static_cast<float>(k % 2 == 0 ? 0.6 * std::exp(-t * 12.0) * std::sin(2.0 * juce::MathConstants<double>::pi * (60.0 * t + 2.0 * (1.0 - std::exp(-t * 40.0))))
                                                                          : 0.3 * std::exp(-t * 18.0) * (2.0 * random.nextDouble() - 1.0));
        }
    auto params = polyphonic::Params::forSampleRate(kRate);
    params.detectionMode = polyphonic::DetectionMode::Percussive;
    auto take = std::make_shared<PolyphonicTake>();
    take->analysis = std::make_shared<const polyphonic::Analysis>(polyphonic::analyze(mono.data(), n, params));
    CHECK(take->analysis->notes.size() == 6);
    take->sourceRate = kRate;
    take->source.setSize(1, n);
    take->source.copyFrom(0, 0, mono.data(), n);
    auto made = std::make_unique<Project>();
    made->getAudioData().sampleRate = SAMPLE_RATE;
    made->getAudioData().waveform.makeCopyOf(take->source);
    made->getAudioData().originalWaveform.makeCopyOf(take->source);
    made->setPolyphonicTake(take);
    AnalysisModeState mode;
    mode.mode = AnalysisMode::Polyphonic;
    mode.detector = PolyphonicDetector::Percussive;
    made->setAnalysisMode(mode);
    Editor editor(std::move(made));
    auto& project = *editor.main.getProject();
    editor.settle("10 drums");
    editor.roll->getPolyphonicLayer().commitPitchCorrection({100.0f, true, true, 0.0f, false});
    CHECK(project.getPolyphonicEdits().empty());

    // another track's hits as the grid: each of these goes to its nearest one, one with none near stays
    static int asked = 0;
    editor.view->getQuantizeReferences = [] {
        return std::vector<QuantizeReference>{{"Bass", [] { return std::vector<double>{0.1}; }},
                                              {"Click", [] { ++asked; return std::vector<double>{0.5, 1.0, 1.5, 2.0, 2.5}; }}};
    };
    editor.view->showTimeQuantizePopup();
    QuantizeTimeDialog::chooseGrid(8 + 1);
    editor.popupSliders()[0]->setValue(100.0, juce::sendNotificationSync);
    editor.settle("11 drums to a track");
    CHECK(asked == 1 && project.getPolyphonicEdits().empty());
    editor.press("dialog.ok");
    const auto& edits = project.getPolyphonicEdits();
    CHECK(edits.size() == 5);
    for (int k = 0; k < 5; ++k)
        CHECK(std::abs(take->analysis->startSeconds(take->analysis->notes[static_cast<size_t>(k)]) + edits.at(k).timeOffsetSeconds - 0.5 * (k + 1)) < 1.0e-4);
    Project again;
    CHECK(ProjectSerializer::fromJson(again, ProjectSerializer::toJson(project)));
    CHECK(again.getAnalysisMode().detector == PolyphonicDetector::Percussive);
    CHECK(again.getPendingPolyphonicRestore() != nullptr && again.getPendingPolyphonicRestore()->params.detectionMode == polyphonic::DetectionMode::Percussive);
    CHECK(again.getPendingPolyphonicRestore()->notes[3].energy == take->analysis->notes[3].energy);
}

void vocalShape()
{
    auto made = vocalProject();
    Editor editor(std::move(made));
    auto& project = *editor.main.getProject();
    const auto was = project.getAudioData().waveform;
    auto& notes = project.getNotes();
    const int a = notes[2].getStartFrame() * HOP_SIZE, b = notes[2].getEndFrame() * HOP_SIZE;
    for (auto& note : notes)
        note.setSelected(&note == &notes[2]);
    editor.view->showNoteShapePopup();
    auto sliders = editor.popupSliders();
    sliders[1]->setValue(200.0, juce::sendNotificationSync);
    editor.press("dialog.ok");
    CHECK(std::abs(notes[2].getShape().fadeOut - 0.2f) < 0.002f && notes[1].getShape().isFlat());
    const auto& is = project.getAudioData().waveform;
    const auto level = [&](const juce::AudioBuffer<float>& x, int from, int to) { return x.getRMSLevel(0, from, to - from); };
    CHECK(std::abs(level(is, a + 1000, a + 4000) / level(was, a + 1000, a + 4000) - 1.0f) < 0.01f);
    CHECK(level(is, b - 1500, b - 300) < 0.1f * level(was, b - 1500, b - 300));
    CHECK(std::abs(level(is, b + 1000, b + 3000) - level(was, b + 1000, b + 3000)) < 1e-6f);
    Project again;
    CHECK(ProjectSerializer::fromJson(again, ProjectSerializer::toJson(project)));
    CHECK(again.getNotes()[2].getShape() == notes[2].getShape());
    editor.command(CommandIDs::undo);
    CHECK(project.getNotes()[2].getShape().isFlat());
    float off = 0.0f;
    for (int i = a; i < b; ++i)
        off = std::max(off, std::abs(project.getAudioData().waveform.getSample(0, i) - was.getSample(0, i)));
    CHECK(off < 1e-4f);
}

void narrowWindow()
{
    // the narrowest window Recorder 8 gives it: nothing in the toolbar lies over anything else
    for (int width : {1300, 1100, 1000, 940})
    {
        Editor editor(polyphonicProject(), width);
        editor.settle("7 width " + juce::String(width));
        std::vector<juce::Component*> shown;
        for (auto* child : editor.toolbar->getChildren())
            if (child->isVisible() && !child->getBounds().isEmpty() && (dynamic_cast<juce::Button*>(child) || dynamic_cast<PolyphonicSelectionBar*>(child)))
                shown.push_back(child);
        for (size_t a = 0; a < shown.size(); ++a)
            for (size_t b = a + 1; b < shown.size(); ++b)
                if (shown[a]->getBounds().intersects(shown[b]->getBounds()))
                {
                    std::cout << "at " << width << ": " << shown[a]->getTitle() << " over " << shown[b]->getTitle() << "\n";
                    CHECK(false);
                }
    }
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    AppFont::initialize();
    TimecodeFont::initialize();
    Localization::getInstance().setLanguage("en");
    arithmetic();
    polyphonicMacros();
    vocalTiming();
    vocalLeveling();
    vocalShape();
    drums();
    narrowWindow();
    TimecodeFont::shutdown();
    AppFont::shutdown();
    std::cout << "Editor macro tests passed\n";
    return 0;
}
