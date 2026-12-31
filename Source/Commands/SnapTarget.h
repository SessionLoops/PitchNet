#pragma once

#include "CommandTools.h"

namespace commandtools
{
/** Where snapping puts a pitch: what double-clicking a note does with each of
 *  its settings (PianoRollComponent::getDoubleClickSnapTarget). */
class SnapTarget
{
public:
    explicit SnapTarget(CommandHost& host) : host(host), project(*host.getCommandProject()) {}

    std::optional<Result> read(const juce::String& name)
    {
        if (name == "semitone")
            mode = DoubleClickSnapMode::PitchCenter;
        else if (name == "scale")
            mode = DoubleClickSnapMode::Scale;
        else if (name == "midi_reference")
            mode = DoubleClickSnapMode::MidiReference;
        else
            return Result::failure("to must be \"semitone\", \"scale\" or \"midi_reference\".");
        if (mode == DoubleClickSnapMode::MidiReference)
        {
            const auto& reference = project.getMidiReference();
            if (reference.guide == nullptr || reference.guide->tracks.empty())
                return Result::failure("The project has no MIDI reference. Add one with set_midi_reference first.");
            placement = host.getCommandMidiPlacement();
            notes = &reference.guide->tracks[reference.selectedTrack].notes;
        }
        return std::nullopt;
    }

    // Nothing when the reference has no single note there.
    std::optional<float> find(float pitch, double start, double end) const
    {
        const int hz = project.getPitchReferenceHz();
        if (mode == DoubleClickSnapMode::PitchCenter)
            return ScaleUtils::snapMidiToSemitone(pitch, hz);
        if (mode == DoubleClickSnapMode::Scale)
            return ScaleUtils::snapMidiToScale(pitch, project.getPreferredScaleMode(), project.getScaleRootNote(), hz);
        const auto found = MidiReference::findPitchWithGreatestOverlap(
            *notes, std::max(placement.start, start) - placement.origin, std::min(placement.end, end) - placement.origin);
        if (!found)
            return std::nullopt;
        return static_cast<float>(*found) + ScaleUtils::getReferenceOffsetSemitones(hz);
    }

private:
    CommandHost& host;
    const Project& project;
    DoubleClickSnapMode mode = DoubleClickSnapMode::PitchCenter;
    MidiReference::Placement placement{};
    const std::vector<MidiReference::Note>* notes = nullptr;
};
} // namespace commandtools
