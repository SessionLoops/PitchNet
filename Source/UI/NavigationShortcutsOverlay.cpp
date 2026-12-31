#include "NavigationShortcutsOverlay.h"
#include "Accessibility/AccessibleControlHelpers.h"
#include "../Utils/UI/Theme.h"
#include <utility>

namespace
{
using NavigationShortcuts::Binding;
using NavigationShortcuts::MiddleDragAction;
using NavigationShortcuts::ShortcutSet;
using NavigationShortcuts::WheelAction;

constexpr std::array<Binding, 8> kBindingChoices{
    Binding::Plain,        Binding::Shift,        Binding::Command,
    Binding::Alt,          Binding::CommandShift, Binding::CommandAlt,
    Binding::ShiftAlt,     Binding::Unassigned};

// ComboBox ids must not be 0.
int bindingId(Binding binding) { return static_cast<int>(binding) + 2; }
Binding bindingFromId(int id) { return static_cast<Binding>(id - 2); }

// The shortcut set box: the built-in default, then the saved sets.
constexpr int kDefaultSetId = 1;
constexpr int kFirstSavedSetId = 2;

constexpr const char *kSetFileExtension = ".pitchnetshortcuts";

// The popup is greyscale throughout: these stand in for the accent colour.
const juce::Colour kGreyFocus{0xFF8A8A8Au};     // focus rings, a key awaiting input
const juce::Colour kGreySelection{0xFF4A4A4Au}; // selected text
const juce::Colour kGreyCaret{0xFFE6E6E6u};

juce::String commandKeyName()
{
#if JUCE_MAC
  return "Cmd";
#else
  return "Ctrl";
#endif
}

juce::String altKeyName()
{
#if JUCE_MAC
  return "Option";
#else
  return "Alt";
#endif
}

juce::String bindingLabel(Binding binding)
{
  if (binding == Binding::Unassigned)
    return TR("shortcuts.not_assigned");

  const int flags = static_cast<int>(binding);
  juce::StringArray keys;
  if (flags & NavigationShortcuts::Command)
    keys.add(commandKeyName());
  if (flags & NavigationShortcuts::Shift)
    keys.add("Shift");
  if (flags & NavigationShortcuts::Alt)
    keys.add(altKeyName());
  keys.add(TR("shortcuts.wheel"));
  return keys.joinIntoString(" + ");
}

const char *wheelActionKey(size_t index)
{
  static constexpr const char *keys[] = {
      "shortcuts.scroll_vertical", "shortcuts.scroll_horizontal",
      "shortcuts.zoom_time", "shortcuts.zoom_pitch"};
  return keys[index];
}

void styleSectionLabel(juce::Label &label)
{
  label.setColour(juce::Label::textColourId, juce::Colour(0xFF9B9B9Bu));
  label.setFont(AppFont::getBoldFont(15.0f));
}

void styleRowLabel(juce::Label &label)
{
  label.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
  label.setFont(AppFont::getFont(14.0f));
  label.setJustificationType(juce::Justification::centredLeft);
}

void styleButton(juce::TextButton &button)
{
  button.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF30302Eu));
  button.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF3E3E3Eu));
  button.setColour(juce::TextButton::textColourOffId, APP_COLOR_TEXT_PRIMARY);
  button.setColour(juce::TextButton::textColourOnId, APP_COLOR_TEXT_PRIMARY);
  button.setLookAndFeel(&DarkLookAndFeel::getInstance());
  button.setMouseCursor(juce::MouseCursor::PointingHandCursor);
}
} // namespace

//==============================================================================
// KeyShortcutsEditor
//==============================================================================

// Shows a command's keys; clicked, it waits for the next key pressed.
class KeyShortcutsEditor::KeyButton : public juce::TextButton
{
public:
  KeyButton()
  {
    setWantsKeyboardFocus(true);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  std::function<void(const juce::KeyPress &)> onKeyChosen;
  // Shown, greyed, when the command has no key (else "None").
  juce::String emptyText;

  bool keyPressed(const juce::KeyPress &key) override
  {
    if (!capturing)
    {
      // Allow Enter or Space to start key capture from the keyboard.
      if (!key.getModifiers().isAnyModifierKeyDown() &&
          (key.getKeyCode() == juce::KeyPress::returnKey ||
           key.getKeyCode() == juce::KeyPress::spaceKey))
      {
        clicked();
        return true;
      }
      return false;
    }
    // Tab / Shift+Tab cancels capture and moves focus normally so Escape remains
    // assignable (it is the default shortcut for Stop).
    if (key.getKeyCode() == juce::KeyPress::tabKey &&
        !key.getModifiers().isCommandDown() && !key.getModifiers().isAltDown())
    {
      stopCapture();
      AccessibilityUI::ScreenReaderAnnouncer::announce(*this, TR("dialog.cancel"));
      return false;
    }
    stopCapture();
    if (onKeyChosen)
      onKeyChosen(key);
    return true;
  }

  void focusLost(FocusChangeType) override { stopCapture(); }

  void paintButton(juce::Graphics &g, bool highlighted, bool down) override
  {
    auto colour = juce::Colour(0xFF30302Eu);
    if (down)
      colour = colour.brighter(0.10f);
    else if (highlighted)
      colour = colour.brighter(0.05f);

    const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
    g.setColour(colour);
    g.fillRoundedRectangle(bounds, 5.0f);
    if (capturing)
    {
      g.setColour(kGreyFocus);
      g.drawRoundedRectangle(bounds, 5.0f, 1.2f);
    }

    const bool empty = getButtonText().isEmpty();
    g.setColour(capturing || empty ? juce::Colour(0xFF9B9B9Bu)
                                   : juce::Colour(0xFFE6E6E6u));
    g.setFont(AppFont::getFont(13.0f));
    g.drawFittedText(capturing ? TR("shortcuts.press_key")
                     : empty   ? (emptyText.isNotEmpty() ? emptyText
                                                         : TR("shortcuts.no_key"))
                               : getButtonText(),
                     getLocalBounds().reduced(8, 0),
                     juce::Justification::centredLeft, 1);
  }

protected:
  void clicked() override
  {
    if (capturing)
    {
      stopCapture();
      return;
    }
    capturing = true;
    grabKeyboardFocus();
    repaint();
    AccessibilityUI::ScreenReaderAnnouncer::announce(*this, TR("shortcuts.press_key"));
  }

private:
  void stopCapture()
  {
    if (!capturing)
      return;
    capturing = false;
    repaint();
  }

  bool capturing = false;
};

// Transparent container that groups a command category for screen readers
// (UIA Group) so Tabbing into a new section announces the category name once.
class KeyShortcutsEditor::CategoryGroup : public juce::Component
{
public:
  explicit CategoryGroup(const juce::String &categoryName)
  {
    setInterceptsMouseClicks(false, true);
    setWantsKeyboardFocus(false);
    // Required by JUCE so AccessibilityHandler::getChildren() exposes child controls under this group
    // without trapping Tab navigation (unlike keyboardFocusContainer).
    setFocusContainerType(juce::Component::FocusContainerType::focusContainer);
    setTitle(categoryName);
  }

  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
  {
    return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::group);
  }
};

KeyShortcutsEditor::KeyShortcutsEditor() = default;

KeyShortcutsEditor::~KeyShortcutsEditor()
{
  for (auto &section : sections)
    for (auto &row : section.rows)
      row.clear->setLookAndFeel(nullptr);
}

void KeyShortcutsEditor::setCommandManager(juce::ApplicationCommandManager *manager)
{
  commandManager = manager;
  rebuild();
}

void KeyShortcutsEditor::rebuild()
{
  for (auto &section : sections)
    for (auto &row : section.rows)
      row.clear->setLookAndFeel(nullptr);
  removeAllChildren();
  sections.clear();

  if (commandManager == nullptr)
    return;

  for (const auto &category : commandManager->getCommandCategories())
  {
    std::vector<juce::CommandID> commands;
    for (auto id : commandManager->getCommandsInCategory(category))
      if (const auto *info = commandManager->getCommandForID(id))
        if ((info->flags & juce::ApplicationCommandInfo::hiddenFromKeyEditor) == 0)
          commands.push_back(id);
    if (commands.empty())
      continue;

    Section section;
    section.group = std::make_unique<CategoryGroup>(category);
    addAndMakeVisible(*section.group);

    section.header = std::make_unique<juce::Label>();
    section.header->setText(category, juce::dontSendNotification);
    styleSectionLabel(*section.header);
    section.group->addAndMakeVisible(*section.header);

    for (auto id : commands)
    {
      const auto *info = commandManager->getCommandForID(id);
      Row row;
      row.command = id;

      row.name = std::make_unique<juce::Label>();
      row.name->setText(info->shortName, juce::dontSendNotification);
      styleRowLabel(*row.name);
      section.group->addAndMakeVisible(*row.name);

      const bool readOnly =
          (info->flags & juce::ApplicationCommandInfo::readOnlyInKeyEditor) != 0;
      row.keys = std::make_unique<KeyButton>();
      row.keys->setEnabled(!readOnly);
      row.keys->onKeyChosen = [this, id](const juce::KeyPress &key)
      { assignKey(id, key); };
      section.group->addAndMakeVisible(*row.keys);

      row.clear = std::make_unique<juce::TextButton>(juce::String::fromUTF8("\xc3\x97"));
      styleButton(*row.clear);
      row.clear->setEnabled(!readOnly);
      row.clear->onClick = [this, id] { clearKeys(id); };
      section.group->addAndMakeVisible(*row.clear);

      section.rows.push_back(std::move(row));
    }

    sections.push_back(std::move(section));
  }

  refreshKeys();
  resized();
}

void KeyShortcutsEditor::note(const juce::String &text)
{
  if (onNote)
    onNote(text);
}

juce::String KeyShortcutsEditor::describeKeys(juce::CommandID command) const
{
  juce::StringArray keys;
  for (const auto &key : commandManager->getKeyMappings()->getKeyPressesAssignedToCommand(command))
    keys.add(key.getTextDescriptionWithIcons());
  return keys.joinIntoString(", ");
}

void KeyShortcutsEditor::refreshKeys()
{
  if (commandManager == nullptr)
    return;
  for (auto &section : sections)
  {
    for (auto &row : section.rows)
    {
      const auto cmdName = row.name->getText();
      const auto keys = describeKeys(row.command);
      row.keys->setButtonText(keys);
      const auto note = emptyKeyNotes.find(row.command);
      const bool showNote = keys.isEmpty() && note != emptyKeyNotes.end();
      row.keys->emptyText = showNote ? note->second.first : juce::String();
      // Include the command name in the accessible titles for both key and clear buttons.
      row.keys->setTitle(keys.isNotEmpty()
                             ? (cmdName + ", " + keys)
                             : (showNote ? (cmdName + ", " + note->second.first) : cmdName));
      row.keys->setTooltip(showNote ? note->second.second : juce::String());
      row.keys->repaint();
      row.clear->setTooltip(TR("shortcuts.clear_key"));
      row.clear->setTitle(TR("shortcuts.clear_key") + ": " + cmdName);
    }
  }
}

void KeyShortcutsEditor::setEmptyKeyNote(juce::CommandID command,
                                         const juce::String &text,
                                         const juce::String &tooltip)
{
  if (text.isEmpty())
    emptyKeyNotes.erase(command);
  else
    emptyKeyNotes[command] = {text, tooltip};
  refreshKeys();
}

void KeyShortcutsEditor::refreshLocalisedText()
{
  refreshKeys();
}

void KeyShortcutsEditor::assignKey(juce::CommandID command, const juce::KeyPress &key)
{
  if (commandManager == nullptr || !key.isValid())
    return;
  auto *mappings = commandManager->getKeyMappings();

  // A key belongs to one command: it moves, and the note says from where.
  const auto previous = mappings->findCommandForKeyPress(key);
  juce::String note;
  if (previous != 0 && previous != command)
  {
    mappings->removeKeyPress(key);
    if (const auto *info = commandManager->getCommandForID(previous))
      note = TR("shortcuts.key_moved")
                 .replace("{key}", key.getTextDescriptionWithIcons())
                 .replace("{command}", info->shortName);
  }

  mappings->clearAllKeyPresses(command);
  mappings->addKeyPress(command, key);
  commit();
  this->note(note);
  AccessibilityUI::ScreenReaderAnnouncer::announce(
      *this, note.isNotEmpty() ? note : key.getTextDescriptionWithIcons());
}

void KeyShortcutsEditor::clearKeys(juce::CommandID command)
{
  if (commandManager == nullptr)
    return;
  commandManager->getKeyMappings()->clearAllKeyPresses(command);
  commit();
  note({});
  AccessibilityUI::ScreenReaderAnnouncer::announce(*this, TR("shortcuts.no_key"));
}

void KeyShortcutsEditor::resetToDefaults()
{
  if (commandManager == nullptr)
    return;
  commandManager->getKeyMappings()->resetToDefaultMappings();
  commit();
  note({});
}

void KeyShortcutsEditor::applyStoredMappings()
{
  if (commandManager == nullptr)
    return;
  auto *mappings = commandManager->getKeyMappings();
  const auto &stored = NavigationShortcuts::getKeyMappings();
  if (stored.isEmpty())
    mappings->resetToDefaultMappings();
  else if (const auto xml = juce::parseXML(stored))
    mappings->restoreFromXml(*xml);
  commandManager->commandStatusChanged();
  refreshKeys();
  note({});
}

void KeyShortcutsEditor::commit()
{
  // Only what differs from the default keys is kept.
  juce::String stored;
  if (const auto xml = commandManager->getKeyMappings()->createXml(true);
      xml != nullptr && xml->getNumChildElements() > 0)
    stored = xml->toString(juce::XmlElement::TextFormat().singleLine().withoutHeader());
  NavigationShortcuts::setKeyMappings(stored);

  commandManager->commandStatusChanged(); // the menus show the new keys
  refreshKeys();
  if (onChanged)
    onChanged();
}

namespace
{
constexpr int kKeyRowHeight = 30;
constexpr int kKeyHeaderHeight = 26;
constexpr int kKeyHeaderGap = 6;
} // namespace

int KeyShortcutsEditor::getPreferredHeight() const
{
  int height = 0;
  bool first = true;
  for (const auto &section : sections)
  {
    if (!std::exchange(first, false))
      height += kKeyHeaderGap;
    height += kKeyHeaderHeight + static_cast<int>(section.rows.size()) * kKeyRowHeight;
  }
  return height;
}

void KeyShortcutsEditor::resized()
{
  constexpr int clearWidth = 28;
  constexpr int keyWidth = 190;
  const int width = getWidth();

  int y = 0;
  bool first = true;
  for (auto &section : sections)
  {
    if (!std::exchange(first, false))
      y += kKeyHeaderGap;
    const int sectionHeight =
        kKeyHeaderHeight + static_cast<int>(section.rows.size()) * kKeyRowHeight;
    section.group->setBounds(0, y, width, sectionHeight);
    section.header->setBounds(0, 0, width, kKeyHeaderHeight);

    int localY = kKeyHeaderHeight;
    for (auto &row : section.rows)
    {
      auto area = juce::Rectangle<int>(0, localY, width, kKeyRowHeight);
      row.clear->setBounds(area.removeFromRight(clearWidth).reduced(0, 3));
      area.removeFromRight(6);
      row.keys->setBounds(area.removeFromRight(keyWidth).reduced(0, 3));
      row.name->setBounds(area);
      localY += kKeyRowHeight;
    }
    y += sectionHeight;
  }
}

//==============================================================================
// NavigationShortcutsPanel
//==============================================================================

NavigationShortcutsPanel::NavigationShortcutsPanel()
{
  setOpaque(false);

  titleLabel.setFont(AppFont::getBoldFont(20.0f));
  titleLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
  addAndMakeVisible(titleLabel);

  // Shortcut sets
  styleRowLabel(setLabel);
  addAndMakeVisible(setLabel);
  setBox.onChange = [this]
  {
    if (isRefreshing)
      return;
    const int id = setBox.getSelectedId();
    if (id == kDefaultSetId)
      loadSet(NavigationShortcuts::getDefaultSet());
    else if (id >= kFirstSavedSetId)
    {
      const auto &sets = NavigationShortcuts::getSavedSets();
      const auto index = static_cast<size_t>(id - kFirstSavedSetId);
      if (index < sets.size())
        loadSet(sets[index]);
    }
  };
  addAndMakeVisible(setBox);

  for (auto *button : {&saveSetButton, &setMenuButton, &confirmNameButton,
                       &cancelNameButton, &resetButton})
  {
    styleButton(*button);
    addAndMakeVisible(button);
  }
  saveSetButton.onClick = [this] { saveActiveSet(); };
  setMenuButton.setButtonText(juce::String::fromUTF8("\xe2\x80\xa6")); // …
  setMenuButton.onClick = [this] { showSetMenu(); };
  confirmNameButton.onClick = [this] { finishNaming(true); };
  cancelNameButton.onClick = [this] { finishNaming(false); };

  setNameEditor.setFont(AppFont::getFont(14.0f));
  setNameEditor.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xFF30302Eu));
  setNameEditor.setColour(juce::TextEditor::textColourId, APP_COLOR_TEXT_PRIMARY);
  setNameEditor.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
  setNameEditor.setColour(juce::TextEditor::focusedOutlineColourId, kGreyFocus);
  setNameEditor.setColour(juce::TextEditor::highlightColourId, kGreySelection);
  setNameEditor.setColour(juce::TextEditor::highlightedTextColourId, APP_COLOR_TEXT_PRIMARY);
  setNameEditor.setColour(juce::CaretComponent::caretColourId, kGreyCaret);
  setNameEditor.setIndents(8, 6);
  setNameEditor.onReturnKey = [this] { finishNaming(true); };
  setNameEditor.onEscapeKey = [this] { finishNaming(false); };
  addChildComponent(setNameEditor);
  confirmNameButton.setVisible(false);
  cancelNameButton.setVisible(false);

  // The page
  viewport.setViewedComponent(&page, false);
  viewport.setScrollBarsShown(true, false);
  // The side panel's bar: same width and colours, drawn by the default look
  // and feel, with the gutter painted behind it in paint().
  viewport.setScrollBarThickness(APP_SCROLLBAR_THICKNESS);
  viewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::never);
  // Avoid an unnamed Tab stop on the scroll viewport while keeping children accessible.
  viewport.setWantsKeyboardFocus(false);
  styleCanvasScrollBar(viewport.getVerticalScrollBar());
  addAndMakeVisible(viewport);

  for (auto *heading : {&mouseHeading, &playbackHeading, &keyboardHeading})
  {
    heading->setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
    heading->setFont(AppFont::getBoldFont(17.0f));
    page.addAndMakeVisible(heading);
  }

  // Mouse
  styleSectionLabel(wheelSectionLabel);
  page.addAndMakeVisible(wheelSectionLabel);
  for (size_t i = 0; i < wheelBoxes.size(); ++i)
  {
    styleRowLabel(wheelLabels[i]);
    page.addAndMakeVisible(wheelLabels[i]);
    wheelBoxes[i].onChange = [this, i]
    {
      if (isRefreshing)
        return;
      auto shortcuts = NavigationShortcuts::get();
      NavigationShortcuts::assign(shortcuts, static_cast<WheelAction>(i),
                                  bindingFromId(wheelBoxes[i].getSelectedId()));
      apply(shortcuts);
    };
    page.addAndMakeVisible(wheelBoxes[i]);
  }

  for (auto *toggle : {&rulerZoomToggle, &invertZoomToggle, &returnOnStopToggle})
  {
    toggle->setClickingTogglesState(true);
    page.addAndMakeVisible(toggle);
  }
  returnOnStopToggle.onClick = [this]
  {
    if (isRefreshing)
      return;
    auto shortcuts = NavigationShortcuts::get();
    shortcuts.returnToStartOnStop = returnOnStopToggle.getToggleState();
    apply(shortcuts);
  };
  rulerZoomToggle.onClick = [this]
  {
    if (isRefreshing)
      return;
    auto shortcuts = NavigationShortcuts::get();
    shortcuts.wheelOverRulersZooms = rulerZoomToggle.getToggleState();
    apply(shortcuts);
  };
  invertZoomToggle.onClick = [this]
  {
    if (isRefreshing)
      return;
    auto shortcuts = NavigationShortcuts::get();
    shortcuts.invertZoom = invertZoomToggle.getToggleState();
    apply(shortcuts);
  };

  styleSectionLabel(middleSectionLabel);
  page.addAndMakeVisible(middleSectionLabel);
  styleRowLabel(middleDragLabel);
  page.addAndMakeVisible(middleDragLabel);
  middleDragBox.onChange = [this]
  {
    if (isRefreshing)
      return;
    auto shortcuts = NavigationShortcuts::get();
    shortcuts.middleDrag = middleDragBox.getSelectedId() == 2
                               ? MiddleDragAction::Pan
                               : MiddleDragAction::Scrub;
    apply(shortcuts);
  };
  page.addAndMakeVisible(middleDragBox);

  fixedGesturesLabel.setColour(juce::Label::textColourId,
                               juce::Colour(0xFF9B9B9Bu));
  fixedGesturesLabel.setFont(AppFont::getFont(13.0f));
  fixedGesturesLabel.setJustificationType(juce::Justification::topLeft);
  page.addAndMakeVisible(fixedGesturesLabel);

  // Keyboard
  keyEditor.onChanged = [this] { notifyChanged(); };
  keyEditor.onNote = [this](const juce::String &text)
  { noteLabel.setText(text, juce::dontSendNotification); };
  page.addAndMakeVisible(keyEditor);

  noteLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF9B9B9Bu));
  noteLabel.setFont(AppFont::getFont(13.0f));
  noteLabel.setJustificationType(juce::Justification::centredLeft);
  noteLabel.setMinimumHorizontalScale(0.8f);
  addAndMakeVisible(noteLabel);

  // Both mouse and keys, keeping the set's name (marked as changed).
  resetButton.onClick = [this]
  {
    NavigationShortcuts::set(NavigationShortcuts::Shortcuts{});
    refreshFromShortcuts();
    keyEditor.resetToDefaults(); // saves and notifies for both
  };

  refreshLocalisedText();
  setSize(preferredWidth, preferredHeight);
}

NavigationShortcutsPanel::~NavigationShortcutsPanel()
{
  for (auto *button : {&saveSetButton, &setMenuButton, &confirmNameButton,
                       &cancelNameButton, &resetButton})
    button->setLookAndFeel(nullptr);
}

void NavigationShortcutsPanel::setCommandManager(juce::ApplicationCommandManager *manager)
{
  // Also run each time the popup opens, so it shows what another editor
  // window may have changed meanwhile.
  keyEditor.setCommandManager(manager);
  refreshFromShortcuts();
  refreshSetBox();
  noteLabel.setText({}, juce::dontSendNotification);
  layoutPage();
}

void NavigationShortcutsPanel::apply(const NavigationShortcuts::Shortcuts &shortcuts)
{
  NavigationShortcuts::set(shortcuts);
  refreshFromShortcuts();
  notifyChanged();
}

void NavigationShortcutsPanel::notifyChanged()
{
  refreshSetBox(); // the set name gains or loses its "modified" mark
  if (onChanged)
    onChanged();
}

void NavigationShortcutsPanel::fillBindingBox(StyledComboBox &box)
{
  box.clear(juce::dontSendNotification);
  for (auto binding : kBindingChoices)
    box.addItem(bindingLabel(binding), bindingId(binding));
}

void NavigationShortcutsPanel::refreshLocalisedText()
{
  const juce::ScopedValueSetter<bool> refreshing(isRefreshing, true);

  titleLabel.setText(TR("shortcuts.title"), juce::dontSendNotification);
  setLabel.setText(TR("shortcuts.set"), juce::dontSendNotification);
  setBox.setTitle(TR("shortcuts.set"));
  saveSetButton.setButtonText(TR("shortcuts.save"));
  saveSetButton.setTooltip(TR("shortcuts.save_tooltip"));
  setMenuButton.setTooltip(TR("shortcuts.set_menu_tooltip"));
  setMenuButton.setTitle(TR("shortcuts.set_menu_tooltip"));
  confirmNameButton.setButtonText(TR("shortcuts.save"));
  cancelNameButton.setButtonText(TR("shortcuts.cancel"));
  setNameEditor.setTitle(TR("shortcuts.set_name"));
  setNameEditor.setTextToShowWhenEmpty(TR("shortcuts.set_name"),
                                       juce::Colour(0xFF7A7A7Au));
  mouseHeading.setText(TR("shortcuts.tab_mouse"), juce::dontSendNotification);
  playbackHeading.setText(TR("shortcuts.playback"), juce::dontSendNotification);
  keyboardHeading.setText(TR("shortcuts.tab_keyboard"), juce::dontSendNotification);

  const auto wheelTitle = TR("shortcuts.mouse_wheel");
  wheelSectionLabel.setText(wheelTitle, juce::dontSendNotification);
  for (size_t i = 0; i < wheelBoxes.size(); ++i)
  {
    const auto actionText = TR(wheelActionKey(i));
    wheelLabels[i].setText(actionText, juce::dontSendNotification);
    wheelBoxes[i].setTitle(wheelTitle + ": " + actionText);
    fillBindingBox(wheelBoxes[i]);
  }
  rulerZoomToggle.setButtonText(TR("shortcuts.ruler_zoom"));
  rulerZoomToggle.setTitle(wheelTitle + ": " + TR("shortcuts.ruler_zoom"));
  invertZoomToggle.setButtonText(TR("shortcuts.invert_zoom"));
  invertZoomToggle.setTitle(wheelTitle + ": " + TR("shortcuts.invert_zoom"));
  returnOnStopToggle.setButtonText(TR("shortcuts.return_on_stop"));
  returnOnStopToggle.setTitle(TR("shortcuts.playback") + ": " + TR("shortcuts.return_on_stop"));
  returnOnStopToggle.setTooltip(TR("shortcuts.return_on_stop_tooltip"));

  const auto middleTitle = TR("shortcuts.middle_button");
  middleSectionLabel.setText(middleTitle, juce::dontSendNotification);
  middleDragLabel.setText(TR("shortcuts.middle_drag"), juce::dontSendNotification);
  middleDragBox.setTitle(middleTitle + ": " + TR("shortcuts.middle_drag"));
  middleDragBox.clear(juce::dontSendNotification);
  middleDragBox.addItem(TR("shortcuts.middle_scrub"), 1);
  middleDragBox.addItem(TR("shortcuts.middle_pan"), 2);

  fixedGesturesLabel.setText(TR("shortcuts.fixed_gestures")
                                 .replace("{cmd}", commandKeyName())
                                 .replace("{alt}", altKeyName()),
                             juce::dontSendNotification);
  resetButton.setButtonText(TR("shortcuts.reset_all"));

  keyEditor.refreshLocalisedText();
  refreshFromShortcuts();
  refreshSetBox();
}

void NavigationShortcutsPanel::refreshFromShortcuts()
{
  const juce::ScopedValueSetter<bool> refreshing(isRefreshing, true);
  const auto &shortcuts = NavigationShortcuts::get();

  for (size_t i = 0; i < wheelBoxes.size(); ++i)
    wheelBoxes[i].setSelectedId(bindingId(shortcuts.wheel[i]),
                                juce::dontSendNotification);
  rulerZoomToggle.setToggleState(shortcuts.wheelOverRulersZooms,
                                 juce::dontSendNotification);
  invertZoomToggle.setToggleState(shortcuts.invertZoom, juce::dontSendNotification);
  returnOnStopToggle.setToggleState(shortcuts.returnToStartOnStop,
                                    juce::dontSendNotification);
  middleDragBox.setSelectedId(shortcuts.middleDrag == MiddleDragAction::Pan ? 2 : 1,
                              juce::dontSendNotification);
}

//------------------------------------------------------------------------------
// Shortcut sets

void NavigationShortcutsPanel::refreshSetBox()
{
  const juce::ScopedValueSetter<bool> refreshing(isRefreshing, true);

  setBox.clear(juce::dontSendNotification);
  setBox.addItem(TR("shortcuts.set_default"), kDefaultSetId);
  const auto &sets = NavigationShortcuts::getSavedSets();
  if (!sets.empty())
    setBox.addSeparator();
  for (size_t i = 0; i < sets.size(); ++i)
    setBox.addItem(sets[i].name, kFirstSavedSetId + static_cast<int>(i));

  // The active set, marked when what is in effect has moved away from it.
  const auto &activeName = NavigationShortcuts::getActiveSetName();
  const auto *active = NavigationShortcuts::findSavedSet(activeName);
  const auto activeSet = active != nullptr ? *active : NavigationShortcuts::getDefaultSet();
  int activeId = kDefaultSetId;
  for (size_t i = 0; i < sets.size(); ++i)
    if (active != nullptr && sets[i].name == active->name)
      activeId = kFirstSavedSetId + static_cast<int>(i);

  const bool modified = !activeSet.matches(NavigationShortcuts::get(),
                                           NavigationShortcuts::getKeyMappings());
  if (modified)
    setBox.setText(setBox.getItemText(setBox.indexOfItemId(activeId)) + " *",
                   juce::dontSendNotification);
  else
    setBox.setSelectedId(activeId, juce::dontSendNotification);

  // Save writes over a saved set; for the default set it asks for a name.
  saveSetButton.setEnabled(modified || active == nullptr);
}

void NavigationShortcutsPanel::loadSet(const ShortcutSet &set)
{
  NavigationShortcuts::applySet(set);
  NavigationShortcuts::setActiveSetName(set.name);
  keyEditor.applyStoredMappings();
  refreshFromShortcuts();
  notifyChanged();
}

void NavigationShortcutsPanel::saveActiveSet()
{
  const auto &activeName = NavigationShortcuts::getActiveSetName();
  if (activeName.isEmpty())
  {
    beginNaming(); // the default set is never written over
    return;
  }
  NavigationShortcuts::saveSet(NavigationShortcuts::captureCurrent(activeName));
  notifyChanged();
}

void NavigationShortcutsPanel::beginNaming()
{
  isNaming = true;
  const auto &activeName = NavigationShortcuts::getActiveSetName();
  setNameEditor.setText(activeName.isNotEmpty()
                            ? NavigationShortcuts::makeUniqueName(activeName)
                            : juce::String(),
                        false);
  for (juce::Component *component : std::initializer_list<juce::Component *>{&setBox,
                          &saveSetButton, &setMenuButton})
    component->setVisible(false);
  for (juce::Component *component : std::initializer_list<juce::Component *>{&setNameEditor,
                          &confirmNameButton, &cancelNameButton})
    component->setVisible(true);
  resized();
  setNameEditor.grabKeyboardFocus();
  setNameEditor.selectAll();
}

void NavigationShortcutsPanel::finishNaming(bool save)
{
  if (!isNaming)
    return;
  isNaming = false;

  const auto name = setNameEditor.getText().trim();
  if (save && name.isNotEmpty())
  {
    // A name already used writes over that set, as Save would.
    NavigationShortcuts::saveSet(NavigationShortcuts::captureCurrent(name));
    NavigationShortcuts::setActiveSetName(name);
  }

  for (juce::Component *component : std::initializer_list<juce::Component *>{&setBox,
                          &saveSetButton, &setMenuButton})
    component->setVisible(true);
  if (setNameEditor.hasKeyboardFocus(true) || confirmNameButton.hasKeyboardFocus(true) ||
      cancelNameButton.hasKeyboardFocus(true))
    setBox.grabKeyboardFocus();
  for (juce::Component *component : std::initializer_list<juce::Component *>{&setNameEditor,
                          &confirmNameButton, &cancelNameButton})
    component->setVisible(false);
  resized();

  if (save && name.isNotEmpty())
    notifyChanged();
}

void NavigationShortcutsPanel::showSetMenu()
{
  const bool savedSetActive = NavigationShortcuts::getActiveSetName().isNotEmpty();

  juce::PopupMenu menu;
  menu.setLookAndFeel(&SidePanelComboLookAndFeel::getInstance()); // as the set box
  menu.addItem(1, TR("shortcuts.save_as"));
  menu.addItem(2, TR("shortcuts.delete_set"), savedSetActive);
  menu.addSeparator();
  menu.addItem(3, TR("shortcuts.import"));
  menu.addItem(4, TR("shortcuts.export"));

  juce::Component::SafePointer<NavigationShortcutsPanel> safeThis(this);
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&setMenuButton),
                     [safeThis](int result)
                     {
                       if (safeThis == nullptr)
                         return;
                       if (result == 0)
                       {
                         AccessibilityUI::restoreAccessibilityFocusAfterPopup(
                             safeThis->setMenuButton, TR("dialog.cancel"));
                         return;
                       }
                       if (result == 1)
                         safeThis->beginNaming();
                       else if (result == 2)
                       {
                         // What is in effect stays; it is just no longer a
                         // saved set, so it shows as a change to the default.
                         NavigationShortcuts::deleteSet(
                             NavigationShortcuts::getActiveSetName());
                         safeThis->notifyChanged();
                         if (safeThis != nullptr)
                           AccessibilityUI::restoreAccessibilityFocusAfterPopup(
                               safeThis->setMenuButton);
                       }
                       else if (result == 3)
                         safeThis->importSet();
                       else if (result == 4)
                         safeThis->exportSet();
                     });
}

void NavigationShortcutsPanel::importSet()
{
  fileChooser = std::make_unique<juce::FileChooser>(
      TR("shortcuts.import"),
      juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
      juce::String("*") + kSetFileExtension);

  juce::Component::SafePointer<NavigationShortcutsPanel> safeThis(this);
  fileChooser->launchAsync(
      juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
      [safeThis](const juce::FileChooser &chooser)
      {
        if (safeThis == nullptr)
          return;
        const auto file = chooser.getResult();
        safeThis->fileChooser.reset();
        const bool cancelled = file == juce::File{};
        if (file.existsAsFile())
        {
          auto set = NavigationShortcuts::setFromFileText(
              file.loadFileAsString(), file.getFileNameWithoutExtension());
          if (set)
          {
            // An imported set never writes over one already saved.
            set->name = NavigationShortcuts::makeUniqueName(set->name);
            NavigationShortcuts::saveSet(*set);
            safeThis->loadSet(*set);
          }
          else
          {
            juce::AlertWindow::showMessageBoxAsync(
                juce::MessageBoxIconType::WarningIcon, TR("shortcuts.import"),
                TR("shortcuts.import_failed"));
          }
        }
        if (safeThis != nullptr)
          AccessibilityUI::restoreAccessibilityFocusAfterPopup(
              safeThis->setMenuButton, cancelled ? TR("dialog.cancel") : juce::String{});
      });
}

void NavigationShortcutsPanel::exportSet()
{
  const auto &activeName = NavigationShortcuts::getActiveSetName();
  const auto name = activeName.isNotEmpty() ? activeName : TR("shortcuts.set_default");
  const auto set = NavigationShortcuts::captureCurrent(name);

  fileChooser = std::make_unique<juce::FileChooser>(
      TR("shortcuts.export"),
      juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
          .getChildFile(juce::File::createLegalFileName(name) + kSetFileExtension),
      juce::String("*") + kSetFileExtension);

  juce::Component::SafePointer<NavigationShortcutsPanel> safeThis(this);
  fileChooser->launchAsync(
      juce::FileBrowserComponent::saveMode |
          juce::FileBrowserComponent::canSelectFiles |
          juce::FileBrowserComponent::warnAboutOverwriting,
      [safeThis, set](const juce::FileChooser &chooser)
      {
        if (safeThis == nullptr)
          return;
        auto file = chooser.getResult();
        safeThis->fileChooser.reset();
        const bool cancelled = file == juce::File{};
        if (!cancelled)
        {
          if (!file.hasFileExtension(kSetFileExtension))
            file = file.withFileExtension(kSetFileExtension);
          if (!file.replaceWithText(NavigationShortcuts::setToFileText(set)))
            juce::AlertWindow::showMessageBoxAsync(
                juce::MessageBoxIconType::WarningIcon, TR("shortcuts.export"),
                TR("shortcuts.export_failed"));
        }
        AccessibilityUI::restoreAccessibilityFocusAfterPopup(
            safeThis->setMenuButton, cancelled ? TR("dialog.cancel") : juce::String{});
      });
}

//------------------------------------------------------------------------------

void NavigationShortcutsPanel::paint(juce::Graphics &g)
{
  const auto bounds = getLocalBounds().toFloat();
  g.setColour(juce::Colour(0xFF232323u));
  g.fillRoundedRectangle(bounds, 10.0f);

  if (!cardBounds.isEmpty())
  {
    const auto card = cardBounds.toFloat();
    g.setColour(juce::Colour(0xFF151515u));
    g.fillRoundedRectangle(card, 8.0f);
    g.setColour(APP_COLOR_BORDER.withAlpha(0.55f));
    g.drawRoundedRectangle(card.reduced(0.5f), 8.0f, 0.75f);
  }

  // Gutter behind the scroll bar, as the side panel paints behind its own.
  const auto &bar = viewport.getVerticalScrollBar();
  if (bar.isVisible())
  {
    g.setColour(APP_COLOR_SCROLLBAR_TRACK);
    g.fillRect(bar.getBounds().translated(viewport.getX(), viewport.getY()));
  }
}

void NavigationShortcutsPanel::resized()
{
  auto bounds = getLocalBounds().reduced(16);
  titleLabel.setBounds(bounds.removeFromTop(34).withTrimmedRight(40));
  bounds.removeFromTop(6);

  // Shortcut set row
  {
    auto row = bounds.removeFromTop(30);
    setLabel.setBounds(row.removeFromLeft(
        juce::GlyphArrangement::getStringWidthInt(setLabel.getFont(), setLabel.getText()) + 14));
    if (isNaming)
    {
      cancelNameButton.setBounds(row.removeFromRight(86).reduced(0, 1));
      row.removeFromRight(6);
      confirmNameButton.setBounds(row.removeFromRight(86).reduced(0, 1));
      row.removeFromRight(6);
      setNameEditor.setBounds(row.reduced(0, 1));
    }
    else
    {
      setMenuButton.setBounds(row.removeFromRight(34).reduced(0, 1));
      row.removeFromRight(6);
      saveSetButton.setBounds(row.removeFromRight(86).reduced(0, 1));
      row.removeFromRight(6);
      setBox.setBounds(row.reduced(0, 1));
    }
  }
  bounds.removeFromTop(12);

  auto footer = bounds.removeFromBottom(30);
  resetButton.setBounds(footer.removeFromRight(170));
  footer.removeFromRight(10);
  noteLabel.setBounds(footer);
  bounds.removeFromBottom(10);

  cardBounds = bounds;
  viewport.setBounds(cardBounds.reduced(4, 6));
  layoutPage();
}

void NavigationShortcutsPanel::layoutPage()
{
  const int width = juce::jmax(0, viewport.getWidth() - viewport.getScrollBarThickness() - 8);
  auto content = juce::Rectangle<int>(12, 6, juce::jmax(0, width - 12), 100000);

  constexpr int rowHeight = 30;
  constexpr int rowGap = 6;
  const int controlWidth = juce::jlimit(180, 260, content.getWidth() / 2);

  auto layoutRow = [&](juce::Label &label, juce::Component &control)
  {
    auto row = content.removeFromTop(rowHeight);
    control.setBounds(row.removeFromRight(controlWidth).reduced(0, 2));
    label.setBounds(row);
    content.removeFromTop(rowGap);
  };
  auto layoutSection = [&](juce::Label &label)
  {
    label.setBounds(content.removeFromTop(22));
    content.removeFromTop(2);
  };

  mouseHeading.setBounds(content.removeFromTop(28));
  content.removeFromTop(2);

  layoutSection(wheelSectionLabel);
  for (size_t i = 0; i < wheelBoxes.size(); ++i)
    layoutRow(wheelLabels[i], wheelBoxes[i]);
  rulerZoomToggle.setBounds(content.removeFromTop(rowHeight - 4));
  content.removeFromTop(2);
  invertZoomToggle.setBounds(content.removeFromTop(rowHeight - 4));
  content.removeFromTop(rowGap + 4);

  layoutSection(middleSectionLabel);
  layoutRow(middleDragLabel, middleDragBox);

  fixedGesturesLabel.setBounds(content.removeFromTop(40));
  content.removeFromTop(14);

  playbackHeading.setBounds(content.removeFromTop(28));
  content.removeFromTop(2);
  returnOnStopToggle.setBounds(content.removeFromTop(rowHeight - 4));
  content.removeFromTop(14);

  keyboardHeading.setBounds(content.removeFromTop(28));
  content.removeFromTop(2);
  keyEditor.setBounds(content.getX(), content.getY(), content.getWidth(),
                      keyEditor.getPreferredHeight());

  page.setSize(width, keyEditor.getBottom() + 10);
}

//==============================================================================
// NavigationShortcutsOverlay
//==============================================================================

NavigationShortcutsOverlay::NavigationShortcutsOverlay()
{
  setOpaque(false);
  setInterceptsMouseClicks(true, true);
  setTitle(TR("shortcuts.title"));
  setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
  setWantsKeyboardFocus(false);

  addAndMakeVisible(panel);

  closeButton.setTitle(TR("dialog.close"));

  closeButton.setColour(juce::TextButton::buttonColourId, APP_COLOR_SURFACE);
  closeButton.setColour(juce::TextButton::textColourOffId, APP_COLOR_TEXT_PRIMARY);
  closeButton.setColour(juce::TextButton::buttonOnColourId, APP_COLOR_SURFACE_RAISED);
  closeButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
  closeButton.setLookAndFeel(&DarkLookAndFeel::getInstance());
  closeButton.setMouseCursor(juce::MouseCursor::PointingHandCursor);
  closeButton.onClick = [this]
  {
    if (onClose)
      onClose();
  };
  addAndMakeVisible(closeButton);
}

NavigationShortcutsOverlay::~NavigationShortcutsOverlay()
{
  closeButton.setLookAndFeel(nullptr);
}

void NavigationShortcutsOverlay::paint(juce::Graphics &g)
{
  g.fillAll(APP_COLOR_OVERLAY_DIM);
  if (!contentBounds.isEmpty())
  {
    juce::DropShadow shadow(APP_COLOR_OVERLAY_SHADOW, 24, {0, 8});
    shadow.drawForRectangle(g, contentBounds);
  }
}

void NavigationShortcutsOverlay::resized()
{
  const auto bounds = getLocalBounds();
  const int width = juce::jmin(NavigationShortcutsPanel::preferredWidth,
                               juce::jmax(420, bounds.getWidth() - 40));
  const int height = juce::jmin(NavigationShortcutsPanel::preferredHeight,
                                juce::jmax(320, bounds.getHeight() - 40));
  contentBounds = juce::Rectangle<int>(0, 0, width, height).withCentre(bounds.getCentre());
  panel.setBounds(contentBounds);

  constexpr int buttonSize = 24;
  closeButton.setBounds(contentBounds.getRight() - buttonSize - 10,
                        contentBounds.getY() + 8, buttonSize, buttonSize);
}

void NavigationShortcutsOverlay::mouseDown(const juce::MouseEvent &e)
{
  if (!contentBounds.contains(e.getPosition()) && onClose)
    onClose();
}

bool NavigationShortcutsOverlay::keyPressed(const juce::KeyPress &key)
{
  if (key == juce::KeyPress::escapeKey)
  {
    if (onClose)
      onClose();
    return true;
  }
  if (key.getKeyCode() == juce::KeyPress::tabKey)
    return false;
  const auto mods = key.getModifiers();
  if (mods.isAltDown() && !mods.isCtrlDown() && !mods.isCommandDown() && !mods.isShiftDown() &&
      (key.getKeyCode() == juce::KeyPress::F4Key ||
       key.getKeyCode() == juce::KeyPress::tabKey))
    return false;
  return true;
}

bool NavigationShortcutsOverlay::keyStateChanged(bool /*isKeyDown*/)
{
  return true;
}

void NavigationShortcutsPanel::focusFirstControl()
{
  setBox.grabKeyboardFocus();
}

void NavigationShortcutsOverlay::focusFirstControl()
{
  auto safeThis = juce::Component::SafePointer<NavigationShortcutsOverlay>(this);
  juce::MessageManager::callAsync([safeThis]
  {
    if (auto *overlay = safeThis.getComponent())
      if (overlay->isShowing())
        overlay->panel.focusFirstControl();
  });
}
