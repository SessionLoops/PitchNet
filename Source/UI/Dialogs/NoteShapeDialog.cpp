#include "NoteShapeDialog.h"
#include "../Components/AppFont.h"
#include "../Components/DarkLookAndFeel.h"
#include "../Components/StyledWidgets.h"
#include "../../Utils/Localization.h"
#include "../../Utils/UI/Theme.h"
#include <utility>

namespace NoteShapeDialog {
namespace {

class Content final : public juce::Component
{
public:
  Content(const NoteShape &initial, std::function<void(const NoteShape &)> preview,
          std::function<void(bool, const NoteShape &)> completed)
      : onPreview(std::move(preview)), onComplete(std::move(completed))
  {
    const auto add = [this](juce::Label &label, juce::Slider &slider, const char *name, double least, double most, const char *unit, double value) {
      label.setText(TR(name), juce::dontSendNotification);
      label.setFont(AppFont::getFont(15.0f));
      label.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
      addAndMakeVisible(label);
      slider.setRange(least, most, 1.0);
      slider.setTextValueSuffix(unit);
      slider.setTextBoxStyle(juce::Slider::TextBoxRight, true, 70, 22);
      slider.setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
      slider.setDoubleClickReturnValue(true, 0.0);
      slider.setValue(value, juce::dontSendNotification);
      slider.onValueChange = [this] { this->preview(); };
      addAndMakeVisible(slider);
    };
    add(fadeInLabel, fadeIn, "shape.fade_in", 0.0, 3000.0, " ms", initial.fadeIn * 1000.0);
    add(fadeOutLabel, fadeOut, "shape.fade_out", 0.0, 3000.0, " ms", initial.fadeOut * 1000.0);
    add(attackLabel, attack, "shape.attack", -100.0, 100.0, " %", initial.attack * 100.0);
    for (auto *slider : {&fadeIn, &fadeOut})
      slider->setSkewFactorFromMidPoint(300.0);

    setupButton(cancelButton, TR("dialog.cancel"));
    setupButton(okButton, TR("dialog.ok"));
    cancelButton.onClick = [this] { finish(false); };
    okButton.onClick = [this] { finish(true); };
    addAndMakeVisible(cancelButton);
    addAndMakeVisible(okButton);
  }

  ~Content() override
  {
    if (!finished && onComplete)
      onComplete(false, {});
  }

  void cancel() { finish(false); }

  void paint(juce::Graphics &g) override
  {
    g.setColour(juce::Colour(0xFF181818));
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 10.0f);
    g.setColour(APP_COLOR_BORDER.withAlpha(0.55f));
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 10.0f, 1.0f);
  }

  void resized() override
  {
    auto area = getLocalBounds().reduced(16, 10);
    auto row = area.removeFromTop(32);
    fadeInLabel.setBounds(row.removeFromLeft(130));
    fadeIn.setBounds(row);
    area.removeFromTop(6);
    row = area.removeFromTop(32);
    fadeOutLabel.setBounds(row.removeFromLeft(130));
    fadeOut.setBounds(row);
    area.removeFromTop(6);
    row = area.removeFromTop(32);
    attackLabel.setBounds(row.removeFromLeft(130));
    attack.setBounds(row);
    area.removeFromTop(10);
    auto buttons = area.removeFromTop(24).removeFromRight(160).translated(1, 0);
    cancelButton.setBounds(buttons.removeFromLeft(75));
    buttons.removeFromLeft(10);
    okButton.setBounds(buttons);
  }

private:
  static void setupButton(juce::TextButton &button, const juce::String &text)
  {
    button.setButtonText(text);
    button.setLookAndFeel(&DarkLookAndFeel::getInstance());
    button.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF5B5B5B));
    button.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF3E3E3E));
    button.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFEFEFEF));
    button.setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  NoteShape value() const
  {
    return {static_cast<float>(fadeIn.getValue() / 1000.0), static_cast<float>(fadeOut.getValue() / 1000.0),
            static_cast<float>(attack.getValue() / 100.0)};
  }

  void preview()
  {
    if (!finished && onPreview)
      onPreview(value());
  }

  void finish(bool accepted)
  {
    if (finished)
      return;
    finished = true;
    if (onComplete)
      onComplete(accepted, value());
    juce::Component::SafePointer<Content> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
      if (auto *content = safeThis.getComponent())
      {
        if (auto *parent = content->getParentComponent())
          parent->removeChildComponent(content);
        delete content;
      }
    });
  }

  std::function<void(const NoteShape &)> onPreview;
  std::function<void(bool, const NoteShape &)> onComplete;
  juce::Label fadeInLabel, fadeOutLabel, attackLabel;
  MacroSlider fadeIn, fadeOut, attack;
  juce::TextButton cancelButton, okButton;
  bool finished = false;
};

juce::Component::SafePointer<Content> activePopup;
} // namespace

void dismissPopup()
{
  if (auto *content = activePopup.getComponent())
    content->cancel();
}

void showPopup(juce::Component *parent, juce::Rectangle<int> anchorBounds,
               const NoteShape &initial, std::function<void(const NoteShape &)> onPreview,
               std::function<void(bool, const NoteShape &)> onComplete)
{
  if (parent == nullptr)
    return;
  dismissPopup();
  constexpr int width = 374, height = 162;
  auto *content = new Content(initial, std::move(onPreview), std::move(onComplete));
  content->setSize(width, height);
  const auto bounds = parent->getLocalBounds();
  parent->addAndMakeVisible(content);
  content->setBounds(juce::jlimit(8, juce::jmax(8, bounds.getWidth() - width - 8), anchorBounds.getRight() - width),
                     juce::jlimit(0, juce::jmax(0, bounds.getHeight() - height), anchorBounds.getY()), width, height);
  content->toFront(false);
  activePopup = content;
}

} // namespace NoteShapeDialog
