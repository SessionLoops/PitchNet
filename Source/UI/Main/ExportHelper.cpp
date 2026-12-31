#include "ExportHelper.h"
#include "../../Utils/AudioResampler.h"
#include "../../Utils/Localization.h"
#include "../Accessibility/ScreenReaderAnnouncer.h"
#include "../StyledComponents.h"
#include <cmath>

namespace ExportHelper {

juce::String getFormatDisplayName(ExportFormat format) {
  switch (format) {
  case ExportFormat::wav:
    return "WAV";
  case ExportFormat::flac:
    return "FLAC";
  case ExportFormat::aiff:
    return "AIFF";
  case ExportFormat::ogg:
    return "OGG";
  }
  return "WAV";
}

juce::String getFormatExtension(ExportFormat format) {
  switch (format) {
  case ExportFormat::wav:
    return "wav";
  case ExportFormat::flac:
    return "flac";
  case ExportFormat::aiff:
    return "aiff";
  case ExportFormat::ogg:
    return "ogg";
  }
  return "wav";
}

juce::String getFormatWildcard(ExportFormat format) {
  return "*." + getFormatExtension(format);
}

juce::AudioBuffer<float> convertChannels(const juce::AudioBuffer<float> &input,
                                          int outChannels) {
  outChannels = juce::jlimit(1, 2, outChannels);
  const int inChannels = juce::jmax(1, input.getNumChannels());
  const int numSamples = input.getNumSamples();

  juce::AudioBuffer<float> output(outChannels, numSamples);
  output.clear();

  if (outChannels == 1) {
    float *dst = output.getWritePointer(0);
    for (int i = 0; i < numSamples; ++i) {
      float sum = 0.0f;
      for (int ch = 0; ch < inChannels; ++ch)
        sum += input.getSample(ch, i);
      dst[i] = sum / static_cast<float>(inChannels);
    }
    return output;
  }

  // Stereo output
  if (inChannels == 1) {
    output.copyFrom(0, 0, input, 0, 0, numSamples);
    output.copyFrom(1, 0, input, 0, 0, numSamples);
  } else {
    output.copyFrom(0, 0, input, 0, 0, numSamples);
    output.copyFrom(1, 0, input, 1, 0, numSamples);
  }
  return output;
}

juce::AudioBuffer<float> resampleAudio(const juce::AudioBuffer<float> &input,
                                        int sourceRate, int targetRate) {
  return AudioResampler::resample(input, sourceRate, targetRate);
}

juce::String writeAudioFile(const juce::AudioBuffer<float> &audio, int sourceRate,
                            const ExportSettings &settings, const juce::File &file,
                            const std::function<void(double)> &onProgress) {
  auto report = [&onProgress](double p) {
    if (onProgress)
      onProgress(juce::jlimit(0.0, 1.0, p));
  };

  report(0.02);
  auto exportBuffer = convertChannels(audio, settings.channels);
  report(0.10);
  exportBuffer = resampleAudio(exportBuffer, sourceRate, settings.sampleRate);
  report(0.25);

  if (file.existsAsFile() && !file.deleteFile())
    return TR("dialog.failed_delete") + "\n" + file.getFullPathName();

  auto fileStream = std::make_unique<juce::FileOutputStream>(file);
  if (!fileStream->openedOk())
    return TR("dialog.failed_open") + "\n" + file.getFullPathName();
  std::unique_ptr<juce::OutputStream> outputStream = std::move(fileStream);

  juce::AudioFormatManager formatManager;
  formatManager.registerBasicFormats();
  auto *format = findFormatForExtension(formatManager, getFormatExtension(settings.format));
  if (!format)
    return TR("error.no_exporter") + " " + getFormatDisplayName(settings.format);

  auto writerOptions = juce::AudioFormatWriterOptions{}
                           .withSampleRate(settings.sampleRate)
                           .withNumChannels(exportBuffer.getNumChannels())
                           .withBitsPerSample(settings.bitsPerSample);
  constexpr int ogg192KbpsQualityOption = 6;
  if (settings.format == ExportFormat::ogg)
    writerOptions = writerOptions.withQualityOptionIndex(ogg192KbpsQualityOption);

  auto writer = format->createWriterFor(outputStream, writerOptions);
  if (!writer)
    return TR("dialog.failed_create_writer") + "\n" + file.getFullPathName();

  constexpr int kWriteChunkSamples = 32768;
  const int totalSamples = exportBuffer.getNumSamples();
  bool written = true;
  if (totalSamples > 0) {
    int offset = 0;
    while (offset < totalSamples) {
      const int chunk = juce::jmin(kWriteChunkSamples, totalSamples - offset);
      if (!writer->writeFromAudioSampleBuffer(exportBuffer, offset, chunk)) {
        written = false;
        break;
      }
      offset += chunk;
      report(0.25 + 0.73 * static_cast<double>(offset) /
                        static_cast<double>(totalSamples));
    }
  }
  if (written) {
    writer->flush();
    report(1.0);
  }
  writer.reset();
  if (!written)
    return TR("dialog.failed_write") + "\n" + file.getFullPathName();
  return {};
}

juce::AudioFormat *findFormatForExtension(juce::AudioFormatManager &manager,
                                           const juce::String &extension) {
  const auto normalizedExtension = extension.trimCharactersAtStart(".");
  for (int i = 0; i < manager.getNumKnownFormats(); ++i) {
    auto *fmt = manager.getKnownFormat(i);
    if (!fmt)
      continue;
    auto exts = fmt->getFileExtensions();
    for (const auto &ext : exts) {
      if (ext.trimCharactersAtStart(".").equalsIgnoreCase(normalizedExtension))
        return fmt;
    }
  }
  return nullptr;
}

// =============================================================================
// ExportSettingsContent — dialog component for choosing export parameters
// =============================================================================

class ExportSettingsContent final : public juce::Component, private juce::Button::Listener {
public:
  ExportSettingsContent(int inputSampleRate,
                        const std::optional<ExportSettings> &savedSettings,
                        std::function<void(std::optional<ExportSettings>)> done,
                        juce::Component *fallbackFocusTarget = nullptr)
      : onDone(std::move(done)),
        preFocus(juce::Component::getCurrentlyFocusedComponent()),
        fallbackTarget(fallbackFocusTarget) {
    setOpaque(false);
    setTitle(TR("export.title"));
    setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
    setWantsKeyboardFocus(false);

    addAndMakeVisible(title);
    title.setText(TR("export.title"), juce::dontSendNotification);
    title.setJustificationType(juce::Justification::centredLeft);
    title.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
    title.setFont(AppFont::getBoldFont(17.0f));

    setupCombo(formatBox, formatLabel, TR("export.format"),
               {"WAV", "FLAC", "AIFF", "OGG"}, 1);

    int srId = 3;
    if (inputSampleRate >= 47000)
      srId = 4;
    else if (inputSampleRate >= 43000)
      srId = 3;
    else if (inputSampleRate >= 30000)
      srId = 2;
    else
      srId = 1;
    setupCombo(sampleRateBox, sampleRateLabel, TR("settings.sample_rate"),
               {"22050", "32000", "44100", "48000"}, srId);
    setupCombo(bitDepthBox, bitDepthLabel, TR("export.bit_depth"),
               {"16", "24", "32"}, 1);
    const juce::StringArray channelItems{TR("settings.mono"),
                                        TR("settings.stereo")};
    setupCombo(channelsBox, channelsLabel, TR("settings.output_channels"),
               channelItems, 1);

    if (savedSettings)
    {
      formatBox.setSelectedId(static_cast<int>(savedSettings->format) + 1,
                              juce::dontSendNotification);
      const juce::StringArray sampleRates{"22050", "32000", "44100", "48000"};
      sampleRateBox.setSelectedId(sampleRates.indexOf(juce::String(savedSettings->sampleRate)) + 1,
                                  juce::dontSendNotification);
      const juce::StringArray bitDepths{"16", "24", "32"};
      bitDepthBox.setSelectedId(bitDepths.indexOf(juce::String(savedSettings->bitsPerSample)) + 1,
                                juce::dontSendNotification);
      channelsBox.setSelectedId(savedSettings->channels, juce::dontSendNotification);
    }

    addAndMakeVisible(cancelButton);
    addAndMakeVisible(exportButton);
    cancelButton.setButtonText(TR("dialog.cancel"));
    exportButton.setButtonText(TR("export.export"));
    configureButton(cancelButton);
    configureButton(exportButton);
    cancelButton.addListener(this);
    exportButton.addListener(this);
  }

  void focusFormatForScreenReader() {
    if (!AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
      return;

    auto safeThis = juce::Component::SafePointer<ExportSettingsContent>(this);
    juce::MessageManager::callAsync([safeThis]
    {
      if (!AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
        return;

      if (auto *self = safeThis.getComponent())
        if (self->isShowing())
          self->formatBox.grabKeyboardFocus();
    });
  }

  ~ExportSettingsContent() override {
    if (!completed && onDone)
      onDone(std::nullopt);
    if (!accepted) {
      const auto isFocusable = [](const juce::Component *target) {
        return target != nullptr && target->isShowing() && target->isEnabled()
               && target->getWantsKeyboardFocus();
      };
      juce::Component *target = preFocus.getComponent();
      if (!isFocusable(target)) {
        target = fallbackTarget.getComponent();
        if (target != nullptr && target->isShowing() && target->isEnabled()
            && !target->getWantsKeyboardFocus()) {
          juce::KeyboardFocusTraverser traverser;
          target = traverser.getDefaultComponent(target);
        }
      }
      if (isFocusable(target)) {
        juce::Component::SafePointer<juce::Component> safeTarget(target);
        target->grabKeyboardFocus();
        if (safeTarget != nullptr && AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
          AccessibilityUI::ScreenReaderAnnouncer::announce(*safeTarget, TR("dialog.cancel"), false);
      }
    }
    cancelButton.removeListener(this);
    exportButton.removeListener(this);
    cancelButton.setLookAndFeel(nullptr);
    exportButton.setLookAndFeel(nullptr);
  }

  bool keyPressed(const juce::KeyPress &key) override {
    if (key == juce::KeyPress::escapeKey)
    {
      finishWith(std::nullopt);
      return true;
    }
    if (key == juce::KeyPress::returnKey)
    {
      finishWith(getSettings());
      return true;
    }
    return false;
  }

  void paint(juce::Graphics &g) override {
    auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xFF232323u));
    g.fillRoundedRectangle(bounds, 10.0f);

    auto card = cardBounds.toFloat();
    g.setColour(juce::Colour(0xFF151515u));
    g.fillRoundedRectangle(card, 8.0f);
    g.setColour(APP_COLOR_BORDER.withAlpha(0.55f));
    g.drawRoundedRectangle(card.reduced(0.5f), 8.0f, 0.75f);
  }

  void resized() override {
    auto area = getLocalBounds().reduced(16);
    title.setBounds(area.removeFromTop(28));
    area.removeFromTop(6);

    // Keep the export options grouped in the card, with the dialog actions
    // deliberately placed below it.
    const int rowHeight = 32;
    const int rowGap = 6;
    constexpr int cardVerticalPadding = 12;
    const int cardHeight = 4 * rowHeight + 3 * rowGap + 2 * cardVerticalPadding;
    cardBounds = area.removeFromTop(cardHeight);
    area.removeFromTop(16);
    auto buttonRow = area.removeFromTop(32);
    auto content = cardBounds.reduced(16, cardVerticalPadding);
    const int controlWidth = juce::jlimit(150, 190, content.getWidth() / 2);
    const int labelWidth = content.getWidth() - controlWidth - 24;

    auto layoutRow = [&](juce::Label &label, juce::Component &control) {
      auto row = content.removeFromTop(rowHeight);
      label.setBounds(row.removeFromLeft(labelWidth));
      control.setBounds(row.removeFromRight(controlWidth).reduced(0, 2));
      if (&label != &channelsLabel)
        content.removeFromTop(rowGap);
    };

    layoutRow(formatLabel, formatBox);
    layoutRow(sampleRateLabel, sampleRateBox);
    layoutRow(bitDepthLabel, bitDepthBox);
    layoutRow(channelsLabel, channelsBox);

    auto right = buttonRow.removeFromRight(190);
    cancelButton.setBounds(right.removeFromLeft(90));
    right.removeFromLeft(10);
    exportButton.setBounds(right);
  }

private:
  void setupCombo(juce::ComboBox &box, juce::Label &label, const juce::String &labelText,
                  const juce::StringArray &items, int selectedId) {
    addAndMakeVisible(label);
    addAndMakeVisible(box);
    label.setText(labelText, juce::dontSendNotification);
    label.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
    label.setFont(AppFont::getFont(15.0f));
    label.setJustificationType(juce::Justification::centredLeft);
    box.setTitle(labelText);
    box.addItemList(items, 1);
    box.setSelectedId(selectedId, juce::dontSendNotification);
  }

  static void configureButton(juce::TextButton &button) {
    button.setLookAndFeel(&DarkLookAndFeel::getInstance());
    button.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF5B5B5Bu));
    button.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xFF3E3E3Eu));
    button.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFEFEFEFu));
    button.setColour(juce::TextButton::textColourOnId, juce::Colour(0xFFEFEFEFu));
    button.setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  ExportSettings getSettings() const {
    ExportSettings settings;
    switch (formatBox.getSelectedId()) {
    case 2:
      settings.format = ExportFormat::flac;
      break;
    case 3:
      settings.format = ExportFormat::aiff;
      break;
    case 4:
      settings.format = ExportFormat::ogg;
      break;
    default:
      settings.format = ExportFormat::wav;
      break;
    }
    settings.sampleRate = sampleRateBox.getText().getIntValue();
    settings.bitsPerSample = bitDepthBox.getText().getIntValue();
    settings.channels = channelsBox.getSelectedId() == 2 ? 2 : 1;
    return settings;
  }

  void finishWith(std::optional<ExportSettings> result) {
    if (completed)
      return;
    completed = true;
    accepted = result.has_value();
    if (onDone)
      onDone(std::move(result));
    if (auto *dw = findParentComponentOfClass<juce::DialogWindow>())
      dw->exitModalState(0);
  }

  void buttonClicked(juce::Button *button) override {
    if (button == &exportButton)
      finishWith(getSettings());
    else if (button == &cancelButton)
      finishWith(std::nullopt);
  }

  std::function<void(std::optional<ExportSettings>)> onDone;
  juce::Component::SafePointer<juce::Component> preFocus;
  juce::Component::SafePointer<juce::Component> fallbackTarget;
  bool completed = false;
  bool accepted = false;
  juce::Rectangle<int> cardBounds;
  juce::Label title;
  juce::Label formatLabel, sampleRateLabel, bitDepthLabel, channelsLabel;
  StyledComboBox formatBox, sampleRateBox, bitDepthBox, channelsBox;
  juce::TextButton cancelButton, exportButton;
};

void showExportSettingsDialogAsync(
    juce::Component *parent, int inputSampleRate,
    const std::optional<ExportSettings> &savedSettings,
    std::function<void(std::optional<ExportSettings>)> onDone) {
  constexpr int dialogWidth = 420;
  constexpr int dialogHeight = 284;
  auto *content = new ExportSettingsContent(inputSampleRate, savedSettings, std::move(onDone), parent);
  content->setSize(dialogWidth, dialogHeight);

  juce::DialogWindow::LaunchOptions opts;
  opts.content.setOwned(content);
  opts.dialogTitle = TR("export.title");
  opts.componentToCentreAround = parent;
  opts.dialogBackgroundColour = APP_COLOR_SURFACE;
  opts.escapeKeyTriggersCloseButton = true;
  opts.useNativeTitleBar = false;
  opts.resizable = false;
  opts.useBottomRightCornerResizer = false;
  if (auto *window = opts.create()) {
    window->setWantsKeyboardFocus(false);
    window->setTitleBarHeight(0);
    if (parent != nullptr)
      window->centreAroundComponent(parent, dialogWidth, dialogHeight);
    else
      window->centreWithSize(dialogWidth, dialogHeight);
    window->setVisible(true);
    window->toFront(false);
    window->enterModalState(false, nullptr, true);
    content->focusFormatForScreenReader();
  }
}

} // namespace ExportHelper
