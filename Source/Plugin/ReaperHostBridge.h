#pragma once

#include "../JuceHeader.h"
#include <atomic>
#include <cstdint>
#include <optional>

/**
 * Минимальный мост к REAPER через VST3-интерфейс IReaperHostApplication.
 * Позволяет читать позицию курсора редактирования REAPER (GetCursorPosition),
 * когда транспорт остановлен — штатный AudioPlayHead в этот момент её не присылает.
 * На других хостах просто возвращает std::nullopt и ни на что не влияет.
 */
class ReaperHostBridge
{
public:
    void setHostApplication(Steinberg::FUnknown* host) noexcept
    {
        getCursorPositionFn_.store(nullptr, std::memory_order_release);
        setEditCurPosFn_.store(nullptr, std::memory_order_release);
        if (host == nullptr)
            return;

        // Вызываем QueryInterface вручную по стандартной vtable Steinberg::FUnknown,
        // чтобы не тянуть приватные заголовки VST3 SDK в код плагина.
        struct MinimalFUnknown
        {
            virtual int32_t
#if JUCE_WINDOWS
                __stdcall
#endif
                queryInterface(const int8_t iid[16], void** obj) = 0;
            virtual uint32_t
#if JUCE_WINDOWS
                __stdcall
#endif
                addRef() = 0;
            virtual uint32_t
#if JUCE_WINDOWS
                __stdcall
#endif
                release() = 0;
        };

        struct MinimalReaperHostApp : MinimalFUnknown
        {
            virtual void*
#if JUCE_WINDOWS
                __stdcall
#endif
                getReaperApi(const char* funcname) = 0;
        };

        // IReaperHostApplication_iid = INLINE_UID(0x79655E36, 0x77EE4267, 0xA573FEF7, 0x4912C27C)
#if JUCE_WINDOWS
        // На Windows Steinberg COM_COMPATIBLE=1 переставляет байты первых 3 полей (GUID layout).
        static constexpr int8_t kReaperHostAppIid[16] = {
            static_cast<int8_t>(0x36), static_cast<int8_t>(0x5E),
            static_cast<int8_t>(0x65), static_cast<int8_t>(0x79),
            static_cast<int8_t>(0xEE), static_cast<int8_t>(0x77),
            static_cast<int8_t>(0x67), static_cast<int8_t>(0x42),
            static_cast<int8_t>(0xA5), static_cast<int8_t>(0x73),
            static_cast<int8_t>(0xFE), static_cast<int8_t>(0xF7),
            static_cast<int8_t>(0x49), static_cast<int8_t>(0x12),
            static_cast<int8_t>(0xC2), static_cast<int8_t>(0x7C)
        };
#else
        static constexpr int8_t kReaperHostAppIid[16] = {
            static_cast<int8_t>(0x79), static_cast<int8_t>(0x65),
            static_cast<int8_t>(0x5E), static_cast<int8_t>(0x36),
            static_cast<int8_t>(0x77), static_cast<int8_t>(0xEE),
            static_cast<int8_t>(0x42), static_cast<int8_t>(0x67),
            static_cast<int8_t>(0xA5), static_cast<int8_t>(0x73),
            static_cast<int8_t>(0xFE), static_cast<int8_t>(0xF7),
            static_cast<int8_t>(0x49), static_cast<int8_t>(0x12),
            static_cast<int8_t>(0xC2), static_cast<int8_t>(0x7C)
        };
#endif

        auto* unknown = reinterpret_cast<MinimalFUnknown*>(host);
        void* rawReaperHost = nullptr;
        if (unknown->queryInterface(kReaperHostAppIid, &rawReaperHost) == 0 && rawReaperHost != nullptr)
        {
            auto* reaperHost = static_cast<MinimalReaperHostApp*>(rawReaperHost);
            if (auto* fn = reaperHost->getReaperApi("GetCursorPosition"))
                getCursorPositionFn_.store(reinterpret_cast<GetCursorPosFn>(fn), std::memory_order_release);
            if (auto* fn = reaperHost->getReaperApi("SetEditCurPos"))
                setEditCurPosFn_.store(reinterpret_cast<SetEditCurPosFn>(fn), std::memory_order_release);
            reaperHost->release();
        }
    }

    /** Возвращает позицию курсора редактирования REAPER в секундах (вызывать только из UI-потока). */
    std::optional<double> getEditCursorSeconds() const noexcept
    {
        if (auto fn = getCursorPositionFn_.load(std::memory_order_acquire))
            return fn();
        return std::nullopt;
    }

    /** Перемещает курсор редактирования REAPER в секундах (вызывать только из UI-потока). */
    bool setEditCursorSeconds(double seconds) const noexcept
    {
        if (auto fn = setEditCurPosFn_.load(std::memory_order_acquire))
        {
            fn(seconds < 0.0 ? 0.0 : seconds, false, false);
            return true;
        }
        return false;
    }

private:
    using GetCursorPosFn = double (*)();
    using SetEditCurPosFn = void (*)(double, bool, bool);
    std::atomic<GetCursorPosFn> getCursorPositionFn_ { nullptr };
    std::atomic<SetEditCurPosFn> setEditCurPosFn_ { nullptr };
};
