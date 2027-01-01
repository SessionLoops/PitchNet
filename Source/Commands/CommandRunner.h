#pragma once

#include "../JuceHeader.h"
#include "../Audio/IO/MidiReference.h"
#include "../Audio/Polyphonic/PolyChords.h"
#include "../Undo/PitchUndoManager.h"

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class Note;
class Project;
struct AnalysisModeState;

/**
 * What the commands need from the editor that is showing a project. The main
 * window implements it, so a command takes the same path as the mouse: the
 * same undo steps, screen refresh and render. Message thread only.
 */
class CommandHost
{
public:
    virtual ~CommandHost() = default;

    virtual Project* getCommandProject() = 0;
    virtual PitchUndoManager* getCommandHistory() = 0;

    // Why the notes must not be read or changed right now (loading, rendering,
    // a drag, an open dialog); empty when they may.
    virtual juce::String getCommandBusyReason() = 0;
    // Whether the last render the editor started finished.
    virtual bool didLastRenderSucceed() const = 0;
    // Error from the last asynchronous save/export command, or empty on success.
    virtual juce::String getLastFileOperationError() const { return {}; }

    // Makes the edit (its redo()), records it as one undo step, refreshes the
    // screen and starts the render.
    virtual void applyCommandAction(std::unique_ptr<UndoableAction> action) = 0;
    // For an action that changes levels to call whenever it is made or undone,
    // so the waveform on screen follows.
    virtual std::function<void()> getLevelsChangedCallback() = 0;
    // Splits a note at a frame inside it (it keeps the left part), or joins the
    // second note to the first. Each adds its own undo step.
    virtual bool splitNoteFromCommand(Note& note, int frame) = 0;
    virtual bool mergeNotesFromCommand(Note& first, Note& second) = 0;
    virtual void undoFromCommand() = 0;
    virtual void redoFromCommand() = 0;

    // For actions to call whenever they are made or undone: after a change to
    // a polyphonic take's edits, to which of its notes were detected (starts
    // the rebuild), and to the project's settings or MIDI reference.
    virtual std::function<void()> getPolyphonicEditsChangedCallback() = 0;
    virtual std::function<void()> getDetectionChangedCallback() = 0;
    virtual std::function<void()> getSettingsChangedCallback() = 0;

    // The chord track, in project seconds.
    struct Chords
    {
        std::vector<polyphonic::ChordSpan> shown;    // as the user sees them
        std::vector<polyphonic::ChordSpan> detected; // what the notes play
        std::vector<double> boundaries;              // where the shown ones start and end
        bool flats = false;                          // write Bb, not A#
        bool fromHost = false;                       // the DAW's own: read only
    };
    virtual Chords getCommandChords() = 0;
    virtual MidiReference::Placement getCommandMidiPlacement() = 0;

    // Whether the DAW decides tempo and playback, and holds the files.
    virtual bool isInHost() const = 0;
    virtual bool usesClassicEngine() const = 0;
    virtual void useClassicEngine(bool classic) = 0;
    // Analyses the take again; drops its edits.
    virtual void reanalyzeFromCommand(const AnalysisModeState& next) = 0;

    // The clips the DAW gives PitchNet (ARA); none in the standalone app.
    struct Clip
    {
        juce::String id, name, track;
        double startSeconds = 0.0, endSeconds = 0.0; // DAW time
        bool open = false;                           // the one being edited
    };
    virtual std::vector<Clip> getClips() = 0;
    virtual bool openClipFromCommand(const juce::String& id) = 0;
    // DAW time minus the time the notes are given in.
    virtual double getTimelineOffsetSeconds() = 0;

    // Files (standalone app). They return why not, or nothing.
    virtual bool hasUnsavedEdits() = 0;
    virtual juce::String openFromCommand(const juce::File& file) = 0;
    virtual juce::String saveAsFromCommand(const juce::File& file) = 0;
    struct AudioExport
    {
        int sampleRate = 44100;
        int bitsPerSample = 16;
        int channels = 1;
    };
    virtual juce::String exportAudioFromCommand(const juce::File& file, const AudioExport& settings) = 0;
    virtual juce::String exportMidiFromCommand(const juce::File& file) = 0;

    struct Transport
    {
        bool playing = false;
        double playheadSeconds = 0.0;
    };
    virtual Transport getTransport() = 0;
    virtual void playFromCommand() = 0;
    virtual void pauseFromCommand() = 0;
    virtual void stopFromCommand() = 0;
    virtual void seekFromCommand(double seconds) = 0;
    virtual void loopFromCommand(std::optional<std::pair<double, double>> range, bool enabled) = 0;

    virtual std::vector<juce::int64> getSelectedNoteIds() = 0;
    virtual void selectNotesFromCommand(const std::vector<juce::int64>& ids) = 0;
    virtual void showRangeFromCommand(double fromSeconds, double toSeconds) = 0;
};

/**
 * Runs PitchNet's operations by name, with JSON arguments and results: the one
 * layer that MCP, and later recipes, share with the UI.
 *
 * Commands run in the order they arrive. One that reads or changes notes waits
 * for the editor to be free, and one that changes the audio replies when its
 * render is done, so the caller always knows what it is looking at. Message
 * thread only.
 *
 * To add a command: write its function in one of the *Commands.cpp files here,
 * name it in findCommand(), and describe it for AI apps in Mcp/McpTools.cpp.
 */
class CommandRunner : private juce::Timer
{
public:
    struct Result
    {
        bool ok = false;
        juce::String error; // for people and AI apps to read, when !ok
        juce::var value;

        static Result success(juce::var value) { return {true, {}, std::move(value)}; }
        static Result failure(const juce::String& error) { return {false, error, {}}; }
    };
    using Reply = std::function<void(const Result&)>;

    explicit CommandRunner(CommandHost& host) : host(host) {}

    // Replies once, now or later; never after the runner is destroyed.
    void run(const juce::String& name, const juce::var& arguments, Reply reply);

    // How long a command waits for the editor to be free, and then for its
    // render. MCP apps commonly give up after 60 seconds in all.
    void setTimeouts(int forEditorMs, int forRenderMs)
    {
        editorTimeoutMs = forEditorMs;
        renderTimeoutMs = forRenderMs;
    }

private:
    struct Command
    {
        Result (*execute)(CommandHost&, const juce::var&);
        bool anyTime; // may run while the editor is busy
        // Once what it started is done, reply with how that went under this
        // name ("render", "loading"); null: reply at once.
        const char* finishes;
    };
    struct Job
    {
        const Command* command;
        juce::var arguments;
        Reply reply;
        juce::uint32 started = 0;
        bool executed = false; // waiting for the render
        Result result;
    };

    static const Command* findCommand(const juce::String& name);
    void timerCallback() override;
    bool advance(Job& job); // true when it has its result

    CommandHost& host;
    std::deque<Job> jobs;
    int editorTimeoutMs = 20000;
    int renderTimeoutMs = 35000;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CommandRunner)
};
