#pragma once

#include "../JuceHeader.h"
#include "../Utils/Localization.h"
#include "../Utils/NavigationShortcuts.h"
#include "Components/StyledWidgets.h"
#include "Workspace/DraggablePanel.h"
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <vector>

/**
 * The keyboard part of the Shortcuts popup: every command PitchNet has a key
 * for, each with the key it answers to. Clicking a key waits for the next key
 * pressed and gives it to that command; a key another command had moves over,
 * and onNote says so. Only the differences from the default keys are stored.
 */
class KeyShortcutsEditor : public juce::Component
{
public:
  KeyShortcutsEditor();
  ~KeyShortcutsEditor() override;

  void setCommandManager(juce::ApplicationCommandManager *manager);
  // What a command with no key of its own shows instead of "None", such as
  // Play/Pause in a plug-in, where the DAW keeps Space; empty text clears it.
  void setEmptyKeyNote(juce::CommandID command, const juce::String &text,
                       const juce::String &tooltip);
  // Puts the stored keys (NavigationShortcuts::getKeyMappings) into effect in
  // this editor's command manager and shows them.
  void applyStoredMappings();
  void resetToDefaults();
  void refreshLocalisedText();
  void resized() override;
  // The height that shows every command, at the current width.
  int getPreferredHeight() const;

  std::function<void()> onChanged;
  // A line for the user, such as which command a key was taken from; empty
  // clears it.
  std::function<void(const juce::String &)> onNote;

private:
  class KeyButton;

  struct Row
  {
    juce::CommandID command = 0;
    std::unique_ptr<juce::Label> name;
    std::unique_ptr<KeyButton> keys;
    std::unique_ptr<juce::TextButton> clear;
  };
  struct Entry
  {
    juce::Label *header = nullptr; // a category heading, or
    int row = -1;                  // a command's row
  };

  void rebuild();
  void refreshKeys();
  void assignKey(juce::CommandID command, const juce::KeyPress &key);
  void clearKeys(juce::CommandID command);
  void commit();
  void note(const juce::String &text);
  juce::String describeKeys(juce::CommandID command) const;

  juce::ApplicationCommandManager *commandManager = nullptr;
  std::map<juce::CommandID, std::pair<juce::String, juce::String>> emptyKeyNotes;
  std::vector<std::unique_ptr<juce::Label>> headers;
  std::vector<Row> rows;
  std::vector<Entry> entries;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KeyShortcutsEditor)
};

/**
 * The Preferences popup, opened from the side panel: one scrolling page with
 * the mouse settings (which modifier each wheel action takes, whether the
 * wheel zooms over the rulers, what a middle-button drag does), playback
 * (whether stopping returns to where playback started) and the keys of
 * PitchNet's commands. All are saved together as named sets, loaded again,
 * exported to a file and imported, as Melodyne does with its shortcuts.
 *
 * Changes apply at once; onChanged is the owner's cue to save them.
 */
class NavigationShortcutsPanel : public juce::Component
{
public:
  NavigationShortcutsPanel();
  ~NavigationShortcutsPanel() override;

  void paint(juce::Graphics &g) override;
  void resized() override;
  void focusFirstControl();

  // The editor's command manager, whose keys the Keyboard tab edits.
  void setCommandManager(juce::ApplicationCommandManager *manager);
  // See KeyShortcutsEditor::setEmptyKeyNote.
  void setEmptyKeyNote(juce::CommandID command, const juce::String &text,
                       const juce::String &tooltip)
  {
    keyEditor.setEmptyKeyNote(command, text, tooltip);
  }

  std::function<void()> onChanged;

  static constexpr int preferredWidth = 580;
  static constexpr int preferredHeight = 600;

private:
  void layoutPage();
  void apply(const NavigationShortcuts::Shortcuts &shortcuts);
  void refreshFromShortcuts();
  void refreshLocalisedText();
  void fillBindingBox(StyledComboBox &box);
  void notifyChanged();

  // Shortcut sets
  void refreshSetBox();
  void loadSet(const NavigationShortcuts::ShortcutSet &set);
  void saveActiveSet();
  void beginNaming();
  void finishNaming(bool save);
  void showSetMenu();
  void importSet();
  void exportSet();

  juce::Label titleLabel;

  juce::Label setLabel;
  StyledComboBox setBox;
  juce::TextButton saveSetButton;
  juce::TextButton setMenuButton;
  juce::TextEditor setNameEditor;
  juce::TextButton confirmNameButton;
  juce::TextButton cancelNameButton;
  bool isNaming = false;
  std::unique_ptr<juce::FileChooser> fileChooser;

  // The scrolling page: Mouse, then Keyboard.
  FocusScrollingViewport viewport;
  juce::Component page;
  juce::Label mouseHeading;
  juce::Label playbackHeading;
  juce::Label keyboardHeading;

  juce::Label wheelSectionLabel;
  std::array<juce::Label, 4> wheelLabels;
  std::array<StyledComboBox, 4> wheelBoxes;
  StyledToggleButton rulerZoomToggle;
  StyledToggleButton invertZoomToggle;

  juce::Label middleSectionLabel;
  juce::Label middleDragLabel;
  StyledComboBox middleDragBox;

  juce::Label fixedGesturesLabel;

  StyledToggleButton returnOnStopToggle;
  KeyShortcutsEditor keyEditor;

  juce::Label noteLabel;
  juce::TextButton resetButton;

  juce::Rectangle<int> cardBounds;
  bool isRefreshing = false;

  // Declared last so it is torn down before the components it refreshes.
  LocalisationWatcher languageWatcher{[this] { refreshLocalisedText(); }};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NavigationShortcutsPanel)
};

/** The panel as an in-window modal, dimming the editor behind it. */
class NavigationShortcutsOverlay : public juce::Component
{
public:
  NavigationShortcutsOverlay();
  ~NavigationShortcutsOverlay() override;

  void paint(juce::Graphics &g) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent &e) override;
  bool keyPressed(const juce::KeyPress &key) override;
  bool keyStateChanged(bool isKeyDown) override;
  void focusFirstControl();

  NavigationShortcutsPanel &getPanel() { return panel; }

  std::function<void()> onClose;

private:
  NavigationShortcutsPanel panel;
  juce::TextButton closeButton{"X"};
  juce::Rectangle<int> contentBounds;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NavigationShortcutsOverlay)
};
