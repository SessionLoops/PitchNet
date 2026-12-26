#pragma once

#include "../JuceHeader.h"
#include "../Undo/PitchUndoManager.h"

#include <deque>
#include <functional>
#include <memory>

class Note;
class Project;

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
 * To add a command: write its function in CommandRunner.cpp, name it in
 * getCommands(), and describe it for AI apps in Mcp/McpTools.cpp.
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
        bool renders; // reply once the render it started is done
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
