#pragma once

#include "../JuceHeader.h"

/** What AI apps are told about PitchNet: its tools and how to use them. */
namespace McpTools
{
juce::String getInstructions();
juce::var getDescriptions(); // the "tools" list, always in the same order
bool exists(const juce::String& name);
}
