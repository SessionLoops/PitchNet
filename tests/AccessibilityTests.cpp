#include "../Source/UI/Accessibility/MusicalSpeechFormatter.h"
#include "../Source/UI/Accessibility/PianoRollAccessibilityController.h"
#include "../Source/UI/PianoRollComponent.h"
#include "../Source/Undo/PitchUndoManager.h"
#include "../Source/Utils/Localization.h"
#include "TestAssert.h"

#include <cmath>
#include <iostream>

using AccessibilityUI::MusicalSpeechFormatter;
using AccessibilityUI::PianoRollAccessibilityController;

static void testMusicalSpeechFormatter()
{
  Localization::getInstance().setLanguage("en");

  CHECK(MusicalSpeechFormatter::midiNoteName(60) == "C4");
  CHECK(MusicalSpeechFormatter::midiNoteName(69) == "A4");
  CHECK(MusicalSpeechFormatter::midiNoteName(49) == "C#3");

  const auto exact = MusicalSpeechFormatter::splitMidiToNoteAndCents(62.0f, 440);
  CHECK(exact.nearestMidi == 62);
  CHECK(std::abs(exact.cents) < 1.0e-5);
  CHECK(exact.fullText == "D4 0.0 cents");

  const auto sharp = MusicalSpeechFormatter::splitMidiToNoteAndCents(62.02f, 440);
  CHECK(sharp.nearestMidi == 62);
  CHECK(sharp.fullText == "D4 +2.0 cents");

  const auto flat = MusicalSpeechFormatter::splitMidiToNoteAndCents(61.985f, 440);
  CHECK(flat.nearestMidi == 62);
  CHECK(flat.fullText == "D4 -1.5 cents");

  CHECK(MusicalSpeechFormatter::formatTimelinePosition(
            TimelineDisplayMode::Time, 65.125, 65.125, 120.0, 4, 4) == "01:05.125");
  CHECK(MusicalSpeechFormatter::formatTimelinePosition(
            TimelineDisplayMode::Beats, 2.0, 2.0, 120.0, 4, 4) == "Bar 2 Beat 1");

  CHECK(MusicalSpeechFormatter::formatDuration(0.25) == "250 ms");
  CHECK(MusicalSpeechFormatter::formatDuration(1.5) == "1.50 s");
  CHECK(MusicalSpeechFormatter::formatDecibels(3.0f) == "+3.0 dB");
  CHECK(MusicalSpeechFormatter::formatDecibels(-1.5f) == "-1.5 dB");
  CHECK(MusicalSpeechFormatter::formatSemitones(1.5f, 1) == "+1.5 st");
  CHECK(MusicalSpeechFormatter::formatPercent(0.5f, false) == "50%");
  CHECK(MusicalSpeechFormatter::formatPercent(0.25f, true) == "+25%");
  CHECK(MusicalSpeechFormatter::formatScale(ScaleMode::None, 0) == "None");
}

static void testLocalizationKeys()
{
  Localization::getInstance().setLanguage("en");
  CHECK(TR("a11y.cents") == "cents");
  CHECK(TR("a11y.restored_pitch") != "a11y.restored_pitch");
  CHECK(TR("a11y.note_of") != "a11y.note_of");
  CHECK(TR("a11y.toolbar") == "Toolbar");

  Localization::getInstance().setLanguage("es");
  CHECK(TR("a11y.toolbar") == "Barra de herramientas");
  CHECK(TR("a11y.horizontal_zoom") == "Zoom horizontal");
  CHECK(TR("a11y.restored_pitch") != "a11y.restored_pitch");

  Localization::getInstance().setLanguage("en");
}

static void testControllerNavigationCoalescingAndUndo()
{
  Project project;
  project.getAudioData().sampleRate = SAMPLE_RATE;
  project.getAudioData().f0.assign(80, 440.0f);
  project.getAudioData().basePitch.assign(80, 69.0f);
  project.getAudioData().deltaPitch.assign(80, 0.0f);

  project.addNote(Note(5, 20, 60.0f));   // C4
  project.addNote(Note(25, 40, 64.0f));  // E4
  project.addNote(Note(45, 65, 67.25f)); // G4 +25 cents

  PianoRollComponent roll;
  PitchUndoManager history;
  roll.setSize(800, 400);
  roll.setProject(&project);
  roll.setUndoManager(&history);

  int pitchEditFinishedCount = 0;
  roll.onPitchEditFinished = [&] { ++pitchEditFinishedCount; };

  PianoRollAccessibilityController controller(roll);

  // Navigate to first note with Right
  CHECK(controller.handleKeyPress(juce::KeyPress(juce::KeyPress::rightKey)));
  CHECK(project.getNotes()[0].isSelected());
  CHECK(!project.getNotes()[1].isSelected());

  // Navigate to second note with Right
  CHECK(controller.handleKeyPress(juce::KeyPress(juce::KeyPress::rightKey)));
  CHECK(!project.getNotes()[0].isSelected());
  CHECK(project.getNotes()[1].isSelected());

  // Extend selection to third note with Shift+Right
  CHECK(controller.handleKeyPress(
      juce::KeyPress(juce::KeyPress::rightKey, juce::ModifierKeys::shiftModifier, 0)));
  CHECK(project.getNotes()[1].isSelected());
  CHECK(project.getNotes()[2].isSelected());

  // Jump to first note with Ctrl+Home
  CHECK(controller.handleKeyPress(
      juce::KeyPress(juce::KeyPress::homeKey, juce::ModifierKeys::ctrlModifier, 0)));
  CHECK(project.getNotes()[0].isSelected());
  CHECK(!project.getNotes()[1].isSelected());
  CHECK(!project.getNotes()[2].isSelected());

  // Coalesced pitch nudges: press Up twice -> single undo step on flush
  CHECK(controller.handleKeyPress(juce::KeyPress(juce::KeyPress::upKey)));
  CHECK(controller.handleKeyPress(juce::KeyPress(juce::KeyPress::upKey)));
  CHECK(std::abs(project.getNotes()[0].getMidiNote() - 62.0f) < 1.0e-4f);
  CHECK(!history.canUndo()); // still coalescing before flush
  CHECK(pitchEditFinishedCount == 0);

  controller.flushPendingCommit();
  CHECK(history.canUndo());
  CHECK(pitchEditFinishedCount == 1);

  // Undo restores original C4 (60.0) in one step
  history.undo();
  CHECK(std::abs(project.getNotes()[0].getMidiNote() - 60.0f) < 1.0e-4f);
  CHECK(!history.canUndo());

  // Fine pitch toggle (CommandIDs::a11yToggleFinePitch) + Up moves by +0.01 semitones (1 cent)
  CHECK(controller.executeCommand(CommandIDs::a11yToggleFinePitch));
  CHECK(controller.handleKeyPress(juce::KeyPress(juce::KeyPress::upKey)));
  CHECK(std::abs(project.getNotes()[0].getMidiNote() - 60.01f) < 1.0e-4f);
  controller.flushPendingCommit();
  CHECK(history.canUndo());
  CHECK(pitchEditFinishedCount == 2);

  // Jump to last note (67.25) with Ctrl+End and quick-snap with CommandIDs::a11ySnapPitch -> 67.0
  CHECK(controller.handleKeyPress(
      juce::KeyPress(juce::KeyPress::endKey, juce::ModifierKeys::ctrlModifier, 0)));
  CHECK(project.getNotes()[2].isSelected());
  CHECK(controller.executeCommand(CommandIDs::a11ySnapPitch));
  CHECK(std::abs(project.getNotes()[2].getAdjustedMidiNote() - 67.0f) < 1.0e-4f);

  // Source-identity matching: even if startFrame changes before flush, flush still
  // resolves the note, pushes an undo step, and undo restores the original pitch.
  CHECK(controller.executeCommand(CommandIDs::a11yPropPitch));
  CHECK(controller.handleKeyPress(juce::KeyPress(juce::KeyPress::upKey)));
  CHECK(std::abs(project.getNotes()[2].getMidiNote() - 68.0f) < 1.0e-4f);
  project.getNotes()[2].setStartFrame(47);
  controller.flushPendingCommit();
  CHECK(history.canUndo());
  history.undo();
  CHECK(std::abs(project.getNotes()[2].getMidiNote() - 67.0f) < 1.0e-4f);

  // PianoRollComponent yields mapped keys to ApplicationCommandManager
  roll.isCommandKeyMapped = [](const juce::KeyPress& k) {
    return k.getKeyCode() == juce::KeyPress::upKey;
  };
  const float beforeMidi = project.getNotes()[2].getMidiNote();
  CHECK(!roll.keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
  CHECK(std::abs(project.getNotes()[2].getMidiNote() - beforeMidi) < 1.0e-5f);
}

int main()
{
  juce::ScopedJuceInitialiser_GUI gui;
  testMusicalSpeechFormatter();
  testLocalizationKeys();
  testControllerNavigationCoalescingAndUndo();
  std::cout << "AccessibilityTests: ALL PASSED\n";
  return 0;
}
