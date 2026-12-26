#pragma once

// What the command files share: reading arguments, building replies, and the
// checks every edit starts with. Included by Commands/*.cpp only.

#include "CommandRunner.h"

#include "../Models/Project.h"
#include "../Utils/Constants.h"
#include "../Utils/ScaleUtils.h"

#include <cmath>
#include <limits>
#include <optional>

namespace commandtools
{
using Result = CommandRunner::Result;

constexpr int kMaxEditsPerCommand = 5000;
constexpr float kMinLevelDb = -60.0f; // as the level handles
constexpr float kMaxLevelDb = 24.0f;
// Times are given rounded to a millisecond; asking for a note's own start and
// end must not catch its neighbours.
constexpr double kTimeTolerance = 0.001;

struct Object
{
    juce::DynamicObject::Ptr object = new juce::DynamicObject();
    Object& set(const char* key, const juce::var& value)
    {
        object->setProperty(key, value);
        return *this;
    }
    operator juce::var() const { return juce::var(object.get()); }
};

inline double rounded(double value, double scale = 1000.0)
{
    return std::round(value * scale) / scale;
}

inline std::optional<double> number(const juce::var& value)
{
    if (!value.isInt() && !value.isInt64() && !value.isDouble())
        return std::nullopt;
    const auto result = static_cast<double>(value);
    return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
}

inline std::optional<juce::int64> wholeNumber(const juce::var& value)
{
    const auto result = number(value);
    if (!result || *result != std::floor(*result) || std::abs(*result) > 9.0e15)
        return std::nullopt;
    return static_cast<juce::int64>(value);
}

// The note a pitch is nearest to in the project's tuning, as PitchNet shows
// it: "A3", or "A3 +12c" when it is off by some cents.
inline juce::String pitchName(double midi, int referenceHz)
{
    const double tuned = midi - ScaleUtils::getReferenceOffsetSemitones(referenceHz);
    const int nearest = static_cast<int>(std::round(tuned));
    const int cents = static_cast<int>(std::round((tuned - nearest) * 100.0));
    auto name = juce::MidiMessage::getMidiNoteName(nearest, true, true, 4);
    if (cents != 0)
        name << (cents > 0 ? " +" : " ") << cents << "c";
    return name;
}

inline juce::String scaleName(ScaleMode mode)
{
    switch (mode)
    {
        case ScaleMode::None: return "none";
        case ScaleMode::Chromatic: return "chromatic";
        case ScaleMode::Major: return "major";
        case ScaleMode::Minor: return "minor";
        case ScaleMode::Dorian: return "dorian";
        case ScaleMode::Phrygian: return "phrygian";
        case ScaleMode::Lydian: return "lydian";
        case ScaleMode::Mixolydian: return "mixolydian";
        case ScaleMode::Locrian: return "locrian";
        case ScaleMode::Blues: return "blues";
        case ScaleMode::HarmonicMinor: return "harmonic minor";
        case ScaleMode::MelodicMinor: return "melodic minor";
        case ScaleMode::MajorPentatonic: return "major pentatonic";
        case ScaleMode::MinorPentatonic: return "minor pentatonic";
        case ScaleMode::PhrygianDominant: return "phrygian dominant";
        case ScaleMode::WholeTone: return "whole tone";
    }
    return {};
}

inline juce::int64 revision(CommandHost& host)
{
    const auto* history = host.getCommandHistory();
    return history != nullptr ? history->getRevision() : 0;
}

// Refuses an edit that was planned from notes that have changed since.
inline std::optional<Result> checkRevision(CommandHost& host, const juce::var& arguments)
{
    const auto expected = arguments["expected_revision"];
    if (expected.isVoid())
        return std::nullopt;
    if (wholeNumber(expected) == revision(host))
        return std::nullopt;
    return Result::failure("The project has changed since revision " + expected.toString()
                           + " (it is now at " + juce::String(revision(host))
                           + "). Nothing was changed. Call get_notes again and plan the edit from those notes.");
}

// The open project if it has vocal notes; otherwise why it can't be used.
inline std::optional<Result> checkOpen(CommandHost& host)
{
    auto* project = host.getCommandProject();
    if (project == nullptr || project->getAudioData().waveform.getNumSamples() == 0)
        return Result::failure("No recording is open in PitchNet. Ask the user to open one.");
    return std::nullopt;
}

inline std::optional<Result> checkVocalNotes(CommandHost& host)
{
    if (const auto problem = checkOpen(host))
        return problem;
    if (host.getCommandProject()->isPolyphonic())
        return Result::failure("This is a polyphonic take. This tool works only on vocal takes.");
    return std::nullopt;
}

// "x is not something ... can change" for a field this version would otherwise
// quietly ignore.
inline std::optional<juce::String> findUnknownField(const juce::var& object, const juce::StringArray& known)
{
    if (const auto* properties = object.getDynamicObject())
        for (const auto& property : properties->getProperties())
            if (!known.contains(property.name.toString()))
                return "\"" + property.name.toString() + "\" is not something this tool can change.";
    return std::nullopt;
}

// A number in [low, high]; nothing when the field is absent, and `problem` set
// when it is there but no good.
inline std::optional<double> numberIn(const juce::var& object, const char* field, double low, double high,
                               juce::String& problem)
{
    const auto value = object[field];
    if (value.isVoid())
        return std::nullopt;
    const auto result = number(value);
    if (result && *result >= low && *result <= high)
        return result;
    problem = juce::String(field) + " must be a number from " + juce::String(low) + " to " + juce::String(high) + ".";
    return std::nullopt;
}
// Refuses arguments this version does not know.
inline std::optional<Result> checkFields(const juce::var& arguments, juce::StringArray known)
{
    known.add("expected_revision");
    known.add("session");
    if (const auto unknown = findUnknownField(arguments, known))
        return Result::failure(*unknown + " Nothing was changed.");
    return std::nullopt;
}

inline Result changedReply(CommandHost& host, int changed)
{
    return Result::success(Object().set("changed", changed).set("revision", revision(host)));
}

// Which part of the notes get_notes returns.
constexpr int kMaxNotesPerReply = 500;
constexpr int kDefaultNotesPerReply = 200;

struct NotePage
{
    double from = -std::numeric_limits<double>::infinity();
    double to = std::numeric_limits<double>::infinity();
    juce::int64 offset = 0, limit = kDefaultNotesPerReply;
    bool selectedOnly = false;

    bool covers(double start, double end) const
    {
        return end > from + kTimeTolerance && start < to - kTimeTolerance;
    }

    std::optional<Result> read(const juce::var& arguments)
    {
        if (const auto value = arguments["from_seconds"]; !value.isVoid())
        {
            const auto seconds = number(value);
            if (!seconds)
                return Result::failure("from_seconds must be a number.");
            from = *seconds;
        }
        if (const auto value = arguments["to_seconds"]; !value.isVoid())
        {
            const auto seconds = number(value);
            if (!seconds)
                return Result::failure("to_seconds must be a number.");
            to = *seconds;
        }
        if (const auto value = arguments["offset"]; !value.isVoid())
        {
            const auto whole = wholeNumber(value);
            if (!whole || *whole < 0)
                return Result::failure("offset must be a whole number, 0 or more.");
            offset = *whole;
        }
        if (const auto value = arguments["limit"]; !value.isVoid())
        {
            const auto whole = wholeNumber(value);
            if (!whole || *whole < 1 || *whole > kMaxNotesPerReply)
                return Result::failure("limit must be a whole number from 1 to "
                                       + juce::String(kMaxNotesPerReply) + ".");
            limit = *whole;
        }
        selectedOnly = static_cast<bool>(arguments["selected_only"]);
        return std::nullopt;
    }
};

// Whether a step this small is a change at all.
inline bool differs(double a, double b) { return std::abs(a - b) > 0.0005; }

inline int frameAt(double seconds) { return static_cast<int>(std::lround(seconds * SAMPLE_RATE / HOP_SIZE)); }
} // namespace commandtools
