#pragma once

// Tool calls as an AI app makes them, over the real connection, and ways to
// hear and see what they did.

#include "../Source/Mcp/McpBridge.h"
#include "../Source/UI/AiAccess.h"
#include "../Source/UI/MainComponent.h"
#include "TestAssert.h"

#include <future>
#include <iostream>

struct Call
{
    std::future<McpServer::ToolResult> future;
    Call(const juce::String& tool, const juce::String& arguments)
        : future(std::async(std::launch::async, [=] {
              return McpBridge::callTool(tool, juce::JSON::parse(arguments));
          })) {}
    bool isDone() { return future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
    McpServer::ToolResult get()
    {
        while (!isDone())
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
        return future.get();
    }
};
inline juce::var ok(const juce::String& tool, const juce::String& arguments = "{}")
{
    const auto result = Call(tool, arguments).get();
    if (result.isError)
        std::cerr << tool << ": " << result.text << "\n";
    CHECK(!result.isError);
    return juce::JSON::parse(result.text);
}
inline juce::String refused(const juce::String& tool, const juce::String& arguments = "{}")
{
    const auto result = Call(tool, arguments).get();
    CHECK(result.isError);
    return result.text;
}

template <typename Type>
Type* findChild(juce::Component& parent)
{
    for (auto* child : parent.getChildren())
    {
        if (auto* found = dynamic_cast<Type*>(child))
            return found;
        if (auto* found = findChild<Type>(*child))
            return found;
    }
    return nullptr;
}

inline void toggleAiAccess(MainComponent& main)
{
    auto* panel = findChild<AiAccessPanel>(main);
    CHECK(panel != nullptr && panel->onAllowChanged != nullptr);
    panel->onAllowChanged(!panel->isAllowed());
}

// The pitch heard in the middle of a note, by autocorrelation.
inline double heardPitch(const Project& project, const juce::var& note)
{
    const auto& audio = project.getAudioData();
    const double middle = (static_cast<double>(note["start"]) + static_cast<double>(note["end"])) / 2.0;
    const int length = 8192, start = static_cast<int>(middle * audio.sampleRate) - length / 2;
    CHECK(start >= 0 && start + 2 * length < audio.waveform.getNumSamples());
    const auto* x = audio.waveform.getReadPointer(0, start);
    const auto match = [&](int lag) {
        double sum = 0.0, a = 0.0, b = 0.0;
        for (int i = 0; i < length; ++i)
        {
            sum += x[i] * x[i + lag];
            a += x[i] * x[i];
            b += x[i + lag] * x[i + lag];
        }
        return sum / std::sqrt(a * b + 1.0e-12);
    };
    // The first strong peak, so not a multiple of the period.
    double best = 0.0;
    for (int lag = 60; lag < 400; ++lag)
        best = std::max(best, match(lag));
    CHECK(best > 0.7);
    for (int lag = 60; lag < 400; ++lag)
        if (match(lag) > best * 0.95 && match(lag) >= match(lag + 1) && match(lag) >= match(lag - 1))
        {
            const double l = match(lag - 1), c = match(lag), r = match(lag + 1);
            const double period = lag + 0.5 * (l - r) / (l - 2.0 * c + r);
            return 69.0 + 12.0 * std::log2(audio.sampleRate / period / 440.0);
        }
    CHECK(false);
    return 0.0;
}
inline bool isNear(double a, double b, double tolerance) { return std::abs(a - b) < tolerance; }
inline double pitch(const juce::var& note) { return static_cast<double>(note["pitch"]); }
inline juce::String edit(const juce::var& note, const juce::String& change)
{
    return "{\"id\":" + note["id"].toString() + "," + change + "}";
}
inline double loudness(const Project& project, int firstFrame, int lastFrame)
{
    const auto& audio = project.getAudioData().waveform;
    const int first = firstFrame * HOP_SIZE, last = lastFrame * HOP_SIZE;
    CHECK(first >= 0 && last > first && last <= audio.getNumSamples());
    return audio.getRMSLevel(0, first, last - first);
}
