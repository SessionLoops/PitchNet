#include "ScreenReaderAnnouncer.h"

#if JUCE_WINDOWS
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#elif JUCE_MAC
  #include <objc/message.h>
  #include <objc/runtime.h>
#endif

namespace AccessibilityUI
{

#if JUCE_WINDOWS
namespace
{
bool areWindowsAccessibilityClientsActive() noexcept
{
    using UiaClientsAreListeningFn = BOOL(WINAPI*)();
    static const auto uiaClientsAreListening = []() -> UiaClientsAreListeningFn
    {
        if (HMODULE uiaMod = ::GetModuleHandleW(L"UIAutomationCore.dll"))
            return reinterpret_cast<UiaClientsAreListeningFn>(
                ::GetProcAddress(uiaMod, "UiaClientsAreListening"));
        return nullptr;
    }();

    if (uiaClientsAreListening != nullptr && uiaClientsAreListening() != FALSE)
        return true;

    BOOL screenReaderRunning = FALSE;
    ::SystemParametersInfoW(SPI_GETSCREENREADER, 0, &screenReaderRunning, 0);
    return screenReaderRunning != FALSE;
}
} // namespace
#endif

bool ScreenReaderAnnouncer::isScreenReaderActive() noexcept
{
#if JUCE_WINDOWS
    // 1. OS screen-reader flag (Narrator, JAWS, installed NVDA, ZoomText, etc.).
    // Note: Some non-screen-reader utilities also toggle SPI_GETSCREENREADER
    // (or leave it set after an unclean exit), which can occasionally cause a
    // false positive and activate screen-reader shortcuts for sighted users.
    BOOL screenReaderFlag = FALSE;
    if (::SystemParametersInfoW(SPI_GETSCREENREADER, 0, &screenReaderFlag, 0) != FALSE &&
        screenReaderFlag != FALSE)
    {
        return true;
    }

    // 2. In-process NVDA controller client (e.g. REAPER + OSARA).
    using TestIfRunningFn = unsigned long(__stdcall*)();
    HMODULE nvdaMod = ::GetModuleHandleW(L"nvdaControllerClient64.dll");
    if (nvdaMod == nullptr)
        nvdaMod = ::GetModuleHandleW(L"nvdaControllerClient.dll");
    if (nvdaMod == nullptr)
        nvdaMod = ::GetModuleHandleW(L"nvdaControllerClient32.dll");
    if (nvdaMod != nullptr)
    {
        if (auto testIfRunning = reinterpret_cast<TestIfRunningFn>(
                ::GetProcAddress(nvdaMod, "nvdaController_testIfRunning")))
        {
            if (testIfRunning() == 0)
                return true;
        }
    }

    // 3. Known screen-reader top-level windows (covers portable NVDA, JAWS, Narrator).
    if (::FindWindowW(L"wxWindowNR", L"NVDA") != nullptr ||
        ::FindWindowW(L"JFWUI2", nullptr) != nullptr ||
        ::FindWindowW(L"NarratorHelperWindow", nullptr) != nullptr)
    {
        return true;
    }

    return false;
#elif JUCE_MAC
    // Note for collaborators: I am not a Mac user and do not have a real macOS
    // machine to test this. Please verify VoiceOver detection on macOS
    // (including sandboxed AU hosts such as Logic Pro).
    // Queries [[NSWorkspace sharedWorkspace] isVoiceOverEnabled] via the Obj-C
    // runtime (matching JUCE's AccessibilityHandler::areAnyAccessibilityClientsActive()
    // instead of CFPreferences, which can be cached or unavailable in sandboxed
    // plug-in hosts).
    if (Class workspaceClass = objc_getClass("NSWorkspace"))
    {
        using SharedWorkspaceFn = id (*)(Class, SEL);
        using RespondsToSelectorFn = BOOL (*)(id, SEL, SEL);
        using IsVoiceOverEnabledFn = BOOL (*)(id, SEL);

        const auto sharedSel = sel_registerName("sharedWorkspace");
        const auto respondsSel = sel_registerName("respondsToSelector:");
        const auto voSel = sel_registerName("isVoiceOverEnabled");

        if (id workspace = reinterpret_cast<SharedWorkspaceFn>(objc_msgSend)(workspaceClass, sharedSel))
        {
            if (reinterpret_cast<RespondsToSelectorFn>(objc_msgSend)(workspace, respondsSel, voSel))
                return reinterpret_cast<IsVoiceOverEnabledFn>(objc_msgSend)(workspace, voSel) != NO;
        }
    }
    return false;
#else
    // Linux screen-reader detection (e.g. Orca / AT-SPI2) is not yet implemented,
    // so accessibility shortcuts stay disabled on Linux for now.
    return false;
#endif
}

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
    if (!isScreenReaderActive())
        return;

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

    // 2. Do nothing when no accessibility client / screen reader is active on Windows.
    if (!areWindowsAccessibilityClientsActive())
        return;

    // 3. When the component's AccessibilityHandler already holds focus, raise JUCE's native
    //    UIA ValueChanged event (never stealing focus from other controls or text fields).
    if (auto* handler = contextComponent.getAccessibilityHandler())
    {
        if (handler->hasFocus(false))
        {
            handler->notifyAccessibilityEvent(juce::AccessibilityEvent::valueChanged);
            return;
        }
    }
#else
    juce::ignoreUnused(contextComponent);
#endif

    // 4. Fallback when unfocused on Windows (with an active client) or on macOS/Linux.
    juce::AccessibilityHandler::postAnnouncement(
        trimmed,
        interrupt ? juce::AccessibilityHandler::AnnouncementPriority::high
                  : juce::AccessibilityHandler::AnnouncementPriority::medium);
}

} // namespace AccessibilityUI
