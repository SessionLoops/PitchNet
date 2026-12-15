#pragma once

#include "../JuceHeader.h"

/**
 * Host compatibility detection and information
 * Identifies DAW hosts and their ARA support status
 */
class HostCompatibility {
public:
    enum class HostType {
        Unknown,
        StudioOne,    // ARA
        Cubase,       // ARA
        LogicPro,     // ARA (AU)
        ProTools,     // ARA (AAX)
        Reaper,       // ARA
        Nuendo,       // ARA
        FLStudio,     // No ARA
        AbletonLive,  // No ARA
        Bitwig,       // No ARA
        AdobeAudition // No ARA
    };

    struct HostInfo {
        HostType type = HostType::Unknown;
        juce::String name;
        bool supportsARA = false;
        bool requiresSpecialHandling = false;
        juce::String notes;
    };

    static HostInfo detectHost(juce::AudioProcessor* processor);
    static bool hostSupportsARA(const HostInfo& info) { return info.supportsARA; }
    static juce::String getRecommendedMode(const HostInfo& info);

    // FL Studio on Windows ignores the unhandled keys JUCE posts to the
    // editor's immediate parent HWND, so space never reaches its transport
    // while the editor has focus. Repost plain space to the grandparent (FL's
    // plugin wrapper window). Returns true if the key was forwarded.
    static bool forwardUnhandledKeyToHost(juce::ComponentPeer* peer,
                                          const juce::KeyPress& key);

private:
    static HostType detectHostType(juce::AudioProcessor* processor);
    static HostInfo createHostInfo(HostType type);
};
