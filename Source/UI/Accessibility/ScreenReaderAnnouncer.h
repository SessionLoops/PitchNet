#pragma once

#include "../../JuceHeader.h"

namespace AccessibilityUI
{

/**
 * Sends live spoken announcements to active screen readers (NVDA, Narrator, JAWS, VoiceOver)
 * without moving keyboard focus.
 *
 * Windows delivery strategy (in priority order, avoiding duplicate speech and focus stealing):
 *   1. If nvdaControllerClient is already loaded in the host process (e.g., REAPER + OSARA)
 *      and NVDA is running, speak + braille directly via NVDA's controller client.
 *   2. Otherwise, if an accessibility client is active (UiaClientsAreListening or
 *      SPI_GETSCREENREADER) and contextComponent's AccessibilityHandler already holds focus,
 *      raise JUCE's native AccessibilityEvent::valueChanged (UIA_ValueValuePropertyId) so
 *      NVDA / JAWS / Narrator speak through their own synthesizer.
 *   3. If an accessibility client is active but contextComponent is not focused (or on
 *      macOS/Linux), fall back to juce::AccessibilityHandler::postAnnouncement().
 */
class ScreenReaderAnnouncer
{
public:
    /** Returns true when a screen reader (NVDA, JAWS, Narrator, VoiceOver, etc.) is running. */
    static bool isScreenReaderActive() noexcept;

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
