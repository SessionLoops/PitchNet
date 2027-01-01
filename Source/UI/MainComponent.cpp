#include "MainComponent.h"
#include "Accessibility/AccessibleControlHelpers.h"
#include "Accessibility/PianoRollAccessibilityController.h"
#include "Accessibility/ScreenReaderAnnouncer.h"
#include "Dialogs/QuantizePitchDialog.h"
#include "GpuDeviceList.h"
#include "Main/ExportHelper.h"
#include "Main/MacMenuIconHelper.h"
#include "Components/DarkLookAndFeel.h"
#include "../Audio/RealtimePitchProcessor.h"
#include "../Audio/IO/MidiExporter.h"
#include "../Audio/Polyphonic/PolyTempo.h"
#include "../Utils/FileNameMusicInfo.h"
#include "../Models/PolyphonicAssignment.h"
#include "../Models/PolyphonicMidi.h"
#include "../Models/ProjectSerializer.h"
#include "../Models/ProjectTimelineOffset.h"
#include "../Utils/AppLogger.h"
#include "../Utils/Constants.h"
#include "../Utils/UI/Theme.h"
#include "../Utils/Localization.h"
#include "../Utils/OnnxRuntime.h"
#include "../Utils/OnnxRuntimeLoader.h"
#include "../Utils/PlatformPaths.h"
#include "../Utils/SHA256Utils.h"
#include "../Utils/NoteTone.h"
#include "../Utils/UI/WindowSizing.h"
#include "BinaryData.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <thread>
#include <utility>

namespace
{
class EditorTooltipWindow final : public juce::TooltipWindow
{
public:
  juce::String getTipFor(juce::Component &component) override
  {
    for (auto *ancestor = &component; ancestor != nullptr;
         ancestor = ancestor->getParentComponent())
      if (dynamic_cast<MainComponent *>(ancestor) != nullptr)
        return juce::TooltipWindow::getTipFor(component);

    return {};
  }
};

std::shared_ptr<juce::TooltipWindow> getEditorTooltipWindow()
{
  // Share one native window across plugin instances in the host process.
  static std::weak_ptr<juce::TooltipWindow> sharedWindow;
  auto window = sharedWindow.lock();
  if (window == nullptr)
  {
    window = std::make_shared<EditorTooltipWindow>();
    window->setLookAndFeel(&DarkLookAndFeel::getInstance());
    sharedWindow = window;
  }
  return window;
}

constexpr float updateSubtitleFontSize = 14.0f;
constexpr float aboutNoticesFontSize = 12.0f;
const juce::Colour updateLogScrollbarTrack(0xFF0D0B0Bu);
const juce::Colour updateLogScrollbarThumb(0xFF565656u);

struct UpdateInfo
{
  juce::String version;
  juce::String releaseNotes;
};

juce::String normalizeVersionString(juce::String version)
{
  version = version.trim();
  if (version.startsWithIgnoreCase("v"))
    version = version.substring(1);
  return version;
}

juce::String getCurrentApplicationVersion()
{
#if defined(JUCE_APPLICATION_VERSION_STRING)
  return JUCE_APPLICATION_VERSION_STRING;
#elif defined(JucePlugin_VersionString)
  return JucePlugin_VersionString;
#else
  return "1.1.1";
#endif
}

std::array<int, 4> parseVersionParts(const juce::String &version)
{
  std::array<int, 4> parts{};
  juce::StringArray tokens;
  tokens.addTokens(normalizeVersionString(version), ".", "");

  for (int i = 0; i < juce::jmin(tokens.size(), static_cast<int>(parts.size())); ++i)
    parts[static_cast<size_t>(i)] = tokens[i].getIntValue();

  return parts;
}

int compareVersions(const juce::String &lhs, const juce::String &rhs)
{
  const auto left = parseVersionParts(lhs);
  const auto right = parseVersionParts(rhs);

  for (size_t i = 0; i < left.size(); ++i)
  {
    if (left[i] < right[i])
      return -1;
    if (left[i] > right[i])
      return 1;
  }

  return 0;
}

std::optional<UpdateInfo> fetchLatestUpdateInfo(juce::WebInputStream &request)
{
  if (!request.connect(nullptr))
    return std::nullopt;

  const auto response = request.readEntireStreamAsString();
  auto parsed = juce::JSON::parse(response);
  auto data = parsed.getProperty("data", {});

  if (!data.isArray())
    return std::nullopt;

  for (const auto &product : *data.getArray())
  {
    if (product.getProperty("appId", "").toString() != "PitchNet")
      continue;

    const auto latestVersion =
        normalizeVersionString(product.getProperty("version", "").toString());

    if (latestVersion.isEmpty() ||
        compareVersions(latestVersion, getCurrentApplicationVersion()) <= 0)
      return std::nullopt;

    UpdateInfo info;
    info.version = latestVersion;
    info.releaseNotes = product.getProperty("log", "").toString();
    return info;
  }

  return std::nullopt;
}

void styleUpdateButton(juce::TextButton &button)
{
  button.setLookAndFeel(&DarkLookAndFeel::getInstance());
  button.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF5B5B5Bu));
  button.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF3E3E3Eu));
  button.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFEFEFEFu));
  button.setColour(juce::TextButton::textColourOnId, juce::Colour(0xFFEFEFEFu));
  button.setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

bool canRestoreKeyboardFocus(const juce::Component *component)
{
  return component != nullptr && component->isShowing() && component->isEnabled() &&
         component->getWantsKeyboardFocus();
}

void restoreDialogFocus(juce::Component *previous, juce::Component *fallback)
{
  if (canRestoreKeyboardFocus(previous))
    previous->grabKeyboardFocus();
  else if (canRestoreKeyboardFocus(fallback))
    fallback->grabKeyboardFocus();
}

bool isEditorOverlayVisible(const SettingsOverlay *settings,
                            const NavigationShortcutsOverlay *shortcuts,
                            const juce::Component &progress)
{
  return (settings != nullptr && settings->isVisible()) ||
         (shortcuts != nullptr && shortcuts->isVisible()) || progress.isVisible();
}

// Match the analysis overlay: dimmed editor and a compact, rounded grey card.
// The in-window question popup used where macOS shows a native sheet (the
// unsaved-project prompt, the re-analysis confirmation): a message and a row
// of buttons, each ending the modal state with its result; Escape gives 0.
class ChoicePopup final : public juce::Component,
                          private juce::ComponentListener
{
public:
  ChoicePopup(juce::Component &parent, juce::String messageText,
              std::vector<std::pair<juce::String, int>> choices,
              juce::Component *fallback)
      : preFocus(juce::Component::getCurrentlyFocusedComponent()),
        fallbackFocus(fallback), owner(&parent), message(std::move(messageText))
  {
    setTitle(message.isNotEmpty() ? message : "PitchNet");
    setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
    setWantsKeyboardFocus(false);
    for (const auto &[text, result] : choices)
    {
      auto button = std::make_unique<juce::TextButton>(text);
      styleUpdateButton(*button);
      button->onClick = [this, result = result] { exitModalState(result); };
      addAndMakeVisible(*button);
      buttons.push_back(std::move(button));
    }
    parent.addAndMakeVisible(this);
    setBounds(parent.getLocalBounds());
    parent.addComponentListener(this);
    toFront(false);
    auto safeThis = juce::Component::SafePointer<ChoicePopup>(this);
    juce::MessageManager::callAsync([safeThis]
    {
      if (auto *p = safeThis.getComponent())
        if (p->isShowing() && !p->buttons.empty())
        {
          auto &firstButton = *p->buttons.front();
          firstButton.grabKeyboardFocus();
          if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() && p->message.isNotEmpty())
            AccessibilityUI::ScreenReaderAnnouncer::announce(firstButton, p->message, false);
        }
    });
  }

  bool keyStateChanged(bool /*isKeyDown*/) override { return true; }

  ~ChoicePopup() override
  {
    restoreDialogFocus(preFocus.getComponent(), fallbackFocus.getComponent());
    if (owner != nullptr)
      owner->removeComponentListener(this);
    for (auto &button : buttons)
      button->setLookAndFeel(nullptr);
  }

  void paint(juce::Graphics &g) override
  {
    g.fillAll(juce::Colours::black.withAlpha(0.40f));
    const auto card = cardBounds();
    g.setColour(juce::Colour(0xFF333333u));
    g.fillRoundedRectangle(card.toFloat(), 7.0f);
    g.setColour(juce::Colour(0xFFEFEFEFu));
    g.setFont(AppFont::getFont(18.0f));
    g.drawFittedText(message, card.getX() + padding,
                     card.getY() + padding, card.getWidth() - padding * 2,
                     descriptionHeight(), juce::Justification::centred,
                     descriptionHeight() / lineHeight);
  }

  void resized() override
  {
    auto row = cardBounds().reduced(padding);
    row.removeFromTop(descriptionHeight() + padding);
    const int count = juce::jmax(1, static_cast<int>(buttons.size()));
    const int width = (row.getWidth() - 10 * (count - 1)) / count;
    for (auto &button : buttons)
    {
      button->setBounds(row.removeFromLeft(width).withHeight(buttonHeight));
      row.removeFromLeft(10);
    }
  }

  bool keyPressed(const juce::KeyPress &key) override
  {
    if (key == juce::KeyPress::escapeKey)
    {
      exitModalState(0);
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

private:
  juce::Component::SafePointer<juce::Component> preFocus;
  juce::Component::SafePointer<juce::Component> fallbackFocus;
  static constexpr int padding = 24;
  static constexpr int lineHeight = 22;
  static constexpr int buttonHeight = 30;
  static constexpr int cardWidth = 460;

  /** Room for the message: as many lines as it needs at the card's width
   *  (explicit line breaks included), never less than two. */
  int descriptionHeight() const
  {
    const auto font = AppFont::getFont(18.0f);
    const float available = static_cast<float>(juce::jmin(cardWidth, getWidth()) - padding * 2);
    int lines = 0;
    for (const auto &paragraph : juce::StringArray::fromLines(message))
      lines += juce::jmax(1, static_cast<int>(std::ceil(
                                 juce::GlyphArrangement::getStringWidth(font, paragraph) * 1.1f /
                                 juce::jmax(1.0f, available))));
    return juce::jlimit(2, 6, lines) * lineHeight;
  }

  juce::Rectangle<int> cardBounds() const
  {
    return getLocalBounds().withSizeKeepingCentre(
        juce::jmin(cardWidth, getWidth()),
        padding * 3 + descriptionHeight() + buttonHeight);
  }

  void componentMovedOrResized(juce::Component &component, bool, bool) override
  {
    setBounds(component.getLocalBounds());
  }

  juce::Component::SafePointer<juce::Component> owner;
  juce::String message;
  std::vector<std::unique_ptr<juce::TextButton>> buttons;
};

void styleUpdateLogScrollBars(juce::Component &component)
{
  if (auto *scrollBar = dynamic_cast<juce::ScrollBar *>(&component))
  {
    scrollBar->setLookAndFeel(&DarkLookAndFeel::getInstance());
    scrollBar->setColour(juce::ScrollBar::backgroundColourId, updateLogScrollbarTrack);
    scrollBar->setColour(juce::ScrollBar::trackColourId, updateLogScrollbarTrack);
    scrollBar->setColour(juce::ScrollBar::thumbColourId, updateLogScrollbarThumb);
  }

  for (int i = 0; i < component.getNumChildComponents(); ++i)
    if (auto *child = component.getChildComponent(i))
      styleUpdateLogScrollBars(*child);
}

class UpdateAvailableContent : public juce::Component
{
public:
  UpdateAvailableContent(const juce::String &latestVersion,
                         const juce::String &currentVersion,
                         const juce::String &releaseNotes)
      : latest(latestVersion),
        current(currentVersion),
        cancelButton(TR("update.ask_later")),
        skipButton(TR("update.skip_version")),
        downloadButton(TR("update.download_now"))
  {
    setWantsKeyboardFocus(false);
    setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
    releaseNotesEditor.setMultiLine(true);
    releaseNotesEditor.setReadOnly(true);
    releaseNotesEditor.setScrollbarsShown(true);
    releaseNotesEditor.setScrollBarThickness(8);
    // Keep the caret visible so NVDA can read line by line.
    releaseNotesEditor.setCaretVisible(true);
    releaseNotesEditor.setTitle(TR("update.title") + ": " + TR("update.message"));
    releaseNotesEditor.setPopupMenuEnabled(false);
    releaseNotesEditor.setText(releaseNotes, juce::dontSendNotification);
    releaseNotesEditor.applyFontToAllText(AppFont::getFont(updateSubtitleFontSize));
    releaseNotesEditor.setColour(juce::TextEditor::backgroundColourId,
                                 juce::Colour(0xFF191717u));
    releaseNotesEditor.setColour(juce::TextEditor::textColourId,
                                 APP_COLOR_TEXT_PRIMARY);
    releaseNotesEditor.setColour(juce::TextEditor::outlineColourId,
                                 juce::Colours::transparentBlack);
    releaseNotesEditor.setColour(juce::TextEditor::focusedOutlineColourId,
                                 juce::Colours::transparentBlack);
    releaseNotesEditor.setColour(juce::TextEditor::shadowColourId,
                                 juce::Colours::transparentBlack);
    releaseNotesEditor.setColour(juce::ScrollBar::backgroundColourId,
                                 updateLogScrollbarTrack);
    releaseNotesEditor.setColour(juce::ScrollBar::trackColourId,
                                 updateLogScrollbarTrack);
    releaseNotesEditor.setColour(juce::ScrollBar::thumbColourId,
                                 updateLogScrollbarThumb);
    releaseNotesEditor.setLookAndFeel(&DarkLookAndFeel::getInstance());
    styleUpdateLogScrollBars(releaseNotesEditor);
    addAndMakeVisible(releaseNotesEditor);

    for (auto *button : {&cancelButton, &skipButton, &downloadButton})
    {
      styleUpdateButton(*button);
      addAndMakeVisible(*button);
    }

    setSize(550, 386);
  }

  ~UpdateAvailableContent() override
  {
    releaseNotesEditor.setLookAndFeel(nullptr);
    cancelButton.setLookAndFeel(nullptr);
    skipButton.setLookAndFeel(nullptr);
    downloadButton.setLookAndFeel(nullptr);
  }

  void resized() override
  {
    auto bounds = getLocalBounds().reduced(24, 20);
    bounds.removeFromTop(36);
    bounds.removeFromTop(40);
    releaseNotesEditor.setBounds(bounds.removeFromTop(231));
    styleUpdateLogScrollBars(releaseNotesEditor);

    auto buttonRow = getLocalBounds().removeFromBottom(46);
    const int buttonY = buttonRow.getY() + 5;
    const int buttonH = 26;
    const int gap = 12;
    const int cancelW = 150;
    const int skipW = 150;
    const int downloadW = 150;
    const int totalW = cancelW + skipW + downloadW + gap * 2;
    int x = (getWidth() - totalW) / 2;

    downloadButton.setBounds(x, buttonY, downloadW, buttonH);
    x += downloadW + gap;
    cancelButton.setBounds(x, buttonY, cancelW, buttonH);
    x += cancelW + gap;
    skipButton.setBounds(x, buttonY, skipW, buttonH);
  }

  void paint(juce::Graphics &g) override
  {
    auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xFF333333u));
    g.fillRoundedRectangle(bounds, 7.0f);

    g.setColour(juce::Colour(0xFFEFEFEFu));
    g.setFont(AppFont::getFont(16.0f));
    g.drawText(TR("update.title"), 24, 24, getWidth() - 48, 24,
               juce::Justification::centred, false);

    g.setFont(juce::Font(juce::FontOptions(updateSubtitleFontSize)).boldened());
    juce::ignoreUnused(latest, current);
    g.drawFittedText(TR("update.message"),
                     24, 54, getWidth() - 48, 34,
                     juce::Justification::centred, 2);
  }

  std::function<void()> onCancel;
  std::function<void()> onSkip;
  std::function<void()> onDownload;

  juce::TextButton cancelButton;
  juce::TextButton skipButton;
  juce::TextButton downloadButton;

private:
  juce::String latest;
  juce::String current;
  juce::TextEditor releaseNotesEditor;
};

class UpdateAvailableDialog : public juce::DialogWindow
{
public:
  UpdateAvailableDialog(juce::Component *parent, juce::Component *fallback,
                        const juce::String &latestVersion,
                        const juce::String &releaseNotes,
                        std::function<void()> onSkipVersion,
                        std::function<void()> onDownloadUpdate)
      : juce::DialogWindow(TR("update.title"), APP_COLOR_BACKGROUND, true),
        preFocus(juce::Component::getCurrentlyFocusedComponent()),
        fallbackFocus(fallback),
        skipCallback(std::move(onSkipVersion)),
        downloadCallback(std::move(onDownloadUpdate))
  {
    setWantsKeyboardFocus(false);
    setOpaque(false);
    setUsingNativeTitleBar(false);
    setTitleBarHeight(0);
    setResizable(false, false);
    setTitleBarButtonsRequired(0, false);

    auto *content = new UpdateAvailableContent(latestVersion,
                                               getCurrentApplicationVersion(),
                                               releaseNotes);
    content->setTitle(TR("update.title") + ": " + TR("update.message"));
    content->onCancel = [this] { closeButtonPressed(); };
    content->onSkip = [this]
    {
      if (skipCallback)
        skipCallback();
      closeButtonPressed();
    };
    content->onDownload = [this]
    {
      if (downloadCallback)
        downloadCallback();
      closeButtonPressed();
    };
    content->cancelButton.onClick = content->onCancel;
    content->skipButton.onClick = content->onSkip;
    content->downloadButton.onClick = content->onDownload;

    setContentOwned(content, true);
    setSize(550, 386);

    if (parent != nullptr)
      centreAroundComponent(parent, getWidth(), getHeight());
    else
      centreWithSize(getWidth(), getHeight());

    auto safeContent = juce::Component::SafePointer<UpdateAvailableContent>(content);
    juce::MessageManager::callAsync([safeContent]
    {
      if (auto *c = safeContent.getComponent())
        if (c->isShowing())
          c->downloadButton.grabKeyboardFocus();
    });
  }

  ~UpdateAvailableDialog() override
  {
    restoreDialogFocus(preFocus.getComponent(), fallbackFocus.getComponent());
  }

  void closeButtonPressed() override
  {
    exitModalState(0);
  }

  void paint(juce::Graphics &g) override
  {
    juce::ignoreUnused(g);
  }

private:
  juce::Component::SafePointer<juce::Component> preFocus;
  juce::Component::SafePointer<juce::Component> fallbackFocus;
  std::function<void()> skipCallback;
  std::function<void()> downloadCallback;
};

// Keep the editor's dark styling while drawing its scrollbar like the side panel.
class AboutLookAndFeel : public DarkLookAndFeel
{
public:
  void drawScrollbar(juce::Graphics &g, juce::ScrollBar &scrollBar,
                     int x, int y, int width, int height, bool isVertical,
                     int thumbStart, int thumbSize, bool isMouseOver,
                     bool isMouseDown) override
  {
    g.fillAll(APP_COLOR_SCROLLBAR_TRACK);
    juce::LookAndFeel_V4::drawScrollbar(g, scrollBar, x, y, width, height,
                                      isVertical, thumbStart, thumbSize,
                                      isMouseOver, isMouseDown);
  }
};

void styleAboutScrollBars(juce::Component &component)
{
  if (auto *scrollBar = dynamic_cast<juce::ScrollBar *>(&component))
    styleCanvasScrollBar(*scrollBar);

  for (int i = 0; i < component.getNumChildComponents(); ++i)
    if (auto *child = component.getChildComponent(i))
      styleAboutScrollBars(*child);
}

class AboutContent : public juce::Component
{
public:
  AboutContent()
      : closeButton(TR("dialog.close"))
  {
    setWantsKeyboardFocus(false);
    setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
    noticesEditor.setMultiLine(true);
    noticesEditor.setReadOnly(true);
    noticesEditor.setScrollbarsShown(true);
    noticesEditor.setScrollBarThickness(APP_SCROLLBAR_THICKNESS);
    // Keep the caret visible so NVDA can read license text line by line.
    noticesEditor.setCaretVisible(true);
    noticesEditor.setTitle(TR("command.about.desp"));
    noticesEditor.setPopupMenuEnabled(false);
    noticesEditor.setText(
        juce::String::fromUTF8(BinaryData::THIRD_PARTY_NOTICES_txt,
                               BinaryData::THIRD_PARTY_NOTICES_txtSize),
        juce::dontSendNotification);
    noticesEditor.applyFontToAllText(AppFont::getFont(aboutNoticesFontSize));
    noticesEditor.setColour(juce::TextEditor::backgroundColourId,
                            juce::Colour(0xFF191717u));
    noticesEditor.setColour(juce::TextEditor::textColourId,
                            APP_COLOR_TEXT_PRIMARY);
    noticesEditor.setColour(juce::TextEditor::outlineColourId,
                            juce::Colours::transparentBlack);
    noticesEditor.setColour(juce::TextEditor::focusedOutlineColourId,
                            juce::Colours::transparentBlack);
    noticesEditor.setColour(juce::TextEditor::shadowColourId,
                            juce::Colours::transparentBlack);
    noticesEditor.setColour(juce::ScrollBar::backgroundColourId,
                            APP_COLOR_SCROLLBAR_TRACK);
    noticesEditor.setColour(juce::ScrollBar::trackColourId,
                            APP_COLOR_SCROLLBAR_TRACK);
    noticesEditor.setColour(juce::ScrollBar::thumbColourId,
                            APP_COLOR_SCROLLBAR_THUMB);
    noticesEditor.setLookAndFeel(&lookAndFeel);
    styleAboutScrollBars(noticesEditor);
    addAndMakeVisible(noticesEditor);

    styleUpdateButton(closeButton);
    addAndMakeVisible(closeButton);

    setSize(550, 386);
  }

  ~AboutContent() override
  {
    noticesEditor.setLookAndFeel(nullptr);
    closeButton.setLookAndFeel(nullptr);
  }

  void resized() override
  {
    auto bounds = getLocalBounds().reduced(24, 20);
    noticesEditor.setBounds(bounds.removeFromTop(311));
    styleAboutScrollBars(noticesEditor);

    auto buttonRow = getLocalBounds().removeFromBottom(46);
    const int buttonW = 150;
    const int buttonH = 26;
    closeButton.setBounds((getWidth() - buttonW) / 2, buttonRow.getY() + 5,
                          buttonW, buttonH);
  }

  void paint(juce::Graphics &g) override
  {
    auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xFF333333u));
    g.fillRoundedRectangle(bounds, 7.0f);
  }

  std::function<void()> onClose;
  juce::TextButton closeButton;

private:
  AboutLookAndFeel lookAndFeel;
  juce::TextEditor noticesEditor;
};

class AboutDialog : public juce::DialogWindow
{
public:
  AboutDialog(juce::Component *parent, juce::Component *fallback)
      : juce::DialogWindow(TR("command.about"), APP_COLOR_BACKGROUND, true),
        preFocus(juce::Component::getCurrentlyFocusedComponent()),
        fallbackFocus(fallback)
  {
    setWantsKeyboardFocus(false);
    setOpaque(false);
    setUsingNativeTitleBar(false);
    setTitleBarHeight(0);
    setResizable(false, false);
    setTitleBarButtonsRequired(0, false);

    auto *content = new AboutContent();
    content->setTitle(TR("command.about"));
    content->onClose = [this] { closeButtonPressed(); };
    content->closeButton.onClick = content->onClose;

    setContentOwned(content, true);
    setSize(550, 386);

    if (parent != nullptr)
      centreAroundComponent(parent, getWidth(), getHeight());
    else
      centreWithSize(getWidth(), getHeight());

    auto safeContent = juce::Component::SafePointer<AboutContent>(content);
    juce::MessageManager::callAsync([safeContent]
    {
      if (auto *c = safeContent.getComponent())
        if (c->isShowing())
          c->closeButton.grabKeyboardFocus();
    });
  }

  ~AboutDialog() override
  {
    restoreDialogFocus(preFocus.getComponent(), fallbackFocus.getComponent());
  }

  void closeButtonPressed() override
  {
    exitModalState(0);
  }

  void paint(juce::Graphics &g) override
  {
    juce::ignoreUnused(g);
  }

private:
  juce::Component::SafePointer<juce::Component> preFocus;
  juce::Component::SafePointer<juce::Component> fallbackFocus;
};
} // namespace

namespace
{
// UI brightness is drawn as a translucent overlay on top of the window rather
// than with a per-pixel juce::ImageEffectFilter. A component effect makes JUCE
// re-render the entire window into an offscreen image on every repaint, no
// matter how small the dirty area, and with the Direct2D renderer the image
// also round-trips through the GPU. That cost grew with window size (issue
// #20). The old filter also had no visible result on Windows, because its
// edited pixels were only flushed back to the GPU after being drawn.
//
// The overlay is painted in paintOverChildren(), clipped to the dirty area, so
// it costs one fill per repaint.
//  - Darker: black at alpha (1 - f) gives exactly c * f.
//  - Brighter: JUCE has no multiply/additive blend, so white at alpha a gives
//    c + a * (1 - c). a is chosen so the app background brightens by exactly
//    f; lighter colours lift slightly less than a true multiply would.
juce::Colour getUiBrightnessOverlayColour(float factor)
{
  if (factor < 1.0f)
    return juce::Colours::black.withAlpha(juce::jlimit(0.0f, 1.0f, 1.0f - factor));

  const float base = APP_COLOR_BACKGROUND.getBrightness();
  if (base >= 1.0f)
    return juce::Colours::transparentBlack;

  const float target = juce::jmin(1.0f, base * factor);
  return juce::Colours::white.withAlpha(
      juce::jlimit(0.0f, 1.0f, (target - base) / (1.0f - base)));
}
} // namespace

MainComponent::MainComponent(bool enableAudioDevice)
    : enableAudioDeviceFlag(enableAudioDevice), pianoRollView(pianoRoll)
{
  pianoRollView.setOverviewFollowsProject(!enableAudioDevice);
  OnnxRuntimeLoader::ensureLoadedFromLocalDirectory();

  juce::String onnxRuntimeError;
  if (!OnnxRuntime::initialise(&onnxRuntimeError))
  {
    DBG("PitchNet: failed to initialise ONNX Runtime: " + onnxRuntimeError);

    // Once per process, after the window is up: every plug-in instance and
    // every reopened editor gets here.
    static bool reported = false;
    if (!std::exchange(reported, true))
      juce::MessageManager::callAsync([onnxRuntimeError] {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon, "PitchNet cannot analyse audio",
            "PitchNet's analysis and AI Resynthesis are unavailable because "
            "ONNX Runtime did not load.\n\n" + onnxRuntimeError);
      });
  }

  LOG("MainComponent: constructor start");
  setSize(WindowSizing::kDefaultWidth, WindowSizing::kDefaultHeight);
  setOpaque(true); // Required for native title bar

  tooltipWindow = getEditorTooltipWindow();

  LOG("MainComponent: creating core components...");
  // Initialize components
  if (enableAudioDeviceFlag)
  {
    ownedEditorController = std::make_unique<EditorController>(true);
    editorController = ownedEditorController.get();
    editorController->setPolyphonicAnalysisEnabled(true);
    // A polyphonic take's notes show as soon as they are found; its masks
    // follow in the background (restorePolyphonicTake after each analysis).
    editorController->setDeferPolyphonicMasks(true);
    if (auto *project = editorController->getProject())
      project->setTimelineDisplayMode(TimelineDisplayMode::Time);

  }
  juce::Component::SafePointer<MainComponent> safeThis(this);
  resampledLoopAudition = std::make_unique<ResampledLoopAudition>(
      [safeThis](juce::AudioBuffer<float> preview) mutable
      {
        if (!safeThis || preview.getNumSamples() == 0 ||
            !safeThis->noteDragAuditionActive)
          return;
        double auditionSampleRate = SAMPLE_RATE;
        if (auto *project = safeThis->getProject())
          auditionSampleRate = project->getAudioData().sampleRate > 0
              ? static_cast<double>(project->getAudioData().sampleRate)
              : auditionSampleRate;
        if (safeThis->isPluginMode())
        {
          // Start the host/ARA preview using the established transport path.
          // The callback below then replaces that path's source with the
          // resampled audition buffer.
          if (!safeThis->noteDragAuditionBackendPreviewStarted)
          {
            if (auto *project = safeThis->getProject(); project &&
                safeThis->onRequestBackendPreview)
            {
              safeThis->onRequestBackendPreview(
                  *project, safeThis->noteDragAuditionStartFrame,
                  safeThis->noteDragAuditionEndFrame);
            }
            safeThis->noteDragAuditionBackendPreviewStarted = true;
          }
          if (safeThis->onRequestDragAudition)
            safeThis->onRequestDragAudition(preview, auditionSampleRate, true);
          return;
        }
        if (auto *engine = safeThis->editorController->getAudioEngine())
        {
          engine->beginAuditionLoop(preview, auditionSampleRate);
        }
      });
  if (!isPluginMode())
  {
    ownedUndoManager = std::make_unique<PitchUndoManager>(100);
    undoManager = ownedUndoManager.get();
  }
  commandManager = std::make_unique<juce::ApplicationCommandManager>();
  if (undoManager)
  {
    undoManager->onHistoryChanged = [this]()
    {
      if (commandManager)
        commandManager->commandStatusChanged();
      toolbar.setUndoRedoEnabled(undoManager && undoManager->canUndo(),
                                 undoManager && undoManager->canRedo());
    };
  }

  // Initialize new modular components
  fileManager = std::make_unique<AudioFileManager>();
  settingsManager = std::make_unique<SettingsManager>();
  if (!isPluginMode())
    menuHandler = std::make_unique<MenuHandler>();

  LOG("MainComponent: loading ONNX models...");
  if (editorController)
  {
    editorController->setPitchDetectorType(
        settingsManager->getPitchDetectorType());
    editorController->setSynthesisEngineType(
        settingsManager->getSynthesisEngineType());
    editorController->setDeviceConfig(settingsManager->getDevice(),
                                      settingsManager->getGPUDeviceId());
    editorController->onSynthesisEngineFallback =
        [safeThis = juce::Component::SafePointer<MainComponent>(this)](
            SynthesisEngineType type)
    {
      if (safeThis != nullptr)
        safeThis->parameterPanel.setSynthesisEngine(type);
    };
    editorController->reloadInferenceModels(false);
  }

  LOG("MainComponent: wiring up components...");
  recentFiles = settingsManager->getRecentFiles();
  if (menuHandler)
  {
    menuHandler->setUndoManager(undoManager);
    menuHandler->setCommandManager(commandManager.get());
    menuHandler->setPluginMode(false);
    refreshRecentFilesMenu();
    menuHandler->setOnRecentFileSelected(
        [this](const juce::File &file)
        { openRecentFile(file); });
  }
  settingsManager->setVocoder(editorController ? editorController->getVocoder()
                                               : nullptr);

  // Load vocoder settings
  settingsManager->applySettings();

  LOG("MainComponent: initializing audio device...");
  // Initialize audio (standalone app only)
  if (auto *audioEngine = editorController
                              ? editorController->getAudioEngine()
                              : nullptr)
    audioEngine->initializeAudio(
        settingsManager->getAudioDeviceState(),
        settingsManager->getFollowSystemAudioOutput());
  LOG("MainComponent: audio initialized");

  LOG("MainComponent: setting up callbacks...");

  // Initialize view state from settings
  pianoRollView.setOverviewVisible(settingsManager->getOverviewVisible());
  pianoRollView.onOverviewVisibilityChanged = [this](bool visible)
  {
    if (auto *project = getProject())
      project->thumbnailVisible = visible;
    settingsManager->setOverviewVisible(visible);
    settingsManager->saveConfig();
  };
  toolbar.onTrackViewModeChanged = [this](bool track)
  {
    pianoRollView.setTrackViewMode(track);
    toolbar.setTrackViewMode(track);
    settingsManager->setTrackViewMode(track);
    settingsManager->saveConfig();
    if (onTrackViewModeChanged)
      onTrackViewModeChanged(track);
  };
  pianoRoll.setShowDeltaPitch(settingsManager->getShowDeltaPitch());
  pianoRoll.setShowBasePitch(settingsManager->getShowBasePitch());
  pianoRoll.setShowSegmentsDebug(
      settingsManager->getShowSegmentsDebug());
  pianoRoll.setShowGameValuesDebug(
      settingsManager->getShowGameValuesDebug());
  pianoRoll.setShowNoteFramesDebug(
      settingsManager->getShowNoteFramesDebug());
  pianoRoll.setShowUvInterpolationDebug(
      settingsManager->getShowUvInterpolationDebug());
  pianoRoll.setShowActualF0Debug(
      settingsManager->getShowActualF0Debug());
  pianoRoll.setShowCleanedF0Debug(
      settingsManager->getShowCleanedF0Debug());
  pianoRoll.setShowVocoderF0Debug(
      settingsManager->getShowVocoderF0Debug());
  pianoRollView.setShowSegmentsDebug(
      settingsManager->getShowSegmentsDebug());
  dragAuditionEnabled = settingsManager->getLiveAuditionEnabled();
  toolbar.setAuditionEnabled(dragAuditionEnabled);
  toolbar.setFollowPlayback(settingsManager->getFollowPlayback());
  if (!isPluginMode())
  {
    pianoRollView.enableAiAccess([this](bool allow) { setAiAccessAllowed(allow); });
    if (settingsManager->getAiAccessAllowed())
      pianoRollView.setAiAccessAllowed(openAiConnection());
  }
  else if (settingsManager->getAiAccessAllowed())
    openAiConnection(); // switched on and off in the standalone app
  pianoRollView.onAutoZoomRequested = [this]()
  {
    if (auto *project = getProject())
      fitAnalyzedPitchRangeToView(*project);
  };

  // Add child components - standalone uses menus; plugin instances do not.
#if JUCE_MAC
#else
  if (!isPluginMode() && menuHandler)
  {
    menuHandler->setOnMenuOpening([this](const juce::String& menuName) {
      menuBarLookAndFeel.setActiveMenuTitle(menuName);
    });
    menuHandler->setOnMenuBarActivated([this](bool isActive) {
      if (isActive)
        return;

      menuBarLookAndFeel.setSelectFirstItemOnOpen(false);
      menuBarLookAndFeel.setActiveMenuTitle({});
      auto restoreTarget = preMenuFocusComponent;
      preMenuFocusComponent = nullptr;
      if (!AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
        return;

      juce::Component::SafePointer<MainComponent> safeThis(this);
      // Wait until the popup window is torn down.
      juce::Timer::callAfterDelay(50, [safeThis, restoreTarget]() {
        if (safeThis == nullptr ||
            !AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() ||
            !juce::Process::isForegroundProcess() ||
            safeThis->isCurrentlyBlockedByAnotherModalComponent() ||
            juce::Component::getNumCurrentlyModalComponents() > 0 ||
            safeThis->fileChooser != nullptr || QuantizePitchDialog::isPopupOpen() ||
            safeThis->progressPopup.isVisible())
          return;

        auto *peer = safeThis->getPeer();
        if (peer == nullptr || !peer->isFocused())
          return;

        if ((safeThis->settingsOverlay != nullptr && safeThis->settingsOverlay->isVisible()) ||
            (safeThis->shortcutsOverlay != nullptr && safeThis->shortcutsOverlay->isVisible()))
          return;

        auto *target = restoreTarget.getComponent();
        if (target == nullptr || !target->isShowing() || !target->isEnabled() ||
            target == &safeThis->menuBar || safeThis->menuBar.isParentOf(target))
          target = safeThis->pianoRoll.isShowing() ? &safeThis->pianoRoll : nullptr;
        if (target == nullptr)
          return;

        auto *current = juce::Component::getCurrentlyFocusedComponent();
        if (current != nullptr && current != target && current != safeThis.getComponent() &&
            current != safeThis->getTopLevelComponent() && current != &safeThis->menuBar &&
            !safeThis->menuBar.isParentOf(current))
          return;

        if (target->hasKeyboardFocus(false))
        {
          if (auto *handler = target->getAccessibilityHandler())
          {
            handler->giveAwayFocus();
            handler->grabFocus();
          }
        }
        else
        {
          target->grabKeyboardFocus();
          if (auto *handler = target->getAccessibilityHandler(); handler != nullptr && !handler->hasFocus(false))
            handler->grabFocus();
        }
      });
    });
    menuBar.setModel(menuHandler.get());
    menuBar.setLookAndFeel(&menuBarLookAndFeel);
    menuBar.onOpening = [this] { menuBarLookAndFeel.setSelectFirstItemOnOpen(true); };
    menuBar.onEscape = [this] { pianoRoll.grabKeyboardFocus(); };
    addAndMakeVisible(menuBar);
  }
#endif
  addAndMakeVisible(toolbar);
  addAndMakeVisible(workspace);
  addChildComponent(progressBackdrop);
  addChildComponent(progressPopup);

  // Setup workspace with stacked piano roll + overview cards
  workspace.setMainContent(&pianoRollView);
  workspace.getMainCard().setBackgroundColour(juce::Colours::transparentBlack);
  workspace.getMainCard().setBorderColour(juce::Colours::transparentBlack);

  // Add parameter panel to workspace.
  workspace.addPanel("parameters", TR("panel.parameters"), &parameterPanel,
                     false);

  // Left side panel (slides in from the left, same width as the right panel).
  workspace.setLeftPanelContent("tracks", TR("panel.tracks"), &trackListPanel);
  trackListPanel.onPreferredHeightChanged = [this]()
  {
    workspace.refreshLeftPanelContentHeight();
  };
  trackListPanel.setUseDawTrackColour(settingsManager->getUseDawTrackColour());
  trackListPanel.onUseDawTrackColourChanged = [this](bool use)
  {
    settingsManager->setUseDawTrackColour(use);
    settingsManager->saveConfig();
    // Pinned notes are outlined in the track colour; redraw them.
    if (onTrackColourModeChanged)
      onTrackColourModeChanged();
  };

  // Configure toolbar for plugin mode
  if (isPluginMode())
    toolbar.setPluginMode(true);
  toolbar.setTransportEnabled(isPluginMode());

  // Set undo manager for piano roll
  pianoRoll.setUndoManager(undoManager);
  parameterPanel.setUndoManager(undoManager);
  parameterPanel.setPluginMode(isPluginMode());
  parameterPanel.setUiBrightness(settingsManager->getUiBrightnessPercent());
  applyUiBrightness(settingsManager->getUiBrightnessPercent());
  const bool showBreathsAndSibilance = settingsManager->getShowBreathsAndSibilance();
  parameterPanel.setNoiseVisibility(showBreathsAndSibilance);
  pianoRoll.setNoiseVisibility(showBreathsAndSibilance);
  parameterPanel.setChordTrackVisibility(settingsManager->getShowChordTrack());
  pianoRoll.setChordTrackEnabled(settingsManager->getShowChordTrack());
  // In a host, chords come only from its chord track (ARA): none, no lane.
  pianoRoll.setChordTrackHostOnly(isPluginMode());
  parameterPanel.onProjectBound = [this](Project* project)
  {
    toolbar.setProject(project);
    // Note assignment is for polyphonic takes only; a take reassigned and
    // then left (another ARA clip shown) has its masks rebuilt when it is back.
    if (polyphonicAssignmentMode && (project == nullptr || !project->isPolyphonic()))
      setPolyphonicAssignmentMode(false, false);
    syncNoteAssignmentSlider();
    rebuildPolyphonicAssignment();
    // Live Audition follows the kind of take: on by default for polyphonic.
    if (settingsManager)
    {
      dragAuditionEnabled = project != nullptr && project->isPolyphonic()
                                ? settingsManager->getLiveAuditionPolyphonicEnabled()
                                : settingsManager->getLiveAuditionEnabled();
      toolbar.setAuditionEnabled(dragAuditionEnabled);
    }
    if (isPluginMode())
      applyEffectiveHostTimelineState();
  };
  // The Regions card changes the panel's natural height when it appears, and
  // that height is what the side panel scrolls against.
  parameterPanel.onPreferredHeightChanged = [this]()
  {
    workspace.refreshPanelContentHeight("parameters");
  };
  parameterPanel.onUiBrightnessChanged = [this](double brightnessPercent)
  {
    settingsManager->setUiBrightnessPercent(brightnessPercent);
    applyUiBrightness(brightnessPercent);
  };
  parameterPanel.onNoiseVisibilityChanged = [this](bool show)
  {
    settingsManager->setNoiseVisibility(show);
    pianoRoll.setNoiseVisibility(show);
    settingsManager->saveConfig();
  };
  parameterPanel.onChordTrackVisibilityChanged = [this](bool show)
  {
    settingsManager->setChordTrackVisibility(show);
    pianoRoll.setChordTrackEnabled(show);
    settingsManager->saveConfig();
  };
  parameterPanel.onShortcutsClicked = [this] { showNavigationShortcuts(); };
  parameterPanel.onCreateMidiDragFile = [this]() { return createMidiDragFile(); };
  parameterPanel.onExportMidiClicked = [this]() { exportMidiFile(); };
  parameterPanel.onOpenMidiReference = [this] { openMidiReference(); };
  parameterPanel.onMidiReferenceChanged = [this](const auto& notes, bool visible)
  { pianoRoll.setMidiReferenceNotes(notes, visible); };
  parameterPanel.onMidiReferenceEdited = [this] { notifyProjectDataChanged(); };
  parameterPanel.onLanguageChanged = [this](const juce::String &languageCode)
  {
    // The panel has already switched the language; this only records it.
    if (settingsManager == nullptr)
      return;
    settingsManager->setLanguage(languageCode);
    settingsManager->saveConfig();
  };
  parameterPanel.setSynthesisEngine(settingsManager->getSynthesisEngineType());
  parameterPanel.onSynthesisEngineChanged = [this](SynthesisEngineType type)
  {
    settingsManager->setSynthesisEngineType(type);
    settingsManager->saveConfig();
    if (editorController)
      editorController->setSynthesisEngineType(type);
  };
  parameterPanel.setAiResynthesisAvailable(GpuDeviceList::hasGpuInference());
  refreshRenderDeviceOptions();
  parameterPanel.onAnalysisModeChangeRequested = [this](const AnalysisModeState &next)
  {
    requestAnalysisModeChange(next);
  };
  parameterPanel.onRenderDeviceChanged = [this](int deviceId)
  {
    if (settingsManager == nullptr)
      return;

    // Same rule the Settings dialog enforces: swapping the device out from
    // under a running inference is what the guard is there to prevent. Put the
    // button back on the device still in use.
    if (isInferenceBusy())
    {
      refreshRenderDeviceOptions();
      return;
    }

#if __APPLE__
    // On macOS the row picks the Core ML vocoder's compute units instead of a
    // GPU adapter; applySettings() reloads the vocoder when it changed.
    settingsManager->setAppleComputeMode(
        static_cast<Vocoder::AppleComputeMode>(juce::jlimit(0, 3, deviceId)));
    settingsManager->saveConfig();
    settingsManager->applySettings();
#else
    settingsManager->setGPUDeviceId(deviceId);
    settingsManager->saveConfig();
    settingsManager->applySettings();
    reloadInferenceModels(true);

    // The Settings dialog, if it has been opened, is showing the old device.
    if (settingsOverlay != nullptr &&
        settingsOverlay->getSettingsComponent() != nullptr)
      settingsOverlay->getSettingsComponent()->loadSettings();
#endif
  };

  // Setup toolbar callbacks
  toolbar.onPlay = [this]()
  { play(); };
  toolbar.onPause = [this]()
  { togglePlayback(); };
  toolbar.onStop = [this]()
  { stop(); };
  toolbar.onZoomChanged = [this](float pps)
  { onZoomChanged(pps); };
  pianoRoll.onEditModeRequested = [this](EditMode mode)
  { setEditMode(mode); };
  toolbar.onEditModeChanged = [this](EditMode mode)
  { setEditMode(mode); };
  toolbar.setScaleSpeechHint([this]
  {
    const auto *a11y = pianoRoll.getAccessibilityController();
    return a11y != nullptr ? a11y->getScaleHint() : juce::String();
  });
  toolbar.onScaleRootChanged = [this](int)
  {
    pianoRoll.refreshScaleFromProject();
    parameterPanel.updateGlobalSliders();
    notifyProjectDataChanged();
  };
  toolbar.onScaleRootPreviewChanged = [this](std::optional<int> rootNote)
  {
    pianoRoll.setScaleRootPreview(rootNote);
  };
  toolbar.onScaleModeChanged = [this](ScaleMode)
  {
    pianoRoll.refreshScaleFromProject();
    parameterPanel.updateGlobalSliders();
    notifyProjectDataChanged();
  };
  toolbar.onScaleModePreviewChanged =
      [this](std::optional<ScaleMode> mode)
  {
    pianoRoll.setScaleModePreview(mode);
  };
  toolbar.onToggleLoop = [this](bool enabled)
  {
    if (auto *project = getProject())
    {
      project->setLoopEnabled(enabled);
      const auto &range = project->getLoopRange();
      const bool hasValidRange = range.endSeconds > range.startSeconds;
      toolbar.setLoopEnabled(enabled);
      pianoRoll.repaint();

      if (isPluginMode() && onRequestHostLoopRange)
        onRequestHostLoopRange(pianoRoll.projectToTimeline(range.startSeconds),
                               pianoRoll.projectToTimeline(range.endSeconds),
                               range.enabled, hasValidRange);

      if (auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr)
      {
        if (hasValidRange)
          audioEngine->setLoopRange(range.startSeconds, range.endSeconds);
        audioEngine->setLoopEnabled(range.enabled);
      }
    }
    else
    {
      toolbar.setLoopEnabled(false);
      pianoRoll.repaint();
    }
  };
  toolbar.onToggleParameters = [this](bool visible)
  {
    const bool manageFocus = AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive();
    if (manageFocus && !visible && parameterPanel.hasKeyboardFocus(true))
      pianoRoll.grabKeyboardFocus();

    workspace.showPanel("parameters", visible);
    if (!manageFocus || !visible)
      return;
    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    juce::MessageManager::callAsync([safeThis]
    {
      if (!AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
        return;

      if (auto *self = safeThis.getComponent())
        if (self->workspace.isPanelVisible("parameters"))
          self->parameterPanel.focusFirstControl();
    });
  };
  toolbar.onToggleLeftPanel = [this](bool visible)
  {
    workspace.showLeftPanel(visible);
    if (!AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
      return;
    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    juce::MessageManager::callAsync([safeThis, visible]
    {
      auto *self = safeThis.getComponent();
      if (self == nullptr)
        return;
      if (visible)
        self->trackListPanel.grabKeyboardFocus();
      else if (self->trackListPanel.hasKeyboardFocus(true))
        self->pianoRoll.grabKeyboardFocus();
    });
  };
  pianoRoll.onUndoRequested = [this]() { undo(); };
  pianoRoll.onRedoRequested = [this]() { redo(); };
  toolbar.onUndo = [this]() { undo(); };
  toolbar.onRedo = [this]() { redo(); };
  toolbar.onToggleRecord = [this](bool armed) {
    if (onRecordArmChanged)
      onRecordArmChanged(armed);
  };
  toolbar.onToggleAudition = [this](bool enabled)
  {
    dragAuditionEnabled = enabled;
    if (settingsManager)
    {
      // Stored for the kind of take shown: each keeps its own on/off.
      if (auto *project = getProject(); project != nullptr && project->isPolyphonic())
        settingsManager->setLiveAuditionPolyphonicEnabled(enabled);
      else
        settingsManager->setLiveAuditionEnabled(enabled);
      settingsManager->saveConfig();
    }
    if (!dragAuditionEnabled)
      finishDraggedNoteAudition();
  };
  toolbar.onFollowPlaybackChanged = [this](bool follow)
  {
    if (settingsManager)
    {
      settingsManager->setFollowPlayback(follow);
      settingsManager->saveConfig();
    }
  };
  toolbar.onCorrectPitchCenter = [this]
  {
    pianoRollView.showPitchCenterPopup();
  };
  toolbar.onNoteAssignmentModeChanged = [this](bool enabled)
  {
    setPolyphonicAssignmentMode(enabled);
  };
  {
    // The note assignment slider: the bracket shows candidates, the ball
    // decides which possible notes are notes (previewed while dragged,
    // committed as one step when let go).
    auto &slider = toolbar.getNoteAssignmentSlider();
    pianoRoll.getPolyphonicLayer().setCandidateThreshold(slider.getBracket());
    slider.onBracketChanged = [this](float probability)
    {
      pianoRoll.getPolyphonicLayer().setCandidateThreshold(probability);
      pianoRoll.repaint();
    };
    slider.onBallDragging = [this](float probability)
    {
      if (!pianoRoll.isPolyphonicActive() || !polyphonicAssignmentMode)
        return;
      pianoRoll.getPolyphonicLayer().setThresholdPreview(probability);
      pianoRoll.repaint();
    };
    slider.onBallChanged = [this](float probability)
    {
      auto &layer = pianoRoll.getPolyphonicLayer();
      if (!pianoRoll.isPolyphonicActive() || !polyphonicAssignmentMode)
      {
        layer.setThresholdPreview(std::nullopt);
        return;
      }
      layer.commitThreshold(probability);
      pianoRoll.repaint();
      syncNoteAssignmentSlider(); // also when nothing changed
    };
  }
  pianoRoll.onPolyphonicAssignmentChanged = [this]()
  {
    if (auto *project = getProject())
      if (const auto pending = project->getPendingPolyphonicRestore())
      {
        assignmentRestores.erase(
            std::remove_if(assignmentRestores.begin(), assignmentRestores.end(),
                           [](const auto &weak) { return weak.expired(); }),
            assignmentRestores.end());
        assignmentRestores.push_back(pending);
      }
    pianoRollView.refreshOverview();
    syncNoteAssignmentSlider(); // undo / redo put the ball back
    notifyProjectDataChanged(); // the plug-in's state keeps the new notes
    rebuildPolyphonicAssignment();
  };
  toolbar.setUndoRedoEnabled(undoManager && undoManager->canUndo(),
                             undoManager && undoManager->canRedo());

  // Removed onRender callback - Melodyne-style: edits automatically trigger
  // real-time processing

  // Setup piano roll callbacks
  pianoRoll.onInactiveRegionClicked = [this](const juce::String &regionKey)
  {
    if (!onRegionActivationRequested)
      return;
    const bool wasFromCanvas = regionActivationFromCanvas;
    regionActivationFromCanvas = true;
    onRegionActivationRequested(regionKey);
    regionActivationFromCanvas = wasFromCanvas;
  };
  pianoRoll.onSeek = [this](double time)
  { seek(time); };
  if (auto *acc = pianoRoll.getAccessibilityController())
  {
    acc->onRequestSeek = [this](double time) { seek(time); };
    acc->onRequestPitchMacroPopup = [this]() { pianoRollView.showPitchCenterPopup(); };
    acc->onCycleLandmarkFocus = [this](bool reverse) { cycleLandmarkFocus(reverse); };
  }
  pianoRoll.onCanvasEmptyDoubleClick = [this](double time)
  {
    seek(time);
    if (isPlaying)
      pause();
    else
      play();
  };
  pianoRoll.onPreviewRegionRequested = [this](int startFrame, int endFrame)
  { previewNoteRegion(startFrame, endFrame); };
  pianoRoll.onNoteSelected = [this](Note *note)
  { onNoteSelected(note); };
  pianoRoll.onPitchEdited = [this]()
  { onPitchEdited(); };
  pianoRoll.onAmplitudeEdited = [this]()
  {
    if (auto* project = getProject())
    {
      if (!isPluginMode() && editorController)
        if (auto* engine = editorController->getAudioEngine())
          engine->loadWaveform(project->getPlaybackBuffer(),
                               project->getAudioData().sampleRate, true);
      onPitchEdited();
      notifyProjectDataChanged();
    }
  };
  pianoRoll.onHistoryActionApplied = [this](bool requiresResynthesis)
  { afterHistoryChange(requiresResynthesis); };
  pianoRoll.onPitchEditFinished = [this]()
  {
    resynthesizeIncremental();
    // Melodyne-style: trigger real-time processor update in plugin mode
    notifyProjectDataChanged();
    if (isPluginMode() && onPitchEditFinished)
      onPitchEditFinished();
  };
  pianoRoll.onPitchPreviewRenderRequested = [this]()
  {
    resynthesizeIncremental();
  };
  pianoRoll.onPitchEditCommitted = [this]()
  {
    notifyProjectDataChanged();
    if (isPluginMode() && onPitchEditFinished)
      onPitchEditFinished();
  };
  pianoRoll.onNoteDragAudition = [this](const Note &note)
  { auditionDraggedNote(note); };
  pianoRoll.onNoteDragAuditionFinished = [this]()
  { finishDraggedNoteAudition(); };
  pianoRoll.onPolyphonicDragAudition = [this](const std::vector<int> &notes)
  {
    // The toolbar's Note / Cent follow a note being dragged; the render waits
    // for the release.
    refreshPolyphonicSelectionBar();
    auditionPolyphonicNotes(notes);
  };
  pianoRoll.onPolyphonicAssignmentAudition = [this]()
  {
    auditionAssignment();
  };
  pianoRoll.onPolyphonicDragFinished = [this]()
  {
    // A render still on its way is kept for the next press (it plays only
    // while a drag is under way).
    finishDraggedNoteAudition();
  };
  pianoRoll.onPolyphonicSelectionChanged = [this]()
  {
    refreshPolyphonicSelectionBar();
    prerenderPolyphonicAudition();
  };
  {
    auto &bar = toolbar.getPolyphonicSelectionBar();
    bar.onShiftSemitones = [this](float semitones, bool fromCents)
    {
      if (!pianoRoll.isPolyphonicActive())
        return;
      pianoRoll.getPolyphonicLayer().shiftSelectionSemitones(
          semitones, fromCents ? "Detune Notes" : "Transpose Notes");
      pianoRoll.repaint();
      refreshPolyphonicSelectionBar(); // also when nothing changed
    };
    bar.onPreviewShift = [this](float semitones)
    {
      if (!pianoRoll.isPolyphonicActive())
        return;
      pianoRoll.getPolyphonicLayer().previewSelectionShift(semitones);
      pianoRoll.repaint();
    };
    bar.onPreviewLevel = [this](float gainDb)
    {
      if (!pianoRoll.isPolyphonicActive())
        return;
      pianoRoll.getPolyphonicLayer().previewSelectionGain(gainDb);
      pianoRoll.repaint();
    };
    bar.onPreviewEnd = [this]()
    {
      pianoRoll.getPolyphonicLayer().endPreview();
      pianoRoll.repaint();
    };
    bar.onLevelChanged = [this](float gainDb)
    {
      if (!pianoRoll.isPolyphonicActive())
        return;
      pianoRoll.getPolyphonicLayer().setSelectionGainDb(gainDb);
      pianoRoll.repaint();
      refreshPolyphonicSelectionBar();
    };
  }
  pianoRoll.onPianoKeyAudition = [this](int midiNote)
  { auditionPianoKey(midiNote); };
  pianoRoll.onPianoKeyAuditionFinished = [this]()
  { finishPianoKeyAudition(); };
  pianoRoll.onZoomChanged = [this](float pps)
  {
    onZoomChanged(pps);
    pianoRollView.repaintOverviewViewport();
  };
  pianoRoll.onScrollChanged = [this](double x)
  {
    juce::ignoreUnused(x);
    pianoRollView.repaintOverviewViewport();
  };
  pianoRoll.onLoopRangeChanged = [this](const LoopRange &range)
  {
    toolbar.setLoopEnabled(range.enabled);
    pianoRoll.repaint();
    if (isPluginMode() && onRequestHostLoopRange)
      onRequestHostLoopRange(pianoRoll.projectToTimeline(range.startSeconds),
                             pianoRoll.projectToTimeline(range.endSeconds),
                             range.enabled,
                             range.endSeconds > range.startSeconds);

    if (auto *audioEngine = editorController
                                ? editorController->getAudioEngine()
                                : nullptr)
    {
      audioEngine->setLoopRange(range.startSeconds, range.endSeconds);
      audioEngine->setLoopEnabled(range.enabled);
    }
  };

  // Setup parameter panel callbacks
  parameterPanel.onParameterChanged = [this]()
  {
    onPitchEdited();
    notifyProjectDataChanged();
  };
  parameterPanel.onParameterEditFinished = [this]()
  {
    resynthesizeIncremental();
    // Melodyne-style: trigger real-time processor update in plugin mode
    notifyProjectDataChanged();
    if (isPluginMode() && onPitchEditFinished)
      onPitchEditFinished();
  };
  parameterPanel.onScaleRootChanged = [this](int rootNote)
  {
    pianoRoll.setScaleRootNote(rootNote);
  };
  parameterPanel.onScaleModeChanged = [this](ScaleMode mode)
  {
    pianoRoll.setScaleMode(mode);
  };
  parameterPanel.onSnapToSemitonesChanged = [this](bool enabled)
  {
    pianoRoll.setSnapToSemitoneDrag(enabled);
  };
  parameterPanel.onDragSnapModeChanged = [this](DragSnapMode mode)
  {
    pianoRoll.setDragSnapMode(mode);
    notifyProjectDataChanged();
  };
  parameterPanel.onDoubleClickSnapModeChanged = [this] { notifyProjectDataChanged(); };
  parameterPanel.onPitchReferenceChanged = [this](int hz)
  {
    pianoRoll.setPitchReferenceHz(hz);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineDisplayModeChanged =
      [this](TimelineDisplayMode mode)
  {
    pianoRoll.setTimelineDisplayMode(mode);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineBeatSignatureChanged =
      [this](int numerator, int denominator)
  {
    pianoRoll.setTimelineBeatSignature(numerator, denominator);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineTempoChanged = [this](double bpm)
  {
    pianoRoll.setTimelineTempoBpm(bpm);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineGridDivisionChanged =
      [this](TimelineGridDivision division)
  {
    pianoRoll.setTimelineGridDivision(division);
    notifyProjectDataChanged();
  };
  parameterPanel.onTimelineDragSnapChanged = [this](bool enabled)
  {
    pianoRoll.setTimelineDragSnap(enabled);
    notifyProjectDataChanged();
  };
  parameterPanel.setProject(getProject());

  // Sync toolbar toggle with panel visibility
  toolbar.setParametersVisible(workspace.isPanelVisible("parameters"));
  workspace.onPanelVisibilityChanged = [this](const juce::String &id, bool visible)
  {
    if (id == "parameters")
      toolbar.setParametersVisible(visible);
  };
  toolbar.setLeftPanelVisible(workspace.isLeftPanelVisible());
  workspace.onLeftPanelVisibilityChanged = [this](bool visible)
  {
    toolbar.setLeftPanelVisible(visible);
  };
  workspace.onLayoutAnimationUpdated = [this]()
  {
    repaint(0, toolbar.getBottom(), getWidth(), 1);
  };

  // Setup audio engine callbacks
  if (auto *audioEngine = editorController
                              ? editorController->getAudioEngine()
                              : nullptr)
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);

    audioEngine->setPositionCallback([safeThis](double position)
                                     {
      if (safeThis == nullptr)
        return;
      // Throttle cursor updates - store position and let timer handle it
      safeThis->pendingCursorTime.store(position);
      safeThis->hasPendingCursorUpdate.store(true); });

    audioEngine->setFinishCallback([safeThis]()
                                   {
      if (safeThis == nullptr)
        return;
      safeThis->isPlaying = false;
      safeThis->toolbar.setPlaying(false);
      safeThis->pianoRoll.setPlaybackActive(false);
      // With Auto Scroll off, don't jump the view back to the start.
      safeThis->seek(0.0, safeThis->toolbar.isFollowPlayback()); });
  }

  // Set initial project
  pianoRoll.setProject(getProject());
  pianoRollView.setProject(getProject());

  // Register commands with the command manager
  accessibilityCommandsRegistered =
      AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive();
  commandManager->registerAllCommandsForTarget(this);
  pianoRoll.isKeyInputBlocked = [this]() -> bool
  {
    return isFileOperationActive();
  };
  pianoRoll.isCommandKeyMapped = [this](const juce::KeyPress &key) -> bool
  {
    if (commandManager == nullptr)
      return false;
    auto *mappings = commandManager->getKeyMappings();
    if (mappings == nullptr)
      return false;
    const auto cmdID = mappings->findCommandForKeyPress(key);
    if (cmdID == 0)
      return false;
    juce::ApplicationCommandInfo info(cmdID);
    getCommandInfo(cmdID, info);
    return (info.flags & juce::ApplicationCommandInfo::isDisabled) == 0;
  };
  commandManager->setFirstCommandTarget(this);
  applyStoredKeyMappings();

  if (menuHandler)
    menuHandler->setApplicationCommandManagerToWatch(commandManager.get());

#if JUCE_MAC
  if (!isPluginMode() && menuHandler)
  {
    macExtraAppleMenuItems = menuHandler->getMacExtraAppleMenu();
    juce::MenuBarModel::setMacMainMenu(menuHandler.get(), &macExtraAppleMenuItems);
    MacMenuIconHelper::applySettingsMenuIcon(TR("command.settings"));
  }
#endif

  // Add command manager key mappings as a KeyListener
  // This enables automatic keyboard shortcut dispatch
  addKeyListener(commandManager->getKeyMappings());
#if !JUCE_MAC
  if (!isPluginMode())
  {
    // Register after key mappings so JUCE invokes this listener first on Alt+<key>
    // (newest-first) and disarms the solo-Alt menu trigger before commands consume the key.
    // Alt is also held for mouse actions (slope handles, free drags, scrolling),
    // and letting go of it must not open a menu then. F10 and Alt+F always work.
    altMenuKeyListener.onTrigger = [this] {
      if (commandManager != nullptr &&
          AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
        commandManager->invokeDirectly(CommandIDs::openFileMenu, false);
    };
    addKeyListener(&altMenuKeyListener);
  }
#endif
  // The root container itself should not catch Tab (otherwise NVDA speaks an empty PitchNet item).
  setWantsKeyboardFocus(false);

  // Load config
  if (enableAudioDeviceFlag)
    settingsManager->loadConfig();

  LOG("MainComponent: starting timer...");
  // Start timer for UI updates
  startTimerHz(60);

  if (!isPluginMode())
    juce::Timer::callAfterDelay(800, [safeThis = juce::Component::SafePointer<MainComponent>(this)]
    {
      if (safeThis != nullptr)
        safeThis->checkForUpdatesOnLaunch();
    });

  LOG("MainComponent: constructor complete");
}

void MainComponent::checkForUpdatesOnLaunch()
{
  if (updateCheckThread.joinable())
    return;

  const auto skippedVersion = settingsManager
                                  ? settingsManager->getSkippedUpdateVersion()
                                  : juce::String();
  juce::Component::SafePointer<MainComponent> safeThis(this);

  updateRequest = std::make_unique<juce::WebInputStream>(
      juce::URL("https://sessionloops.com/api/app/getApps"), false);
  updateRequest->withConnectionTimeout(3000);

  updateCheckThread = std::thread([this, safeThis, skippedVersion]
  {
    auto updateInfo = fetchLatestUpdateInfo(*updateRequest);
    if (stoppingUpdateCheck.load() || !updateInfo.has_value())
      return;

    if (updateInfo->version == skippedVersion)
      return;

    juce::MessageManager::callAsync([safeThis,
                                     latestVersion = updateInfo->version,
                                     releaseNotes = updateInfo->releaseNotes]
    {
      if (safeThis != nullptr)
        safeThis->showUpdateAvailablePopup(latestVersion, releaseNotes);
    });
  });
}

void MainComponent::showUpdateAvailablePopup(const juce::String &latestVersion,
                                             const juce::String &releaseNotes)
{
  juce::Component::SafePointer<MainComponent> safeThis(this);
  auto *dialog = new UpdateAvailableDialog(
      this, &pianoRoll,
      latestVersion,
      releaseNotes,
      [safeThis, latestVersion]
      {
        if (safeThis != nullptr)
          safeThis->skipUpdateVersion(latestVersion);
      },
      []
      {
        juce::Process::openDocument("https://sessionloops.com/pitchnet#downloads", "");
      });

  dialog->setVisible(true);
  dialog->toFront(false);
  dialog->enterModalState(false, nullptr, true);
}

void MainComponent::showAboutPopup()
{
  auto *dialog = new AboutDialog(this, &pianoRoll);
  dialog->setVisible(true);
  dialog->toFront(false);
  dialog->enterModalState(false, nullptr, true);
}

void MainComponent::skipUpdateVersion(const juce::String &version)
{
  if (settingsManager == nullptr)
    return;

  settingsManager->setSkippedUpdateVersion(version);
  settingsManager->saveConfig();
}

void MainComponent::bindBackendController(EditorController *controller)
{
  if (!isPluginMode())
    return;

  editorController = controller;

  if (settingsManager)
  {
    settingsManager->setVocoder(editorController
                                    ? editorController->getVocoder()
                                    : nullptr);
    if (editorController)
    {
      editorController->setPitchDetectorType(
          settingsManager->getPitchDetectorType());
      editorController->setSynthesisEngineType(
          settingsManager->getSynthesisEngineType());
      editorController->setDeviceConfig(settingsManager->getDevice(),
                                        settingsManager->getGPUDeviceId());
      editorController->onSynthesisEngineFallback =
          [safeThis = juce::Component::SafePointer<MainComponent>(this)](
              SynthesisEngineType type)
      {
        if (safeThis != nullptr)
          safeThis->parameterPanel.setSynthesisEngine(type);
      };
      // Async: this runs on the message thread while the host opens the
      // editor, and a synchronous load froze the host for seconds.
      if (!editorController->isSelectedPitchDetectorLoaded())
        editorController->reloadInferenceModels(true);
      settingsManager->applySettings();
      refreshRenderDeviceOptions();
    }
  }

  auto *project = getProject();
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  if (project)
  {
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
  }
}

void MainComponent::bindUndoManager(PitchUndoManager *manager)
{
  if (!isPluginMode())
    return;

  if (undoManager)
    undoManager->onHistoryChanged = nullptr;

  undoManager = manager;
  pianoRoll.setUndoManager(undoManager);
  parameterPanel.setUndoManager(undoManager);

  if (undoManager)
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    undoManager->onHistoryChanged = [safeThis]()
    {
      if (safeThis == nullptr)
        return;

      if (safeThis->commandManager)
        safeThis->commandManager->commandStatusChanged();
      safeThis->toolbar.setUndoRedoEnabled(
          safeThis->undoManager && safeThis->undoManager->canUndo(),
          safeThis->undoManager && safeThis->undoManager->canRedo());
    };
  }

  if (commandManager)
    commandManager->commandStatusChanged();
  toolbar.setUndoRedoEnabled(undoManager && undoManager->canUndo(),
                             undoManager && undoManager->canRedo());
}

std::unique_ptr<Project>
MainComponent::exchangeProject(std::unique_ptr<Project> newProject)
{
  if (!isPluginMode() || editorController == nullptr)
    return newProject;

  projectReplaced();
  auto previousProject = editorController->takeProject();
  editorController->setProject(std::move(newProject));

  auto *project = getProject();
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  toolbar.setProject(project);
  refreshPolyphonicSelectionBar();
  if (project)
  {
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setTransportEnabled(true);
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
    applyCachedHostLoopRange();
    if (hasAnalyzedProject() && !regionActivationFromCanvas &&
        (!pianoRoll.isTrackViewMode() || autoZoomOnFirstProject))
      fitAnalyzedPitchRangeToView(*project);
  }
  repaint();
  return previousProject;
}

MainViewViewportState MainComponent::getViewportState() const
{
  MainViewViewportState state;
  state.scrollX = pianoRoll.getScrollX();
  state.scrollY = pianoRoll.getScrollY();
  state.pixelsPerSecond = pianoRoll.getPixelsPerSecond();
  state.pixelsPerSemitone = pianoRoll.getPixelsPerSemitone();
  state.valid = true;
  return state;
}

void MainComponent::restoreViewportState(
    const MainViewViewportState &state)
{
  if (!state.valid)
    return;

  // Reopening the editor within a session restores the user's own viewport;
  // do not let a deferred first-project auto-zoom override it.
  autoZoomOnFirstProject = false;
  autoZoomPendingLayout = false;

  pianoRoll.setPixelsPerSecond(state.pixelsPerSecond, false);
  pianoRoll.setPixelsPerSemitone(state.pixelsPerSemitone, 0.0f);
  pianoRoll.setScrollX(state.scrollX);
  pianoRoll.setScrollY(state.scrollY);
  toolbar.setZoom(pianoRoll.getPixelsPerSecond());
  pianoRollView.refreshOverview();
}

void MainComponent::reloadInferenceModels(bool async)
{
  if (!settingsManager || !editorController)
    return;

  editorController->setDeviceConfig(settingsManager->getDevice(),
                                    settingsManager->getGPUDeviceId());
  editorController->reloadInferenceModels(async);
}

void MainComponent::refreshRenderDeviceOptions()
{
  if (settingsManager == nullptr)
    return;

#if __APPLE__
  // Order matches Vocoder::AppleComputeMode.
  juce::StringArray computeUnitNames;
  computeUnitNames.add(TR("settings.auto"));
  computeUnitNames.add("Neural Engine");
  computeUnitNames.add("GPU");
  computeUnitNames.add("CPU");
  parameterPanel.setRenderDeviceOptions(
      computeUnitNames,
      static_cast<int>(settingsManager->getAppleComputeMode()));
#else
  const auto executionDevice = settingsManager->getDevice();
  parameterPanel.setRenderDeviceOptions(
      GpuDeviceList::getDeviceNames(executionDevice),
      settingsManager->getGPUDeviceId());
#endif
}

bool MainComponent::isInferenceBusy() const
{
  if (isLoadingAudio.load() || isFileOperationActive())
    return true;
  if (editorController && editorController->isLoading())
    return true;
  if (isRenderBusy())
    return true;
  return false;
}

MainComponent::~MainComponent()
{
  aiConnection.reset(); // no more commands from here on

  pendingFileOperation = nullptr;
  pendingCloseCallback = nullptr;
  if (fileOperationThread.joinable())
    fileOperationThread.join();
  fileOperationActive.store(false);

  // A note-assignment rebuild in flight stops at once (the pool waits for it).
  if (assignmentRebuildCancel)
    assignmentRebuildCancel->store(true);
  assignmentRebuildPool.reset();

  // Finish the network worker before JUCE tears down its networking state.
  stoppingUpdateCheck.store(true);
  if (updateRequest != nullptr)
    updateRequest->cancel();
  if (updateCheckThread.joinable())
    updateCheckThread.join();
  updateRequest.reset();

  noteDragAuditionActive = false;
  resampledLoopAudition.reset();
#if JUCE_MAC
  if (!isPluginMode() && menuHandler)
    juce::MenuBarModel::setMacMainMenu(nullptr);
#else
  if (!isPluginMode() && menuHandler)
  {
    menuHandler->setOnMenuBarActivated(nullptr);
    menuHandler->setOnMenuOpening(nullptr);
    menuBar.setModel(nullptr);
    menuBar.setLookAndFeel(nullptr);
  }
#endif
#if !JUCE_MAC
  removeKeyListener(&altMenuKeyListener);
#endif
  removeKeyListener(commandManager->getKeyMappings());
  stopTimer();

  // The Lab plays through the audio device: close it while the device exists.

  if (auto *audioEngine = editorController
                              ? editorController->getAudioEngine()
                              : nullptr)
  {
    audioEngine->clearCallbacks();
    audioEngine->shutdownAudio();
  }

  if (enableAudioDeviceFlag)
    settingsManager->saveConfig();
}

juce::Point<int> MainComponent::getSavedWindowSize() const
{
  if (settingsManager)
    return {settingsManager->getWindowWidth(),
            settingsManager->getWindowHeight()};
  return {WindowSizing::kDefaultWidth, WindowSizing::kDefaultHeight};
}

void MainComponent::paint(juce::Graphics &g)
{
  g.fillAll(APP_COLOR_BACKGROUND);
}

void MainComponent::paintOverChildren(juce::Graphics &g)
{
  const bool settingsOverlayVisible =
      (settingsOverlay != nullptr && settingsOverlay->isVisible()) ||
      (shortcutsOverlay != nullptr && shortcutsOverlay->isVisible());

  constexpr int scrollBarWidth = 8;
  const int y = toolbar.getBottom();
  if (!settingsOverlayVisible && y < getHeight())
  {
    const int viewLeft = workspace.getX() + workspace.getMainViewX();
    const int viewRight = workspace.getX() + workspace.getMainViewRight();
    g.setColour(juce::Colour(0xFF3C3C3Cu));
    g.fillRect(viewLeft, y,
               juce::jmax(0, viewRight - scrollBarWidth - viewLeft), 1);
  }

  // Last, so it covers everything in the window, the settings overlay included.
  if (std::abs(uiBrightnessFactor - 1.0f) > 0.0001f)
  {
    g.setColour(getUiBrightnessOverlayColour(uiBrightnessFactor));
    g.fillAll();
  }
}

void MainComponent::applyUiBrightness(double brightnessPercent)
{
  const auto factor = static_cast<float>(
      juce::jlimit(75.0, 200.0, brightnessPercent) / 100.0);
  if (std::abs(factor - uiBrightnessFactor) < 0.0001f)
    return;

  uiBrightnessFactor = factor;
  repaint();
}

void MainComponent::resized()
{
  if (auto *project = getProject(); project && getWidth() > 0 && getHeight() > 0)
  {
    project->uiWidth = getWidth();
    project->uiHeight = getHeight();
  }
  auto bounds = getLocalBounds();

#if !JUCE_MAC
  // Menu bar at top for non-mac platforms
  if (!isPluginMode() && menuHandler)
    menuBar.setBounds(bounds.removeFromTop(24));
#endif

  // Toolbar
  toolbar.setBounds(bounds.removeFromTop(60));

  // Workspace takes remaining space (includes piano roll, panels, and sidebar)
  workspace.setBounds(bounds);

  if (settingsOverlay)
    settingsOverlay->setBounds(getLocalBounds());
  if (shortcutsOverlay)
    shortcutsOverlay->setBounds(getLocalBounds());

  progressBackdrop.setBounds(getLocalBounds());
  progressPopup.setBounds(getLocalBounds().withSizeKeepingCentre(399, 98));

  if (enableAudioDeviceFlag && settingsManager)
    settingsManager->setWindowSize(getWidth(), getHeight());

  // Plug-in editors attach their project before the host gives them a size,
  // so an auto-zoom requested then is applied on the first real layout.
  if (autoZoomPendingLayout && pianoRoll.getVisibleContentHeight() > 0)
  {
    autoZoomPendingLayout = false;
    if (auto *project = getProject())
      fitAnalyzedPitchRangeToView(*project);
  }
}

void MainComponent::mouseDown(const juce::MouseEvent &e)
{
  juce::ignoreUnused(e);
}

void MainComponent::mouseDrag(const juce::MouseEvent &e)
{
  juce::ignoreUnused(e);
}

void MainComponent::mouseDoubleClick(const juce::MouseEvent &e)
{
  juce::ignoreUnused(e);
}

void MainComponent::timerCallback()
{
  // Keys changed in another editor window (or loaded with a shortcut set).
  if (appliedKeyMappingsVersion != NavigationShortcuts::getKeyMappingsVersion())
    applyStoredKeyMappings();

  // Re-register accessibility commands dynamically if a screen reader starts or exits.
  if (++screenReaderPollCounter >= 30)
  {
    screenReaderPollCounter = 0;
    syncAccessibilityCommandRegistration();
  }

  dispatchPendingDragAudition();
  refreshNoteAuditions();

  advanceHostPlaybackClock();

  // Handle throttled cursor updates (30Hz max)
  if (hasPendingCursorUpdate.load())
  {
    double position = pendingCursorTime.load();
    hasPendingCursorUpdate.store(false);

    if (previewRegionActive)
    {
      if (isPluginMode())
      {
        // ARA editor preview is driven locally below; host stopped/position
        // updates should not interrupt or move that preview.
      }
      else if (position >= previewRegionEndTime)
      {
        finishPreviewRegion(true);
        return;
      }
      else
      {
        pianoRoll.setPreviewPlaybackPosition(position);
        return;
      }
    }

    if (!previewRegionActive || !isPluginMode())
    {
      pianoRoll.setCursorTime(position);
      toolbar.setCurrentTime(position);

      // Follow playback: scroll to keep cursor visible
      const bool suppressPlaybackFollow =
          juce::Time::getMillisecondCounterHiRes() <
          suppressPlaybackFollowUntilMs;
      if (isPlaying && toolbar.isFollowPlayback() && !suppressPlaybackFollow)
      {
        float cursorX =
            static_cast<float>(position * pianoRoll.getPixelsPerSecond());
        float viewWidth =
            static_cast<float>(pianoRoll.getVisibleContentWidth());
        float scrollX = static_cast<float>(pianoRoll.getScrollX());

        // If cursor is outside visible area, scroll to center it
        if (cursorX < scrollX || cursorX > scrollX + viewWidth)
        {
          double newScrollX =
              std::max(0.0, static_cast<double>(cursorX - viewWidth * 0.3f));
          pianoRoll.setScrollX(newScrollX);
        }
      }
    }
  }

  if (previewRegionActive && isPluginMode())
  {
    const double elapsedSeconds =
        (juce::Time::getMillisecondCounterHiRes() -
         previewRegionWallClockStartMs) /
        1000.0;
    const double previewDuration =
        std::max(0.0, previewRegionEndTime - previewRegionStartTime);
    if (previewDuration > 0.0)
    {
      if (elapsedSeconds >= previewDuration)
      {
        pianoRoll.setPreviewPlaybackPosition(previewRegionEndTime);
        finishPreviewRegion(true);
      }
      else
      {
        pianoRoll.setPreviewPlaybackPosition(previewRegionStartTime +
                                            elapsedSeconds);
      }
    }
  }

  if (pendingFileOperation != nullptr)
  {
    if (isRenderBusy())
    {
      toolbar.hideProgress();
      showProgressOverlay(waitingForBackgroundTitle(), 0.0);
      return;
    }

    auto operation = std::move(pendingFileOperation);
    pendingFileOperation = nullptr;
    operation();
    if (!fileOperationActive.load() && pendingFileOperation == nullptr &&
        !isLoadingAudio.load())
    {
      hideProgressOverlay();
      if (commandManager)
        commandManager->commandStatusChanged();
      resumePendingClose(false);
    }
    return;
  }

  if (fileOperationActive.load())
  {
    toolbar.hideProgress();
    showProgressOverlay(fileOperationTitle, fileOperationProgress.load());
    return;
  }

  if (isLoadingAudio.load())
  {
    const auto progress = static_cast<float>(loadingProgress.load());

    juce::String msg;
    {
      const juce::ScopedLock sl(loadingMessageLock);
      msg = loadingMessage;
    }

    toolbar.hideProgress();
    showAnalysisProgress(progress);
    lastLoadingMessage = msg;

    return;
  }

  if (lastLoadingMessage.isNotEmpty())
  {
    toolbar.hideProgress();
    hideAnalysisProgress();
    lastLoadingMessage.clear();
  }
}

bool MainComponent::focusInitialAccessibilityTarget()
{
  if (juce::Component::getNumCurrentlyModalComponents() > 0 ||
      fileChooser != nullptr || QuantizePitchDialog::isPopupOpen() ||
      isEditorOverlayVisible(settingsOverlay.get(), shortcutsOverlay.get(), progressPopup))
    return false;

  // Register a11y commands only while a screen reader is active, but always
  // place focus on the piano roll so sighted users keep working shortcuts and
  // IPlugView::onKeyDown without focus on the root container.
  if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
    syncAccessibilityCommandRegistration();

  if (pianoRoll.isShowing())
  {
    pianoRoll.grabKeyboardFocus();
    return true;
  }
  return false;
}

bool MainComponent::keyPressed(const juce::KeyPress &key)
{
  if (juce::Component::getNumCurrentlyModalComponents() > 0 ||
      fileChooser != nullptr || QuantizePitchDialog::isPopupOpen() ||
      isEditorOverlayVisible(settingsOverlay.get(), shortcutsOverlay.get(), progressPopup) ||
      isFileOperationActive())
    return false;

  if (pianoRoll.getAccessibilityController() == nullptr ||
      !AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
    return false;

  auto *focused = juce::Component::getCurrentlyFocusedComponent();

  // Only forward keys to the piano roll when focus is on MainComponent itself,
  // its AudioProcessorEditor wrapper, or nothing (initial plugin-open state).
  // Keys pressed while focus is on toolbar buttons, TrackListPanel, or
  // ParameterPanel controls must never be hijacked into the piano roll.
  if (focused == nullptr || focused == this || focused == getParentComponent())
  {
    if (pianoRoll.keyPressed(key))
    {
      pianoRoll.grabKeyboardFocus();
      return true;
    }
  }

  return false;
}

void MainComponent::focusInitialControl()
{
  if (!pianoRoll.isShowing() || juce::Component::getNumCurrentlyModalComponents() > 0 ||
      fileChooser != nullptr || QuantizePitchDialog::isPopupOpen() || progressPopup.isVisible() ||
      (settingsOverlay != nullptr && settingsOverlay->isVisible()) ||
      (shortcutsOverlay != nullptr && shortcutsOverlay->isVisible()))
    return;

  auto *focused = juce::Component::getCurrentlyFocusedComponent();
  if (focused != nullptr && focused != this && focused != getTopLevelComponent() &&
      focused != &pianoRoll)
    return;

  syncAccessibilityCommandRegistration();
  const bool screenReaderActive = AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive();
  if (pianoRoll.hasKeyboardFocus(false))
  {
    if (screenReaderActive)
    {
      if (auto *handler = pianoRoll.getAccessibilityHandler();
          handler != nullptr && !handler->hasFocus(false))
      {
        handler->grabFocus();
      }
    }
  }
  else
  {
    pianoRoll.grabKeyboardFocus();
    if (screenReaderActive)
    {
      if (auto *handler = pianoRoll.getAccessibilityHandler(); handler != nullptr && !handler->hasFocus(false))
        handler->grabFocus();
    }
  }
}

void MainComponent::cycleLandmarkFocus(bool reverse)
{
  pianoRoll.flushPendingAccessibilityCommit();

  struct Landmark
  {
    juce::Component *container;
    juce::String label;
    bool focusSelf;
  };

  std::vector<Landmark> landmarks;
  if (menuBar.isShowing())
    landmarks.push_back({&menuBar, TR("a11y.menu_bar"), false});
  landmarks.push_back({&pianoRoll, TR("titlebar.pitch_editor"), true});
  landmarks.push_back({&toolbar, TR("a11y.toolbar"), false});
  if (workspace.isLeftPanelVisible() && trackListPanel.isShowing())
    landmarks.push_back({&trackListPanel, TR("panel.tracks"), true});
  if (workspace.isPanelVisible("parameters") && parameterPanel.isShowing())
    landmarks.push_back({&parameterPanel, TR("panel.parameters"), false});

  auto *focused = juce::Component::getCurrentlyFocusedComponent();
  int currentIdx = -1;
  if (focused != nullptr)
  {
    for (size_t i = 0; i < landmarks.size(); ++i)
    {
      if (focused == landmarks[i].container ||
          landmarks[i].container->isParentOf(focused))
      {
        currentIdx = static_cast<int>(i);
        break;
      }
    }
  }

  const int count = static_cast<int>(landmarks.size());
  const int step = reverse ? -1 : 1;
  // With focus nowhere in particular, start at the piano roll.
  const int pianoRollIdx = menuBar.isShowing() ? 1 : 0;
  const int nextIdx = currentIdx < 0
                          ? pianoRollIdx
                          : ((currentIdx + step) % count + count) % count;

  const auto &target = landmarks[static_cast<size_t>(nextIdx)];
  if (target.focusSelf)
  {
    // Keep the live accessible title on self-focusing landmarks.
    target.container->grabKeyboardFocus();
  }
  else if (target.container == &menuBar)
  {
    menuBar.focusItem(0);
    AccessibilityUI::ScreenReaderAnnouncer::announce(pianoRoll, target.label, false);
  }
  else
  {
    target.container->setTitle(target.label);
    bool moved = false;
    if (target.container == &parameterPanel)
    {
      parameterPanel.focusFirstControl();
      moved = parameterPanel.hasKeyboardFocus(true);
    }
    else if (auto traverser = target.container->createFocusTraverser())
    {
      if (auto *firstChild = traverser->getDefaultComponent(target.container))
      {
        firstChild->grabKeyboardFocus();
        moved = true;
      }
    }
    if (!moved)
      target.container->grabKeyboardFocus();

    // Queue the panel name so it does not interrupt the newly focused control.
    if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
      AccessibilityUI::ScreenReaderAnnouncer::announce(pianoRoll, target.label, false);
  }
}

juce::String MainComponent::projectSaveSnapshot(const Project &project)
{
  auto json = ProjectSerializer::toJson(project);
  // Window geometry does not change the document's edited content.
  json.getDynamicObject()->removeProperty("uiWidth");
  json.getDynamicObject()->removeProperty("uiHeight");
  return juce::JSON::toString(json, true);
}

juce::String MainComponent::projectSaveSnapshot() const
{
  auto *project = getProject();
  if (!project)
    return {};
  return projectSaveSnapshot(*project);
}

void MainComponent::requestClose(std::function<void()> onClose)
{
  if (closePromptActive || fileChooser != nullptr || isLoadingAudio.load())
    return;

  if (isFileOperationActive())
  {
    if (!pendingCloseCallback)
      pendingCloseCallback = std::move(onClose);
    return;
  }

  auto *project = getProject();
  if (!project || (project->getAudioData().waveform.getNumSamples() == 0 &&
                   project->getNotes().empty()) ||
      (project->getProjectFilePath() != juce::File{} &&
       savedProjectSnapshot == projectSaveSnapshot()))
  {
    onClose();
    return;
  }

  closePromptActive = true;
  juce::Component::SafePointer<MainComponent> safeThis(this);
  auto handleResult = [safeThis, onClose = std::move(onClose)](int result) {
            if (safeThis == nullptr)
              return;
            if (result == 1)
            {
              safeThis->saveProject(false, [safeThis, onClose](bool success) {
                if (safeThis == nullptr)
                  return;
                safeThis->closePromptActive = false;
                if (success)
                  onClose();
              });
            }
            else
            {
              safeThis->closePromptActive = false;
              if (result == 2)
                onClose();
            }
          };

#if JUCE_MAC
  // JUCE presents an NSAlert sheet attached to the standalone window.
  // NativeMessageBox returns button indices; the custom popup uses 1/2/0.
  juce::NativeMessageBox::showAsync(
      juce::MessageBoxOptions()
          .withIconType(juce::MessageBoxIconType::QuestionIcon)
          .withTitle(TR("dialog.unsaved_title"))
          .withMessage(TR("dialog.unsaved_message"))
          .withButton(TR("dialog.save"))
          .withButton(TR("dialog.dont_save"))
          .withButton(TR("dialog.cancel"))
          .withAssociatedComponent(this),
      [handleResult = std::move(handleResult)](int buttonIndex) {
        handleResult(buttonIndex == 0 ? 1 : buttonIndex == 1 ? 2 : 0);
      });
#else
  auto *popup = new ChoicePopup(*this, TR("dialog.unsaved_message"),
                                {{TR("dialog.save"), 1},
                                 {TR("dialog.dont_save"), 2},
                                 {TR("dialog.cancel"), 0}}, &pianoRoll);
  popup->enterModalState(
      false, juce::ModalCallbackFunction::create(std::move(handleResult)), true);
#endif
}

void MainComponent::performSaveProject(const juce::File &file,
                                       std::function<void(bool)> onComplete,
                                       bool interactiveUi)
{
  auto *project = getProject();
  if (!project || isHardFileOperationBlocked())
  {
    if (onComplete)
      onComplete(false);
    return;
  }

  if (isRenderBusy())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    queueFileOperation([safeThis, file, onComplete = std::move(onComplete),
                        interactiveUi]() mutable
                       {
      if (safeThis != nullptr)
        safeThis->performSaveProject(file, std::move(onComplete), interactiveUi); });
    return;
  }

  pianoRoll.flushPendingAccessibilityCommit();
  project->uiWidth = getWidth();
  project->uiHeight = getHeight();

  auto projectSnapshot = std::make_shared<Project>(*project);
  if (auto params = project->getMacroParameters())
    projectSnapshot->setMacroParameters(std::make_shared<MacroParameters>(*params));

  juce::Component::SafePointer<MainComponent> safeThis(this);
  auto *self = this;
  startFileOperation(
      TR("progress.saving"),
      [self, safeThis, projectSnapshot = std::move(projectSnapshot), file,
       onComplete = std::move(onComplete), interactiveUi]() mutable
      {
        juce::String audioSha;
        auto audioFile = projectSnapshot->getFilePath();
        if (audioFile.existsAsFile())
        {
          audioSha = SHA256Utils::fileSHA256(audioFile);
          projectSnapshot->setAudioSha256(audioSha);
        }
        const auto writtenSnapshot = projectSaveSnapshot(*projectSnapshot);
        self->setFileOperationProgress(0.05);

        const bool ok = ProjectSerializer::saveToFile(
            *projectSnapshot, file,
            [self](double p)
            {
              self->setFileOperationProgress(0.05 + 0.95 * p);
            });

        juce::MessageManager::callAsync(
            [safeThis, file, audioSha, writtenSnapshot, ok,
             onComplete = std::move(onComplete), interactiveUi]()
            {
              if (safeThis == nullptr)
                return;

              safeThis->finishFileOperation();

              if (ok)
              {
                if (auto *liveProject = safeThis->getProject())
                {
                  if (audioSha.isNotEmpty())
                    liveProject->setAudioSha256(audioSha);
                  liveProject->setProjectFilePath(file);
                }
                safeThis->savedProjectSnapshot = writtenSnapshot;
                if (interactiveUi &&
                    !isEditorOverlayVisible(safeThis->settingsOverlay.get(),
                                            safeThis->shortcutsOverlay.get(),
                                            safeThis->progressPopup))
                  AccessibilityUI::restoreAccessibilityFocusAfterPopup(safeThis->pianoRoll);
              }
              else if (interactiveUi)
              {
                StyledMessageBox::show(safeThis.getComponent(),
                                       TR("dialog.save_failed"),
                                       TR("dialog.project_save_failed"),
                                       StyledMessageBox::WarningIcon);
              }

              if (onComplete)
                onComplete(ok);
              safeThis->resumePendingClose(ok);
            });
      });
}

void MainComponent::saveProject(bool saveAs, std::function<void(bool)> onComplete)
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, saveAs, onComplete]()
                                    {
      if (safeThis != nullptr)
        safeThis->saveProject(saveAs, onComplete); });
    return;
  }

  auto *project = getProject();
  if (!project || isHardFileOperationBlocked())
  {
    if (onComplete) onComplete(false);
    return;
  }

  auto target = saveAs ? juce::File{} : project->getProjectFilePath();
  if (target == juce::File{})
  {
    // Prevent re-triggering while dialog is open
    if (fileChooser != nullptr)
    {
      if (onComplete) onComplete(false);
      return;
    }

    // Default next to audio if possible
    auto audio = project->getFilePath();
    if (audio.existsAsFile())
      target = audio.withFileExtension("pitchnet");
    else
      target =
          juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
              .getChildFile("Untitled.pitchnet");

#if JUCE_WINDOWS && JUCE_MODAL_LOOPS_PERMITTED
    juce::FileChooser chooser(TR("dialog.save_project"), target, "*.pitchnet",
                              true, false, this);
    auto file = chooser.browseForFileToSave(true) ? chooser.getResult() : juce::File{};
    if (file == juce::File{})
    {
      AccessibilityUI::restoreAccessibilityFocusAfterPopup(pianoRoll, TR("dialog.cancel"));
      if (onComplete) onComplete(false);
      return;
    }

    if (file.getFileExtension().isEmpty())
      file = file.withFileExtension("pitchnet");

    performSaveProject(file, std::move(onComplete));
    return;
#else
    fileChooser = std::make_unique<juce::FileChooser>(
        TR("dialog.save_project"), target, "*.pitchnet");

    auto chooserFlags = juce::FileBrowserComponent::saveMode |
                        juce::FileBrowserComponent::canSelectFiles |
                        juce::FileBrowserComponent::warnAboutOverwriting;

    juce::Component::SafePointer<MainComponent> safeThis(this);
    fileChooser->launchAsync(chooserFlags, [safeThis, onComplete](
                                               const juce::FileChooser &fc)
                             {
      if (safeThis == nullptr)
        return;

      auto file = fc.getResult();
      safeThis->fileChooser
          .reset(); // Allow next dialog to open (must be after getResult)

      if (file == juce::File{}) {
        AccessibilityUI::restoreAccessibilityFocusAfterPopup(safeThis->pianoRoll, TR("dialog.cancel"));
        if (onComplete) onComplete(false);
        return;
      }

      if (file.getFileExtension().isEmpty())
        file = file.withFileExtension("pitchnet");

      safeThis->performSaveProject(file, onComplete); });

    return;
#endif
  }

  performSaveProject(target, std::move(onComplete));
}

void MainComponent::openFile()
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
                                    {
      if (safeThis != nullptr)
        safeThis->openFile(); });
    return;
  }

  // Prevent re-triggering while dialog or file operation is active
  if (fileChooser != nullptr || isHardFileOperationBlocked())
    return;

  fileChooser = std::make_unique<juce::FileChooser>(
      TR("dialog.select_audio"), juce::File{},
      "*.pitchnet;*.wav;*.mp3;*.flac;*.aiff");

  auto chooserFlags = juce::FileBrowserComponent::openMode |
                      juce::FileBrowserComponent::canSelectFiles;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  fileChooser->launchAsync(
      chooserFlags, [safeThis](const juce::FileChooser &fc)
      {
        if (safeThis == nullptr)
          return;

        auto file = fc.getResult();
        safeThis->fileChooser.reset(); // Allow next dialog to open
        const bool cancelled = file == juce::File{};
        if (file.existsAsFile()) {
          safeThis->addRecentFile(file);
          if (file.hasFileExtension("pitchnet") || file.hasFileExtension(".pitchnet"))
            safeThis->openProjectFile(file);
          else
            safeThis->loadAudioFile(file);
        }
        if (safeThis != nullptr && safeThis->fileChooser == nullptr &&
            (cancelled || !isEditorOverlayVisible(safeThis->settingsOverlay.get(), safeThis->shortcutsOverlay.get(),
                                                  safeThis->progressPopup)))
          AccessibilityUI::restoreAccessibilityFocusAfterPopup(
              safeThis->pianoRoll, cancelled ? TR("dialog.cancel") : juce::String{});
      });
}

void MainComponent::openMidiReference()
{
  if (fileChooser != nullptr)
    return;

  fileChooser = std::make_unique<juce::FileChooser>(
      TR("dialog.open_midi_reference"), juce::File{}, "*.mid;*.midi");
  const auto flags = juce::FileBrowserComponent::openMode |
                     juce::FileBrowserComponent::canSelectFiles;
  fileChooser->launchAsync(flags,
      [safeThis = juce::Component::SafePointer<MainComponent>(this)](const juce::FileChooser& chooser)
      {
        if (!safeThis)
          return;

        const auto file = chooser.getResult();
        safeThis->fileChooser.reset();
        if (file == juce::File{})
        {
          AccessibilityUI::restoreAccessibilityFocusAfterPopup(safeThis->pianoRoll, TR("dialog.cancel"));
          return;
        }

        juce::FileInputStream input(file);
        auto tracks = input.openedOk() ? MidiReference::readTracks(input)
                                      : std::vector<MidiReference::Track>{};
        if (tracks.empty())
        {
          StyledMessageBox::show(safeThis.getComponent(), TR("dialog.open_failed"),
              TR("dialog.midi_reference_read_failed"), StyledMessageBox::WarningIcon);
          return;
        }

        safeThis->parameterPanel.setMidiReference(file.getFileName(), std::move(tracks));
        if (safeThis != nullptr &&
            !isEditorOverlayVisible(safeThis->settingsOverlay.get(), safeThis->shortcutsOverlay.get(),
                                    safeThis->progressPopup))
          AccessibilityUI::restoreAccessibilityFocusAfterPopup(safeThis->pianoRoll);
      });
}

void MainComponent::refreshRecentFilesMenu()
{
  if (menuHandler)
    menuHandler->setRecentFiles(recentFiles);
  if (menuHandler)
    menuHandler->menuItemsChanged();
}

void MainComponent::addRecentFile(const juce::File &file)
{
  if (!file.existsAsFile())
    return;

  const auto fullPath = file.getFullPathName();
  recentFiles.removeString(fullPath);
  recentFiles.insert(0, fullPath);

  constexpr int kMaxRecentFiles = 10;
  while (recentFiles.size() > kMaxRecentFiles)
    recentFiles.remove(recentFiles.size() - 1);

  if (settingsManager)
  {
    settingsManager->setLastFilePath(file);
    settingsManager->setRecentFiles(recentFiles);
    settingsManager->saveConfig();
  }
  refreshRecentFilesMenu();
}

void MainComponent::refreshLocalisedText()
{
  // Command names and categories are read back from the string table every
  // time JUCE asks for them, so the menus only need to be told to reread.
  if (commandManager)
    commandManager->commandStatusChanged();

  if (menuHandler)
  {
    menuHandler->menuItemsChanged();

#if JUCE_MAC
    if (!isPluginMode())
    {
      macExtraAppleMenuItems = menuHandler->getMacExtraAppleMenu();
      juce::MenuBarModel::setMacMainMenu(menuHandler.get(),
                                         &macExtraAppleMenuItems);
    }
#endif
  }

  resized();
  repaint();
}

namespace
{
// The notes MIDI export writes: a polyphonic take's own notes (with their
// edits and per-note velocity, PolyphonicMidi.h), otherwise the vocal notes.
std::vector<MidiExportNote> midiExportNotes(const Project &project, int velocity = 100)
{
  return project.isPolyphonic()
             ? polyphonicmidi::exportNotes(project)
             : MidiExporter::toExportNotes(project.getNotes(), velocity);
}
} // namespace

void MainComponent::openRecentFile(const juce::File &file)
{
  if (!file.existsAsFile())
  {
    StyledMessageBox::show(this, TR("dialog.recent_missing"),
                           TR("dialog.file_not_found") + "\n" +
                               file.getFullPathName(),
                           StyledMessageBox::WarningIcon);
    recentFiles.removeString(file.getFullPathName());
    if (settingsManager)
    {
      settingsManager->setRecentFiles(recentFiles);
      settingsManager->saveConfig();
    }
    refreshRecentFilesMenu();
    return;
  }

  if (file.hasFileExtension("pitchnet") || file.hasFileExtension(".pitchnet"))
    openProjectFile(file);
  else
    loadAudioFile(file);
}

// openProjectFile and loadAudioFile implementations are in Main/MainComponent_ProjectIO.cpp

void MainComponent::analyzeAudio()
{
  auto *project = getProject();
  if (!project || !editorController)
    return;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->analyzeAudioAsync(
      [safeThis](Project &projectRef)
      {
        if (safeThis == nullptr)
          return;
        safeThis->pianoRoll.setProject(&projectRef);
        safeThis->pianoRollView.setProject(&projectRef);
        safeThis->fitAnalyzedPitchRangeToView(projectRef);
        safeThis->pianoRoll.repaint();
        // a polyphonic take's masks, in the background
        safeThis->restorePolyphonicTake();

        // Analysis may have fallen back to CPU inference and taken the
        // synthesis engine with it. Keep the Synthesis card showing whatever
        // is actually rendering.
        if (safeThis->editorController != nullptr)
          safeThis->parameterPanel.setSynthesisEngine(
              safeThis->editorController->getSynthesisEngineType());
      },
      [safeThis]()
      {
        if (safeThis == nullptr)
          return;
        safeThis->notifyProjectDataChanged();
      });
}

void MainComponent::requestAnalysisModeChange(const AnalysisModeState &next)
{
  auto *project = getProject();
  if (project == nullptr || editorController == nullptr)
    return;

  const auto &current = project->getAnalysisMode();
  const bool needsAnalysis =
      next.mode != current.mode ||
      (next.mode == AnalysisMode::Polyphonic && next.detector != current.detector);

  // The plugin: the mode is the track's, so a choice re-analyses every clip on
  // the track (PitchNetAudioProcessor::changeAraTrackAnalysisMode).
  if (isPluginMode())
  {
    if (!needsAnalysis || !onTrackAnalysisModeChange)
    {
      project->setAnalysisMode(next);
      parameterPanel.setProject(project);
      notifyProjectDataChanged();
      return;
    }
    if (isInferenceBusy())
    {
      parameterPanel.setProject(project); // put the controls back
      return;
    }
    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto apply = [safeThis, next](bool confirmed) {
      if (safeThis == nullptr)
        return;
      if (!confirmed)
      {
        if (auto *p = safeThis->getProject())
          safeThis->parameterPanel.setProject(p); // put the controls back
        return;
      }
      if (safeThis->onTrackAnalysisModeChange)
        safeThis->onTrackAnalysisModeChange(next);
    };
    if (trackHasEdits && trackHasEdits())
      confirmReanalysis(TR("dialog.reanalyze_track_discards_edits"), std::move(apply));
    else
      apply(true);
    return;
  }

  if (!needsAnalysis)
  {
    project->setAnalysisMode(next);
    parameterPanel.setProject(project);
    notifyProjectDataChanged();
    return;
  }

  if (isInferenceBusy())
  {
    parameterPanel.setProject(project); // put the controls back
    return;
  }

  if (undoManager == nullptr || !undoManager->canUndo())
  {
    reanalyzeTake(next);
    return;
  }

  juce::Component::SafePointer<MainComponent> safeThis(this);
  confirmReanalysis(TR("dialog.reanalyze_mode_discards_edits"),
                    [safeThis, next](bool confirmed) {
                      if (safeThis == nullptr)
                        return;
                      if (!confirmed)
                      {
                        if (auto *p = safeThis->getProject())
                          safeThis->parameterPanel.setProject(p); // put the controls back
                        return;
                      }
                      safeThis->reanalyzeTake(next);
                    });
}

void MainComponent::confirmReanalysis(const juce::String &message,
                                      std::function<void(bool)> onAnswer)
{
  // The same question style as the unsaved-project prompt: a native sheet on
  // macOS, the in-window popup elsewhere.
#if JUCE_MAC
  juce::NativeMessageBox::showAsync(
      juce::MessageBoxOptions()
          .withIconType(juce::MessageBoxIconType::QuestionIcon)
          .withTitle(TR("dialog.reanalyze_mode_title"))
          .withMessage(message)
          .withButton(TR("dialog.reanalyze"))
          .withButton(TR("dialog.cancel"))
          .withAssociatedComponent(this),
      [onAnswer = std::move(onAnswer)](int buttonIndex) {
        onAnswer(buttonIndex == 0);
      });
#else
  auto *popup = new ChoicePopup(
      *this, TR("dialog.reanalyze_mode_title") + "\n" + message,
      {{TR("dialog.reanalyze"), 1}, {TR("dialog.cancel"), 0}}, &pianoRoll);
  popup->enterModalState(
      false,
      juce::ModalCallbackFunction::create(
          [onAnswer = std::move(onAnswer)](int result) { onAnswer(result == 1); }),
      true);
#endif
}

void MainComponent::reanalyzeTake(const AnalysisModeState &next)
{
  if (isLoadingAudio.load() || editorController == nullptr || getProject() == nullptr)
    return;

  if (auto *audioEngine = editorController->getAudioEngine())
    audioEngine->stop();
  isPlaying = false;
  toolbar.setPlaying(false);
  pianoRoll.setPlaybackActive(false);

  isLoadingAudio = true;
  loadingProgress = 0.0;
  {
    const juce::ScopedLock sl(loadingMessageLock);
    loadingMessage = TR("progress.analyzing_audio");
  }
  toolbar.hideProgress();
  showAnalysisProgress(0.0);

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->reanalyzeAsync(
      next,
      [safeThis](double p, const juce::String &msg) {
        if (safeThis == nullptr)
          return;
        safeThis->loadingProgress = juce::jlimit(0.0, 1.0, p);
        const juce::ScopedLock sl(safeThis->loadingMessageLock);
        safeThis->loadingMessage = msg;
      },
      [safeThis](std::unique_ptr<Project> analysed) {
        if (safeThis == nullptr)
          return;
        safeThis->isLoadingAudio = false;
        auto *editor = safeThis->editorController;
        if (analysed == nullptr || editor == nullptr)
        {
          if (auto *p = safeThis->getProject())
            safeThis->parameterPanel.setProject(p);
          return;
        }

        // The undo history points into the project being replaced.
        if (safeThis->undoManager)
          safeThis->undoManager->clear();
        editor->setProject(std::move(analysed));

        auto *project = safeThis->getProject();
        safeThis->detectPolyphonicTempo(*project);
        safeThis->pianoRoll.setProject(project);
        safeThis->pianoRollView.setProject(project);
        safeThis->parameterPanel.setProject(project);
        safeThis->parameterPanel.setSelectedNote(nullptr);
        if (auto *engine = editor->getAudioEngine();
            engine != nullptr && !safeThis->isPluginMode())
        {
          const auto &audioData = project->getAudioData();
          engine->loadWaveform(project->getPlaybackBuffer(), audioData.sampleRate);
        }
        safeThis->fitAnalyzedPitchRangeToView(*project);
        safeThis->notifyProjectDataChanged();
        safeThis->repaint();
        // a polyphonic take's masks, in the background
        safeThis->restorePolyphonicTake();
      });
}

void MainComponent::analyzeAudio(
    Project &targetProject,
    const std::function<void(double, const juce::String &)> &onProgress,
    std::function<void()> onComplete)
{
  if (editorController)
  {
    editorController->analyzeAudio(targetProject, onProgress, onComplete);
  }
}

void MainComponent::fitAnalyzedPitchRangeToView()
{
  if (auto *project = getProject(); project != nullptr && hasAnalyzedProject())
    fitAnalyzedPitchRangeToView(*project);
}

void MainComponent::fitAnalyzedPitchRangeToView(Project &project)
{
  autoZoomOnFirstProject = false;
  if (pianoRoll.getVisibleContentHeight() <= 0)
  {
    autoZoomPendingLayout = true;
    return;
  }
  autoZoomPendingLayout = false;

  float minMidi = std::numeric_limits<float>::max();
  float maxMidi = std::numeric_limits<float>::lowest();

  for (const auto &note : project.getNotes())
  {
    if (note.isRest())
      continue;

    const float midi = note.getAdjustedMidiNote();
    if (!std::isfinite(midi))
      continue;

    minMidi = std::min(minMidi, midi);
    maxMidi = std::max(maxMidi, midi);
  }

  if (const auto take = project.getPolyphonicTake(); take && take->hasAnalysis())
  {
    for (const auto &note : take->analysis->notes)
    {
      if (!note.active)
        continue;
      const float midi = note.medianMidi();
      if (!std::isfinite(midi))
        continue;
      minMidi = std::min(minMidi, midi);
      maxMidi = std::max(maxMidi, midi);
    }
  }

  if (minMidi == std::numeric_limits<float>::max())
  {
    const auto &f0 = project.getAudioData().f0;
    for (float freq : f0)
    {
      if (freq <= 50.0f || !std::isfinite(freq))
        continue;

      const float midi = freqToMidi(freq);
      if (!std::isfinite(midi))
        continue;

      minMidi = std::min(minMidi, midi);
      maxMidi = std::max(maxMidi, midi);
    }
  }

  if (minMidi != std::numeric_limits<float>::max() && maxMidi >= minMidi)
  {
    maxMidi = std::min(maxMidi + 1.0f, static_cast<float>(MAX_MIDI_NOTE));
    pianoRoll.fitPitchRangeToView(minMidi, maxMidi);
  }
}

void MainComponent::performExportAudio(
    const juce::File &targetFile, const ExportHelper::ExportSettings &settings,
    bool usePlaybackBuffer, std::function<void(const juce::String &)> onComplete,
    bool interactiveUi)
{
  auto *activeProject = getProject();
  if (!activeProject || isHardFileOperationBlocked())
  {
    if (onComplete)
      onComplete("PitchNet is busy.");
    return;
  }

  if (isRenderBusy())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    queueFileOperation([safeThis, targetFile, settings, usePlaybackBuffer,
                        onComplete = std::move(onComplete), interactiveUi]() mutable
                       {
      if (safeThis != nullptr)
        safeThis->performExportAudio(targetFile, settings, usePlaybackBuffer,
                                     std::move(onComplete), interactiveUi); });
    return;
  }

  auto file = targetFile;
  const auto extension = ExportHelper::getFormatExtension(settings.format);
  if (file.getFileExtension().isEmpty())
    file = file.withFileExtension(extension);

  auto &audioData = activeProject->getAudioData();
  juce::AudioBuffer<float> sourceBuffer;
  sourceBuffer.makeCopyOf(usePlaybackBuffer ? activeProject->getPlaybackBuffer()
                                            : audioData.waveform);
  const int sourceRate = audioData.sampleRate;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  auto *self = this;
  startFileOperation(
      TR("progress.exporting_audio"),
      [self, safeThis, settings, file = std::move(file),
       sourceBuffer = std::move(sourceBuffer), sourceRate,
       onComplete = std::move(onComplete), interactiveUi]() mutable
      {
        const auto error = ExportHelper::writeAudioFile(
            sourceBuffer, sourceRate, settings, file,
            [self](double p)
            {
              self->setFileOperationProgress(p);
            });
        const bool success = error.isEmpty();

        juce::MessageManager::callAsync(
            [safeThis, success, error, onComplete = std::move(onComplete),
             interactiveUi]()
            {
              if (safeThis == nullptr)
                return;
              safeThis->finishFileOperation();
              if (interactiveUi)
              {
                if (!success)
                {
                  StyledMessageBox::show(
                      safeThis.getComponent(), TR("dialog.export_failed"), error,
                      StyledMessageBox::WarningIcon);
                }
                else if (!isEditorOverlayVisible(safeThis->settingsOverlay.get(),
                                                 safeThis->shortcutsOverlay.get(),
                                                 safeThis->progressPopup))
                {
                  AccessibilityUI::restoreAccessibilityFocusAfterPopup(
                      safeThis->pianoRoll, TR("progress.export_complete"));
                }
                else
                {
                  AccessibilityUI::ScreenReaderAnnouncer::announce(
                      *safeThis.getComponent(), TR("progress.export_complete"));
                }
              }
              if (onComplete)
                onComplete(error);
              safeThis->resumePendingClose(success);
            });
      });
}

void MainComponent::exportFile()
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
                                    {
      if (safeThis != nullptr)
        safeThis->exportFile(); });
    return;
  }

  auto *project = getProject();
  if (!project)
    return;

  // Prevent re-triggering while dialog or file operation is active
  if (fileChooser != nullptr || isHardFileOperationBlocked())
    return;

  const int inputSampleRate = project->getAudioData().sampleRate;
  juce::Component::SafePointer<MainComponent> safeThis(this);
  ExportHelper::showExportSettingsDialogAsync(
      this, inputSampleRate, settingsManager->getExportSettings(),
      [safeThis](std::optional<ExportHelper::ExportSettings> exportSettings)
      {
        if (safeThis == nullptr || !exportSettings.has_value())
          return;

        safeThis->settingsManager->setExportSettings(*exportSettings);
        safeThis->settingsManager->saveConfig();

        auto performExport = [safeThis, exportSettings](const juce::File &targetFile)
        {
          if (safeThis == nullptr)
            return;
          safeThis->performExportAudio(targetFile, *exportSettings);
        };

        if (safeThis->fileChooser != nullptr)
          return;

        juce::File defaultFile;
        if (!safeThis->isPluginMode())
        {
          if (auto *activeProject = safeThis->getProject())
          {
            if (activeProject->getFilePath().existsAsFile())
              defaultFile = activeProject->getFilePath();
            else if (activeProject->getProjectFilePath().existsAsFile())
              defaultFile = activeProject->getProjectFilePath();

            // Save dialogs need a full file path to initialise both the folder
            // and filename consistently across native platform backends.
            if (defaultFile != juce::File{})
              defaultFile = defaultFile.withFileExtension(
                  ExportHelper::getFormatExtension(exportSettings->format));
          }
        }

        safeThis->fileChooser = std::make_unique<juce::FileChooser>(
            TR("dialog.save_audio"), defaultFile,
            ExportHelper::getFormatWildcard(exportSettings->format));

        auto chooserFlags = juce::FileBrowserComponent::saveMode |
                            juce::FileBrowserComponent::canSelectFiles |
                            juce::FileBrowserComponent::warnAboutOverwriting;

        safeThis->fileChooser->launchAsync(
            chooserFlags, [safeThis, performExport](const juce::FileChooser &fc)
            {
              if (safeThis == nullptr)
                return;
              const auto file = fc.getResult();
              safeThis->fileChooser.reset();
              const bool cancelled = file == juce::File{};
              if (!cancelled)
                performExport(file);
              if (safeThis != nullptr &&
                  (cancelled || !isEditorOverlayVisible(safeThis->settingsOverlay.get(), safeThis->shortcutsOverlay.get(),
                                                        safeThis->progressPopup)))
                AccessibilityUI::restoreAccessibilityFocusAfterPopup(
                    safeThis->pianoRoll, cancelled ? TR("dialog.cancel") : juce::String{});
            });
      });
}

void MainComponent::exportMidiFile()
{
  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
                                    {
      if (safeThis != nullptr)
        safeThis->exportMidiFile(); });
    return;
  }

  auto *project = getProject();
  if (!project)
    return;

  // Prevent re-triggering while dialog or file operation is active
  if (fileChooser != nullptr || isHardFileOperationBlocked())
    return;

  if (!MidiExporter::hasExportableNotes(midiExportNotes(*project)))
  {
    StyledMessageBox::show(this, TR("dialog.export_failed"),
                           TR("dialog.no_notes_to_export"),
                           StyledMessageBox::WarningIcon);
    return;
  }

  // Suggest filename based on project or audio file
  juce::File defaultFile;
  if (project->getFilePath().existsAsFile())
  {
    defaultFile = project->getFilePath().withFileExtension("mid");
  }
  else if (project->getProjectFilePath().existsAsFile())
  {
    defaultFile = project->getProjectFilePath().withFileExtension("mid");
  }

#if JUCE_WINDOWS && JUCE_MODAL_LOOPS_PERMITTED
  juce::FileChooser chooser(TR("dialog.export_midi"), defaultFile,
                            "*.mid;*.midi", true, false, this);
  auto file = chooser.browseForFileToSave(true) ? chooser.getResult() : juce::File{};
  if (file == juce::File{})
  {
    AccessibilityUI::restoreAccessibilityFocusAfterPopup(pianoRoll, TR("dialog.cancel"));
    return;
  }

  // Ensure .mid extension
  if (file.getFileExtension().isEmpty())
    file = file.withFileExtension("mid");

  // Show progress
  toolbar.showProgress(TR("progress.exporting_midi"));
  toolbar.setProgress(0.3f);

  // Configure export options
  MidiExporter::ExportOptions options;
  options.tempo = static_cast<float>(project->getTimelineTempoBpm());
  options.ticksPerQuarterNote = 480;
  options.velocity = 100;
  options.quantizePitch = true; // Round to nearest semitone

  toolbar.setProgress(0.6f);

  // Export using adjusted pitch data (includes user edits)
  bool success = MidiExporter::exportToFile(midiExportNotes(*project, options.velocity), file, options);

  toolbar.setProgress(1.0f);
  toolbar.hideProgress();

  if (!success)
  {
    StyledMessageBox::show(
        this, TR("dialog.export_failed"),
        TR("dialog.failed_write_midi") + "\n" + file.getFullPathName(),
        StyledMessageBox::WarningIcon);
  }
  else if (!isEditorOverlayVisible(settingsOverlay.get(), shortcutsOverlay.get(), progressPopup))
  {
    AccessibilityUI::restoreAccessibilityFocusAfterPopup(pianoRoll, TR("progress.export_complete"));
  }
  else
  {
    AccessibilityUI::ScreenReaderAnnouncer::announce(*this, TR("progress.export_complete"));
  }
#else
  fileChooser = std::make_unique<juce::FileChooser>(
      TR("dialog.export_midi"), defaultFile, "*.mid;*.midi");

  auto chooserFlags = juce::FileBrowserComponent::saveMode |
                      juce::FileBrowserComponent::canSelectFiles |
                      juce::FileBrowserComponent::warnAboutOverwriting;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  fileChooser->launchAsync(
      chooserFlags, [safeThis](const juce::FileChooser &fc)
      {
        if (safeThis == nullptr)
          return;

        auto file = fc.getResult();
        safeThis->fileChooser
            .reset(); // Allow next dialog to open (must be after getResult)

        if (file == juce::File{})
        {
          AccessibilityUI::restoreAccessibilityFocusAfterPopup(safeThis->pianoRoll, TR("dialog.cancel"));
          return;
        }

        auto *project = safeThis->getProject();
        if (!project)
        {
          if (!isEditorOverlayVisible(safeThis->settingsOverlay.get(), safeThis->shortcutsOverlay.get(),
                                      safeThis->progressPopup))
            AccessibilityUI::restoreAccessibilityFocusAfterPopup(safeThis->pianoRoll);
          return;
        }

        // Ensure .mid extension
        if (file.getFileExtension().isEmpty())
          file = file.withFileExtension("mid");

        // Show progress
        safeThis->toolbar.showProgress(TR("progress.exporting_midi"));
        safeThis->toolbar.setProgress(0.3f);

        // Configure export options
        MidiExporter::ExportOptions options;
        options.tempo = static_cast<float>(project->getTimelineTempoBpm());
        options.ticksPerQuarterNote = 480;
        options.velocity = 100;
        options.quantizePitch = true; // Round to nearest semitone

        safeThis->toolbar.setProgress(0.6f);

        // Export using adjusted pitch data (includes user edits)
        bool success =
            MidiExporter::exportToFile(midiExportNotes(*project, options.velocity), file, options);

        safeThis->toolbar.setProgress(1.0f);
        safeThis->toolbar.hideProgress();

        if (!success) {
          StyledMessageBox::show(
              safeThis.getComponent(), TR("dialog.export_failed"),
              TR("dialog.failed_write_midi") + "\n" + file.getFullPathName(),
              StyledMessageBox::WarningIcon);
        } else if (!isEditorOverlayVisible(safeThis->settingsOverlay.get(), safeThis->shortcutsOverlay.get(),
                                           safeThis->progressPopup)) {
          AccessibilityUI::restoreAccessibilityFocusAfterPopup(safeThis->pianoRoll, TR("progress.export_complete"));
        } else {
          AccessibilityUI::ScreenReaderAnnouncer::announce(*safeThis.getComponent(), TR("progress.export_complete"));
        }
      });
#endif
}

juce::File MainComponent::createMidiDragFile()
{
  auto *project = getProject();
  if (project == nullptr || !MidiExporter::hasExportableNotes(midiExportNotes(*project)))
    return {};

  // Name the clip after the source so it reads sensibly in the DAW.
  juce::String baseName = project->getFilePath().getFileNameWithoutExtension();
  if (baseName.isEmpty())
    baseName = project->getProjectFilePath().getFileNameWithoutExtension();
  if (baseName.isEmpty())
    baseName = project->getName();
  baseName = juce::File::createLegalFileName(baseName.trim());
  if (baseName.isEmpty())
    baseName = "PitchNet";

  // A fixed temp folder: each drag overwrites the previous file, so nothing
  // piles up. The DAW imports (copies) the MIDI on drop.
  auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                 .getChildFile("PitchNet MIDI");
  if (!dir.createDirectory())
    return {};

  auto file = dir.getChildFile(baseName + ".mid");

  MidiExporter::ExportOptions options;
  options.tempo = static_cast<float>(project->getTimelineTempoBpm());
  options.ticksPerQuarterNote = 480;
  options.velocity = 100;
  options.quantizePitch = true; // Round to nearest semitone

  if (!MidiExporter::exportToFile(midiExportNotes(*project, options.velocity), file, options))
  {
    AppLogger::log("MIDI drag export failed: " + file.getFullPathName());
    return {};
  }

  return file;
}

void MainComponent::play()
{
  auto *project = getProject();

  // In plugin mode, playback is controlled by the host. Update immediately for
  // responsiveness; host/ARA callbacks will keep the state in sync.
  if (isPluginMode())
  {
    if (onRequestHostPlayState)
      onRequestHostPlayState(true);
    playbackReturnTime = pianoRoll.getCursorTime();
    isPlaying = true;
    toolbar.setPlaying(true);
    pianoRoll.setPlaybackActive(true);
    return;
  }

  if (!project || project->getAudioData().waveform.getNumSamples() == 0)
  {
    isPlaying = false;
    toolbar.setPlaying(false);
    pianoRoll.setPlaybackActive(false);
    return;
  }

  // Standalone mode: use AudioEngine for playback
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;

  const auto &loopRange = project->getLoopRange();
  if (loopRange.isValid())
  {
    double position = audioEngine->getPosition();
    if (position < loopRange.startSeconds || position >= loopRange.endSeconds)
    {
      audioEngine->seek(loopRange.startSeconds);
      pianoRoll.setCursorTime(loopRange.startSeconds);
      toolbar.setCurrentTime(loopRange.startSeconds);
    }
  }

  // After any jump into the loop: where this playback really starts.
  playbackReturnTime = audioEngine->getPosition();
  isPlaying = true;
  toolbar.setPlaying(true);
  pianoRoll.setPlaybackActive(true);
  audioEngine->play();
}

void MainComponent::togglePlayback()
{
  if (!isPlaying)
  {
    play();
    return;
  }

  // A region preview has its own end; it is not ordinary playback.
  const bool wasPreview = previewRegionActive;
  pause();
  if (!wasPreview && NavigationShortcuts::get().returnToStartOnStop)
    seek(playbackReturnTime, toolbar.isFollowPlayback());
}

void MainComponent::pause()
{
  if (previewRegionActive)
  {
    finishPreviewRegion(true);
    return;
  }

  // In plugin mode, playback is controlled by the host
  if (isPluginMode())
  {
    if (onRequestHostPlayState)
      onRequestHostPlayState(false);
    isPlaying = false;
    toolbar.setPlaying(false);
    pianoRoll.setPlaybackActive(false);
    return;
  }

  // Standalone mode: use AudioEngine for playback
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;
  isPlaying = false;
  toolbar.setPlaying(false);
  pianoRoll.setPlaybackActive(false);
  audioEngine->pause();
}

void MainComponent::stop()
{
  if (previewRegionActive)
  {
    finishPreviewRegion(false);
  }

  // In plugin mode, playback is controlled by the host
  if (isPluginMode())
  {
    if (onRequestHostStop)
      onRequestHostStop();
    isPlaying = false;
    toolbar.setPlaying(false);
    pianoRoll.setPlaybackActive(false);
    seek(0.0);
    return;
  }

  // Standalone mode: use AudioEngine for playback
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;
  isPlaying = false;
  toolbar.setPlaying(false);
  pianoRoll.setPlaybackActive(false);
  audioEngine->stop();
  // With Auto Scroll off, don't jump the view back to the start.
  seek(0.0, toolbar.isFollowPlayback());
}

void MainComponent::seek(double time, bool scrollToCursor)
{
  // Setting the cursor while playing also sets where a stop returns to.
  playbackReturnTime = time;

  // In plugin mode, request a host seek when the host supports it and update
  // the UI cursor immediately for responsiveness.
  if (isPluginMode())
  {
    // 'time' is project time; the host expects its own timeline.
    if (onRequestHostSeek)
      onRequestHostSeek(pianoRoll.projectToTimeline(time));

    const double nowMs = juce::Time::getMillisecondCounterHiRes();
    localSeekTarget = time;
    localSeekMs = nowMs;
    localSeekUntilMs = nowMs + 1000.0;
    // Restart the playback clock from the new position so it does not steer
    // the cursor back toward the pre-seek host report.
    hostClockReportedTime = time;
    hostClockReportedMs = nowMs;
    hostClockDisplayTime = time;
    hostClockLastTickMs = nowMs;

    pendingCursorTime.store(time);
    pianoRoll.setCursorTime(time);
    toolbar.setCurrentTime(time);
    return;
  }

  // Standalone mode: use AudioEngine for seeking
  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;
  audioEngine->seek(time);
  pendingCursorTime.store(time);
  pianoRoll.setCursorTime(time);
  toolbar.setCurrentTime(time);

  if (!scrollToCursor)
    return;

  // Scroll view to make cursor visible
  float cursorX = static_cast<float>(time * pianoRoll.getPixelsPerSecond());
  float viewWidth = static_cast<float>(pianoRoll.getVisibleContentWidth());
  float scrollX = static_cast<float>(pianoRoll.getScrollX());

  // If cursor is outside visible area, scroll to show it
  if (cursorX < scrollX || cursorX > scrollX + viewWidth)
  {
    // Center cursor in view, or scroll to start if time is 0
    double newScrollX;
    if (time < 0.001)
    {
      newScrollX = 0.0; // Go to start
    }
    else
    {
      newScrollX =
          std::max(0.0, static_cast<double>(cursorX - viewWidth * 0.3));
    }
    pianoRoll.setScrollX(newScrollX);
  }
}

void MainComponent::previewNoteRegion(int startFrame, int endFrame)
{
  if (endFrame <= startFrame)
    return;

  const double startTime = framesToSeconds(startFrame);
  const double endTime = framesToSeconds(endFrame);
  if (endTime <= startTime)
    return;

  if (isPluginMode())
  {
    previewRegionActive = true;
    previewRegionStartTime = startTime;
    previewRegionEndTime = endTime;
    previewRegionReturnTime = pianoRoll.getCursorTime();
    previewRegionWallClockStartMs = juce::Time::getMillisecondCounterHiRes();
    previewRegionWasProjectPlaying = isPlaying;
    pianoRoll.setPreviewPlaybackState(true, startFrame, endFrame);
    pianoRoll.setPreviewPlaybackPosition(startTime);

    if (auto *project = getProject(); project && onRequestBackendPreview)
      onRequestBackendPreview(*project, startFrame, endFrame);

    return;
  }

  auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr;
  if (!audioEngine)
    return;

  previewRegionActive = true;
  previewRegionStartTime = startTime;
  previewRegionEndTime = endTime;
  previewRegionReturnTime = pianoRoll.getCursorTime();
  previewRegionWallClockStartMs = juce::Time::getMillisecondCounterHiRes();
  previewRegionWasProjectPlaying = isPlaying;
  pianoRoll.setPreviewPlaybackState(true, startFrame, endFrame);
  pianoRoll.setPreviewPlaybackPosition(startTime);

  audioEngine->seek(startTime);
  audioEngine->play();
}

void MainComponent::finishPreviewRegion(bool restorePosition)
{
  if (!previewRegionActive)
    return;

  const double returnTime = previewRegionReturnTime;
  const bool shouldResumeProjectPlayback =
      previewRegionWasProjectPlaying && restorePosition;
  previewRegionActive = false;
  previewRegionStartTime = 0.0;
  previewRegionWallClockStartMs = 0.0;
  previewRegionWasProjectPlaying = false;
  pianoRoll.setPreviewPlaybackState(false, 0, 0);

  if (isPluginMode())
  {
    if (onStopBackendPreview)
      onStopBackendPreview();

    juce::ignoreUnused(shouldResumeProjectPlayback);
    hasPendingCursorUpdate.store(false);
    return;
  }

  if (auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr)
  {
    audioEngine->pause();
    if (restorePosition)
      audioEngine->seek(returnTime);
    if (shouldResumeProjectPlayback)
      audioEngine->play();
  }

  pendingCursorTime.store(returnTime);
  hasPendingCursorUpdate.store(false);
}

void MainComponent::auditionDraggedNote(const Note &note)
{
  if (!dragAuditionEnabled || !resampledLoopAudition || note.isRest())
    return;

  std::vector<float> source;
  if (auto *project = getProject())
  {
    // Use the same timeline audio that the normal note-preview signal path
    // reads, rather than depending on optional/stale per-note clip caches.
    const auto &audioData = project->getAudioData();
    const auto &waveform = audioData.originalWaveform.getNumSamples() > 0
                               ? audioData.originalWaveform
                               : audioData.waveform;
    const int startFrame = note.getSrcStartFrame() >= 0
                               ? note.getSrcStartFrame()
                               : note.getStartFrame();
    const int endFrame = note.getSrcEndFrame() > startFrame
                             ? note.getSrcEndFrame()
                             : note.getEndFrame();
    const int startSample = juce::jlimit(0, waveform.getNumSamples(),
                                         startFrame * HOP_SIZE);
    const int endSample = juce::jlimit(startSample, waveform.getNumSamples(),
                                       endFrame * HOP_SIZE);
    if (endSample > startSample)
    {
      const auto *samples = waveform.getReadPointer(0);
      source.assign(samples + startSample, samples + endSample);
    }
  }

  if (source.empty())
    return;

  if (!noteDragAuditionActive)
  {
    noteDragAuditionActive = true;
    noteDragAuditionBackendPreviewStarted = false;
    if (!isPluginMode())
    {
      auto *engine = editorController ? editorController->getAudioEngine() : nullptr;
      if (!engine)
      {
        noteDragAuditionActive = false;
        return;
      }
      noteDragAuditionWasPlaying = engine->isPlaying();
      noteDragAuditionReturnTime = engine->getPosition();
    }
  }

  const float shift = note.getAdjustedMidiNote() - note.getOriginalMidiNote();
  noteDragAuditionStartFrame = note.getStartFrame();
  noteDragAuditionEndFrame = note.getEndFrame();
  pendingNoteDragAuditionSource = std::move(source);
  pendingNoteDragAuditionShift = shift;
  pendingNoteDragAuditionMidiNote = note.getAdjustedMidiNote();
  noteDragAuditionLastInputMs = juce::Time::currentTimeMillis();
  noteDragAuditionPending = true;
}

void MainComponent::dispatchPendingDragAudition()
{
  if (!noteDragAuditionActive || !noteDragAuditionPending ||
      !resampledLoopAudition)
    return;

  const auto now = juce::Time::currentTimeMillis();
  if (now - noteDragAuditionLastInputMs < noteDragAuditionDebounceMs)
    return;

  noteDragAuditionPending = false;
  resampledLoopAudition->request(std::move(pendingNoteDragAuditionSource),
                                 pendingNoteDragAuditionShift,
                                 pendingNoteDragAuditionMidiNote);
}

void MainComponent::finishDraggedNoteAudition()
{
  if (!noteDragAuditionActive)
    return;

  if (resampledLoopAudition)
    resampledLoopAudition->cancel();
  noteDragAuditionPending = false;
  pendingNoteDragAuditionSource.clear();

  if (isPluginMode())
  {
    if (onStopDragAudition)
      onStopDragAudition();
    noteDragAuditionActive = false;
    noteDragAuditionBackendPreviewStarted = false;
    return;
  }

  if (auto *engine = editorController ? editorController->getAudioEngine() : nullptr)
  {
    engine->endAuditionLoop();
    if (noteDragAuditionWasPlaying)
      engine->play();
    else
      engine->pause();
  }

  noteDragAuditionActive = false;
  noteDragAuditionBackendPreviewStarted = false;
  noteDragAuditionWasPlaying = false;
}

void MainComponent::auditionPianoKey(int midiNote)
{
  constexpr double bufferDurationSeconds = 1.0;
  constexpr double fallbackSampleRate = 44100.0;
  constexpr float amplitude = 0.18f;
  constexpr int fadeSamples = 256;

  const double sampleRate =
      getProject() && getProject()->getAudioData().sampleRate > 0
          ? static_cast<double>(getProject()->getAudioData().sampleRate)
          : fallbackSampleRate;
  const int samples =
      juce::jmax(2, juce::roundToInt(bufferDurationSeconds * sampleRate));
  juce::AudioBuffer<float> tone(1, samples);
  const double frequency = 440.0 * std::pow(2.0, (midiNote - 69) / 12.0);

  for (int sample = 0; sample < samples; ++sample)
  {
    const float fadeIn =
        juce::jmin(1.0f, static_cast<float>(sample) / fadeSamples);
    const float fadeOut = juce::jmin(
        1.0f, static_cast<float>(samples - 1 - sample) / fadeSamples);
    const float value = amplitude * fadeIn * fadeOut *
                        std::sin(juce::MathConstants<double>::twoPi * frequency *
                                 static_cast<double>(sample) / sampleRate);
    tone.setSample(0, sample, value);
  }

  if (isPluginMode())
  {
    // ARA starts the host preview signal flow for a range; the temporary tone
    // buffer then replaces that source in the established audition path.
    if (auto *project = getProject(); project && onRequestBackendPreview)
      onRequestBackendPreview(*project, 0, 1);
    if (onRequestDragAudition)
      onRequestDragAudition(tone, sampleRate, true);
  }
  else if (auto *engine = editorController ? editorController->getAudioEngine()
                                            : nullptr)
  {
    pianoKeyAuditionWasPlaying = engine->isPlaying();
    pianoKeyAuditionReturnTime = engine->getPosition();
    engine->beginAuditionLoop(tone, sampleRate);
  }
  else
  {
    return;
  }

  pianoKeyAuditionActive = true;
}

void MainComponent::finishPianoKeyAudition()
{
  if (!pianoKeyAuditionActive)
    return;

  if (isPluginMode())
  {
    if (onStopDragAudition)
      onStopDragAudition();
  }
  else if (auto *engine = editorController ? editorController->getAudioEngine()
                                            : nullptr)
  {
    engine->endAuditionLoop();
    if (pianoKeyAuditionWasPlaying)
      engine->play();
    else
    {
      engine->pause();
      engine->seek(pianoKeyAuditionReturnTime);
    }
  }

  pianoKeyAuditionActive = false;
  pianoKeyAuditionWasPlaying = false;
}

void MainComponent::jumpTransport(bool forward)
{
  auto *project = getProject();
  if (!project)
    return;

  double currentTime = pendingCursorTime.load();
  if (!isPluginMode())
  {
    if (auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr)
      currentTime = audioEngine->getPosition();
  }

  const double duration = project->getAudioData().getDuration();
  double targetTime = currentTime;

  if (project->getTimelineDisplayMode() == TimelineDisplayMode::Beats)
  {
    const double bpm = juce::jlimit(20.0, 300.0, project->getTimelineTempoBpm());
    const int numerator = juce::jmax(1, project->getTimelineBeatNumerator());
    const int denominator = juce::jmax(1, project->getTimelineBeatDenominator());
    const double beatSeconds = (60.0 / bpm) * (4.0 / static_cast<double>(denominator));
    const double barSeconds = beatSeconds * static_cast<double>(numerator);

    if (barSeconds > 1.0e-6)
    {
      // Bars start at the beat grid's origin (the detected downbeat).
      const double origin =
          pianoRoll.isTrackViewMode() ? 0.0 : project->getTimelineBeatOriginSeconds();
      constexpr double epsilon = 1.0e-6;
      const double barPosition = (currentTime - origin) / barSeconds;
      targetTime = origin + (forward
                                 ? (std::floor(barPosition + epsilon) + 1.0) * barSeconds
                                 : (std::ceil(barPosition - epsilon) - 1.0) * barSeconds);
    }
  }
  else
  {
    constexpr double epsilon = 1.0e-6;
    targetTime = forward
                     ? (std::floor(currentTime / 2.0 + epsilon) + 1.0) * 2.0
                     : (std::ceil(currentTime / 2.0 - epsilon) - 1.0) * 2.0;
  }

  seek(juce::jlimit(0.0, duration, targetTime));
}

void MainComponent::detectPolyphonicTempo(Project &project)
{
  // A host supplies the tempo; a vocal take has no onsets to read it from.
  if (isPluginMode() || !project.isPolyphonic())
    return;
  // Only a tempo nobody has set: the default 120 with bar 1 at the start.
  if (std::abs(project.getTimelineTempoBpm() - 120.0) > 1.0e-6 ||
      project.getTimelineBeatOriginSeconds() != 0.0)
    return;
  // A tempo in the imported file's name ("Pad_Am_120bpm.wav") stands in for
  // detection, with bar 1 at the start of the file.
  const auto named = FileNameMusicInfo::parse(
      project.getFilePath().getFileNameWithoutExtension().toStdString());
  if (named.bpm)
  {
    AppLogger::log("Polyphonic tempo: " + juce::String(*named.bpm, 2) +
                   " BPM from the file name; detection skipped");
    project.setTimelineTempoBpm(*named.bpm);
    project.setTimelineBeatOriginSeconds(0.0);
    project.setTimelineDisplayMode(TimelineDisplayMode::Beats);
    return;
  }
  const auto take = project.getPolyphonicTake();
  if (take == nullptr || take->analysis == nullptr)
    return;

  polyphonic::TempoOptions options;
  options.beatsPerBar = juce::jmax(1, project.getTimelineBeatNumerator());
  const auto estimate = polyphonic::estimateTempo(*take->analysis, options);
  AppLogger::log("Polyphonic tempo: " +
                 (estimate.found
                      ? juce::String(estimate.bpm, 2) + " BPM, bar 1 at " +
                            juce::String(estimate.downbeatSeconds, 3) + " s"
                      : juce::String("none")) +
                 ", confidence " + juce::String(estimate.confidence, 2));
  if (!estimate.found)
    return;

  // The estimate counts the signature's beats; the project's tempo counts
  // quarter notes.
  const int denominator = juce::jmax(1, project.getTimelineBeatDenominator());
  project.setTimelineTempoBpm(estimate.bpm * 4.0 / static_cast<double>(denominator));
  project.setTimelineBeatOriginSeconds(estimate.downbeatSeconds);
  project.setTimelineDisplayMode(TimelineDisplayMode::Beats);
}

void MainComponent::resynthesizeIncremental()
{

  auto *project = getProject();
  if (!project || !editorController)
  {
    return;
  }

  if (project->isPolyphonic())
  {
    renderPolyphonicEdits();
    return;
  }

  toolbar.showProgress(TR("progress.synthesizing"));
  toolbar.setProgress(-1.0f);
  setToolGroupEnabled(false);

  if (isPluginMode() && onRequestBackendRender)
  {
    backendRenderRunning = true;
    onRequestBackendRender(*project);
    return;
  }

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->resynthesizeIncrementalAsync(
      *project,
      [safeThis](const juce::String &message)
      {
        if (safeThis == nullptr)
          return;
        safeThis->toolbar.showProgress(message);
      },
      [safeThis](bool success)
      {
        if (safeThis == nullptr)
          return;

        safeThis->setToolGroupEnabled(true);
        safeThis->toolbar.hideProgress();
        safeThis->lastRenderSucceeded = success;

        if (!success)
        {
          return;
        }

        safeThis->pianoRoll.invalidateWaveformCache();
        safeThis->pianoRoll.repaint();
        if (safeThis->isPluginMode())
          safeThis->notifyProjectDataChanged();
      },
      pendingIncrementalResynth,
      isPluginMode());
}

void MainComponent::refreshPolyphonicSelectionBar()
{
  PolyphonicSelectionBar::State state;
  if (auto *project = getProject(); project != nullptr && pianoRoll.isPolyphonicActive())
  {
    const auto &layer = pianoRoll.getPolyphonicLayer();
    state.referenceHz = project->getPitchReferenceHz();
    if (const auto pitch = layer.getSelectionPitch(state.referenceHz))
    {
      state.hasSelection = true;
      state.midi = pitch->midi;
      state.notesDiffer = pitch->notesDiffer;
      state.centsDiffer = pitch->centsDiffer;
    }
    state.levelDb = layer.getSelectionGainDb();
  }
  toolbar.getPolyphonicSelectionBar().setState(state);
}

namespace
{
// The listed notes' entries of `edits`.
Project::PolyphonicEdits editsOf(const std::vector<int> &notes,
                                 const Project::PolyphonicEdits &edits)
{
  Project::PolyphonicEdits out;
  for (const int note : notes)
    if (const auto it = edits.find(note); it != edits.end())
      out.emplace(note, it->second);
  return out;
}

// `buffer` played `semitones` higher by reading it faster (shorter), or lower.
juce::AudioBuffer<float> resampledBySemitones(const juce::AudioBuffer<float> &buffer,
                                              float semitones)
{
  if (std::abs(semitones) < 1.0e-4f)
    return buffer;
  const double ratio = std::pow(2.0, static_cast<double>(semitones) / 12.0);
  const int inSamples = buffer.getNumSamples();
  const int outSamples = std::max(1, static_cast<int>(std::floor((inSamples - 4) / ratio)));
  juce::AudioBuffer<float> out(buffer.getNumChannels(), outSamples);
  for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
  {
    juce::LagrangeInterpolator interpolator;
    interpolator.process(ratio, buffer.getReadPointer(ch), out.getWritePointer(ch),
                         outSamples, inSamples, 0);
  }
  return out;
}
} // namespace

bool MainComponent::polyphonicAuditionShift(const std::vector<int> &notes,
                                            const Project::PolyphonicEdits &edits,
                                            float &shift) const
{
  const auto &cache = polyphonicAudition;
  const auto *project = getProject();
  if (!cache.ready || project == nullptr || project->getPolyphonicTake() != cache.take ||
      cache.notes != notes)
    return false;
  // The render holds for these edits when they differ from its own only in a
  // pitch shift common to every note (and where the notes sit in time).
  bool first = true;
  for (const int note : notes)
  {
    const auto at = [note](const Project::PolyphonicEdits &map) {
      const auto it = map.find(note);
      return it != map.end() ? it->second : polyphonic::NoteEdit{};
    };
    auto rendered = at(cache.edits);
    auto now = at(edits);
    const float delta = now.semitones - rendered.semitones;
    rendered.semitones = now.semitones = 0.0f;
    rendered.timeOffsetSeconds = now.timeOffsetSeconds = 0.0;
    if (!(rendered == now))
      return false;
    if (first)
      shift = delta;
    else if (std::abs(delta - shift) > 1.0e-4f)
      return false;
    first = false;
  }
  return !first;
}

void MainComponent::requestPolyphonicAuditionRender(std::vector<int> notes,
                                                    Project::PolyphonicEdits edits)
{
  if (editorController == nullptr)
    return;
  auto &cache = polyphonicAudition;
  const auto *project = getProject();
  auto take = project != nullptr ? project->getPolyphonicTake() : nullptr;
  if (take == cache.requestedTake && notes == cache.requestedNotes &&
      edits == cache.requestedEdits)
    return; // already asked for (or rendered)
  cache.requestedTake = take;
  cache.requestedNotes = notes;
  cache.requestedEdits = edits;
  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->renderPolyphonicAuditionAsync(
      notes, edits,
      [safeThis, take, notes, edits](juce::AudioBuffer<float> buffer) {
        if (safeThis == nullptr)
          return;
        auto &cache = safeThis->polyphonicAudition;
        cache.take = take;
        cache.notes = notes;
        cache.edits = edits;
        cache.buffer = std::move(buffer);
        cache.ready = cache.buffer.getNumSamples() > 0;
        // A drag already under way plays it now, at its current shift.
        if (safeThis->noteDragAuditionActive)
          safeThis->updatePolyphonicAudition();
      });
}

void MainComponent::prerenderPolyphonicAudition()
{
  if (!dragAuditionEnabled || editorController == nullptr || !pianoRoll.isPolyphonicActive())
    return;
  const auto *project = getProject();
  const auto take = project != nullptr ? project->getPolyphonicTake() : nullptr;
  if (take == nullptr || take->restoring)
    return;
  const auto &layer = pianoRoll.getPolyphonicLayer();
  const auto &edits = layer.currentEdits();
  std::vector<int> notes;
  for (const int note : layer.getSelection())
  {
    const auto it = edits.find(note);
    if (it == edits.end() || !it->second.mute)
      notes.push_back(note);
  }
  // A handful of notes: a whole selected passage is not pre-rendered.
  constexpr size_t kMaxPrerenderedNotes = 16;
  if (notes.empty() || notes.size() > kMaxPrerenderedNotes)
    return;
  float shift = 0.0f;
  auto own = editsOf(notes, edits);
  if (polyphonicAuditionShift(notes, own, shift))
    return; // the render on hand already serves them
  requestPolyphonicAuditionRender(std::move(notes), std::move(own));
}

void MainComponent::updatePolyphonicAudition()
{
  const auto notes = [this] {
    auto dragged = pianoRoll.getPolyphonicLayer().getDraggedNotes();
    std::sort(dragged.begin(), dragged.end());
    return dragged;
  }();
  if (notes.empty())
    return;
  const auto edits = editsOf(notes, pianoRoll.getPolyphonicLayer().currentEdits());
  float shift = 0.0f;
  auto &cache = polyphonicAudition;
  // The notes' own renders, made ahead of time.
  juce::AudioBuffer<float> mix;
  if (mixNoteAuditions(notes, edits, mix, shift))
  {
    if (!cache.played || std::abs(shift - cache.playedShift) > 1.0e-4f)
    {
      cache.played = true;
      cache.playedShift = shift;
      playPolyphonicAudition(resampledBySemitones(mix, shift));
    }
    return;
  }
  if (polyphonicAuditionShift(notes, edits, shift))
  {
    // Only a change of pitch starts the sound again.
    if (!cache.played || std::abs(shift - cache.playedShift) > 1.0e-4f)
    {
      cache.played = true;
      cache.playedShift = shift;
      playPolyphonicAudition(resampledBySemitones(cache.buffer, shift));
    }
    return;
  }
  cache.played = false;
  requestPolyphonicAuditionRender(notes, edits);
}

namespace
{
// Two edits that sound the same apart from a pitch shift and where they sit.
bool sameButPitchAndTime(polyphonic::NoteEdit a, polyphonic::NoteEdit b)
{
  a.semitones = b.semitones = 0.0f;
  a.timeOffsetSeconds = b.timeOffsetSeconds = 0.0;
  return a == b;
}

polyphonic::NoteEdit editAt(const Project::PolyphonicEdits &edits, int note)
{
  const auto it = edits.find(note);
  return it != edits.end() ? it->second : polyphonic::NoteEdit{};
}

// At most this many samples of note renders are kept (64 MB of floats).
constexpr size_t kMaxNoteAuditionSamples = 16u * 1024u * 1024u;
} // namespace

bool MainComponent::mixNoteAuditions(const std::vector<int> &notes,
                                     const Project::PolyphonicEdits &edits,
                                     juce::AudioBuffer<float> &mix, float &shift) const
{
  const auto *project = getProject();
  if (project == nullptr || notes.empty() || noteAuditionTake == nullptr ||
      project->getPolyphonicTake() != noteAuditionTake)
    return false;
  // Every note rendered, with what it has now but for one pitch shift common
  // to all of them; placed where each sits now.
  double first = std::numeric_limits<double>::max();
  double last = std::numeric_limits<double>::lowest();
  bool haveShift = false;
  for (const int note : notes)
  {
    const auto it = noteAuditions.find(note);
    if (it == noteAuditions.end())
      return false;
    const auto now = editAt(edits, note);
    if (!sameButPitchAndTime(it->second.edit, now))
      return false;
    const float delta = now.semitones - it->second.edit.semitones;
    if (!haveShift)
      shift = delta;
    else if (std::abs(delta - shift) > 1.0e-4f)
      return false;
    haveShift = true;
    const double start = it->second.startSeconds +
                         (now.timeOffsetSeconds - it->second.edit.timeOffsetSeconds);
    first = std::min(first, start);
    last = std::max(last, start + it->second.buffer.getNumSamples() /
                                      static_cast<double>(noteAuditionTake->analysis->params.sampleRate));
  }
  const double rate = noteAuditionTake->analysis->params.sampleRate;
  const int length = std::max(1, static_cast<int>(std::ceil((last - first) * rate)));
  mix.setSize(1, length);
  mix.clear();
  for (const int note : notes)
  {
    const auto &audition = noteAuditions.at(note);
    const auto now = editAt(edits, note);
    const double start = audition.startSeconds +
                         (now.timeOffsetSeconds - audition.edit.timeOffsetSeconds);
    const int at = juce::jlimit(0, length - 1, static_cast<int>(std::llround((start - first) * rate)));
    const int count = std::min(audition.buffer.getNumSamples(), length - at);
    if (count > 0)
      mix.addFrom(0, at, audition.buffer, 0, 0, count);
  }
  return true;
}

void MainComponent::refreshNoteAuditions()
{
  if (editorController == nullptr || noteDragAuditionActive)
    return;
  const auto *project = getProject();
  const auto take = project != nullptr && pianoRoll.isPolyphonicActive()
                        ? project->getPolyphonicTake()
                        : nullptr;
  if (!dragAuditionEnabled || take == nullptr || take->restoring)
  {
    if (noteAuditionTake != nullptr || noteAuditionRequestedFor)
    {
      editorController->cancelPolyphonicPrerender();
      noteAuditionTake = nullptr;
      noteAuditions.clear();
      noteAuditionSamples = 0;
      noteAuditionRequestedFor.reset();
    }
    return;
  }
  if (take != noteAuditionTake)
  {
    editorController->cancelPolyphonicPrerender();
    noteAuditionTake = take;
    noteAuditions.clear();
    noteAuditionSamples = 0;
    noteAuditionRequestedFor.reset();
  }
  const auto &edits = project->getPolyphonicEdits();
  if (noteAuditionRequestedFor && *noteAuditionRequestedFor == edits)
    return; // asked for these already

  // The notes still to render (or rendered with something else than a pitch
  // shift or a move), nearest to the view first.
  const auto &analysis = *take->analysis;
  const double viewCentre =
      (pianoRoll.getScrollX() + pianoRoll.getWidth() * 0.5) /
      std::max(1.0f, pianoRoll.getPixelsPerSecond());
  std::vector<std::pair<double, int>> order;
  for (int i = 0; i < static_cast<int>(analysis.notes.size()); ++i)
  {
    const auto &note = analysis.notes[static_cast<size_t>(i)];
    const auto edit = editAt(edits, i);
    if (!note.active || edit.mute)
      continue;
    if (const auto it = noteAuditions.find(i);
        it != noteAuditions.end() && sameButPitchAndTime(it->second.edit, edit))
      continue;
    const double start = analysis.frameToSeconds(note.startFrame) + edit.timeOffsetSeconds;
    order.emplace_back(std::abs(start - viewCentre), i);
  }
  // Pasted notes (copies, keyed below zero) are dragged like any other.
  for (auto it = edits.begin(); it != edits.end() && polyphonic::isCopyKey(it->first); ++it)
  {
    const int source = it->second.copyOf;
    if (it->second.mute || source < 0 || source >= static_cast<int>(analysis.notes.size()) ||
        !analysis.notes[static_cast<size_t>(source)].active)
      continue;
    if (const auto done = noteAuditions.find(it->first);
        done != noteAuditions.end() && sameButPitchAndTime(done->second.edit, it->second))
      continue;
    const double start = analysis.frameToSeconds(analysis.notes[static_cast<size_t>(source)].startFrame) +
                         it->second.timeOffsetSeconds;
    order.emplace_back(std::abs(start - viewCentre), it->first);
  }
  noteAuditionRequestedFor = edits;
  if (order.empty())
    return;
  std::sort(order.begin(), order.end());
  std::vector<int> notes;
  notes.reserve(order.size());
  for (const auto &[distance, note] : order)
    notes.push_back(note);

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->prerenderPolyphonicNotesAsync(
      take, edits, std::move(notes),
      [safeThis, take, edits](int note, juce::AudioBuffer<float> buffer, double start) {
        if (safeThis == nullptr || safeThis->noteAuditionTake != take)
          return;
        auto &cache = safeThis->noteAuditions;
        size_t total = safeThis->noteAuditionSamples;
        if (const auto it = cache.find(note); it != cache.end())
          total -= static_cast<size_t>(it->second.buffer.getNumSamples());
        if (total + static_cast<size_t>(buffer.getNumSamples()) > kMaxNoteAuditionSamples)
          return; // over budget: that note renders when it is dragged
        safeThis->noteAuditionSamples = total + static_cast<size_t>(buffer.getNumSamples());
        cache[note] = {editAt(edits, note), std::move(buffer), start};
      });
}

void MainComponent::playPolyphonicAudition(const juce::AudioBuffer<float> &source)
{
  auto *project = getProject();
  if (project == nullptr || source.getNumSamples() == 0 || !noteDragAuditionActive)
    return;
  const double rate = static_cast<double>(std::max(1, project->getAudioData().sampleRate));
  // Played once, not looped: each new pitch starts the notes again from their
  // start and they then stop. A short fade-out so a render trimmed mid-sound
  // does not end on a click.
  juce::AudioBuffer<float> buffer;
  buffer.makeCopyOf(source);
  const int fade = std::min(buffer.getNumSamples(), static_cast<int>(rate * 0.01));
  if (fade > 0)
    buffer.applyGainRamp(buffer.getNumSamples() - fade, fade, 1.0f, 0.0f);
  if (isPluginMode())
  {
    // Through the host's preview, as the vocal drag audition: the preview
    // range starts it on the notes' clip, the audition buffer replaces it.
    if (!noteDragAuditionBackendPreviewStarted && onRequestBackendPreview)
    {
      onRequestBackendPreview(*project, noteDragAuditionStartFrame, noteDragAuditionEndFrame);
      noteDragAuditionBackendPreviewStarted = true;
    }
    if (onRequestDragAudition)
      onRequestDragAudition(buffer, rate, false);
    return;
  }
  if (auto *engine = editorController ? editorController->getAudioEngine() : nullptr)
    engine->beginAuditionLoop(buffer, rate, false);
}

void MainComponent::auditionPolyphonicNotes(const std::vector<int> &notes)
{
  if (!dragAuditionEnabled || notes.empty() || editorController == nullptr)
    return;
  auto *project = getProject();
  const auto take = project != nullptr ? project->getPolyphonicTake() : nullptr;
  if (take == nullptr || !take->hasAnalysis() || take->restoring)
    return;

  if (!noteDragAuditionActive)
  {
    noteDragAuditionActive = true;
    noteDragAuditionBackendPreviewStarted = false;
    polyphonicAudition.played = false;
    if (!isPluginMode())
    {
      auto *engine = editorController->getAudioEngine();
      if (engine == nullptr)
      {
        noteDragAuditionActive = false;
        return;
      }
      noteDragAuditionWasPlaying = engine->isPlaying();
      noteDragAuditionReturnTime = engine->getPosition();
    }

    // The plugin's preview range: where the notes sit (host frames).
    const auto edits = pianoRoll.getPolyphonicLayer().currentEdits();
    const auto &analysis = *take->analysis;
    double first = std::numeric_limits<double>::max();
    double last = 0.0;
    for (const int key : notes)
    {
      const auto it = edits.find(key);
      const auto edit = it != edits.end() ? it->second : polyphonic::NoteEdit{};
      const int index = polyphonic::sourceNote(key, edit); // a copy: its source note
      if (index < 0 || index >= static_cast<int>(analysis.notes.size()))
        continue;
      const auto &note = analysis.notes[static_cast<size_t>(index)];
      const auto map = polyphonic::stretchMap(analysis, index, edit);
      const double lastOut =
          map.cuts() ? map.end + 1.0 : map.outputFrame(note.endFrame + 1.0);
      first = std::min(first, analysis.frameToSeconds(note.startFrame) + edit.timeOffsetSeconds);
      last = std::max(last, analysis.frameToSeconds(lastOut) + edit.timeOffsetSeconds);
    }
    const double framesPerSecond =
        static_cast<double>(std::max(1, project->getAudioData().sampleRate)) / HOP_SIZE;
    noteDragAuditionStartFrame =
        std::max(0, static_cast<int>(std::floor(std::max(0.0, first) * framesPerSecond)));
    noteDragAuditionEndFrame = std::max(noteDragAuditionStartFrame + 1,
                                        static_cast<int>(std::ceil(last * framesPerSecond)));
  }
  updatePolyphonicAudition();
}

void MainComponent::auditionAssignment()
{
  if (!dragAuditionEnabled || editorController == nullptr || !pianoRoll.isPolyphonicActive())
    return;
  auto *project = getProject();
  const auto take = project != nullptr ? project->getPolyphonicTake() : nullptr;
  if (take == nullptr || take->analysis == nullptr)
    return;
  const auto audition = pianoRoll.getPolyphonicLayer().getAssignmentAudition();
  if (audition.note < 0)
    return;

  const auto &analysis = *take->analysis;
  const int frames = audition.separated
                         ? analysis.notes[static_cast<size_t>(audition.note)].numFrames()
                         : static_cast<int>(audition.f0.size());
  const int startFrame = audition.separated
                             ? analysis.notes[static_cast<size_t>(audition.note)].startFrame
                             : audition.startFrame;
  if (!noteDragAuditionActive)
  {
    noteDragAuditionActive = true;
    noteDragAuditionBackendPreviewStarted = false;
    polyphonicAudition.played = false;
    if (!isPluginMode())
    {
      auto *engine = editorController->getAudioEngine();
      if (engine == nullptr)
      {
        noteDragAuditionActive = false;
        return;
      }
      noteDragAuditionWasPlaying = engine->isPlaying();
      noteDragAuditionReturnTime = engine->getPosition();
    }
    // The plug-in's preview range: where the note sits (host frames).
    const double framesPerSecond =
        static_cast<double>(std::max(1, project->getAudioData().sampleRate)) / HOP_SIZE;
    noteDragAuditionStartFrame = std::max(
        0, static_cast<int>(std::floor(analysis.frameToSeconds(startFrame) * framesPerSecond)));
    noteDragAuditionEndFrame = std::max(
        noteDragAuditionStartFrame + 1,
        static_cast<int>(std::ceil(analysis.frameToSeconds(startFrame + frames) * framesPerSecond)));
  }

  if (audition.separated)
  {
    // The note's own sound: the drag audition's renders (no edits here).
    polyphonicAudition.played = false;
    updatePolyphonicAudition();
    return;
  }
  // A tone along the pitch it stands for, at the take's rate.
  const auto tone = notetone::render(audition.f0, audition.level, analysis.params.sampleRate,
                                     analysis.params.hop);
  if (tone.empty())
    return;
  juce::AudioBuffer<float> buffer(1, static_cast<int>(tone.size()));
  buffer.copyFrom(0, 0, tone.data(), static_cast<int>(tone.size()));
  polyphonicAudition.played = false; // back on the note itself, it plays again
  playPolyphonicAudition(buffer);
}

void MainComponent::renderPolyphonicEdits(bool showProgress)
{
  if (editorController == nullptr)
    return;
  // The plugin renders on the host's backend and publishes the render to the
  // host (finishBackendRender hides the progress again).
  if (isPluginMode())
  {
    auto *project = getProject();
    if (project == nullptr || !onRequestBackendRender)
      return;
    if (showProgress)
    {
      toolbar.showProgress(TR("progress.synthesizing"));
      toolbar.setProgress(-1.0f);
    }
    backendRenderRunning = true;
    onRequestBackendRender(*project);
    return;
  }
  // An opened take whose masks are still being rebuilt renders once they are
  // (restorePolyphonicTake); its edits wait until then.
  if (auto *project = getProject(); project != nullptr)
    if (const auto take = project->getPolyphonicTake(); take != nullptr && take->restoring)
      return;

  if (showProgress) {
    toolbar.showProgress(TR("progress.synthesizing"));
    toolbar.setProgress(-1.0f);
  }

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->renderPolyphonicAsync([safeThis, showProgress](bool rendered) {
    if (safeThis == nullptr)
      return;
    safeThis->lastRenderSucceeded = rendered;
    if (showProgress)
      safeThis->toolbar.hideProgress();
    auto *project = safeThis->getProject();
    if (!rendered || project == nullptr)
      return;
    // In note assignment mode the recording itself plays; the render is
    // loaded when the mode is left.
    if (auto *engine = safeThis->editorController->getAudioEngine();
        engine != nullptr && !safeThis->polyphonicAssignmentMode)
      engine->loadWaveform(project->getPlaybackBuffer(),
                           project->getAudioData().sampleRate, true);
    // A note lengthened past the end makes the take longer (and undoing it
    // shorter again).
    safeThis->toolbar.setTotalTime(project->getAudioData().getDuration());
    safeThis->pianoRoll.invalidateWaveformCache();
    safeThis->pianoRoll.refreshTimelineExtent();
    safeThis->pianoRollView.refreshOverview();
  });
}

void MainComponent::setPolyphonicAssignmentMode(bool enabled, bool reloadPlayback)
{
  auto *project = getProject();
  if (enabled && (project == nullptr || !project->isPolyphonic()))
    enabled = false;
  toolbar.setNoteAssignmentMode(enabled);
  if (enabled == polyphonicAssignmentMode)
    return;
  polyphonicAssignmentMode = enabled;
  pianoRoll.setPolyphonicAssignmentMode(enabled);
  // Its tools are Select and Split (split and merge notes). It always starts
  // with Select, so a first click never splits a note, and gives the editor
  // back the tool it had (shared with vocal takes) when it is left.
  if (enabled)
  {
    editModeBeforeAssignment = pianoRoll.getEditMode();
    setEditMode(EditMode::Select);
  }
  else if (editModeBeforeAssignment)
  {
    setEditMode(*editModeBeforeAssignment);
    editModeBeforeAssignment.reset();
  }
  // The toolbar's Note / Cent / Level edit notes, not their detection.
  toolbar.getPolyphonicSelectionBar().setEnabled(!enabled);

  // What is heard follows what is shown: the recording as it is while
  // assigning, the render again afterwards. The plug-in's host plays the
  // clip, so the processor switches it (setOriginalPlayback).
  if (isPluginMode() && onOriginalPlaybackChanged)
    onOriginalPlaybackChanged(enabled);
  if (reloadPlayback && project != nullptr && !isPluginMode() && editorController != nullptr)
    if (auto *engine = editorController->getAudioEngine())
    {
      const auto take = project->getPolyphonicTake();
      if (enabled && take != nullptr && take->source.getNumSamples() > 0)
        engine->loadWaveform(take->source,
                             static_cast<int>(std::lround(take->sourceRate)), true);
      else
        engine->loadWaveform(project->getPlaybackBuffer(),
                             project->getAudioData().sampleRate, true);
    }
  syncNoteAssignmentSlider();
  refreshPolyphonicSelectionBar();
  pianoRollView.refreshOverview();
}

void MainComponent::syncNoteAssignmentSlider()
{
  auto &slider = toolbar.getNoteAssignmentSlider();
  const auto *project = getProject();
  const auto take = project != nullptr ? project->getPolyphonicTake() : nullptr;
  if (take == nullptr || take->analysis == nullptr)
    return;
  const auto &params = take->analysis->params;
  slider.setDefaultBall(polyphonic::Params{}.activationThresholdFor(params.detectionMode));
  slider.setBall(polyphonicassignment::thresholdOf(params));
  pianoRoll.getPolyphonicLayer().setCandidateThreshold(slider.getBracket());
}

void MainComponent::rebuildPolyphonicAssignment()
{
  auto *project = getProject();
  const auto pending = project != nullptr ? project->getPendingPolyphonicRestore() : nullptr;
  const auto take = project != nullptr ? project->getPolyphonicTake() : nullptr;
  if (pending == nullptr || take == nullptr || !take->restoring ||
      take->source.getNumSamples() == 0 || take->sourceRate <= 0.0 ||
      pending == assignmentRebuildRunning)
    return;
  const bool ours = std::any_of(assignmentRestores.begin(), assignmentRestores.end(),
                                [&](const auto &weak) { return weak.lock() == pending; });
  if (!ours)
    return;

  if (assignmentRebuildCancel)
    assignmentRebuildCancel->store(true);
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  assignmentRebuildCancel = cancel;
  assignmentRebuildRunning = pending;
  auto source = std::make_shared<juce::AudioBuffer<float>>();
  source->makeCopyOf(take->source);
  const double rate = take->sourceRate;
  if (!assignmentRebuildPool)
    assignmentRebuildPool = std::make_unique<juce::ThreadPool>(1);

  toolbar.showProgress(TR("progress.assigning_notes"));
  toolbar.setProgress(-1.0f);
  juce::Component::SafePointer<MainComponent> safeThis(this);
  const Project *target = project;
  assignmentRebuildPool->addJob([safeThis, target, pending, source, rate, cancel]() {
    std::shared_ptr<const PolyphonicTake> restored;
    try
    {
      restored = EditorController::restorePolyphonicTake(*pending, std::move(*source), rate,
                                                         cancel.get());
    }
    catch (const std::exception &e)
    {
      AppLogger::log("Note assignment rebuild failed: " + juce::String(e.what()));
    }
    catch (...)
    {
      AppLogger::log("Note assignment rebuild failed");
    }
    if (cancel->load())
      return;
    juce::MessageManager::callAsync([safeThis, target, pending, restored, cancel]() {
      if (safeThis != nullptr && !cancel->load())
        safeThis->finishPolyphonicAssignmentRebuild(target, pending, restored);
    });
  });
}

void MainComponent::finishPolyphonicAssignmentRebuild(
    const Project *target, std::shared_ptr<const PolyphonicRestore> pending,
    std::shared_ptr<const PolyphonicTake> restored)
{
  if (assignmentRebuildRunning == pending)
    assignmentRebuildRunning = nullptr;
  toolbar.hideProgress();
  auto *project = getProject();
  if (project == nullptr || project != target ||
      project->getPendingPolyphonicRestore() != pending)
  {
    // Another clip is shown, or the assignment changed again meanwhile.
    rebuildPolyphonicAssignment();
    return;
  }
  if (restored == nullptr)
  {
    // Drawn from its notes; it renders nothing until reassigned or analysed again.
    AppLogger::log("Note assignment rebuild did not finish");
    return;
  }

  // Edits made meanwhile (and their undo steps) stay: they live in the project.
  project->setPolyphonicTake(restored);
  project->setPendingPolyphonicRestore(nullptr);
  pianoRoll.repaint();
  pianoRollView.refreshOverview();
  refreshPolyphonicSelectionBar();
  notifyProjectDataChanged();
  // Always rendered: the previous render may hold edits of notes that are no
  // longer active.
  renderPolyphonicEdits(false);
}

void MainComponent::onNoteSelected(Note *note)
{
  parameterPanel.setSelectedNote(note);
}

void MainComponent::onPitchEdited()
{
  pianoRoll.repaint();
  pianoRollView.refreshOverview();
  parameterPanel.updateFromNote();
}

void MainComponent::onZoomChanged(float pixelsPerSecond)
{
  if (isSyncingZoom)
    return;

  isSyncingZoom = true;

  // Update all components with zoom centered on cursor
  pianoRoll.setPixelsPerSecond(pixelsPerSecond, true);
  toolbar.setZoom(pixelsPerSecond);
  pianoRollView.repaintOverviewViewport();

  isSyncingZoom = false;
}

void MainComponent::notifyProjectDataChanged()
{
  if (onProjectDataChanged)
    onProjectDataChanged();
}

void MainComponent::undo()
{
  pianoRoll.flushPendingAccessibilityCommit();
  // Restore any transient anchor preview before changing history.
  pianoRoll.cancelPitchDrawingPreview();

  if (undoManager && undoManager->canUndo())
  {
    const auto actionName = undoManager->getUndoName();
    LOG("history: undo " + actionName);
    afterHistoryChange(undoManager->undo());
    if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
      AccessibilityUI::ScreenReaderAnnouncer::announce(
          pianoRoll, TR("command.undo") + ": " + actionName);
  }
}

void MainComponent::redo()
{
  pianoRoll.flushPendingAccessibilityCommit();
  // Restore any transient anchor preview before changing history.
  pianoRoll.cancelPitchDrawingPreview();

  if (undoManager && undoManager->canRedo())
  {
    const auto actionName = undoManager->getRedoName();
    LOG("history: redo " + actionName);
    afterHistoryChange(undoManager->redo());
    if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
      AccessibilityUI::ScreenReaderAnnouncer::announce(
          pianoRoll, TR("command.redo") + ": " + actionName);
  }
}

void MainComponent::afterHistoryChange(bool requiresResynthesis)
{
  pianoRoll.noteListChanged(); // undoing a split or merge adds or removes notes
  parameterPanel.updateFromNote();
  pianoRoll.invalidateBasePitchCache(); // Refresh cache after note split etc.
  pianoRoll.repaint();
  pianoRollView.refreshOverview();

  if (requiresResynthesis && getProject())
  {
    // Don't mark all notes as dirty - the action marked the notes it changed
    // and set any F0 dirty range. This avoids synthesizing the entire project.
    resynthesizeIncremental();
  }

  // Update command states (undo/redo availability changed)
  if (commandManager)
    commandManager->commandStatusChanged();
}

void MainComponent::setEditMode(EditMode mode)
{
  pianoRoll.setEditMode(mode);
  toolbar.setEditMode(mode);

  // Update command states (draw mode toggle state changed)
  if (commandManager)
    commandManager->commandStatusChanged();

  juce::String modeLabel;
  switch (mode)
  {
    case EditMode::Select:       modeLabel = TR("command.main_tool"); break;
    case EditMode::Split:        modeLabel = TR("command.split_tool"); break;
    case EditMode::PitchDrawing: modeLabel = TR("command.pitch_drawing_tool"); break;
    case EditMode::Timing:       modeLabel = TR("command.timing_tool"); break;
  }
  if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() && modeLabel.isNotEmpty())
  {
    const auto hint = getEditModeHint(mode);
    AccessibilityUI::ScreenReaderAnnouncer::announce(
        pianoRoll, hint.isEmpty() ? modeLabel : modeLabel + ". " + hint);
  }
}

juce::String MainComponent::getEditModeHint(EditMode mode) const
{
  using AccessibilityUI::PianoRollAccessibilityController;
  switch (mode)
  {
    case EditMode::Split:
    {
      // Splitting from the keyboard works on vocal takes only, and its key
      // can be changed in Preferences.
      if (pianoRoll.isPolyphonicActive() || commandManager == nullptr)
        return {};
      const auto keys = commandManager->getKeyMappings()->getKeyPressesAssignedToCommand(
          CommandIDs::a11ySplitNote);
      return keys.isEmpty() ? juce::String()
                            : TR("a11y.tool_split_hint")
                                  .replace("{key}", keys.getReference(0).getTextDescription());
    }
    case EditMode::PitchDrawing:
      return PianoRollAccessibilityController::localizeModifierNames(TR("a11y.tool_draw_hint"));
    case EditMode::Timing:
      return PianoRollAccessibilityController::localizeModifierNames(TR("a11y.tool_timing_hint"));
    case EditMode::Select:
      break;
  }
  return {};
}

void MainComponent::setToolGroupEnabled(bool enabled)
{
  toolGroupEnabled = enabled;
  toolbar.setToolGroupEnabled(enabled);

  if (commandManager)
    commandManager->commandStatusChanged();
}

void MainComponent::segmentIntoNotes()
{
  auto *project = getProject();
  if (!project || !editorController)
    return;

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->segmentIntoNotesAsync(
      [safeThis](Project &projectRef)
      {
        if (safeThis == nullptr)
          return;
        safeThis->pianoRoll.setProject(&projectRef);
        safeThis->pianoRollView.setProject(&projectRef);
        safeThis->parameterPanel.updateFromNote();
      },
      [safeThis]()
      {
        if (safeThis == nullptr)
          return;
        safeThis->pianoRoll.invalidateBasePitchCache();
        safeThis->pianoRoll.repaint();
      });
}

void MainComponent::segmentIntoNotes(Project &targetProject)
{
  if (editorController)
  {
    editorController->segmentIntoNotes(targetProject, [this]()
                                       {
      pianoRoll.invalidateBasePitchCache();
      pianoRoll.repaint(); },
                                       [this](double progress)
                                       { showAnalysisProgress(progress); });
    hideAnalysisProgress();
  }
}

void MainComponent::showProgressOverlay(const juce::String &title,
                                        double progress)
{
  pianoRollView.dismissPitchCenterPopup();
  progressPopup.setTitle(title);
  progressPopup.setProgress(progress);
  if (!progressBackdrop.isVisible())
    progressBackdrop.setVisible(true);
  progressBackdrop.toFront(false);

  if (!progressPopup.isVisible())
    progressPopup.setVisible(true);
  progressPopup.toFront(false);
}

void MainComponent::hideProgressOverlay()
{
  if (progressPopup.isVisible())
    progressPopup.setVisible(false);
  if (progressBackdrop.isVisible())
    progressBackdrop.setVisible(false);
}

bool MainComponent::isHardFileOperationBlocked() const
{
  return isFileOperationActive() || isLoadingAudio.load();
}

bool MainComponent::isRenderBusy() const
{
  if (pendingIncrementalResynth.load())
    return true;
  if (editorController &&
      (editorController->isInferenceBusy() || editorController->isLoading()))
    return true;
  return false;
}

juce::String MainComponent::waitingForBackgroundTitle() const
{
  if (editorController && editorController->isLoading())
    return TR("progress.preparing_project");
  return TR("progress.rendering");
}

void MainComponent::queueFileOperation(std::function<void()> operation)
{
  if (isHardFileOperationBlocked())
    return;

  pianoRoll.flushPendingAccessibilityCommit();
  pendingFileOperation = std::move(operation);
  toolbar.hideProgress();
  showProgressOverlay(waitingForBackgroundTitle(), 0.0);
  if (commandManager)
    commandManager->commandStatusChanged();
}

void MainComponent::startFileOperation(const juce::String &title,
                                       std::function<void()> work)
{
  if (fileOperationThread.joinable())
    fileOperationThread.join();

  pianoRoll.flushPendingAccessibilityCommit();
  fileOperationTitle = title;
  fileOperationProgress.store(0.0);
  fileOperationActive.store(true);
  toolbar.hideProgress();
  showProgressOverlay(title, 0.0);
  if (commandManager)
    commandManager->commandStatusChanged();

  fileOperationThread = std::thread(std::move(work));
}

void MainComponent::setFileOperationProgress(double progress)
{
  fileOperationProgress.store(juce::jlimit(0.0, 1.0, progress));
}

void MainComponent::finishFileOperation()
{
  if (fileOperationThread.joinable())
    fileOperationThread.join();

  fileOperationActive.store(false);
  fileOperationTitle.clear();
  hideProgressOverlay();
  if (commandManager)
    commandManager->commandStatusChanged();
}

bool MainComponent::resumePendingClose(bool shouldClose)
{
  auto closeCallback = std::move(pendingCloseCallback);
  pendingCloseCallback = nullptr;
  if (!shouldClose || !closeCallback)
    return false;

  requestClose(std::move(closeCallback));
  return true;
}

void MainComponent::showAnalysisProgress(double progress)
{
  if (isFileOperationActive())
    return;
  // The plug-in announces its own analysis; see setStatusMessage().
  if (!isPluginMode() && !progressPopup.isVisible())
    toolbar.setStatusMessage(TR("progress.analyzing"));
  showProgressOverlay(TR("progress.analyzing_title"), progress);
}

void MainComponent::hideAnalysisProgress()
{
  if (isFileOperationActive())
    return;
  const bool wasShowing = progressPopup.isVisible();
  if (wasShowing)
    toolbar.setStatusMessage({}); // so the next analysis is announced again
  hideProgressOverlay();

  // If the window opened during analysis, initial focus fell back to the
  // toolbar; move focus to the piano roll once analysis finishes so keyboard
  // shortcuts work without clicking first.
  if (wasShowing && !pianoRoll.hasKeyboardFocus(false) &&
      juce::Process::isForegroundProcess())
  {
    auto *focused = juce::Component::getCurrentlyFocusedComponent();
    const bool focusInsideEditor =
        focused != nullptr &&
        (focused == this || isParentOf(focused) || focused == getParentComponent());
    auto *peer = getPeer();
    if (focusInsideEditor || (peer != nullptr && peer->isFocused()))
      focusInitialAccessibilityTarget();
  }

  if (wasShowing && AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
  {
    if (auto *project = getProject())
    {
      int count = 0;
      if (pianoRoll.isPolyphonicActive())
      {
        count = static_cast<int>(
            pianoRoll.getPolyphonicLayer().getOrderedNotesForNavigation().size());
      }
      else
      {
        for (const auto &n : project->getNotes())
          if (!n.isRest())
            ++count;
      }
      AccessibilityUI::ScreenReaderAnnouncer::announce(
          pianoRoll,
          TR("a11y.ready_notes")
              .replace("{ready}", TR("progress.ready"))
              .replace("{count}", juce::String(count)),
          false);
    }
  }
}

void MainComponent::showBackendRender()
{
  toolbar.showProgress(TR("progress.synthesizing"));
  toolbar.setProgress(-1.0f);
  // As when the render starts here: a polyphonic one leaves the tools on.
  if (const auto *project = getProject(); project == nullptr || !project->isPolyphonic())
    setToolGroupEnabled(false);
  backendRenderRunning = true;
}

void MainComponent::finishBackendRender(bool success)
{
  setToolGroupEnabled(true);
  toolbar.hideProgress();
  backendRenderRunning = false;
  lastRenderSucceeded = success;

  if (!success)
    return;

  pianoRoll.invalidateWaveformCache();
  pianoRoll.repaint();
}

void MainComponent::showSettings()
{
  if (isReleasePluginBuild())
    return;

  if (!settingsOverlay)
  {
    // Pass AudioDeviceManager only in standalone mode
    juce::AudioDeviceManager *deviceMgr = nullptr;
    if (!isPluginMode() && editorController &&
        editorController->getAudioEngine())
      deviceMgr = &editorController->getAudioEngine()->getDeviceManager();

    settingsOverlay =
        std::make_unique<SettingsOverlay>(settingsManager.get(), deviceMgr);
    addAndMakeVisible(settingsOverlay.get());
    settingsOverlay->setVisible(false);
    settingsOverlay->onClose = [this]()
    {
      // Restore focus before hiding the overlay so it stays in the editor.
      auto *previous = preOverlayFocus.getComponent();
#if !JUCE_MAC
      if (previous == &menuBar || (previous != nullptr && menuBar.isParentOf(previous)))
        previous = nullptr;
#endif
      restoreDialogFocus(previous, &pianoRoll);
      preOverlayFocus = nullptr;
      if (settingsOverlay)
        settingsOverlay->setVisible(false);
    };

    settingsOverlay->getSettingsComponent()->onSettingsChanged = [this]()
    {
      settingsManager->applySettings();
      reloadInferenceModels(true);
      // Execution provider or device may have changed; both decide what the
      // Rendering card's device row offers.
      refreshRenderDeviceOptions();
    };
    settingsOverlay->getSettingsComponent()->canChangeDevice = [this]()
    {
      return !isInferenceBusy();
    };
    settingsOverlay->getSettingsComponent()->onPitchDetectorChanged =
        [this](PitchDetectorType type)
    {
      if (editorController)
        editorController->setPitchDetectorType(type);
    };
    settingsOverlay->getSettingsComponent()->onShowSegmentsDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowSegmentsDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowSegmentsDebug(show);
      pianoRollView.setShowSegmentsDebug(show);
      pianoRollView.refreshOverview();
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowGameValuesDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowGameValuesDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowGameValuesDebug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowNoteFramesDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowNoteFramesDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowNoteFramesDebug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowUvInterpolationDebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowUvInterpolationDebug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowUvInterpolationDebug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowActualF0DebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowActualF0Debug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowActualF0Debug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowCleanedF0DebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowCleanedF0Debug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowCleanedF0Debug(show);
      pianoRoll.repaint();
    };
    settingsOverlay->getSettingsComponent()->onShowVocoderF0DebugChanged =
        [this](bool show)
    {
      if (settingsManager)
      {
        settingsManager->setShowVocoderF0Debug(show);
        settingsManager->saveConfig();
      }
      pianoRoll.setShowVocoderF0Debug(show);
      pianoRoll.repaint();
    };
  }

  preOverlayFocus = juce::Component::getCurrentlyFocusedComponent();
  settingsOverlay->setBounds(getLocalBounds());
  settingsOverlay->setVisible(true);
  settingsOverlay->toFront(false);
  juce::Component::SafePointer<SettingsOverlay> safeOverlay(settingsOverlay.get());
  juce::MessageManager::callAsync([safeOverlay]
  {
    if (auto *overlay = safeOverlay.getComponent();
        overlay != nullptr && overlay->isVisible() && overlay->isShowing())
      overlay->focusFirstControl();
  });
}

void MainComponent::applyStoredKeyMappings()
{
  appliedKeyMappingsVersion = NavigationShortcuts::getKeyMappingsVersion();
  if (!commandManager)
    return;
  auto *mappings = commandManager->getKeyMappings();
  const auto &stored = NavigationShortcuts::getKeyMappings();
  if (stored.isEmpty())
    mappings->resetToDefaultMappings();
  else if (const auto xml = juce::parseXML(stored))
    mappings->restoreFromXml(*xml);
  commandManager->commandStatusChanged();
}

void MainComponent::syncAccessibilityCommandRegistration()
{
  const bool srActive = AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive();
  if (srActive == accessibilityCommandsRegistered)
    return;

  accessibilityCommandsRegistered = srActive;
  if (!commandManager)
    return;

  commandManager->clearCommands();
  commandManager->registerAllCommandsForTarget(this);
  applyStoredKeyMappings();
  if (shortcutsOverlay != nullptr && shortcutsOverlay->isVisible())
    shortcutsOverlay->getPanel().setCommandManager(commandManager.get());
}

void MainComponent::showNavigationShortcuts()
{
  syncAccessibilityCommandRegistration();
  if (!shortcutsOverlay)
  {
    shortcutsOverlay = std::make_unique<NavigationShortcutsOverlay>();
    addChildComponent(shortcutsOverlay.get());
    shortcutsOverlay->onClose = [this]
    {
      auto *previous = preOverlayFocus.getComponent();
#if !JUCE_MAC
      if (previous == &menuBar || (previous != nullptr && menuBar.isParentOf(previous)))
        previous = nullptr;
#endif
      restoreDialogFocus(previous, &pianoRoll);
      preOverlayFocus = nullptr;
      if (shortcutsOverlay)
        shortcutsOverlay->setVisible(false);
    };
    // The piano roll reads the shortcuts on every gesture; only saving is left.
    shortcutsOverlay->getPanel().onChanged = [this]
    {
      if (settingsManager)
        settingsManager->saveConfig();
    };
  }

  // In a plug-in on macOS and Windows, Play/Pause has no key: the DAW keeps
  // Space (see getCommandInfo). Say so rather than show "None".
  auto &shortcutsPanel = shortcutsOverlay->getPanel();
 #if JUCE_LINUX || JUCE_BSD
  const bool spaceLeftToHost = false;
 #else
  const bool spaceLeftToHost = isPluginMode();
 #endif
  shortcutsPanel.setEmptyKeyNote(CommandIDs::playPause,
                                 spaceLeftToHost ? TR("shortcuts.space_in_daw") : juce::String(),
                                 TR("shortcuts.space_in_daw_tooltip"));
  shortcutsPanel.setCommandManager(commandManager.get());
  preOverlayFocus = juce::Component::getCurrentlyFocusedComponent();
  shortcutsOverlay->setBounds(getLocalBounds());
  shortcutsOverlay->setVisible(true);
  shortcutsOverlay->toFront(false);
  shortcutsOverlay->focusFirstControl();
}

bool MainComponent::isInterestedInFileDrag(const juce::StringArray &files)
{
  if (isPluginMode() || isHardFileOperationBlocked())
    return false;

  for (const auto &file : files)
  {
    if (file.endsWithIgnoreCase(".pitchnet") || file.endsWithIgnoreCase(".wav") ||
        file.endsWithIgnoreCase(".mp3") ||
        file.endsWithIgnoreCase(".flac") || file.endsWithIgnoreCase(".aiff") ||
        file.endsWithIgnoreCase(".ogg") || file.endsWithIgnoreCase(".m4a"))
      return true;
  }
  return false;
}

void MainComponent::filesDropped(const juce::StringArray &files, int /*x*/,
                                 int /*y*/)
{
  if (files.isEmpty())
    return;

  openFileFromPath(juce::File(files[0]));
}

void MainComponent::openFileFromPath(const juce::File &file)
{
  if (isPluginMode())
    return;

  if (!file.existsAsFile())
    return;

  if (!juce::MessageManager::getInstance()->isThisTheMessageThread())
  {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, file]()
                                    {
      if (safeThis != nullptr)
        safeThis->openFileFromPath(file); });
    return;
  }

  if (file.hasFileExtension("pitchnet") || file.hasFileExtension(".pitchnet"))
    openProjectFile(file);
  else
    loadAudioFile(file);
}

void MainComponent::setHostAudio(const juce::AudioBuffer<float> &buffer,
                                 double sampleRate,
                                 double timelineOffsetSeconds)
{
  if (!isPluginMode())
    return;

  if (!editorController)
    return;

  showAnalysisProgress(0.0);

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->setHostAudioAsync(
      buffer, sampleRate,
      [safeThis](double p, const juce::String &msg)
      {
        if (safeThis == nullptr)
          return;
        juce::MessageManager::callAsync([safeThis, p, msg]()
                                        {
          if (safeThis == nullptr)
            return;

          safeThis->toolbar.hideProgress();
          safeThis->showAnalysisProgress(p); });
      },
      [safeThis, timelineOffsetSeconds](const juce::AudioBuffer<float> &original)
      {
        if (safeThis == nullptr)
          return;

        if (safeThis->undoManager)
          safeThis->undoManager->clear();

        auto *project = safeThis->getProject();
        if (!project)
          return;

        project->getAudioData().timelineOffsetSeconds =
            std::max(0.0, timelineOffsetSeconds);

        safeThis->pianoRoll.setProject(project);
        safeThis->pianoRollView.setProject(project);
        safeThis->parameterPanel.setProject(project);
        safeThis->toolbar.setTotalTime(project->getAudioData().getDuration());
        safeThis->toolbar.setTransportEnabled(true);
        safeThis->applyCachedHostLoopRange();

        safeThis->fitAnalyzedPitchRangeToView(*project);

        auto *vocoder = safeThis->editorController
                            ? safeThis->editorController->getVocoder()
                            : nullptr;
        if (vocoder && !vocoder->isLoaded())
        {
          auto modelPath = PlatformPaths::getVocoderModelFile();
          if (modelPath.exists())
          {
            if (!vocoder->loadModel(modelPath))
            {
              juce::AlertWindow::showMessageBoxAsync(
                  juce::AlertWindow::WarningIcon, TR("error.inference_failed"),
                  TR("error.vocoder_load_failed") + "\n" +
                      modelPath.getFullPathName() + "\n\n" +
                      TR("error.check_model_install"));
              safeThis->toolbar.hideProgress();
              return;
            }
          }
          else
          {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon, TR("error.missing_model"),
                TR("error.vocoder_not_found") + "\n" +
                    modelPath.getFullPathName() + "\n\n" +
                    TR("error.install_models"));
            safeThis->toolbar.hideProgress();
            return;
          }
        }

        safeThis->repaint();

        safeThis->notifyProjectDataChanged();

        safeThis->hideAnalysisProgress();
        safeThis->toolbar.hideProgress();
      });
}

void MainComponent::beginLiveRecording(double sampleRate,
                                       double timelineOffsetSeconds)
{
  if (!isPluginMode())
    return;
  liveRecordingActive = true;
  pianoRoll.beginLiveRecordingWaveform(sampleRate, timelineOffsetSeconds);
}

void MainComponent::appendLiveRecordingAudio(
    const juce::AudioBuffer<float> &buffer)
{
  if (!isPluginMode())
    return;
  pianoRoll.appendLiveRecordingWaveform(buffer);
}

void MainComponent::setTimelineDisplayOffset(double seconds)
{
  // Switching active modifications changes project-time coordinates, not the
  // host transport. Preserve both the drawn cursor and any queued host update
  // in host time so the next timer tick cannot restore the old coordinates.
  const bool preserveTrackCursor = pianoRoll.isTrackViewMode();
  const double cursorHostTime =
      pianoRoll.projectToTimeline(pianoRoll.getCursorTime());
  const double pendingHostTime =
      pianoRoll.projectToTimeline(pendingCursorTime.load());

  pianoRoll.setTimelineDisplayOffset(seconds);

  if (preserveTrackCursor)
  {
    const double cursorTime = pianoRoll.timelineToProject(cursorHostTime);
    pianoRoll.setCursorTime(cursorTime);
    pendingCursorTime.store(pianoRoll.timelineToProject(pendingHostTime));
    toolbar.setCurrentTime(cursorTime);
  }

  // pianoRoll's own setter skips repainting when the offset is unchanged,
  // which a right-edge-only resize never changes (the offset is purely
  // start-derived). This is the only signal PluginProcessor sends on ANY
  // active-region property update though, so the highlighted region's
  // extent - which does change on a right-edge resize - would otherwise
  // stay stale until the region is deselected and reselected.
  pianoRoll.repaint();

  // The cached loop range is host timeline seconds, mapped to project time
  // through this same offset - a moved region invalidates that mapping until
  // it is recomputed here.
  applyCachedHostLoopRange();
  // Track mode places every other region through this offset.
  if (pianoRoll.isTrackViewMode())
    pianoRollView.refreshOverview();
}

void MainComponent::updateHostAudioTimelineOffset(double timelineOffsetSeconds)
{
  if (!isPluginMode())
    return;

  auto *project = getProject();
  if (!project)
    return;

  auto &audioData = project->getAudioData();
  if (!repadProjectToTimelineOffset(*project, timelineOffsetSeconds))
    return;
  toolbar.setTotalTime(audioData.getDuration());
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  repaint();
  notifyProjectDataChanged();
}

void MainComponent::clearHostAudio()
{
  if (!isPluginMode())
    return;

  clearProjectForNewLoad();
  hideAnalysisProgress();
  toolbar.hideProgress();
  notifyProjectDataChanged();
}

void MainComponent::focusTimelineRange(double startSeconds, double endSeconds)
{
  const double start = std::max(pianoRoll.getTimelineStart(), startSeconds);
  const double end = std::max(start, endSeconds);
  const double pixelsPerSecond = pianoRoll.getPixelsPerSecond();
  const int visibleWidth = pianoRoll.getVisibleContentWidth();
  if (pixelsPerSecond <= 0.0 || visibleWidth <= 0)
    return;

  const double rangeWidth = (end - start) * pixelsPerSecond;
  double newScrollX = start * pixelsPerSecond;

  if (rangeWidth > 0.0 && rangeWidth < static_cast<double>(visibleWidth) * 0.75)
    newScrollX += rangeWidth * 0.5 - static_cast<double>(visibleWidth) * 0.5;
  else
    newScrollX -= static_cast<double>(visibleWidth) * 0.12;

  pianoRoll.setScrollX(newScrollX); // clamps to the timeline start/end
  pianoRollView.repaintOverviewViewport();

  // Let a host selection visually win over the playback follow cursor for a
  // short moment, even if the transport is running elsewhere.
  suppressPlaybackFollowUntilMs =
      juce::Time::getMillisecondCounterHiRes() + 1200.0;
}

void MainComponent::updatePlaybackPosition(double timeSeconds)
{
  if (!isPluginMode())
    return;

  const bool changed =
      !hasLastDirectPosition ||
      std::abs(timeSeconds - lastDirectPositionSeconds) > 1.0e-6;
  hasLastDirectPosition = true;
  lastDirectPositionSeconds = timeSeconds;

  if (changed)
    directPositionAliveMs = juce::Time::getMillisecondCounterHiRes();
  else if (isPlaying)
    return; // a frozen position during playback carries no information

  applyHostPlaybackPosition(timeSeconds);
}

void MainComponent::updatePlaybackPositionFromRenderer(double timeSeconds)
{
  if (!isPluginMode())
    return;

  if (juce::Time::getMillisecondCounterHiRes() - directPositionAliveMs < 500.0)
    return; // the editor's own playhead is live; it is the accurate source

  applyHostPlaybackPosition(timeSeconds);
}

void MainComponent::applyHostPlaybackPosition(double timeSeconds)
{

  // The host reports transport position on ITS timeline; everything below is
  // in project time. Convert here, at the boundary. Do not clamp before the
  // conversion - with a negative display offset a valid host position maps to
  // a valid project position that a zero clamp would destroy.
  // Track mode may show host time before the active take's own zero, i.e. a
  // negative project time; the canvas's timeline start is the true floor.
  double displayTime = std::max(pianoRoll.getTimelineStart(),
                                pianoRoll.timelineToProject(timeSeconds));

  // The host playhead can continue past the active ARA region. Retain that
  // furthest position as part of the timeline so follow-playback can scroll
  // there instead of stopping at the region's audio end.
  if (pianoRoll.extendTimelineTo(displayTime))
    pianoRollView.refreshOverview();

  const double reportMs = juce::Time::getMillisecondCounterHiRes();
  if (reportMs < localSeekUntilMs)
  {
    const double expected =
        localSeekTarget +
        (isPlaying ? (reportMs - localSeekMs) / 1000.0 : 0.0);
    if (std::abs(displayTime - expected) > 0.25)
      return; // host has not applied our seek yet
    localSeekUntilMs = 0.0; // host caught up; follow it normally again
  }

  if (isPlaying)
  {
    const double nowMs = reportMs;
    hostClockReportedTime = displayTime;
    hostClockReportedMs = nowMs;
    if (!hostClockValid)
    {
      hostClockValid = true;
      hostClockDisplayTime = displayTime;
      hostClockLastTickMs = nowMs;
      pendingCursorTime.store(displayTime);
      hasPendingCursorUpdate.store(true);
    }
    // Otherwise timerCallback() moves the cursor smoothly toward this report.
    return;
  }

  hostClockValid = false;

  // Update cursor position using the same mechanism as AudioEngine
  pendingCursorTime.store(displayTime);
  hasPendingCursorUpdate.store(true);
}

void MainComponent::advanceHostPlaybackClock()
{
  if (!isPluginMode() || !isPlaying || !hostClockValid || previewRegionActive)
    return;

  const double nowMs = juce::Time::getMillisecondCounterHiRes();
  const double dt =
      juce::jlimit(0.0, 0.1, (nowMs - hostClockLastTickMs) / 1000.0);
  hostClockLastTickMs = nowMs;

  // If the host has gone quiet (stall, stop not yet reported), do not run
  // ahead of it indefinitely.
  const double sinceReport = (nowMs - hostClockReportedMs) / 1000.0;
  const double predicted =
      hostClockReportedTime + juce::jmin(sinceReport, 0.25);

  hostClockDisplayTime += (sinceReport <= 0.25) ? dt : 0.0;

  const double error = predicted - hostClockDisplayTime;
  if (std::abs(error) > 0.15)
    hostClockDisplayTime = predicted; // seek or loop wrap: jump
  else
    hostClockDisplayTime += error * 0.1; // gentle correction, no visible jitter

  pendingCursorTime.store(hostClockDisplayTime);
  hasPendingCursorUpdate.store(true);
}

void MainComponent::updateHostPlaybackState(bool hostIsPlaying)
{
  if (!isPluginMode())
    return;

  // Playback the host started on its own returns to where it started too.
  if (hostIsPlaying && !isPlaying)
    playbackReturnTime = pianoRoll.getCursorTime();
  isPlaying = hostIsPlaying;
  if (!hostIsPlaying)
    hostClockValid = false;
  toolbar.setPlaying(hostIsPlaying);
  pianoRoll.setPlaybackActive(hostIsPlaying);
}

void MainComponent::updateHostTimelineState(double bpm, int numerator,
                                            int denominator)
{
  if (!isPluginMode())
    return;

  hasCachedHostTimelineState = true;
  cachedHostTempoBpm = bpm;
  cachedHostBeatNumerator = numerator;
  cachedHostBeatDenominator = denominator;
  applyEffectiveHostTimelineState();
}

void MainComponent::updateHostMusicalTimeline(bool available, double bpm,
                                              int numerator, int denominator,
                                              bool hasSignature)
{
  if (!isPluginMode())
    return;

  hasAraMusicalTimeline = available && std::isfinite(bpm) && bpm > 0.0;
  if (hasAraMusicalTimeline)
  {
    araMusicalTempoBpm = bpm;
    araMusicalHasSignature = hasSignature && numerator > 0 && denominator > 0;
    if (araMusicalHasSignature)
    {
      araMusicalBeatNumerator = numerator;
      araMusicalBeatDenominator = denominator;
    }
  }
  applyEffectiveHostTimelineState();
}

void MainComponent::updateHostChords(const std::vector<polyphonic::ChordSpan> &chords)
{
  if (!isPluginMode())
    return;
  // Kept in host timeline seconds; the piano roll places them on the canvas
  // with the region's timeline offset, which follows the active region.
  pianoRoll.setHostChords(chords);
}

void MainComponent::applyEffectiveHostTimelineState()
{
  // The ARA musical context is authoritative when the host provides one: in
  // Pro Tools the playhead seen by the editor's instance keeps reporting the
  // 120 BPM default (#30). The playhead still supplies the meter if the
  // context has no bar signatures.
  if (hasAraMusicalTimeline)
  {
    applyHostTimelineState(
        araMusicalTempoBpm,
        araMusicalHasSignature ? araMusicalBeatNumerator : cachedHostBeatNumerator,
        araMusicalHasSignature ? araMusicalBeatDenominator
                               : cachedHostBeatDenominator);
    return;
  }

  if (hasCachedHostTimelineState)
    applyHostTimelineState(cachedHostTempoBpm, cachedHostBeatNumerator,
                           cachedHostBeatDenominator);
}

void MainComponent::applyHostTimelineState(double bpm, int numerator,
                                           int denominator)
{
  // Analysis and project restoration can replace timeline settings without a
  // host tempo change. Reapply the host values whenever a project is bound.
  if (auto *project = getProject())
  {
    project->setTimelineTempoBpm(bpm);
    project->setTimelineBeatSignature(numerator, denominator);
  }
  parameterPanel.setHostTimelineState(bpm, numerator, denominator);
  pianoRoll.setTimelineTempoBpm(bpm);
  pianoRoll.setTimelineBeatSignature(numerator, denominator);
}

void MainComponent::updateHostLoopRange(double startSeconds, double endSeconds,
                                        bool enabled, bool hasRange)
{
  hasCachedHostLoopRange = true;
  cachedHostLoopStartSeconds = startSeconds;
  cachedHostLoopEndSeconds = endSeconds;
  cachedHostLoopEnabled = enabled;
  cachedHostLoopHasRange = hasRange;

  applyCachedHostLoopRange();
}

void MainComponent::applyCachedHostLoopRange()
{
  if (!hasCachedHostLoopRange)
    return;

  auto *project = getProject();
  if (!project)
    return;

  if (cachedHostLoopHasRange &&
      cachedHostLoopEndSeconds > cachedHostLoopStartSeconds)
  {
    // Cached values are host timeline seconds; the project's loop range is
    // stored in project (modification) time, same as everything else drawn.
    project->setLoopRange(
        pianoRoll.timelineToProject(cachedHostLoopStartSeconds),
        pianoRoll.timelineToProject(cachedHostLoopEndSeconds));
    project->setLoopEnabled(cachedHostLoopEnabled);
  }
  else
  {
    if (cachedHostLoopHasRange)
      project->clearLoopRange();
    else
      project->setLoopEnabled(false);
  }

  toolbar.setLoopEnabled(cachedHostLoopEnabled);
  pianoRoll.repaint();
}

bool MainComponent::hasAnalyzedProject() const
{
  if (auto *project = getProject())
  {
    auto &audioData = project->getAudioData();
    // A polyphonic take has no pitch curve: its analysis is the engine's.
    return audioData.waveform.getNumSamples() > 0 &&
           (!audioData.f0.empty() || project->isPolyphonic());
  }
  return false;
}

void MainComponent::bindRealtimeProcessor(RealtimePitchProcessor &processor)
{
  processor.setProject(getProject());
}

juce::String MainComponent::serializeProjectJson() const
{
  if (auto *project = getProject())
  {
    auto json = ProjectSerializer::toJson(*project);
    return juce::JSON::toString(json, false);
  }
  return {};
}

bool MainComponent::restoreProjectJson(const juce::String &jsonString)
{
  if (jsonString.isEmpty())
    return false;
  projectReplaced();
  if (auto *project = getProject())
  {
    auto json = juce::JSON::parse(jsonString);
    if (json.isObject())
    {
      if (!ProjectSerializer::fromJson(*project, json))
        return false;

      pianoRoll.setProject(project);
      pianoRollView.setProject(project);
      restoreProjectPresentation();
      parameterPanel.setProject(project);
      toolbar.setTotalTime(project->getAudioData().getDuration());
      toolbar.setTransportEnabled(true);
      toolbar.setLoopEnabled(project->getLoopRange().enabled);
      applyCachedHostLoopRange();
      if (hasAnalyzedProject())
        fitAnalyzedPitchRangeToView(*project);
      repaint();
      notifyProjectDataChanged();
      return true;
    }
  }
  return false;
}

bool MainComponent::restoreProjectSnapshot(const Project &snapshot)
{
  projectReplaced();
  liveRecordingActive = false;
  if (auto *project = getProject())
  {
    const auto macroParameters =
        isPluginMode() ? project->getMacroParameters() : nullptr;
    *project = snapshot;
    if (macroParameters)
    {
      macroParameters->midiReference = snapshot.getMidiReference();
      project->setMacroParameters(macroParameters);
    }
    pianoRoll.setProject(project);
    pianoRollView.setProject(project);
    restoreProjectPresentation();
    parameterPanel.setProject(project);
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setTransportEnabled(true);
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
    applyCachedHostLoopRange();
    if (hasAnalyzedProject())
      fitAnalyzedPitchRangeToView(*project);
    repaint();
    notifyProjectDataChanged();
    return true;
  }
  return false;
}

void MainComponent::notifyHostStopped()
{
  if (!isPluginMode())
    return;

  if (previewRegionActive)
    return;

  updateHostPlaybackState(false);
}

void MainComponent::triggerResynthesis()
{
  if (!isPluginMode())
    return;

  // Triggered by DAW parameter automation (pitch offset, formant shift).
  // These parameters affect the complete render and do not dirty a particular
  // note, so explicitly request a full-range incremental pass.
  if (auto *project = getProject())
  {
    const int totalFrames = static_cast<int>(
        project->getAudioData().melSpectrogram.size());
    if (totalFrames > 0)
      project->setF0DirtyRange(0, totalFrames);
  }
  resynthesizeIncremental();
  notifyProjectDataChanged();
  if (onPitchEditFinished)
    onPitchEditFinished();
}

void MainComponent::setTrackViewModeAvailable(bool available) {
  toolbar.setTrackViewAvailable(available);
  // The left side panel is ARA only, like the Clip / Track toggle.
  toolbar.setLeftPanelAvailable(available);
  if (!available)
    workspace.showLeftPanel(false);
  pianoRollView.setTrackViewModeAvailable(available);
  const bool track = available && settingsManager != nullptr &&
                     settingsManager->getTrackViewMode();
  pianoRollView.setTrackViewMode(track);
  toolbar.setTrackViewMode(track);
}

void MainComponent::updateRegionPreviews(MainViewRegionPreviewList previews) {
  pianoRoll.setRegionPreviews(previews);
  pianoRollView.setRegionPreviews(std::move(previews));
}

void MainComponent::updateTrackList(
    const std::vector<MainViewTrackEntry> &tracks,
    const juce::String &activeKey) {
  trackListPanel.setTracks(tracks, activeKey);
}

void MainComponent::setHostTransportControlAvailable(bool available)
{
  hostTransportControlAvailable = available;

  // Play / stop / cycle only make sense when the host transport is reachable
  // (ARA). In non-ARA plugin mode the plugin cannot move the host playhead, so
  // those controls - and cycle-range editing on the timeline - stay inert.
  toolbar.setHostTransportAvailable(available);
  pianoRoll.setCycleEditEnabled(available);

  if (!available)
  {
    isPlaying = false;
    toolbar.setPlaying(false);
  }

  if (commandManager)
    commandManager->commandStatusChanged();
}

bool MainComponent::isARAModeActive() const
{
  // Check if we're in plugin mode and have project data from ARA
  // ARA mode is indicated by having project data but no manual capture
  // In ARA mode, audio comes from ARA document controller, not from
  // processBlock
  if (!isPluginMode())
    return false;

  // If we have project data and it wasn't captured manually, it's likely from
  // ARA This is a heuristic - in a real implementation, we'd track this
  // explicitly
  if (auto *project = getProject();
      project && project->getAudioData().waveform.getNumSamples() > 0)
  {
    // Check if we're not currently capturing (which would indicate non-ARA
    // mode) Note: This requires access to PluginProcessor, which we don't have
    // here A better approach would be to set a flag when ARA audio is received
    return true; // Assume ARA if we have project data in plugin mode
  }

  return false;
}

// ApplicationCommandTarget interface implementations
juce::ApplicationCommandTarget *MainComponent::getNextCommandTarget()
{
  return nullptr;
}

void MainComponent::getAllCommands(juce::Array<juce::CommandID> &commands)
{
  // Register all application commands that MainComponent handles
  const juce::CommandID commandArray[] = {
      // File commands
      CommandIDs::openFile,
      CommandIDs::saveProject,
      CommandIDs::saveProjectAs,
      CommandIDs::exportAudio,
      CommandIDs::exportMidi,
      CommandIDs::quit,

      // Edit commands
      CommandIDs::undo,
      CommandIDs::redo,
      CommandIDs::selectAll,
      CommandIDs::cutNotes,
      CommandIDs::copyNotes,
      CommandIDs::pasteNotes,

      // View commands
      CommandIDs::showSettings,
      CommandIDs::showAbout,
      CommandIDs::showDeltaPitch,
      CommandIDs::showBasePitch,

      // Transport commands
      CommandIDs::playPause,
      CommandIDs::stop,
      CommandIDs::goToStart,
      CommandIDs::goToEnd,

      // Edit mode commands
      CommandIDs::activateMainTool,
      CommandIDs::activateSplitTool,
      CommandIDs::activatePitchDrawingTool,
      CommandIDs::activateTimingTool};

  commands.addArray(commandArray, sizeof(commandArray) / sizeof(commandArray[0]));
#if !JUCE_MAC
  if (!isPluginMode())
  {
    commands.add(CommandIDs::openFileMenu);
    commands.add(CommandIDs::openEditMenu);
  }
#endif

  if (accessibilityCommandsRegistered && pianoRoll.getAccessibilityController() != nullptr)
  {
    const juce::CommandID a11yCommands[] = {
        CommandIDs::a11yNextLandmark,
        CommandIDs::a11yPrevLandmark,
        CommandIDs::a11yToggleParameters,
        CommandIDs::a11ySpeakHelp,
        CommandIDs::a11yRestoreMenu,
        CommandIDs::a11yPrevProperty,
        CommandIDs::a11yNextProperty,
        CommandIDs::a11ySpeakPitch,
        CommandIDs::a11yToggleFinePitch,
        CommandIDs::a11ySpeakInspector,
        CommandIDs::a11ySpeakTimeline,
        CommandIDs::a11yPreviewNote,
        CommandIDs::a11yToggleAutoPreview,
        CommandIDs::a11yPlayheadToNote,
        CommandIDs::a11yNoteAtPlayhead,
        CommandIDs::a11ySnapPitch,
        CommandIDs::a11yCorrectPitchMacro,
        CommandIDs::a11ySplitNote,
        CommandIDs::a11yMergeNotes,
        CommandIDs::a11yResetProperty,
        CommandIDs::a11yResetAllEdits,
        CommandIDs::a11yToggleBreathMode,
        CommandIDs::a11yToggleChordMode,
        CommandIDs::a11yPropPitch,
        CommandIDs::a11yPropFinePitch,
        CommandIDs::a11yPropNoteStart,
        CommandIDs::a11yPropNoteEnd,
        CommandIDs::a11yPropNoteDuration,
        CommandIDs::a11yPropPitchDrift,
        CommandIDs::a11yPropVibrato,
        CommandIDs::a11yPropFormant,
        CommandIDs::a11yPropAmplitude,
        CommandIDs::a11yPropSibilantBalance,
        CommandIDs::a11yNudgePitchUpChromatic,
        CommandIDs::a11yNudgePitchDownChromatic,
        CommandIDs::a11yNextOutOfTuneNote,
        CommandIDs::a11yPrevOutOfTuneNote,
        CommandIDs::a11yCompareReference,
        CommandIDs::a11yNextChordGroup,
        CommandIDs::a11yPrevChordGroup};
    commands.addArray(a11yCommands, sizeof(a11yCommands) / sizeof(a11yCommands[0]));
  }
}

void MainComponent::getCommandInfo(juce::CommandID commandID,
                                   juce::ApplicationCommandInfo &result)
{
  const auto primaryModifier =
#if JUCE_MAC
      juce::ModifierKeys::commandModifier;
#else
      juce::ModifierKeys::ctrlModifier;
#endif
  auto *project = getProject();
  switch (commandID)
  {
  // File commands
  case CommandIDs::openFile:
    result.setInfo(TR("command.open_audio"), TR("command.open_audio.desp"), TR("menu.file"), 0);
    result.addDefaultKeypress('o', primaryModifier);
    break;

  case CommandIDs::saveProject:
    result.setInfo(TR("command.save_project"), TR("command.save_project.desp"), TR("menu.file"), 0);
    result.addDefaultKeypress('s', primaryModifier);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::saveProjectAs:
    result.setInfo(TR("command.save_project_as"), TR("command.save_project_as.desp"),
                   TR("menu.file"), 0);
    result.addDefaultKeypress('s', primaryModifier | juce::ModifierKeys::shiftModifier);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::exportAudio:
    result.setInfo(TR("command.export_audio"), TR("command.export_audio.desp"), TR("menu.file"), 0);
    result.addDefaultKeypress('e', primaryModifier);
    result.setActive(project != nullptr &&
                     project->getAudioData().waveform.getNumSamples() > 0);
    break;

  case CommandIDs::exportMidi:
    result.setInfo(TR("command.export_midi"), TR("command.export_midi.desp"), TR("menu.file"), 0);
    result.setActive(project != nullptr && !project->getNotes().empty());
    break;

  case CommandIDs::quit:
    result.setInfo(TR("command.quit"), TR("command.quit.desp"), TR("menu.file"), 0);
    result.addDefaultKeypress('q', primaryModifier);
    result.setActive(!isPluginMode());
    break;

  // Edit commands
  case CommandIDs::undo:
    result.setInfo(TR("command.undo"), TR("command.undo.desp"), TR("menu.edit"), 0);
    result.addDefaultKeypress('z', primaryModifier);
    result.setActive(isPluginMode() ||
                     (undoManager != nullptr && undoManager->canUndo()));
    break;

  case CommandIDs::redo:
    result.setInfo(TR("command.redo"), TR("command.redo.desp"), TR("menu.edit"), 0);
#if JUCE_MAC
    result.addDefaultKeypress('z', primaryModifier | juce::ModifierKeys::shiftModifier);
#else
    result.addDefaultKeypress('y', primaryModifier);
#endif
    result.setActive(isPluginMode() ||
                     (undoManager != nullptr && undoManager->canRedo()));
    break;

  case CommandIDs::selectAll:
    result.setInfo(TR("command.select_all"), TR("command.select_all.desp"), TR("menu.edit"), 0);
    result.addDefaultKeypress('a', primaryModifier);
    result.setActive(project != nullptr);
    break;

  // A polyphonic take's notes (a text field being typed in keeps its own
  // Cmd+X/C/V: it handles the keys before these mappings see them).
  case CommandIDs::cutNotes:
    result.setInfo(TR("polyphonic.cut"), TR("command.cut_notes.desp"), TR("menu.edit"), 0);
    result.addDefaultKeypress('x', primaryModifier);
    result.setActive(pianoRoll.canCopyPolyphonicNotes());
    break;

  case CommandIDs::copyNotes:
    result.setInfo(TR("polyphonic.copy"), TR("command.copy_notes.desp"), TR("menu.edit"), 0);
    result.addDefaultKeypress('c', primaryModifier);
    result.setActive(pianoRoll.canCopyPolyphonicNotes());
    break;

  case CommandIDs::pasteNotes:
    result.setInfo(TR("polyphonic.paste"), TR("command.paste_notes.desp"), TR("menu.edit"), 0);
    result.addDefaultKeypress('v', primaryModifier);
    result.setActive(pianoRoll.canPastePolyphonicNotes());
    break;

  // View commands
  case CommandIDs::showSettings:
    result.setInfo(TR("command.settings"), TR("command.settings.desp"), TR("menu.view"), 0);
    result.addDefaultKeypress(',', primaryModifier);
    // Release plug-ins have no Settings: it opens on the General tab, which
    // only holds debug options (including detectors whose models are not
    // shipped). Disabled, the shortcut also falls through to the host.
    result.setActive(!isReleasePluginBuild());
    break;

  case CommandIDs::showAbout:
    result.setInfo(TR("command.about"), TR("command.about.desp"), TR("menu.view"), 0);
    break;

#if !JUCE_MAC
  case CommandIDs::openFileMenu:
    result.setInfo(TR("menu.file"), TR("menu.file"), TR("menu.file"), juce::ApplicationCommandInfo::hiddenFromKeyEditor);
    result.addDefaultKeypress(juce::KeyPress::F10Key, juce::ModifierKeys::noModifiers);
    result.addDefaultKeypress('f', juce::ModifierKeys::altModifier);
    result.setActive(!isPluginMode() && menuHandler != nullptr);
    break;

  case CommandIDs::openEditMenu:
    result.setInfo(TR("menu.edit"), TR("menu.edit"), TR("menu.edit"), juce::ApplicationCommandInfo::hiddenFromKeyEditor);
    result.addDefaultKeypress('e', juce::ModifierKeys::altModifier);
    result.setActive(!isPluginMode() && menuHandler != nullptr);
    break;
#endif

  case CommandIDs::showDeltaPitch:
    result.setInfo(TR("command.show_delta_pitch"), TR("command.show_delta_pitch.desp"), TR("menu.view"), 0);
    result.addDefaultKeypress('d', primaryModifier | juce::ModifierKeys::shiftModifier);
    result.setTicked(settingsManager->getShowDeltaPitch());
    break;

  case CommandIDs::showBasePitch:
    result.setInfo(TR("command.show_base_pitch"), TR("command.show_base_pitch.desp"), TR("menu.view"), 0);
    result.addDefaultKeypress('b', primaryModifier | juce::ModifierKeys::shiftModifier);
    result.setTicked(settingsManager->getShowBasePitch());
    break;

  // Transport commands
  case CommandIDs::playPause:
    result.setInfo(TR("command.play_pause"), TR("command.play_pause.desp"), TR("category.transport"), 0);
    // In plugin mode space is normally left to the host. JUCE's Windows peer
    // forwards unhandled keys to the host window, but the Linux X11 peer does
    // not, so a focused editor would swallow space. Bind it on Linux; the
    // setActive() guard below keeps it inert without ARA transport control.
   #if JUCE_LINUX || JUCE_BSD
    result.addDefaultKeypress(juce::KeyPress::spaceKey, juce::ModifierKeys::noModifiers);
   #else
    if (!isPluginMode())
      result.addDefaultKeypress(juce::KeyPress::spaceKey, juce::ModifierKeys::noModifiers);
   #endif
    // Non-ARA plugin mode has no host transport to drive.
    result.setActive(project != nullptr && hostTransportControlAvailable);
    break;

  case CommandIDs::stop:
    result.setInfo(TR("command.stop"), TR("command.stop.desp"), TR("category.transport"), 0);
    result.addDefaultKeypress(juce::KeyPress::escapeKey, juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && isPlaying &&
                     hostTransportControlAvailable);
    break;

  case CommandIDs::goToStart:
    result.setInfo(TR("command.go_to_start"), TR("command.go_to_start.desp"), TR("category.transport"), 0);
    result.addDefaultKeypress(juce::KeyPress::homeKey, juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr);
    break;

  case CommandIDs::goToEnd:
    result.setInfo(TR("command.go_to_end"), TR("command.go_to_end.desp"), TR("category.transport"), 0);
    result.addDefaultKeypress(juce::KeyPress::endKey, juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr);
    break;

  // Edit mode commands
  case CommandIDs::activateMainTool:
    result.setInfo(TR("command.main_tool"), TR("command.main_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('1', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::Select);
    break;

  case CommandIDs::activateSplitTool:
    result.setInfo(TR("command.split_tool"), TR("command.split_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('2', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::Split);
    break;

  case CommandIDs::activatePitchDrawingTool:
    result.setInfo(TR("command.pitch_drawing_tool"), TR("command.pitch_drawing_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('3', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::PitchDrawing);
    break;

  case CommandIDs::activateTimingTool:
    result.setInfo(TR("command.timing_tool"), TR("command.timing_tool.desp"),
                   TR("category.edit_mode"), 0);
    result.addDefaultKeypress('4', juce::ModifierKeys::noModifiers);
    result.setActive(project != nullptr && toolGroupEnabled);
    result.setTicked(pianoRoll.getEditMode() == EditMode::Timing);
    break;

  // Accessibility commands (only registered when a screen reader is active)
  case CommandIDs::a11yNextLandmark:
  case CommandIDs::a11yPrevLandmark:
  case CommandIDs::a11yToggleParameters:
  case CommandIDs::a11ySpeakHelp:
  case CommandIDs::a11yRestoreMenu:
  case CommandIDs::a11yPrevProperty:
  case CommandIDs::a11yNextProperty:
  case CommandIDs::a11ySpeakPitch:
  case CommandIDs::a11yToggleFinePitch:
  case CommandIDs::a11ySpeakInspector:
  case CommandIDs::a11ySpeakTimeline:
  case CommandIDs::a11yPreviewNote:
  case CommandIDs::a11yToggleAutoPreview:
  case CommandIDs::a11yPlayheadToNote:
  case CommandIDs::a11yNoteAtPlayhead:
  case CommandIDs::a11ySnapPitch:
  case CommandIDs::a11yCorrectPitchMacro:
  case CommandIDs::a11ySplitNote:
  case CommandIDs::a11yMergeNotes:
  case CommandIDs::a11yResetProperty:
  case CommandIDs::a11yResetAllEdits:
  case CommandIDs::a11yToggleBreathMode:
  case CommandIDs::a11yToggleChordMode:
  case CommandIDs::a11yPropPitch:
  case CommandIDs::a11yPropFinePitch:
  case CommandIDs::a11yPropNoteStart:
  case CommandIDs::a11yPropNoteEnd:
  case CommandIDs::a11yPropNoteDuration:
  case CommandIDs::a11yPropPitchDrift:
  case CommandIDs::a11yPropVibrato:
  case CommandIDs::a11yPropFormant:
  case CommandIDs::a11yPropAmplitude:
  case CommandIDs::a11yPropSibilantBalance:
  case CommandIDs::a11yNudgePitchUpChromatic:
  case CommandIDs::a11yNudgePitchDownChromatic:
  case CommandIDs::a11yNextOutOfTuneNote:
  case CommandIDs::a11yPrevOutOfTuneNote:
  case CommandIDs::a11yCompareReference:
  case CommandIDs::a11yNextChordGroup:
  case CommandIDs::a11yPrevChordGroup:
  {
    const auto a11yCat = TR("category.accessibility");
    const bool overlayOpen =
        (settingsOverlay != nullptr && settingsOverlay->isVisible()) ||
        (shortcutsOverlay != nullptr && shortcutsOverlay->isVisible());
    const bool a11yActive = accessibilityCommandsRegistered &&
                            pianoRoll.getAccessibilityController() != nullptr &&
                            AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() &&
                            !overlayOpen;

    switch (commandID)
    {
      case CommandIDs::a11yNextLandmark:
        result.setInfo(TR("a11y.cmd.next_landmark"), TR("a11y.cmd.next_landmark"), a11yCat, 0);
        result.addDefaultKeypress(juce::KeyPress::F6Key, juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPrevLandmark:
        result.setInfo(TR("a11y.cmd.prev_landmark"), TR("a11y.cmd.prev_landmark"), a11yCat, 0);
        result.addDefaultKeypress(juce::KeyPress::F6Key, juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yToggleParameters:
        result.setInfo(TR("a11y.cmd.toggle_parameters"), TR("a11y.cmd.toggle_parameters"), a11yCat, 0);
        result.addDefaultKeypress('p', primaryModifier | juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11ySpeakHelp:
        result.setInfo(TR("a11y.cmd.speak_help"), TR("a11y.cmd.speak_help"), a11yCat, 0);
        result.addDefaultKeypress('h', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yRestoreMenu:
        result.setInfo(TR("a11y.cmd.restore_menu"), TR("a11y.cmd.restore_menu"), a11yCat, 0);
        result.addDefaultKeypress(juce::KeyPress::F10Key, juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yPrevProperty:
        result.setInfo(TR("a11y.cmd.prev_property"), TR("a11y.cmd.prev_property"), a11yCat, 0);
        result.addDefaultKeypress(',', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yNextProperty:
        result.setInfo(TR("a11y.cmd.next_property"), TR("a11y.cmd.next_property"), a11yCat, 0);
        result.addDefaultKeypress('.', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11ySpeakPitch:
        result.setInfo(TR("a11y.cmd.speak_pitch"), TR("a11y.cmd.speak_pitch"), a11yCat, 0);
        result.addDefaultKeypress('s', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yToggleFinePitch:
        result.setInfo(TR("a11y.cmd.toggle_fine_pitch"), TR("a11y.cmd.toggle_fine_pitch"), a11yCat, 0);
        result.addDefaultKeypress('f', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11ySpeakInspector:
        result.setInfo(TR("a11y.cmd.speak_inspector"), TR("a11y.cmd.speak_inspector"), a11yCat, 0);
        result.addDefaultKeypress('i', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11ySpeakTimeline:
        result.setInfo(TR("a11y.cmd.speak_timeline"), TR("a11y.cmd.speak_timeline"), a11yCat, 0);
        result.addDefaultKeypress('t', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPreviewNote:
        result.setInfo(TR("a11y.cmd.preview_note"), TR("a11y.cmd.preview_note"), a11yCat, 0);
        result.addDefaultKeypress('p', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yToggleAutoPreview:
        result.setInfo(TR("a11y.cmd.toggle_auto_preview"), TR("a11y.cmd.toggle_auto_preview"), a11yCat, 0);
        result.addDefaultKeypress('p', juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPlayheadToNote:
        result.setInfo(TR("a11y.cmd.playhead_to_note"), TR("a11y.cmd.playhead_to_note"), a11yCat, 0);
        result.addDefaultKeypress('g', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yNoteAtPlayhead:
        result.setInfo(TR("a11y.cmd.note_at_playhead"), TR("a11y.cmd.note_at_playhead"), a11yCat, 0);
        result.addDefaultKeypress('g', juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11ySnapPitch:
        result.setInfo(TR("a11y.cmd.snap_pitch"), TR("a11y.cmd.snap_pitch"), a11yCat, 0);
        result.addDefaultKeypress('q', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yCorrectPitchMacro:
        result.setInfo(TR("a11y.cmd.correct_pitch_macro"), TR("a11y.cmd.correct_pitch_macro"), a11yCat, 0);
        result.addDefaultKeypress('q', juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive && project != nullptr && !pianoRoll.isPolyphonicActive());
        break;
      case CommandIDs::a11ySplitNote:
        result.setInfo(TR("a11y.cmd.split_note"), TR("a11y.cmd.split_note"), a11yCat, 0);
        result.addDefaultKeypress('k', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive && project != nullptr && !pianoRoll.isPolyphonicActive());
        break;
      case CommandIDs::a11yMergeNotes:
        result.setInfo(TR("a11y.cmd.merge_notes"), TR("a11y.cmd.merge_notes"), a11yCat, 0);
        result.addDefaultKeypress('k', juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive && project != nullptr && !pianoRoll.isPolyphonicActive());
        break;
      case CommandIDs::a11yResetProperty:
        result.setInfo(TR("a11y.cmd.reset_property"), TR("a11y.cmd.reset_property"), a11yCat, 0);
        result.addDefaultKeypress('r', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yResetAllEdits:
        result.setInfo(TR("a11y.cmd.reset_all_edits"), TR("a11y.cmd.reset_all_edits"), a11yCat, 0);
        result.addDefaultKeypress('r', juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yToggleBreathMode:
        result.setInfo(TR("a11y.cmd.toggle_breath_mode"), TR("a11y.cmd.toggle_breath_mode"), a11yCat, 0);
        result.addDefaultKeypress('b', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yToggleChordMode:
        result.setInfo(TR("a11y.cmd.toggle_chord_mode"), TR("a11y.cmd.toggle_chord_mode"), a11yCat, 0);
        result.addDefaultKeypress('c', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive && pianoRoll.isChordLaneVisible());
        break;
      case CommandIDs::a11yPropPitch:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("param.pitch")),
                       TR("param.pitch"), a11yCat, 0);
        result.addDefaultKeypress('1', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropFinePitch:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("handle.fine_pitch")),
                       TR("handle.fine_pitch"), a11yCat, 0);
        result.addDefaultKeypress('2', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropNoteStart:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("a11y.prop.note_start")),
                       TR("a11y.prop.note_start"), a11yCat, 0);
        result.addDefaultKeypress('3', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropNoteEnd:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("a11y.prop.note_end")),
                       TR("a11y.prop.note_end"), a11yCat, 0);
        result.addDefaultKeypress('4', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropNoteDuration:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("a11y.prop.note_duration")),
                       TR("a11y.prop.note_duration"), a11yCat, 0);
        result.addDefaultKeypress('5', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropPitchDrift:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("handle.pitch_drift")),
                       TR("handle.pitch_drift"), a11yCat, 0);
        result.addDefaultKeypress('6', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropVibrato:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("handle.vibrato")),
                       TR("handle.vibrato"), a11yCat, 0);
        result.addDefaultKeypress('7', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropFormant:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("handle.formant")),
                       TR("handle.formant"), a11yCat, 0);
        result.addDefaultKeypress('8', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropAmplitude:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("handle.amplitude")),
                       TR("handle.amplitude"), a11yCat, 0);
        result.addDefaultKeypress('9', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yPropSibilantBalance:
        result.setInfo(TR("a11y.cmd.select_property").replace("{property}", TR("handle.sibilant_balance")),
                       TR("handle.sibilant_balance"), a11yCat, 0);
        result.addDefaultKeypress('0', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive);
        break;
      case CommandIDs::a11yNudgePitchUpChromatic:
        result.setInfo(TR("a11y.cmd.nudge_chromatic_up"), TR("a11y.cmd.nudge_chromatic_up"), a11yCat, 0);
        result.addDefaultKeypress(juce::KeyPress::upKey, primaryModifier | juce::ModifierKeys::altModifier);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yNudgePitchDownChromatic:
        result.setInfo(TR("a11y.cmd.nudge_chromatic_down"), TR("a11y.cmd.nudge_chromatic_down"), a11yCat, 0);
        result.addDefaultKeypress(juce::KeyPress::downKey, primaryModifier | juce::ModifierKeys::altModifier);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yNextOutOfTuneNote:
        result.setInfo(TR("a11y.cmd.next_out_of_tune"), TR("a11y.cmd.next_out_of_tune"), a11yCat, 0);
        result.addDefaultKeypress('n', juce::ModifierKeys::noModifiers);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yPrevOutOfTuneNote:
        result.setInfo(TR("a11y.cmd.prev_out_of_tune"), TR("a11y.cmd.prev_out_of_tune"), a11yCat, 0);
        result.addDefaultKeypress('n', juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yCompareReference:
        result.setInfo(TR("a11y.cmd.compare_reference"), TR("a11y.cmd.compare_reference"), a11yCat, 0);
        result.addDefaultKeypress('i', juce::ModifierKeys::shiftModifier);
        result.setActive(a11yActive && project != nullptr);
        break;
      case CommandIDs::a11yNextChordGroup:
        result.setInfo(TR("a11y.cmd.next_chord_group"), TR("a11y.cmd.next_chord_group"), a11yCat, 0);
        result.addDefaultKeypress(']', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive && project != nullptr && pianoRoll.isPolyphonicActive());
        break;
      case CommandIDs::a11yPrevChordGroup:
        result.setInfo(TR("a11y.cmd.prev_chord_group"), TR("a11y.cmd.prev_chord_group"), a11yCat, 0);
        result.addDefaultKeypress('[', juce::ModifierKeys::altModifier);
        result.setActive(a11yActive && project != nullptr && pianoRoll.isPolyphonicActive());
        break;
      default:
        break;
    }
    break;
  }

  default:
    break;
  }

  // The View commands are for development (Settings holds debug options and
  // the pitch overlays have no menu), so the Shortcuts popup leaves them out.
  if (commandID == CommandIDs::showSettings || commandID == CommandIDs::showAbout ||
      commandID == CommandIDs::showDeltaPitch || commandID == CommandIDs::showBasePitch)
    result.flags |= juce::ApplicationCommandInfo::hiddenFromKeyEditor;

  if (isFileOperationActive() && commandID != CommandIDs::quit)
    result.setActive(false);
}

bool MainComponent::perform(const ApplicationCommandTarget::InvocationInfo &info)
{
  if (isFileOperationActive())
  {
    if (info.commandID == CommandIDs::quit)
      juce::JUCEApplication::getInstance()->systemRequestedQuit();
    return true;
  }

  pianoRoll.flushPendingAccessibilityCommit();
  switch (info.commandID)
  {
  // File commands
  case CommandIDs::openFile:
    this->openFile();
    return true;

  case CommandIDs::saveProject:
    this->saveProject();
    return true;

  case CommandIDs::saveProjectAs:
    this->saveProject(true);
    return true;

  case CommandIDs::exportAudio:
    exportFile();
    return true;

  case CommandIDs::exportMidi:
    exportMidiFile();
    return true;

  case CommandIDs::quit:
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
    return true;

  // Edit commands
  case CommandIDs::undo:
    if (isPluginMode())
    {
      if (undoManager != nullptr && undoManager->canUndo())
        this->undo();
      return true; // Consume in plugin mode to avoid host-level undo conflicts
    }
    this->undo();
    return true;

  case CommandIDs::redo:
    if (isPluginMode())
    {
      if (undoManager != nullptr && undoManager->canRedo())
        this->redo();
      return true; // Consume in plugin mode to avoid host-level redo conflicts
    }
    this->redo();
    return true;

  case CommandIDs::selectAll:
    pianoRoll.flushPendingAccessibilityCommit();
    if (pianoRoll.isPolyphonicActive())
    {
      pianoRoll.selectAllPolyphonicNotes();
      if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
        AccessibilityUI::ScreenReaderAnnouncer::announce(
            pianoRoll,
            TR("a11y.notes_selected")
                .replace("{count}",
                         juce::String(pianoRoll.getPolyphonicLayer().getSelection().size())));
    }
    else if (auto *project = getProject())
    {
      project->selectAllNotes();
      pianoRoll.repaint();
      if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
        AccessibilityUI::ScreenReaderAnnouncer::announce(
            pianoRoll,
            TR("a11y.notes_selected")
                .replace("{count}", juce::String(project->getSelectedNotes().size())));
    }
    return true;

  case CommandIDs::cutNotes:
    if (!pianoRoll.canCopyPolyphonicNotes())
      return false;
    pianoRoll.cutPolyphonicNotes();
    return true;

  case CommandIDs::copyNotes:
    if (!pianoRoll.canCopyPolyphonicNotes())
      return false;
    pianoRoll.copyPolyphonicNotes();
    if (commandManager)
      commandManager->commandStatusChanged(); // Paste can be used now
    return true;

  case CommandIDs::pasteNotes:
    if (!pianoRoll.canPastePolyphonicNotes())
      return false;
    pianoRoll.pastePolyphonicNotes();
    return true;

  // View commands
  case CommandIDs::showSettings:
    showSettings();
    return true;

  case CommandIDs::showAbout:
    showAboutPopup();
    return true;

  case CommandIDs::showDeltaPitch:
  {
    bool newState = !settingsManager->getShowDeltaPitch();
    pianoRoll.setShowDeltaPitch(newState);
    settingsManager->setShowDeltaPitch(newState);
    settingsManager->saveConfig();
    commandManager->commandStatusChanged();
    return true;
  }

  case CommandIDs::showBasePitch:
  {
    bool newState = !settingsManager->getShowBasePitch();
    pianoRoll.setShowBasePitch(newState);
    settingsManager->setShowBasePitch(newState);
    settingsManager->saveConfig();
    commandManager->commandStatusChanged();
    return true;
  }

  // Transport commands
  case CommandIDs::playPause:
    togglePlayback();
    return true;


  case CommandIDs::stop:
    this->stop();
    return true;

  case CommandIDs::goToStart:
    if (auto *project = getProject())
      seek(std::max(0.0, project->getAudioData().timelineOffsetSeconds));
    return true;

  case CommandIDs::goToEnd:
    if (auto *project = getProject())
    {
      seek(project->getAudioData().getDuration());
    }
    return true;

  // Edit mode commands
  case CommandIDs::activateMainTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::Select);
    return true;

  case CommandIDs::activateSplitTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::Split);
    return true;

  case CommandIDs::activatePitchDrawingTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::PitchDrawing);
    return true;

  case CommandIDs::activateTimingTool:
    if (toolGroupEnabled)
      setEditMode(EditMode::Timing);
    return true;

#if !JUCE_MAC
  case CommandIDs::openFileMenu:
  case CommandIDs::openEditMenu:
    if (isPluginMode() || menuHandler == nullptr || QuantizePitchDialog::isPopupOpen() ||
        juce::Component::getNumCurrentlyModalComponents() > 0 ||
        dynamic_cast<juce::TextEditor *>(juce::Component::getCurrentlyFocusedComponent()) != nullptr ||
        (settingsOverlay != nullptr && settingsOverlay->isVisible()) ||
        (shortcutsOverlay != nullptr && shortcutsOverlay->isVisible()))
      return false;
    preMenuFocusComponent = juce::Component::getCurrentlyFocusedComponent();
    menuBarLookAndFeel.setSelectFirstItemOnOpen(true);
    menuBarLookAndFeel.setActiveMenuTitle(TR(info.commandID == CommandIDs::openFileMenu ? "menu.file" : "menu.edit"));
    menuBar.showMenu(info.commandID == CommandIDs::openFileMenu ? 0 : 1);
    return true;
#endif

  // Accessibility commands
  case CommandIDs::a11yNextLandmark:
  case CommandIDs::a11yPrevLandmark:
    if (pianoRoll.getAccessibilityController() == nullptr ||
        !AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
      return false;
    cycleLandmarkFocus(info.commandID == CommandIDs::a11yPrevLandmark);
    return true;

  case CommandIDs::a11yToggleParameters:
    if (pianoRoll.getAccessibilityController() == nullptr ||
        !AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
      return false;
    {
      const bool nextVisible = !workspace.isPanelVisible("parameters");
      toolbar.onToggleParameters(nextVisible);
      toolbar.setParametersVisible(nextVisible);
      AccessibilityUI::ScreenReaderAnnouncer::announce(
          pianoRoll,
          TR(nextVisible ? "a11y.panel_opened" : "a11y.panel_closed")
              .replace("{panel}", TR("panel.parameters")),
          false);
    }
    return true;

  case CommandIDs::a11ySpeakHelp:
  case CommandIDs::a11yRestoreMenu:
  case CommandIDs::a11yPrevProperty:
  case CommandIDs::a11yNextProperty:
  case CommandIDs::a11ySpeakPitch:
  case CommandIDs::a11yToggleFinePitch:
  case CommandIDs::a11ySpeakInspector:
  case CommandIDs::a11ySpeakTimeline:
  case CommandIDs::a11yPreviewNote:
  case CommandIDs::a11yToggleAutoPreview:
  case CommandIDs::a11yPlayheadToNote:
  case CommandIDs::a11yNoteAtPlayhead:
  case CommandIDs::a11ySnapPitch:
  case CommandIDs::a11yCorrectPitchMacro:
  case CommandIDs::a11ySplitNote:
  case CommandIDs::a11yMergeNotes:
  case CommandIDs::a11yResetProperty:
  case CommandIDs::a11yResetAllEdits:
  case CommandIDs::a11yToggleBreathMode:
  case CommandIDs::a11yToggleChordMode:
  case CommandIDs::a11yPropPitch:
  case CommandIDs::a11yPropFinePitch:
  case CommandIDs::a11yPropNoteStart:
  case CommandIDs::a11yPropNoteEnd:
  case CommandIDs::a11yPropNoteDuration:
  case CommandIDs::a11yPropPitchDrift:
  case CommandIDs::a11yPropVibrato:
  case CommandIDs::a11yPropFormant:
  case CommandIDs::a11yPropAmplitude:
  case CommandIDs::a11yPropSibilantBalance:
  case CommandIDs::a11yNudgePitchUpChromatic:
  case CommandIDs::a11yNudgePitchDownChromatic:
  case CommandIDs::a11yNextOutOfTuneNote:
  case CommandIDs::a11yPrevOutOfTuneNote:
  case CommandIDs::a11yCompareReference:
  case CommandIDs::a11yNextChordGroup:
  case CommandIDs::a11yPrevChordGroup:
    if (auto *a11y = pianoRoll.getAccessibilityController();
        a11y != nullptr && AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
    {
      const auto *focused = juce::Component::getCurrentlyFocusedComponent();
      if (dynamic_cast<const juce::TextEditor *>(focused) != nullptr)
        return true;
      const bool pianoRollFocused =
          pianoRoll.hasKeyboardFocus(true) ||
          focused == nullptr || focused == this || focused == getParentComponent();
      if (!pianoRollFocused)
        return true; // Ignore editor-only keys on toolbar/side panels without beeping
      return a11y->executeCommand(info.commandID);
    }
    return false;

  default:
    return false;
  }
}

void MainComponent::restoreProjectPresentation()
{
  auto *project = getProject();
  if (project == nullptr)
    return;
  const int width = project->uiWidth;
  const int height = project->uiHeight;
  // Standalone: the navigation bar follows the app setting (issue #42).
  if (isPluginMode())
    pianoRollView.setOverviewVisible(project->thumbnailVisible);
  else
    project->thumbnailVisible = settingsManager->getOverviewVisible();
  if (width <= 0 || height <= 0)
    return;
  auto size = juce::Point<int>(width, height);
  if (auto *display = WindowSizing::getDisplayForComponent(this))
    size = WindowSizing::getClampedSize(width, height, *display,
                                       WindowSizing::Constraints());
  if (auto *editor = findParentComponentOfClass<juce::AudioProcessorEditor>())
    editor->setSize(size.x, size.y);
  else if (auto *window = findParentComponentOfClass<juce::DocumentWindow>())
    window->setContentComponentSize(size.x, size.y);
  else
    setSize(size.x, size.y);
}
