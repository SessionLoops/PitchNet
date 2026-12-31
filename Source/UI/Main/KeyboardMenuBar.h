#pragma once

#include "../../JuceHeader.h"
#include <functional>

/**
 * The standalone menu bar, reachable from the keyboard. JUCE's own menu bar
 * never takes keyboard focus, so a screen reader cannot get to it.
 */
class KeyboardMenuBar : public juce::MenuBarComponent
{
public:
  /** Called before a menu is opened from its name with the keyboard. */
  std::function<void()> onOpening;
  /** Called when Escape is pressed on a menu name. */
  std::function<void()> onEscape;

  /** Puts keyboard focus on a menu's name without opening it. */
  void focusItem(int index)
  {
    // JUCE keeps one child component per menu, in menu order.
    if (auto *item = getChildComponent(index))
    {
      item->setWantsKeyboardFocus(true);
      item->grabKeyboardFocus();
    }
  }

  bool keyPressed(const juce::KeyPress &key) override
  {
    // An open menu passes on the Left and Right keys it does not use itself:
    // JUCE then opens the menu beside it.
    const int focused = getFocusedItem();
    if (focused < 0 || juce::Component::getCurrentlyModalComponent() != nullptr)
      return juce::MenuBarComponent::keyPressed(key);

    const int count = getNumChildComponents();
    if (key == juce::KeyPress::leftKey)
    {
      focusItem((focused + count - 1) % count);
      return true;
    }
    if (key == juce::KeyPress::rightKey)
    {
      focusItem((focused + 1) % count);
      return true;
    }
    if (key == juce::KeyPress::returnKey || key == juce::KeyPress::spaceKey ||
        key == juce::KeyPress::downKey)
    {
      if (onOpening)
        onOpening();
      showMenu(focused);
      return true;
    }
    if (key == juce::KeyPress::escapeKey && onEscape)
    {
      onEscape();
      return true;
    }
    return false;
  }

private:
  int getFocusedItem() const
  {
    for (int i = 0; i < getNumChildComponents(); ++i)
      if (getChildComponent(i)->hasKeyboardFocus(false))
        return i;
    return -1;
  }
};
