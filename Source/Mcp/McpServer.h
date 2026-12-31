#pragma once

#include "../JuceHeader.h"

#include <functional>

/**
 * The Model Context Protocol, for a server that offers tools over stdio: one
 * JSON-RPC message per line in, one per line out. It knows nothing about
 * PitchNet's windows; callTool does the work.
 *
 * Serves both generations of the protocol, as apps in use speak either: the
 * 2026-07-28 revision, where every request names its version, and the earlier
 * ones that open with "initialize".
 */
class McpServer
{
public:
    struct ToolResult
    {
        juce::String text;
        bool isError = false;
    };
    using CallTool = std::function<ToolResult(const juce::String& name, const juce::var& arguments)>;

    McpServer(juce::String version, CallTool callTool)
        : version(std::move(version)), callTool(std::move(callTool)) {}

    // The reply to one line, itself one line; empty when none is due.
    juce::String handle(const juce::String& line);

private:
    juce::String version;
    CallTool callTool;
    bool initialized = false; // by an app that speaks an earlier revision
};
