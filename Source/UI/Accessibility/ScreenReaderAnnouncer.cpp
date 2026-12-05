#include "ScreenReaderAnnouncer.h"

#if JUCE_WINDOWS
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#endif

namespace AccessibilityUI
{

juce::String& ScreenReaderAnnouncer::lastAnnouncementStorage()
{
    static juce::String text;
    return text;
}

bool& ScreenReaderAnnouncer::repeatToggleStorage()
{
    static bool toggle = false;
    return toggle;
}

juce::String ScreenReaderAnnouncer::getLastAnnouncement()
{
    return lastAnnouncementStorage();
}

bool ScreenReaderAnnouncer::trySpeakViaNvdaController(const juce::String& message, bool interrupt)
{
#if JUCE_WINDOWS
    using TestIfRunningFn = unsigned long(__stdcall*)();
    using CancelSpeechFn = unsigned long(__stdcall*)();
    using SpeakTextFn = unsigned long(__stdcall*)(const wchar_t*);
    using BrailleMessageFn = unsigned long(__stdcall*)(const wchar_t*);

    HMODULE nvdaMod = ::GetModuleHandleW(L"nvdaControllerClient64.dll");
    if (nvdaMod == nullptr)
        nvdaMod = ::GetModuleHandleW(L"nvdaControllerClient.dll");
    if (nvdaMod == nullptr)
        nvdaMod = ::GetModuleHandleW(L"nvdaControllerClient32.dll");

    if (nvdaMod == nullptr)
        return false;

    auto testIfRunning = reinterpret_cast<TestIfRunningFn>(
        ::GetProcAddress(nvdaMod, "nvdaController_testIfRunning"));
    auto speakText = reinterpret_cast<SpeakTextFn>(
        ::GetProcAddress(nvdaMod, "nvdaController_speakText"));
    if (testIfRunning == nullptr || speakText == nullptr)
        return false;

    if (testIfRunning() != 0)
        return false;

    if (interrupt)
    {
        if (auto cancelSpeech = reinterpret_cast<CancelSpeechFn>(
                ::GetProcAddress(nvdaMod, "nvdaController_cancelSpeech")))
        {
            cancelSpeech();
        }
    }

    const wchar_t* wide = message.toWideCharPointer();
    const bool spoke = (speakText(wide) == 0);
    if (auto brailleMsg = reinterpret_cast<BrailleMessageFn>(
            ::GetProcAddress(nvdaMod, "nvdaController_brailleMessage")))
    {
        brailleMsg(wide);
    }
    return spoke;
#else
    juce::ignoreUnused(message, interrupt);
    return false;
#endif
}

void ScreenReaderAnnouncer::announce(juce::Component& contextComponent,
                                     const juce::String& message,
                                     bool interrupt)
{
    const auto trimmed = message.trim();
    if (trimmed.isEmpty())
        return;

    // Ensure repeated identical announcements (e.g. pressing S twice) always register
    // as a distinct string value in UIA caches by alternating an invisible trailing space.
    auto& storage = lastAnnouncementStorage();
    auto& toggle = repeatToggleStorage();
    toggle = !toggle;
    storage = toggle ? trimmed : (trimmed + " ");

#if JUCE_WINDOWS
    // 1. Direct NVDA controller client when already loaded in the DAW host (e.g. REAPER + OSARA).
    if (trySpeakViaNvdaController(trimmed, interrupt))
        return;

    // 2. Native JUCE UIA ValueChanged event on the component's registered AccessibilityHandler.
    //    This uses JUCE's real IRawElementProviderSimple* and routes directly through NVDA / JAWS /
    //    Narrator without invoking SAPI5.
    if (auto* handler = contextComponent.getAccessibilityHandler())
    {
        if (contextComponent.isShowing() && !handler->hasFocus(false))
            handler->grabFocus();
        handler->notifyAccessibilityEvent(juce::AccessibilityEvent::valueChanged);
        return;
    }
#else
    juce::ignoreUnused(contextComponent);
#endif

    juce::AccessibilityHandler::postAnnouncement(
        trimmed,
        interrupt ? juce::AccessibilityHandler::AnnouncementPriority::high
                  : juce::AccessibilityHandler::AnnouncementPriority::medium);
}

} // namespace AccessibilityUI
