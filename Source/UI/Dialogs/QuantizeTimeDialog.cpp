#include "QuantizeTimeDialog.h"
#include "../Components/AppFont.h"
#include "../Components/DarkLookAndFeel.h"
#include "../Components/PitchPopupMenu.h"
#include "../Components/StyledWidgets.h"
#include "../../Utils/Localization.h"
#include "../../Utils/UI/Theme.h"
#include <array>
#include <cmath>
#include <utility>

namespace QuantizeTimeDialog {
namespace {

struct Grid { const char *name; double quarterNotes; };
constexpr std::array<Grid, 8> kGrids {{
  {"1/2", 2.0}, {"1/4", 1.0}, {"1/4 T", 2.0 / 3.0}, {"1/8", 0.5},
  {"1/8 T", 1.0 / 3.0}, {"1/16", 0.25}, {"1/16 T", 1.0 / 6.0}, {"1/32", 0.125}}};

class Content final : public juce::Component
{
public:
  Content(double initialQuarterNotes, juce::StringArray trackNames, std::function<void(float, TimeGrid)> preview,
          std::function<void(bool, float, TimeGrid)> completed)
      : tracks(std::move(trackNames)), onPreview(std::move(preview)), onComplete(std::move(completed))
  {
    for (size_t i = 0; i < kGrids.size(); ++i)
      if (std::abs(kGrids[i].quarterNotes - initialQuarterNotes) < 1.0e-6)
        grid = i;

    amountLabel.setText(TR("quantize.time_amount"), juce::dontSendNotification);
    gridLabel.setText(TR("param.grid"), juce::dontSendNotification);
    for (auto *label : {&amountLabel, &gridLabel})
    {
      label->setFont(AppFont::getFont(15.0f));
      label->setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
      addAndMakeVisible(label);
    }
    amount.setRange(0.0, 100.0, 1.0);
    amount.setTextValueSuffix(" %");
    amount.setTextBoxStyle(juce::Slider::TextBoxRight, true, 88, 22);
    amount.setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    amount.setValue(0.0, juce::dontSendNotification);
    amount.onValueChange = [this] { this->preview(); };
    addAndMakeVisible(amount);

    gridButton.setButtonText(kGrids[grid].name);
    gridButton.onClick = [this] { chooseGrid(); };
    addAndMakeVisible(gridButton);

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
      onComplete(false, 0.0f, value());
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
    gridLabel.setBounds(row.removeFromLeft(94));
    gridButton.setBounds(row.removeFromLeft(track < 0 ? 84 : 220).withTrimmedTop(4).withHeight(24));
    area.removeFromTop(6);
    row = area.removeFromTop(32);
    amountLabel.setBounds(row.removeFromLeft(94));
    amount.setBounds(row);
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

  void chooseGrid()
  {
    juce::PopupMenu menu;
    menu.setLookAndFeel(&pitchPopupMenu::getLookAndFeel());
    for (size_t i = 0; i < kGrids.size(); ++i)
      menu.addItem(static_cast<int>(i) + 1, kGrids[i].name, true, track < 0 && i == grid);
    if (!tracks.isEmpty())
    {
      menu.addSectionHeader(TR("quantize.track_hits"));
      for (int i = 0; i < tracks.size(); ++i)
        menu.addItem(static_cast<int>(kGrids.size()) + 1 + i, tracks[i], true, track == i);
    }
    juce::Component::SafePointer<Content> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&gridButton),
                       [safeThis](int result) {
                         auto *content = safeThis.getComponent();
                         if (content == nullptr || result <= 0)
                           return;
                         content->choose(result - 1);
                       });
  }

public:
  /** An entry of the grid menu: the note values, then the tracks. */
  void choose(int index)
  {
    track = index - static_cast<int>(kGrids.size());
    if (track < 0)
      grid = static_cast<size_t>(index);
    gridButton.setButtonText(track < 0 ? juce::String(kGrids[grid].name) : tracks[track]);
    resized();
    preview();
  }

private:
  TimeGrid value() const { return {kGrids[grid].quarterNotes, juce::jmax(-1, track)}; }

  void preview()
  {
    if (!finished && onPreview)
      onPreview(static_cast<float>(amount.getValue()), value());
  }

  void finish(bool accepted)
  {
    if (finished)
      return;
    finished = true;
    if (onComplete)
      onComplete(accepted, static_cast<float>(amount.getValue()), value());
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

  juce::StringArray tracks;
  std::function<void(float, TimeGrid)> onPreview;
  std::function<void(bool, float, TimeGrid)> onComplete;
  size_t grid = 5;
  int track = -1;
  juce::Label amountLabel, gridLabel;
  MacroSlider amount;
  CompactSelectionButton gridButton;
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
               double initialQuarterNotes, const juce::StringArray &tracks,
               std::function<void(float, TimeGrid)> onPreview,
               std::function<void(bool, float, TimeGrid)> onComplete)
{
  if (parent == nullptr)
    return;
  dismissPopup();
  constexpr int width = 374, height = 124;
  auto *content = new Content(initialQuarterNotes, tracks, std::move(onPreview), std::move(onComplete));
  content->setSize(width, height);
  const auto bounds = parent->getLocalBounds();
  parent->addAndMakeVisible(content);
  content->setBounds(juce::jlimit(8, juce::jmax(8, bounds.getWidth() - width - 8), anchorBounds.getRight() - width),
                     juce::jlimit(0, juce::jmax(0, bounds.getHeight() - height), anchorBounds.getY()), width, height);
  content->toFront(false);
  activePopup = content;
}

void chooseGrid(int index)
{
  if (auto *content = activePopup.getComponent())
    content->choose(index);
}

} // namespace QuantizeTimeDialog
