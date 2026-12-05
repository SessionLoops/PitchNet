#pragma once

#include "../../JuceHeader.h"

namespace AccessibilityUI
{

/**
 * Sends live spoken announcements to active screen readers (NVDA, Narrator, JAWS, VoiceOver).
 *
 * Windows delivery strategy (in priority order, avoiding duplicate speech):
 *   1. If nvdaControllerClient64.dll is already loaded in the host process (e.g., REAPER + OSARA)
 *      and NVDA is running, speak + braille directly via NVDA's controller client.
 *   2. Otherwise, update the focused component's AccessibilityHandler text value and raise
 *      JUCE's native UIA ValueChanged event (UIA_ValueValuePropertyId) on JUCE's registered
 *      IRawElementProviderSimple so NVDA / JAWS / Narrator speak through their own synthesizer.
 *   3. Fallback to JUCE's AccessibilityHandler::postAnnouncement() on macOS/Linux or if no
 *      AccessibilityHandler is available.
 */
class ScreenReaderAnnouncer
{
public:
    static void announce(juce::Component& contextComponent,
                         const juce::String& message,
                         bool interrupt = true);

    /** Returns true if message was spoken directly via an active in-process NVDA controller client. */
    static bool trySpeakViaNvdaController(const juce::String& message, bool interrupt);

    /** Stores the latest spoken text for a component's AccessibilityTextValueInterface. */
    static juce::String getLastAnnouncement();

private:
    static juce::String& lastAnnouncementStorage();
    static bool& repeatToggleStorage();
};

} // namespace AccessibilityUI
