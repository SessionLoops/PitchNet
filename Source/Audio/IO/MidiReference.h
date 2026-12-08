#pragma once

#include "../../JuceHeader.h"
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace MidiReference
{
struct Note
{
    double startSeconds;
    double endSeconds;
    int midiPitch;
};

struct Track
{
    int number;
    juce::String name;
    std::vector<Note> notes;
};

struct Guide
{
    juce::String filename;
    std::vector<Track> tracks;
};

struct State
{
    std::shared_ptr<const Guide> guide;
    size_t selectedTrack = 0;
    bool visible = false;
    // Where the file's time zero goes: the song start (a reference exported
    // from the DAW covers the whole song) or the start of this clip (a
    // reference made for this clip alone). Projects saved before the choice
    // existed read back as clip start, where their reference already sat.
    bool alignToSongStart = true;
};

// Where a guide sits on the canvas, in project seconds: `origin` is the
// file's time zero, and only notes inside [start, end) are drawn or snapped to.
struct Placement
{
    double origin;
    double start;
    double end;
};

// songStartSeconds: the song start in project seconds (0 in the standalone
// app and in non-ARA captures, whose timelines begin at the song start; in
// ARA, minus the canvas's timeline display offset). [clipStart, clipEnd): the
// clip's span in project seconds. Aligned to the song, the guide is not cut
// to the clip, so the melody around it stays in view in Track mode.
inline Placement place(bool alignToSongStart, double songStartSeconds,
                       double clipStartSeconds, double clipEndSeconds)
{
    if (alignToSongStart)
        return { songStartSeconds, -std::numeric_limits<double>::infinity(),
                 std::numeric_limits<double>::infinity() };
    return { clipStartSeconds, clipStartSeconds, clipEndSeconds };
}

// Track numbers are one-based file indices. Tracks without notes are omitted.
std::vector<Track> readTracks(juce::InputStream& input);

// All times are relative to the guide's start. Different pitches tied for
// the greatest overlap have no unambiguous target.
std::optional<int> findPitchWithGreatestOverlap(const std::vector<Note>& notes,
                                                double startSeconds, double endSeconds);
}
