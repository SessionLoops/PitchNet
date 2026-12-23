#pragma once

#include "../../JuceHeader.h"

namespace AccessibilityUI
{

/**
 * Отправляет голосовые уведомления активному скринридеру (NVDA, Экранный диктор,
 * JAWS, VoiceOver), не перехватывая фокус клавиатуры.
 *
 * Стратегия доставки на Windows:
 *   1. Если загружен JAWS или Dolphin (они игнорируют UIA-уведомления), используется
 *      запасной путь через временное MSAA-имя сфокусированного окна (как в OSARA).
 *   2. Иначе отправляется нативное уведомление UI Automation (UiaRaiseNotificationEvent)
 *      от скрытого дочернего окна 1x1 внутри окна редактора. Оно работает независимо от
 *      текущего фокуса и не требует OSARA или nvdaControllerClient.
 *   3. Штатный postAnnouncement на Windows НЕ используется, так как говорит через SAPI.
 *
 * На macOS используется postAnnouncement (VoiceOver обрабатывает его штатно).
 */
class ScreenReaderAnnouncer
{
public:
    /** Возвращает true, если в системе запущен скринридер. */
    static bool isScreenReaderActive() noexcept;

    /** Озвучивает сообщение. interrupt=true перебивает предыдущее, false ставит в очередь. */
    static void announce(juce::Component& contextComponent,
                         const juce::String& message,
                         bool interrupt = true);

    /**
     * Поднимает UIA-событие смены состояния переключателя (ToggleState) на Windows
     * для JUCE младше 9.0.2, чтобы NVDA озвучивала «отмечено» / «не отмечено» по Пробелу.
     */
    static void notifyToggleChanged(juce::Component& toggle, bool checked);
};

} // namespace AccessibilityUI
