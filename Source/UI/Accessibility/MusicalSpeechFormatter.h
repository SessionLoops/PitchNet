#pragma once

#include "../../JuceHeader.h"
#include "../../Models/Project.h"

namespace AccessibilityUI
{

struct PitchCentsReadout
{
    int nearestMidi = 60;
    double cents = 0.0;
    juce::String noteName;
    juce::String fullText; // e.g., "D3 +2.0 cents", "D3 -1.5 cents", "D3 0.0 cents"
};

class MusicalSpeechFormatter
{
public:
    static juce::String midiNoteName(int midiNote);

    static PitchCentsReadout splitMidiToNoteAndCents(float midi, int referenceHz = 440);

    /** Formats e.g. "D3 +1 cents", "D3 -1 cents", or "D3 0 cents". */
    static juce::String formatPitchAndCents(float midi, int referenceHz = 440);

    /** Formats project/timeline position as "Bar X Beat Y" (Beats mode) or "00:03.250" (Time mode). */
    static juce::String formatTimelinePosition(TimelineDisplayMode mode,
                                               double timelineSeconds,
                                               double beatGridSeconds,
                                               double tempoBpm,
                                               int beatNumerator,
                                               int beatDenominator);

    /** Formats duration in milliseconds (under 1 s) or seconds (1 s and above). */
    static juce::String formatDuration(double durationSeconds);

    /** Formats signed value in dB, e.g. "+1.5 dB", "0.0 dB", "-3.0 dB". */
    static juce::String formatDecibels(float db);

    /** Formats signed semitones, e.g. "+1.5 semitones", "0.0 semitones". */
    static juce::String formatSemitones(float semitones, int decimals = 1);

    /** Formats percentage, e.g. "100%", "+25%". */
    static juce::String formatPercent(float ratioOrNormalized, bool signedPrefix = false);

    /** Human-readable scale description, e.g. "Chromatic" or "D Minor". */
    static juce::String formatScale(ScaleMode mode, int rootNote);
};

} // namespace AccessibilityUI
