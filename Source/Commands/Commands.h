#pragma once

#include "CommandRunner.h"

// Every command there is; CommandRunner.cpp names them.
namespace commands
{
using Result = CommandRunner::Result;

// ProjectCommands.cpp: the project, its settings, files and playback
Result getState(CommandHost&, const juce::var&);
Result setProject(CommandHost&, const juce::var&);
Result getMidiReference(CommandHost&, const juce::var&);
Result setMidiReference(CommandHost&, const juce::var&);
Result analyzeAs(CommandHost&, const juce::var&);
Result listClips(CommandHost&, const juce::var&);
Result openClip(CommandHost&, const juce::var&);
Result openFile(CommandHost&, const juce::var&);
Result saveProject(CommandHost&, const juce::var&);
Result exportFile(CommandHost&, const juce::var&);
Result playback(CommandHost&, const juce::var&);
Result selectNotes(CommandHost&, const juce::var&);
Result changeHistory(CommandHost&, const juce::var&);

// NoteCommands.cpp: notes. The first five hand a polyphonic take on to
// PolyphonicCommands.cpp.
Result getNotes(CommandHost&, const juce::var&);
Result editNotes(CommandHost&, const juce::var&);
Result restructureNotes(CommandHost&, const juce::var&);
Result snapNotes(CommandHost&, const juce::var&);
Result restoreNotes(CommandHost&, const juce::var&);
Result correctPitch(CommandHost&, const juce::var&);
Result getPitchCurve(CommandHost&, const juce::var&);
Result drawPitch(CommandHost&, const juce::var&);
Result getBreaths(CommandHost&, const juce::var&);
Result editBreaths(CommandHost&, const juce::var&);

// PolyphonicCommands.cpp
Result getPolyphonicNotes(CommandHost&, const juce::var&);
Result editPolyphonicNotes(CommandHost&, const juce::var&);
Result restructurePolyphonicNotes(CommandHost&, const juce::var&);
Result snapPolyphonicNotes(CommandHost&, const juce::var&);
Result restorePolyphonicNotes(CommandHost&, const juce::var&);
Result copyNotes(CommandHost&, const juce::var&);
Result editDetection(CommandHost&, const juce::var&);
Result getChords(CommandHost&, const juce::var&);
Result editChords(CommandHost&, const juce::var&);
} // namespace commands
