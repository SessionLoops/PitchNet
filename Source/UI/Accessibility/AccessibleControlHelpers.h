#pragma once

#include "../../JuceHeader.h"
#include "ScreenReaderAnnouncer.h"
#include <cmath>
#include <memory>

namespace AccessibilityUI
{

/**
 * Creates an AccessibilityHandler for a toggle/checkbox button without JUCE's
 * default read-only "On/Off" ValueInterface, which causes NVDA to speak
 * "read only" on every checkbox.
 */
inline std::unique_ptr<juce::AccessibilityHandler>
createCleanToggleHandler(juce::Button& button,
                         juce::AccessibilityRole role = juce::AccessibilityRole::toggleButton)
{
    class CleanToggleHandler final : public juce::AccessibilityHandler
    {
    public:
        CleanToggleHandler(juce::Button& b, juce::AccessibilityRole r)
            : juce::AccessibilityHandler(b, r, makeActions(b)), btn(b)
        {
        }

        juce::String getTitle() const override
        {
            if (auto t = btn.getTitle(); t.isNotEmpty())
                return t;
            if (auto t = btn.getButtonText(); t.isNotEmpty())
                return t;
            return btn.getTooltip();
        }

        juce::AccessibleState getCurrentState() const override
        {
            auto state = juce::AccessibilityHandler::getCurrentState().withCheckable();
            if (btn.getToggleState())
                state = state.withChecked();
            return state;
        }

    private:
        static juce::AccessibilityActions makeActions(juce::Button& b)
        {
            juce::AccessibilityActions actions;
            actions.addAction(juce::AccessibilityActionType::press, [&b] { b.triggerClick(); });
            actions.addAction(juce::AccessibilityActionType::toggle, [&b] { b.triggerClick(); });
            return actions;
        }

        juce::Button& btn;
    };

    return std::make_unique<CleanToggleHandler>(button, role);
}

/**
 * Shared keyboard handling for accessible sliders:
 * - Up/Right and Down/Left: standard step
 * - Alt + arrows: fine step (1/10 on continuous sliders, minimum interval on discrete sliders)
 * - Page Up / Page Down: coarse step (10x)
 * - Home / End: minimum and maximum
 * - Backspace: reset to default value (when doubleClickReturnValue is enabled)
 * - Enter: open the inline text box for exact numeric entry
 */
inline bool handleAccessibleSliderKeyPress(juce::Slider& slider, const juce::KeyPress& key)
{
    if (!slider.isEnabled())
        return false;

    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();
    const double minVal = slider.getMinimum();
    const double maxVal = slider.getMaximum();
    const double span = maxVal - minVal;
    if (span <= 0.0)
        return false;

    double baseStep = slider.getInterval();
    const bool hasDiscreteInterval = baseStep > 0.0;
    if (!hasDiscreteInterval)
        baseStep = span / 100.0;

    auto applyValue = [&slider, minVal, maxVal](double next)
    {
        const double clamped = juce::jlimit(minVal, maxVal, next);
        if (std::abs(clamped - slider.getValue()) > 1.0e-9)
        {
            slider.setValue(clamped, juce::sendNotificationSync);
            if (auto* h = slider.getAccessibilityHandler())
                h->notifyAccessibilityEvent(juce::AccessibilityEvent::valueChanged);
        }
    };

    if (!mods.isCommandDown() && !mods.isCtrlDown())
    {
        int dir = 0;
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::rightKey)
            dir = 1;
        else if (code == juce::KeyPress::downKey || code == juce::KeyPress::leftKey)
            dir = -1;

        if (dir != 0)
        {
            // Sliders with an explicit interval snap values back to multiples of
            // that interval, so a tenth of the interval would round back to a no-op.
            const double step = (mods.isAltDown() && !hasDiscreteInterval)
                                    ? (baseStep * 0.1)
                                    : baseStep;
            applyValue(slider.getValue() + dir * step);
            return true;
        }

        if (code == juce::KeyPress::pageUpKey)
        {
            applyValue(slider.getValue() + baseStep * 10.0);
            return true;
        }
        if (code == juce::KeyPress::pageDownKey)
        {
            applyValue(slider.getValue() - baseStep * 10.0);
            return true;
        }
        if (code == juce::KeyPress::homeKey)
        {
            applyValue(minVal);
            return true;
        }
        if (code == juce::KeyPress::endKey)
        {
            applyValue(maxVal);
            return true;
        }
        if (code == juce::KeyPress::backspaceKey && slider.isDoubleClickReturnEnabled())
        {
            applyValue(slider.getDoubleClickReturnValue());
            return true;
        }
        if (code == juce::KeyPress::returnKey && slider.isTextBoxEditable())
        {
            slider.showTextBox();
            return true;
        }
    }

    return false;
}

/**
 * Restores screen-reader (UIA) focus to the trigger control after a PopupMenu closes,
 * and optionally queues a spoken announcement right after focus is restored so speech
 * is not preempted or duplicated by the focus-changed event.
 *
 * Uses only public JUCE AccessibilityHandler APIs (giveAwayFocus + grabFocus) to
 * re-raise UIA focus when the trigger control already holds JUCE keyboard focus.
 */
inline void restoreAccessibilityFocusAfterPopup(juce::Component& target,
                                                juce::String announcement = {})
{
    if (!ScreenReaderAnnouncer::isScreenReaderActive())
        return;

    juce::Component::SafePointer<juce::Component> safeTarget(&target);
    juce::MessageManager::callAsync([safeTarget, msg = std::move(announcement)]()
    {
        if (!ScreenReaderAnnouncer::isScreenReaderActive())
            return;

        auto* comp = safeTarget.getComponent();
        if (comp == nullptr || !comp->isShowing() || !comp->isEnabled())
            return;

        // Do not steal focus if the user switched away to the DAW / another app
        // or if a menu action opened a modal dialog.
        if (!juce::Process::isForegroundProcess() ||
            comp->isCurrentlyBlockedByAnotherModalComponent())
            return;

        auto* peer = comp->getPeer();
        if (peer == nullptr || !peer->isFocused())
            return;

        // Do not override focus if it already moved to another control or a child editor.
        auto* current = juce::Component::getCurrentlyFocusedComponent();
        if (current != nullptr && current != comp)
            return;

        if (comp->hasKeyboardFocus(false))
        {
            if (auto* handler = comp->getAccessibilityHandler())
            {
                handler->giveAwayFocus();
                handler->grabFocus();
            }
        }
        else
        {
            comp->grabKeyboardFocus();
            if (auto* handler = comp->getAccessibilityHandler();
                handler != nullptr && !handler->hasFocus(false))
            {
                handler->grabFocus();
            }
        }

        if (msg.isNotEmpty())
            ScreenReaderAnnouncer::announce(*comp, msg, false);
    });
}

} // namespace AccessibilityUI
