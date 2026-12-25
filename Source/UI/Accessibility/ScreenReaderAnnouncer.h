#pragma once

#include "../../JuceHeader.h"

namespace AccessibilityUI
{

/**
 * Sends live spoken announcements to active screen readers (NVDA, Narrator,
 * JAWS, VoiceOver) without moving keyboard focus.
 *
 * Windows delivery strategy:
 *   1. If JAWS or Dolphin is loaded (they ignore UIA notification events),
 *      fall back to updating the focused window's temporary MSAA name (as in OSARA).
 *   2. Otherwise, raise a native UI Automation notification event
 *      (UiaRaiseNotificationEvent) from a hidden 1x1 child window inside the
 *      editor window. This works regardless of focus and does not depend on
 *      OSARA or nvdaControllerClient.
 *   3. JUCE's postAnnouncement is NOT used on Windows because it speaks through SAPI.
 *
 * On macOS, postAnnouncement is used (VoiceOver handles it natively).
 */
class ScreenReaderAnnouncer
{
public:
    /** Returns true when a screen reader (NVDA, JAWS, Narrator, VoiceOver, etc.) is running. */
    static bool isScreenReaderActive() noexcept;

    /** Announces a message. interrupt=true preempts prior speech; false queues it. */
    static void announce(juce::Component& contextComponent,
                         const juce::String& message,
                         bool interrupt = true);
};

} // namespace AccessibilityUI
