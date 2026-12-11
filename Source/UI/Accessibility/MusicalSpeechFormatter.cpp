#include "MusicalSpeechFormatter.h"
#include "../../Utils/Localization.h"
#include "../../Utils/ScaleUtils.h"

#include <cmath>

namespace AccessibilityUI
{

namespace
{
constexpr const char* kPitchClassNames[12] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};
} // namespace

juce::String MusicalSpeechFormatter::midiNoteName(int midiNote)
{
    const int pitchClass = ((midiNote % 12) + 12) % 12;
    const int octave = static_cast<int>(std::floor(static_cast<double>(midiNote) / 12.0)) - 1;
    return juce::String(kPitchClassNames[pitchClass]) + juce::String(octave);
}

PitchCentsReadout MusicalSpeechFormatter::splitMidiToNoteAndCents(float midi, int referenceHz)
{
    const float offset = ScaleUtils::getReferenceOffsetSemitones(referenceHz);
    const double totalCents = static_cast<double>(midi - offset) * 100.0;
    const int nearestMidi = static_cast<int>(std::floor((totalCents + 50.0) / 100.0));
    double cents = totalCents - static_cast<double>(nearestMidi * 100);
    cents = std::round(cents * 10.0) / 10.0;
    if (std::abs(cents) < 0.05)
        cents = 0.0;

    PitchCentsReadout out;
    out.nearestMidi = nearestMidi;
    out.cents = cents;
    out.noteName = midiNoteName(nearestMidi);

    const juce::String centsUnit = TR("a11y.cents");
    juce::String centsText;
    if (cents > 0.0)
        centsText = "+" + juce::String(cents, 1) + " " + centsUnit;
    else if (cents < 0.0)
        centsText = juce::String(cents, 1) + " " + centsUnit;
    else
        centsText = "0.0 " + centsUnit;

    out.fullText = out.noteName + " " + centsText;
    return out;
}

juce::String MusicalSpeechFormatter::formatPitchAndCents(float midi, int referenceHz)
{
    return splitMidiToNoteAndCents(midi, referenceHz).fullText;
}

juce::String MusicalSpeechFormatter::formatTimelinePosition(TimelineDisplayMode mode,
                                                            double timelineSeconds,
                                                            double beatGridSeconds,
                                                            double tempoBpm,
                                                            int beatNumerator,
                                                            int beatDenominator)
{
    if (mode == TimelineDisplayMode::Beats && tempoBpm > 0.0 && beatNumerator > 0 && beatDenominator > 0)
    {
        const double quarterSeconds = 60.0 / tempoBpm;
        const double beatSeconds = quarterSeconds * (4.0 / static_cast<double>(beatDenominator));
        if (beatSeconds > 1.0e-6)
        {
            const double totalBeats = beatGridSeconds / beatSeconds;
            const int barZeroBased = static_cast<int>(std::floor(totalBeats / static_cast<double>(beatNumerator)));
            const double beatInBar = totalBeats - static_cast<double>(barZeroBased * beatNumerator) + 1.0;
            const int barNumber = barZeroBased >= 0 ? (barZeroBased + 1) : barZeroBased;

            const double roundedBeat = std::round(beatInBar * 100.0) / 100.0;
            const bool wholeBeat = std::abs(roundedBeat - std::round(roundedBeat)) < 0.01;
            const juce::String beatStr = wholeBeat
                                             ? juce::String(static_cast<int>(std::lround(roundedBeat)))
                                             : juce::String(roundedBeat, 2);
            return TR("a11y.bar_beat")
                .replace("{bar}", juce::String(barNumber))
                .replace("{beat}", beatStr);
        }
    }

    const bool negative = timelineSeconds < 0.0;
    const double absSec = std::abs(timelineSeconds);
    const int minutes = static_cast<int>(std::floor(absSec / 60.0));
    const double seconds = absSec - static_cast<double>(minutes * 60);
    const int wholeSec = static_cast<int>(std::floor(seconds));
    const int millis = static_cast<int>(std::lround((seconds - static_cast<double>(wholeSec)) * 1000.0));

    int adjMin = minutes;
    int adjSec = wholeSec;
    int adjMs = millis;
    if (adjMs >= 1000)
    {
        adjMs -= 1000;
        ++adjSec;
    }
    if (adjSec >= 60)
    {
        adjSec -= 60;
        ++adjMin;
    }

    juce::String formatted = juce::String::formatted("%02d:%02d.%03d", adjMin, adjSec, adjMs);
    return negative ? ("-" + formatted) : formatted;
}

juce::String MusicalSpeechFormatter::formatDuration(double durationSeconds)
{
    const double clamped = std::max(0.0, durationSeconds);
    if (clamped < 1.0)
    {
        const int ms = static_cast<int>(std::lround(clamped * 1000.0));
        return juce::String(ms) + " ms";
    }
    return juce::String(clamped, 2) + " s";
}

juce::String MusicalSpeechFormatter::formatDecibels(float db)
{
    const float rounded = std::round(db * 10.0f) / 10.0f;
    const juce::String sign = rounded > 0.0f ? "+" : "";
    return sign + juce::String(rounded, 1) + " dB";
}

juce::String MusicalSpeechFormatter::formatSemitones(float semitones, int decimals)
{
    const float scale = std::pow(10.0f, static_cast<float>(decimals));
    const float rounded = std::round(semitones * scale) / scale;
    const juce::String sign = rounded > 0.0f ? "+" : "";
    return sign + juce::String(rounded, decimals) + " st";
}

juce::String MusicalSpeechFormatter::formatPercent(float ratioOrNormalized, bool signedPrefix)
{
    const int pct = static_cast<int>(std::lround(ratioOrNormalized * 100.0f));
    const juce::String sign = (signedPrefix && pct > 0) ? "+" : "";
    return sign + juce::String(pct) + "%";
}

juce::String MusicalSpeechFormatter::formatScale(ScaleMode mode, int rootNote)
{
    if (mode == ScaleMode::None)
        return TR("a11y.scale_none");
    if (mode == ScaleMode::Chromatic)
        return TR("param.chromatic");

    const int normalizedRoot = ((rootNote % 12) + 12) % 12;
    const juce::String root = kPitchClassNames[normalizedRoot];

    juce::String modeName;
    switch (mode)
    {
        case ScaleMode::Major:              modeName = TR("scale.major"); break;
        case ScaleMode::Minor:              modeName = TR("scale.minor"); break;
        case ScaleMode::Blues:              modeName = TR("scale.blues"); break;
        case ScaleMode::Dorian:             modeName = TR("scale.dorian"); break;
        case ScaleMode::HarmonicMinor:      modeName = TR("scale.harmonic_minor"); break;
        case ScaleMode::Locrian:            modeName = TR("scale.locrian"); break;
        case ScaleMode::Lydian:             modeName = TR("scale.lydian"); break;
        case ScaleMode::MajorPentatonic:    modeName = TR("scale.major_pentatonic"); break;
        case ScaleMode::MelodicMinor:       modeName = TR("scale.melodic_minor"); break;
        case ScaleMode::MinorPentatonic:    modeName = TR("scale.minor_pentatonic"); break;
        case ScaleMode::Mixolydian:         modeName = TR("scale.mixolydian"); break;
        case ScaleMode::Phrygian:           modeName = TR("scale.phrygian"); break;
        case ScaleMode::PhrygianDominant:   modeName = TR("scale.phrygian_dominant"); break;
        case ScaleMode::WholeTone:          modeName = TR("scale.whole_tone"); break;
        case ScaleMode::None:
        case ScaleMode::Chromatic:          break;
    }
    return root + " " + modeName;
}

} // namespace AccessibilityUI
