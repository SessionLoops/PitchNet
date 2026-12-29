#include "LevelingDialog.h"
#include "../Components/AppFont.h"
#include "../Components/DarkLookAndFeel.h"
#include "../Components/StyledWidgets.h"
#include "../../Utils/Localization.h"
#include "../../Utils/UI/Theme.h"
#include <utility>

namespace LevelingDialog {
namespace {

class Content final : public juce::Component
{
public:
  Content(std::function<void(float, float)> preview,
          std::function<void(bool, float, float)> completed)
      : onPreview(std::move(preview)), onComplete(std::move(completed))
  {
    quietLabel.setText(TR("leveling.quiet"), juce::dontSendNotification);
    loudLabel.setText(TR("leveling.loud"), juce::dontSendNotification);
    for (auto *label : {&quietLabel, &loudLabel})
    {
      label->setFont(AppFont::getFont(15.0f));
      label->setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
      addAndMakeVisible(label);
    }
    for (auto *slider : {&quiet, &loud})
    {
      slider->setRange(0.0, 100.0, 1.0);
      slider->setTextValueSuffix(" %");
      slider->setTextBoxStyle(juce::Slider::TextBoxRight, true, 62, 22);
      slider->setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
      slider->setValue(0.0, juce::dontSendNotification);
      slider->onValueChange = [this] { this->preview(); };
      addAndMakeVisible(slider);
    }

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
      onComplete(false, 0.0f, 0.0f);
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
    quietLabel.setBounds(row.removeFromLeft(160));
    quiet.setBounds(row);
    area.removeFromTop(6);
    row = area.removeFromTop(32);
    loudLabel.setBounds(row.removeFromLeft(160));
    loud.setBounds(row);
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

  void preview()
  {
    if (!finished && onPreview)
      onPreview(static_cast<float>(quiet.getValue()), static_cast<float>(loud.getValue()));
  }

  void finish(bool accepted)
  {
    if (finished)
      return;
    finished = true;
    if (onComplete)
      onComplete(accepted, static_cast<float>(quiet.getValue()), static_cast<float>(loud.getValue()));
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

  std::function<void(float, float)> onPreview;
  std::function<void(bool, float, float)> onComplete;
  juce::Label quietLabel, loudLabel;
  MacroSlider quiet, loud;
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
               std::function<void(float, float)> onPreview,
               std::function<void(bool, float, float)> onComplete)
{
  if (parent == nullptr)
    return;
  dismissPopup();
  constexpr int width = 374, height = 124;
  auto *content = new Content(std::move(onPreview), std::move(onComplete));
  content->setSize(width, height);
  const auto bounds = parent->getLocalBounds();
  parent->addAndMakeVisible(content);
  content->setBounds(juce::jlimit(8, juce::jmax(8, bounds.getWidth() - width - 8), anchorBounds.getRight() - width),
                     juce::jlimit(0, juce::jmax(0, bounds.getHeight() - height), anchorBounds.getY()), width, height);
  content->toFront(false);
  activePopup = content;
}

} // namespace LevelingDialog
