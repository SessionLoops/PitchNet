#pragma once

#include "McpServer.h"

/**
 * "PitchNet --mcp": what an AI app starts. It speaks MCP on stdin and stdout
 * and passes every tool call to the PitchNet window that is open, so it has no
 * window, project or audio of its own.
 */
namespace McpBridge
{
constexpr auto kArgument = "--mcp";

McpServer::ToolResult callTool(const juce::String& name, const juce::var& arguments);
int run(const juce::String& version); // until stdin closes
} // namespace McpBridge
