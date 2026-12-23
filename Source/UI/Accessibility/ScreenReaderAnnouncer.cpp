#include "ScreenReaderAnnouncer.h"

#if JUCE_WINDOWS
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <ole2.h>
  #include <oleauto.h>
  #include <oleacc.h>
  #include <UIAutomation.h>
  #include <atomic>
  #if JUCE_MSVC
    #pragma comment(lib, "ole32.lib")
    #pragma comment(lib, "oleaut32.lib")
    #pragma comment(lib, "user32.lib")
  #endif
#elif JUCE_MAC
  #include <objc/message.h>
  #include <objc/runtime.h>
#endif

namespace AccessibilityUI
{

#if JUCE_WINDOWS
namespace
{
// Константы из UIAutomationCore.h (Windows 10 1709+), объявлены локально
// для совместимости с любым Windows SDK.
constexpr int kNotificationKindOther = 4;       // NotificationKind_Other
constexpr int kProcessingAll = 2;               // NotificationProcessing_All (в очередь)
constexpr int kProcessingMostRecent = 3;        // NotificationProcessing_MostRecent (перебить)
constexpr int kToggleStatePropertyId = 30086;   // UIA_ToggleToggleStatePropertyId

// PROPID_ACC_NAME из oleacc.h, чтобы не тянуть дополнительные GUID-библиотеки.
constexpr GUID kPropIdAccName {
    0x608d3df8, 0x8128, 0x4aa7, { 0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91 }
};

using RaiseNotificationFn = HRESULT(WINAPI*)(IRawElementProviderSimple*, int, int, BSTR, BSTR);
using ReturnProviderFn    = LRESULT(WINAPI*)(HWND, WPARAM, LPARAM, IRawElementProviderSimple*);
using HostFromHwndFn      = HRESULT(WINAPI*)(HWND, IRawElementProviderSimple**);
using ClientsListeningFn  = BOOL(WINAPI*)();
using DisconnectFn        = HRESULT(WINAPI*)(IRawElementProviderSimple*);
using RaisePropertyFn     = HRESULT(WINAPI*)(IRawElementProviderSimple*, int, VARIANT, VARIANT);

// Загружаем функции UIAutomationCore.dll динамически, чтобы плагин не падал
// на старых сборках Windows, где UiaRaiseNotificationEvent отсутствует.
struct UiaApi
{
    UiaApi()
    {
        if (auto* dll = ::LoadLibraryW(L"UIAutomationCore.dll"))
        {
            raise          = reinterpret_cast<RaiseNotificationFn>(::GetProcAddress(dll, "UiaRaiseNotificationEvent"));
            returnProvider = reinterpret_cast<ReturnProviderFn>(::GetProcAddress(dll, "UiaReturnRawElementProvider"));
            hostFromHwnd   = reinterpret_cast<HostFromHwndFn>(::GetProcAddress(dll, "UiaHostProviderFromHwnd"));
            listening      = reinterpret_cast<ClientsListeningFn>(::GetProcAddress(dll, "UiaClientsAreListening"));
            disconnect     = reinterpret_cast<DisconnectFn>(::GetProcAddress(dll, "UiaDisconnectProvider"));
            raiseProperty  = reinterpret_cast<RaisePropertyFn>(::GetProcAddress(dll, "UiaRaiseAutomationPropertyChangedEvent"));
        }
    }

    bool usable() const noexcept
    {
        return raise != nullptr && returnProvider != nullptr &&
               hostFromHwnd != nullptr && listening != nullptr;
    }

    RaiseNotificationFn raise = nullptr;
    ReturnProviderFn returnProvider = nullptr;
    HostFromHwndFn hostFromHwnd = nullptr;
    ClientsListeningFn listening = nullptr;
    DisconnectFn disconnect = nullptr;
    RaisePropertyFn raiseProperty = nullptr;
};

const UiaApi& uia()
{
    static const UiaApi api;
    return api;
}

// Минимальный UIA-провайдер для скрытого окна уведомлений.
// Помечен как не-контрол и нефокусируемый, чтобы скринридер никогда не попадал на него.
class NotifyProvider final : public IRawElementProviderSimple
{
public:
    explicit NotifyProvider(HWND windowToUse) : hwnd(windowToUse) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (out == nullptr)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple))
        {
            *out = static_cast<IRawElementProviderSimple*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto remaining = --refCount;
        if (remaining == 0)
            delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* result) override
    {
        if (result == nullptr)
            return E_POINTER;
        *result = ProviderOptions_ServerSideProvider;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(int, IUnknown** result) override
    {
        if (result == nullptr)
            return E_POINTER;
        *result = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(int propertyId, VARIANT* result) override
    {
        if (result == nullptr)
            return E_POINTER;
        result->vt = VT_EMPTY;

        switch (propertyId)
        {
            case UIA_ControlTypePropertyId:
                result->vt = VT_I4;
                result->lVal = UIA_CustomControlTypeId;
                break;
            case UIA_NamePropertyId:
                result->vt = VT_BSTR;
                result->bstrVal = ::SysAllocString(L"PitchNet announcements");
                break;
            case UIA_IsControlElementPropertyId:
            case UIA_IsContentElementPropertyId:
            case UIA_IsKeyboardFocusablePropertyId:
                result->vt = VT_BOOL;
                result->boolVal = VARIANT_FALSE;
                break;
            default:
                break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** result) override
    {
        if (result == nullptr)
            return E_POINTER;
        *result = nullptr;
        return uia().hostFromHwnd(hwnd, result);
    }

private:
    ~NotifyProvider() = default;

    HWND hwnd;
    std::atomic<ULONG> refCount { 1 };
};

LRESULT CALLBACK notifyWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    auto* provider = reinterpret_cast<NotifyProvider*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    const auto& api = uia();

    switch (message)
    {
        case WM_GETOBJECT:
            if (provider != nullptr && static_cast<LONG>(lParam) == UiaRootObjectId)
                return api.returnProvider(hwnd, wParam, lParam, provider);
            break;

        case WM_DESTROY:
            api.returnProvider(hwnd, 0, 0, nullptr);
            break;

        case WM_NCDESTROY:
            // Дочернее окно уничтожается вместе с редактором — освобождаем провайдер здесь.
            if (provider != nullptr)
            {
                ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                if (api.disconnect != nullptr)
                    api.disconnect(provider);
                provider->Release();
            }
            break;

        default:
            break;
    }
    return ::DefWindowProcW(hwnd, message, wParam, lParam);
}

HINSTANCE moduleHandle()
{
    return static_cast<HINSTANCE>(juce::Process::getCurrentModuleInstanceHandle());
}

// Уникальное имя класса окна на каждую загрузку DLL, чтобы при переоткрытии
// или перезагрузке плагина хостом не осталась ссылка на выгруженную WndProc.
struct WindowClass
{
    WindowClass()
        : name("PitchNetA11yNotify_" +
               juce::String::toHexString(static_cast<juce::int64>(
                   reinterpret_cast<juce::pointer_sized_int>(moduleHandle()))) +
               "_" + juce::String::toHexString(juce::Time::getHighResolutionTicks()))
    {
        WNDCLASSEXW wc {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = notifyWindowProc;
        wc.hInstance = moduleHandle();
        wc.lpszClassName = name.toWideCharPointer();
        atom = ::RegisterClassExW(&wc);
    }

    juce::String name;
    ATOM atom = 0;
};

const WindowClass& windowClass()
{
    static const WindowClass instance;
    return instance;
}

NotifyProvider* providerForEditorWindow(HWND editorWindow)
{
    const auto& cls = windowClass();
    if (cls.atom == 0 || editorWindow == nullptr)
        return nullptr;

    HWND hwnd = ::FindWindowExW(editorWindow, nullptr, cls.name.toWideCharPointer(), nullptr);
    if (hwnd == nullptr)
    {
        hwnd = ::CreateWindowExW(0, cls.name.toWideCharPointer(), L"", WS_CHILD | WS_DISABLED,
                                 0, 0, 1, 1, editorWindow, nullptr, moduleHandle(), nullptr);
        if (hwnd == nullptr)
            return nullptr;
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(new NotifyProvider(hwnd)));
    }
    return reinterpret_cast<NotifyProvider*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

// JAWS и Dolphin игнорируют UIA-уведомления — для них используется MSAA fallback.
bool screenReaderIgnoresUiaNotifications() noexcept
{
    return ::GetModuleHandleW(L"jhook.dll") != nullptr ||
           ::GetModuleHandleW(L"dolwinhk.dll") != nullptr;
}

IAccPropServices* createAccPropServices()
{
    IAccPropServices* services = nullptr;
    if (FAILED(::CoCreateInstance(__uuidof(CAccPropServices), nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IAccPropServices), reinterpret_cast<void**>(&services))))
        return nullptr;
    return services;
}

void clearMsaaName(HWND hwnd)
{
    if (hwnd == nullptr || !::IsWindow(hwnd))
        return;
    if (auto* services = createAccPropServices())
    {
        services->ClearHwndProps(hwnd, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &kPropIdAccName, 1);
        services->Release();
    }
}

bool announceViaMsaaName(const juce::String& text)
{
    static juce::String lastText;
    static HWND lastWindow = nullptr;

    HWND focus = ::GetFocus();
    if (focus == nullptr)
        return false;

    auto* services = createAccPropServices();
    if (services == nullptr)
        return false;

    if (lastWindow != nullptr && lastWindow != focus)
        clearMsaaName(lastWindow);

    const auto spoken = (text == lastText) ? (text + " ") : text;
    services->SetHwndPropStr(focus, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                             kPropIdAccName, spoken.toWideCharPointer());
    services->Release();
    ::NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, focus, OBJID_CLIENT, CHILDID_SELF);

    lastText = spoken;
    lastWindow = focus;

    // Убираем временное имя через 2 секунды, чтобы оно не прилипло к окну.
    juce::Timer::callAfterDelay(2000, [focus, spoken]
    {
        if (lastWindow == focus && lastText == spoken)
        {
            clearMsaaName(focus);
            lastWindow = nullptr;
        }
    });
    return true;
}
} // namespace
#endif

bool ScreenReaderAnnouncer::isScreenReaderActive() noexcept
{
#if JUCE_WINDOWS
    // 1. Системный флаг скринридера (Narrator, JAWS, установленная NVDA, ZoomText).
    BOOL screenReaderFlag = FALSE;
    if (::SystemParametersInfoW(SPI_GETSCREENREADER, 0, &screenReaderFlag, 0) != FALSE &&
        screenReaderFlag != FALSE)
    {
        return true;
    }

    // 2. Загруженный в процесс клиент NVDA (например, REAPER + OSARA).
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

    // 3. Известные окна скринридеров (покрывает портативную NVDA, JAWS, Экранный диктор).
    if (::FindWindowW(L"wxWindowNR", L"NVDA") != nullptr ||
        ::FindWindowW(L"JFWUI2", nullptr) != nullptr ||
        ::FindWindowW(L"NarratorHelperWindow", nullptr) != nullptr)
    {
        return true;
    }

    return false;
#elif JUCE_MAC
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
    return false;
#endif
}

void ScreenReaderAnnouncer::announce(juce::Component& contextComponent,
                                     const juce::String& message,
                                     bool interrupt)
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (!isScreenReaderActive())
        return;

    const auto trimmed = message.trim();
    if (trimmed.isEmpty())
        return;

#if JUCE_WINDOWS
    auto* peer = contextComponent.getPeer();
    if (peer == nullptr)
        return;

    if (screenReaderIgnoresUiaNotifications())
    {
        announceViaMsaaName(trimmed);
        return;
    }

    const auto& api = uia();
    if (!api.usable() || !api.listening())
        return;

    auto* provider = providerForEditorWindow(static_cast<HWND>(peer->getNativeHandle()));
    if (provider == nullptr)
        return;

    auto* msgBstr = ::SysAllocString(trimmed.toWideCharPointer());
    auto* actBstr = ::SysAllocString(L"PitchNetAnnouncement");
    api.raise(provider, kNotificationKindOther,
              interrupt ? kProcessingMostRecent : kProcessingAll,
              msgBstr, actBstr);
    ::SysFreeString(msgBstr);
    ::SysFreeString(actBstr);

#elif JUCE_MAC
    juce::ignoreUnused(contextComponent);
    juce::AccessibilityHandler::postAnnouncement(
        trimmed,
        interrupt ? juce::AccessibilityHandler::AnnouncementPriority::high
                  : juce::AccessibilityHandler::AnnouncementPriority::medium);
#else
    juce::ignoreUnused(contextComponent, interrupt);
#endif
}

void ScreenReaderAnnouncer::notifyToggleChanged(juce::Component& toggle, bool checked)
{
    JUCE_ASSERT_MESSAGE_THREAD

#if JUCE_WINDOWS && JUCE_VERSION < 0x090002
    const auto& api = uia();
    if (api.raiseProperty == nullptr || api.listening == nullptr || !api.listening())
        return;

    auto* handler = toggle.getAccessibilityHandler();
    if (handler == nullptr)
        return;

    auto* native = reinterpret_cast<IUnknown*>(handler->getNativeImplementation()); // a11y-ignore: SPK-02 toggle state event for focused checkbox
    IRawElementProviderSimple* provider = nullptr;
    if (native == nullptr ||
        FAILED(native->QueryInterface(__uuidof(IRawElementProviderSimple),
                                      reinterpret_cast<void**>(&provider))))
        return;

    VARIANT oldState, newState;
    ::VariantInit(&oldState);
    ::VariantInit(&newState);
    oldState.vt = newState.vt = VT_I4;
    oldState.lVal = checked ? 0 : 1;
    newState.lVal = checked ? 1 : 0;
    api.raiseProperty(provider, kToggleStatePropertyId, oldState, newState);
    provider->Release();
#else
    juce::ignoreUnused(toggle, checked);
#endif
}

} // namespace AccessibilityUI
