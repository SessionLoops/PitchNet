#include "ParameterPanel.h"
#include "Accessibility/ScreenReaderAnnouncer.h"
#include "../Audio/IO/MidiExporter.h"
#include "../Utils/Localization.h"
#include <array>
#include <cmath>

namespace
{
constexpr bool kShowPitchCard = true;

// =========================================================================
// LAYOUT METRICS
//
// resized() lays the cards out strictly top down at these fixed sizes, so the
// height the panel needs is a sum of them rather than a function of the space
// it is given. kPreferredPanelHeight is that sum; the hosting panel uses it to
// decide when to scroll. resized() asserts the two agree, so changing a row
// height here without updating the sum is caught in a debug build.
// =========================================================================
constexpr int kCardPadX = 5;   // horizontal padding outside cards
constexpr int kCardPadY = 6;   // vertical padding outside cards
constexpr int kCardGap = 6;    // gap between cards
constexpr int kInnerPadX = 10; // padding inside each card
constexpr int kInnerPadY = 8;  // padding inside each card
constexpr int kRowGap = 5;
constexpr int kColumnGap = 6;

constexpr int kSectionLabelHeight = 20;
constexpr int kSectionLabelGap = kRowGap + 2;
constexpr int kRadioRowHeight = 22;         // Rendering / Pitch mode toggles
constexpr int kTimelineModeRowHeight = 32;  // Beats | Time
constexpr int kControlRowHeight = 26;       // label + control rows
constexpr int kLanguageRowHeight = 26;          // language selector row
constexpr int kMidiButtonHeight = 28;
constexpr int kMidiExportRowGap = kRowGap + 1;

constexpr int kSynthesisCardHeight =
    kInnerPadY + kSectionLabelHeight + kSectionLabelGap + kRadioRowHeight +
    (kRowGap + 1) + kControlRowHeight + // Input (classifier result)
    kInnerPadY;

// The inference device row is optional: it adds itself, leading gap included,
// only while it is showing.
constexpr int kRenderDeviceRowExtraHeight = (kRowGap + 1) + kControlRowHeight;
constexpr int kTimeCardHeight =
    kInnerPadY + kSectionLabelHeight + kSectionLabelGap + kTimelineModeRowHeight +
    (kRowGap + 1) + kControlRowHeight + kRowGap + kControlRowHeight + kInnerPadY;
constexpr int kPitchCardHeight =
    kInnerPadY + kSectionLabelHeight + kSectionLabelGap + kRadioRowHeight +
    ((kRowGap + 1) + kControlRowHeight) * 3 + kInnerPadY;
constexpr int kUiCardHeight =
    kInnerPadY + kSectionLabelHeight + kSectionLabelGap +
    kControlRowHeight * 4 + kRowGap * 3 + kInnerPadY;
constexpr int kLanguageCardHeight =
    kInnerPadY + kSectionLabelHeight + kSectionLabelGap + kLanguageRowHeight + kInnerPadY;
constexpr int kMidiReferenceCardHeight =
    kInnerPadY * 2 + kSectionLabelHeight + kSectionLabelGap +
    kMidiButtonHeight * 2 + kControlRowHeight * 2 + kMidiExportRowGap + kRowGap * 2;

// Six cards with a gap between each.
constexpr int kPreferredPanelHeight =
    kCardPadY * 2 + kCardGap * 5 + kSynthesisCardHeight + kLanguageCardHeight +
    kTimeCardHeight + kPitchCardHeight + kMidiReferenceCardHeight + kUiCardHeight;

// "System default" sits above the real languages in the picker.
constexpr int kLanguageMenuAutoId = 7601;
constexpr int kLanguageMenuBaseId = 7602;
constexpr int kRenderDeviceMenuBaseId = 7501;
constexpr int kAnalysisModeMenuAutoId = 7701;
constexpr int kAnalysisModeMenuVocalId = 7702;
constexpr int kAnalysisModeMenuPolyphonicId = 7703;



struct TimelineBeatOption
{
    int numerator = 4;
    int denominator = 4;
    const char* label = "4/4";
};

struct TimelineGridOption
{
    TimelineGridDivision division = TimelineGridDivision::Quarter;
    const char* label = "1/4";
};

constexpr std::array<TimelineBeatOption, 6> kTimelineBeatOptions {{
    { 3, 4, "3/4" },
    { 4, 4, "4/4" },
    { 5, 4, "5/4" },
    { 6, 8, "6/8" },
    { 7, 8, "7/8" },
    { 12, 8, "12/8" }
}};

constexpr std::array<TimelineGridOption, 6> kTimelineGridOptions {{
    { TimelineGridDivision::Whole, "1/1" },
    { TimelineGridDivision::Half, "1/2" },
    { TimelineGridDivision::Quarter, "1/4" },
    { TimelineGridDivision::Eighth, "1/8" },
    { TimelineGridDivision::Sixteenth, "1/16" },
    { TimelineGridDivision::ThirtySecond, "1/32" }
}};

int normalizeTimelineBeatDenominator(int denominator)
{
    denominator = juce::jlimit(1, 32, denominator);
    int normalized = 1;
    while (normalized < denominator)
        normalized <<= 1;
    const int lower = normalized >> 1;
    if (lower >= 1 && (denominator - lower) < (normalized - denominator))
        normalized = lower;
    return juce::jlimit(1, 32, normalized);
}

juce::String getTimelineBeatLabel(int numerator, int denominator)
{
    const int normalizedNumerator = juce::jlimit(1, 32, numerator);
    const int normalizedDenominator = normalizeTimelineBeatDenominator(denominator);
    return juce::String(normalizedNumerator) + "/" + juce::String(normalizedDenominator);
}

juce::String getTimelineGridLabel(TimelineGridDivision division)
{
    for (const auto& option : kTimelineGridOptions)
        if (option.division == division)
            return option.label;
    return "1/4";
}

juce::String getDragSnapModeLabel(DragSnapMode mode)
{
    return mode == DragSnapMode::Scale ? TR("param.scale") : TR("param.chromatic");
}

juce::String getDoubleClickSnapModeLabel(DoubleClickSnapMode mode)
{
    switch (mode)
    {
        case DoubleClickSnapMode::PitchCenter: return TR("quantize.pitch_center");
        case DoubleClickSnapMode::Scale: return TR("param.scale");
        case DoubleClickSnapMode::MidiReference: return TR("param.midi_ref");
    }
    return {};
}

juce::String getMidiReferenceTrackLabel(const MidiReference::Track& track)
{
    auto label = TR("param.midi_reference_track") + " " + juce::String(track.number);
    if (track.name.isNotEmpty())
        label += "  " + track.name;
    return label;
}

// Device names arrive provider-tagged ("Radeon RX 7900 XT (DirectML)") because
// the Settings list mixes providers. In this card they never do - the provider
// is fixed - so the tag is dead weight in a 150px button. Strip it here rather
// than at the source, so Settings keeps the disambiguation it needs.
juce::String getRenderDeviceLabel(const juce::String& deviceName)
{
    const int suffixStart = deviceName.lastIndexOfChar('(');
    if (suffixStart > 0 && deviceName.trimEnd().endsWithChar(')'))
        return deviceName.substring(0, suffixStart).trimEnd();
    return deviceName;
}

class PitchPopupLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    PitchPopupLookAndFeel()
    {
        setColour(juce::PopupMenu::backgroundColourId, juce::Colours::transparentBlack);
        setColour(juce::PopupMenu::textColourId, APP_COLOR_TEXT_PRIMARY);
        setColour(juce::PopupMenu::highlightedBackgroundColourId,
                  juce::Colour(0xFF171717u));
        setColour(juce::PopupMenu::highlightedTextColourId, APP_COLOR_TEXT_PRIMARY);
    }

    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override
    {
        const auto bounds = juce::Rectangle<float>(
            0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
        const auto area = bounds.reduced(0.5f);
        juce::Path shape;
        shape.addRoundedRectangle(area, 9.0f);

        g.setColour(juce::Colour(0xFF30302Eu));
        g.fillPath(shape);
        g.setColour(juce::Colour(0xFF3E3E3Eu));
        g.strokePath(shape, juce::PathStrokeType(1.0f));
    }

    void drawResizableFrame(juce::Graphics&, int, int,
                            const juce::BorderSize<int>&) override
    {
        // PopupMenu draws this frame when a parent component is provided.
        // The default implementation is a square outline that breaks rounded corners.
    }
};

PitchPopupLookAndFeel& getPitchPopupLookAndFeel()
{
    static PitchPopupLookAndFeel lookAndFeel;
    return lookAndFeel;
}

class HoverMenuItemComponent final : public juce::PopupMenu::CustomComponent
{
public:
    HoverMenuItemComponent(juce::String text, bool selected, std::function<void()> hoverCallback = {})
        : juce::PopupMenu::CustomComponent(true),
          itemText(std::move(text)),
          isSelected(selected),
          onHover(std::move(hoverCallback))
    {
        setOpaque(false);
    }

    void getIdealSize(int& idealWidth, int& idealHeight) override
    {
        const int textWidth = juce::GlyphArrangement::getStringWidthInt(
            AppFont::getFont(14.0f), itemText);
        idealWidth = textWidth + 44; // matching 22 px left/right insets
        idealHeight = 26;
    }

    void paint(juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        if (isItemHighlighted())
        {
            g.setColour(juce::Colour(0xFF171717u));
            g.fillRoundedRectangle(area.reduced(2.0f, 1.0f), 5.0f);
        }

        if (isSelected)
        {
            g.setColour(juce::Colour(0xFFEFEFEFu));
            g.fillEllipse(8.0f, area.getCentreY() - 3.5f, 7.0f, 7.0f);
        }

        g.setColour(APP_COLOR_TEXT_PRIMARY);
        g.setFont(AppFont::getFont(14.0f));
        g.drawText(itemText, getLocalBounds().withTrimmedLeft(22),
                   juce::Justification::centredLeft, true);
    }

    void mouseEnter(const juce::MouseEvent& e) override
    {
        juce::PopupMenu::CustomComponent::mouseEnter(e);
        if (onHover)
            onHover();
    }

    void mouseMove(const juce::MouseEvent& e) override
    {
        juce::PopupMenu::CustomComponent::mouseMove(e);
        if (onHover)
            onHover();
    }

private:
    juce::String itemText;
    bool isSelected = false;
    std::function<void()> onHover;
};
}

ParameterPanel::ParameterPanel()
{
    addAndMakeVisible(pitchSectionLabel);
    pitchSectionLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF9B9B9Bu));
    pitchSectionLabel.setFont(AppFont::getBoldFont(16.0f));
    addAndMakeVisible(doubleClickSnapLabel);
    doubleClickSnapLabel.setFont(AppFont::getFont(14.0f));
    doubleClickSnapLabel.setBorderSize({1, 5, 1, 0});
    doubleClickSnapLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
    addAndMakeVisible(doubleClickSnapBox);
    doubleClickSnapBox.setEnabled(false);
    doubleClickSnapBox.onClick = [this] { showDoubleClickSnapModeMenu(); };
    addAndMakeVisible(timeSectionLabel);
    timeSectionLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF9B9B9Bu));
    timeSectionLabel.setFont(AppFont::getBoldFont(16.0f));
    addAndMakeVisible(synthesisSectionLabel);
    synthesisSectionLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF9B9B9Bu));
    synthesisSectionLabel.setFont(AppFont::getBoldFont(16.0f));
    addAndMakeVisible(uiSectionLabel);
    uiSectionLabel.setColour(juce::Label::textColourId,
                             juce::Colour(0xFF9B9B9Bu));
    uiSectionLabel.setFont(AppFont::getBoldFont(16.0f));

    addAndMakeVisible(midiReferenceSectionLabel);
    midiReferenceSectionLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF9B9B9Bu));
    midiReferenceSectionLabel.setFont(AppFont::getBoldFont(16.0f));
    addAndMakeVisible(midiReferenceFileButton);
    midiReferenceFileButton.onClick = [this]
    {
        if (onOpenMidiReference)
            onOpenMidiReference();
    };
    addAndMakeVisible(midiReferenceTrackButton);
    midiReferenceTrackButton.onClick = [this] { showMidiReferenceTrackMenu(); };
    addAndMakeVisible(midiReferenceVisibilityToggle);
    midiReferenceVisibilityToggle.setClickingTogglesState(true);
    midiReferenceVisibilityToggle.onClick = [this]
    {
        if (!project)
            return;
        auto state = project->getMidiReference();
        state.visible = midiReferenceVisibilityToggle.getToggleState();
        editMidiReference(std::move(state));
    };
    addAndMakeVisible(midiReferenceAlignToSongToggle);
    midiReferenceAlignToSongToggle.setClickingTogglesState(true);
    midiReferenceAlignToSongToggle.setToggleState(true, juce::dontSendNotification);
    midiReferenceAlignToSongToggle.onClick = [this]
    {
        if (!project)
            return;
        auto state = project->getMidiReference();
        state.alignToSongStart = midiReferenceAlignToSongToggle.getToggleState();
        editMidiReference(std::move(state));
    };

    // MIDI button: drag the notes straight into the DAW, or click to save.
    addAndMakeVisible(midiDragButton);
    midiDragButton.setEnabled(false);
    midiDragButton.onCreateDragFile = [this]
    {
        return onCreateMidiDragFile ? onCreateMidiDragFile() : juce::File{};
    };
    midiDragButton.onClick = [this]
    {
        if (onExportMidiClicked)
            onExportMidiClicked();
    };

    // Language card: always present, directly below Rendering.
    addAndMakeVisible(languageSectionLabel);
    languageSectionLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF9B9B9Bu));
    languageSectionLabel.setFont(AppFont::getBoldFont(16.0f));
    addAndMakeVisible(languageSelectorButton);
    languageSelectorButton.addListener(this);
    selectedLanguageCode = Localization::getInstance().getPersistedLanguageCode();

    for (auto* toggle : { &snapToSemitonesToggle, &timelineDragSnapToggle })
    {
        addAndMakeVisible(toggle);
        toggle->setClickingTogglesState(true);
        toggle->addListener(this);
    }

    for (auto* radio : { &chromaticToggle, &scaleToggle,
                         &beatsTimelineToggle, &timeTimelineToggle,
                         &vocoderEngineToggle, &psolaEngineToggle })
    {
        addAndMakeVisible(radio);
        radio->setClickingTogglesState(true);
        radio->addListener(this);
    }
    // Shown instead of the engine radios for polyphonic takes.
    for (auto* radio : { &harmonicDetectorToggle, &guidedDetectorToggle })
    {
        addChildComponent(radio);
        radio->setClickingTogglesState(true);
        radio->addListener(this);
    }

    // The button text stays plain language; the algorithm names live here, so
    // they are discoverable without putting "PC-NSF-HiFiGAN" in a 55px label.
    vocoderEngineToggle.setTooltip(TR(aiResynthesisAvailable ? "tooltip.engine_vocoder"
                                                             : "tooltip.engine_vocoder_unavailable"));
    psolaEngineToggle.setTooltip(TR("tooltip.engine_psola"));

    // Device row: added hidden. It appears only once the host tells us the
    // engine is AI Resynthesis and there is more than one device to run it on
    // (see setRenderDeviceOptions).
    addChildComponent(renderDeviceLabel);
    renderDeviceLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFE6E6E6u));
    renderDeviceLabel.setFont(AppFont::getFont(15.0f));
    addChildComponent(renderDeviceButton);
    renderDeviceButton.addListener(this);

    addAndMakeVisible(analysisModeLabel);
    analysisModeLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFE6E6E6u));
    analysisModeLabel.setFont(AppFont::getFont(15.0f));
    addAndMakeVisible(analysisModeButton);
    analysisModeButton.addListener(this);


    for (auto* label : { &referenceLabel, &timelineBeatLabel,
                         &timelineTempoLabel, &timelineGridLabel, &brightnessLabel })
    {
        addAndMakeVisible(label);
        label->setColour(juce::Label::textColourId, APP_COLOR_TEXT_MUTED);
    }

    for (auto* label : { &referenceLabel, &timelineBeatLabel,
                         &timelineTempoLabel, &timelineGridLabel, &brightnessLabel })
    {
        label->setColour(juce::Label::textColourId, juce::Colour(0xFFE6E6E6u));
        label->setFont(AppFont::getFont(16.0f));
    }
    referenceLabel.setFont(AppFont::getFont(15.0f));

    const std::array<juce::TextButton*, 3> textButtons {{
        &dragSnapModeButton, &timelineBeatButton, &timelineGridButton
    }};
    for (auto* button : textButtons)
    {
        setupTextButton(*button);
        addAndMakeVisible(button);
        button->addListener(this);
    }

    referenceSlider.setRange(420.0, 450.0, 1.0);
    referenceSlider.setValue(pitchReferenceHz, juce::dontSendNotification);
    referenceSlider.setNumDecimalPlacesToDisplay(0);
    referenceSlider.setTextValueSuffix(" Hz");
    referenceSlider.setHideSuffixWhileEditing(true);
    referenceSlider.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 64, 22);
    referenceSlider.setColour(juce::Slider::backgroundColourId,
                              juce::Colour(0xFF30302Eu));
    referenceSlider.setColour(juce::Slider::trackColourId,
                              juce::Colour(0xFF30302Eu));
    referenceSlider.setColour(juce::Slider::textBoxBackgroundColourId,
                              juce::Colours::transparentBlack);
    referenceSlider.setColour(juce::Slider::textBoxOutlineColourId,
                              juce::Colours::transparentBlack);
    referenceSlider.setColour(juce::Slider::textBoxTextColourId,
                              juce::Colour(0xFFE6E6E6u));
    referenceSlider.onValueChange = [this]()
    {
        if (!isUpdating)
            setPitchReferenceInternal(
                static_cast<int>(std::round(referenceSlider.getValue())), true);
    };
    addAndMakeVisible(referenceSlider);

    timelineTempoSlider.setRange(20.0, 300.0, 0.01);
    timelineTempoSlider.setValue(timelineTempoBpm, juce::dontSendNotification);
    timelineTempoSlider.setNumDecimalPlacesToDisplay(2);
    timelineTempoSlider.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 54, 22);
    timelineTempoSlider.setColour(juce::Slider::backgroundColourId,
                                  juce::Colour(0xFF30302Eu));
    timelineTempoSlider.setColour(juce::Slider::trackColourId,
                                  juce::Colour(0xFF30302Eu));
    timelineTempoSlider.setColour(juce::Slider::textBoxBackgroundColourId,
                                  juce::Colours::transparentBlack);
    timelineTempoSlider.setColour(juce::Slider::textBoxOutlineColourId,
                                  juce::Colours::transparentBlack);
    timelineTempoSlider.setColour(juce::Slider::textBoxTextColourId,
                                  juce::Colour(0xFFE6E6E6u));
    timelineTempoSlider.onValueChange = [this]()
    {
        if (!isUpdating)
            setTimelineTempoBpmInternal(timelineTempoSlider.getValue(), true);
    };
    addAndMakeVisible(timelineTempoSlider);

    brightnessSlider.setRange(75.0, 200.0, 1.0);
    brightnessSlider.setValue(uiBrightnessPercent, juce::dontSendNotification);
    brightnessSlider.setNumDecimalPlacesToDisplay(0);
    brightnessSlider.setTextValueSuffix(" %");
    brightnessSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    brightnessSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    brightnessSlider.setLookAndFeel(&brightnessSliderLookAndFeel);
    brightnessSlider.setDoubleClickReturnValue(true, 100.0);
    brightnessSlider.onValueChange = [this]()
    {
        if (isUpdating)
            return;

        uiBrightnessPercent = brightnessSlider.getValue();
        if (onUiBrightnessChanged)
            onUiBrightnessChanged(uiBrightnessPercent);
    };
    addAndMakeVisible(brightnessSlider);

    addAndMakeVisible(showBreathsAndSibilanceToggle);
    showBreathsAndSibilanceToggle.setClickingTogglesState(true);
    showBreathsAndSibilanceToggle.setToggleState(true, juce::dontSendNotification);
    showBreathsAndSibilanceToggle.onClick = [this]()
    {
        if (onNoiseVisibilityChanged)
            onNoiseVisibilityChanged(showBreathsAndSibilanceToggle.getToggleState());
    };

    addAndMakeVisible(showChordTrackToggle);
    showChordTrackToggle.setClickingTogglesState(true);
    showChordTrackToggle.setToggleState(true, juce::dontSendNotification);
    showChordTrackToggle.onClick = [this]()
    {
        if (onChordTrackVisibilityChanged)
            onChordTrackVisibilityChanged(showChordTrackToggle.getToggleState());
    };

    addAndMakeVisible(shortcutsButton);
    shortcutsButton.onClick = [this]()
    {
        if (onShortcutsClicked)
            onShortcutsClicked();
    };

    timelineBeatButton.setButtonText(getTimelineBeatLabel(timelineBeatNumerator, timelineBeatDenominator));
    timelineGridButton.setButtonText(getTimelineGridLabel(timelineGridDivision));
    dragSnapModeButton.setButtonText(getDragSnapModeLabel(dragSnapMode));
    dragSnapModeButton.setEnabled(snapToSemitones);
    timelineDragSnapToggle.setToggleState(timelineDragSnap, juce::dontSendNotification);

    const std::array<juce::Component*, 9> pitchComponents {{
        &pitchSectionLabel, &chromaticToggle, &scaleToggle,
        &referenceLabel, &referenceSlider,
        &snapToSemitonesToggle, &dragSnapModeButton, &doubleClickSnapLabel, &doubleClickSnapBox
    }};
    for (auto* component : pitchComponents)
        component->setVisible(kShowPitchCard);

    refreshModeToggles();
    refreshTimelineModeToggles();
    refreshSynthesisToggles();

    // Every caption above is a translated string, applied in one place.
    refreshLocalisedText();
}

ParameterPanel::~ParameterPanel()
{
    brightnessSlider.setLookAndFeel(nullptr);
}

void ParameterPanel::setupTextButton(juce::TextButton& button)
{
    button.setColour(juce::TextButton::buttonColourId, APP_COLOR_SURFACE_ALT);
    button.setColour(juce::TextButton::buttonOnColourId, APP_COLOR_SURFACE_RAISED);
    button.setColour(juce::TextButton::textColourOffId, APP_COLOR_TEXT_PRIMARY);
    button.setColour(juce::TextButton::textColourOnId, APP_COLOR_TEXT_PRIMARY);
}

void ParameterPanel::paint(juce::Graphics& g)
{
    // Two separate cards for Pitch and Time sections
    const float radius = 8.0f;

    if (!pitchCardBounds.isEmpty())
    {
        auto pitchRect = pitchCardBounds.toFloat();
        g.setColour(juce::Colour(0xFF171717u));
        g.fillRoundedRectangle(pitchRect, radius);
        g.setColour(APP_COLOR_BORDER.withAlpha(0.4f));
        g.drawRoundedRectangle(pitchRect.reduced(0.5f), radius, 0.75f);
    }

    if (!timeCardBounds.isEmpty())
    {
        auto timeRect = timeCardBounds.toFloat();
        g.setColour(juce::Colour(0xFF171717u));
        g.fillRoundedRectangle(timeRect, radius);
        g.setColour(APP_COLOR_BORDER.withAlpha(0.4f));
        g.drawRoundedRectangle(timeRect.reduced(0.5f), radius, 0.75f);
    }

    if (!synthesisCardBounds.isEmpty())
    {
        auto synthesisRect = synthesisCardBounds.toFloat();
        g.setColour(juce::Colour(0xFF171717u));
        g.fillRoundedRectangle(synthesisRect, radius);
        g.setColour(APP_COLOR_BORDER.withAlpha(0.4f));
        g.drawRoundedRectangle(synthesisRect.reduced(0.5f), radius, 0.75f);
    }

    if (!languageCardBounds.isEmpty())
    {
        auto languageRect = languageCardBounds.toFloat();
        g.setColour(juce::Colour(0xFF171717u));
        g.fillRoundedRectangle(languageRect, radius);
        g.setColour(APP_COLOR_BORDER.withAlpha(0.4f));
        g.drawRoundedRectangle(languageRect.reduced(0.5f), radius, 0.75f);
    }

    if (!uiCardBounds.isEmpty())
    {
        auto uiRect = uiCardBounds.toFloat();
        g.setColour(juce::Colour(0xFF171717u));
        g.fillRoundedRectangle(uiRect, radius);
        g.setColour(APP_COLOR_BORDER.withAlpha(0.4f));
        g.drawRoundedRectangle(uiRect.reduced(0.5f), radius, 0.75f);
    }

    if (!midiReferenceCardBounds.isEmpty())
    {
        const auto rect = midiReferenceCardBounds.toFloat();
        g.setColour(juce::Colour(0xFF171717u));
        g.fillRoundedRectangle(rect, radius);
        g.setColour(APP_COLOR_BORDER.withAlpha(0.4f));
        g.drawRoundedRectangle(rect.reduced(0.5f), radius, 0.75f);
    }
}

void ParameterPanel::resized()
{
    auto outerBounds = getLocalBounds();

    // Metrics live at the top of this file so getPreferredHeight() can sum them.
    constexpr int cardPadY = kCardPadY;
    constexpr int cardGap = kCardGap;
    constexpr int innerPadX = kInnerPadX;
    constexpr int innerPadY = kInnerPadY;
    constexpr int rowGap = kRowGap;
    constexpr int columnGap = kColumnGap;

    auto cardArea = outerBounds.reduced(kCardPadX, cardPadY);
    // =========================================================================
    // SYNTHESIS CARD
    // =========================================================================
    const int synthesisCardStart = cardArea.getY();
    auto bounds = juce::Rectangle<int>(cardArea.getX() + innerPadX,
                                       synthesisCardStart + innerPadY,
                                       cardArea.getWidth() - innerPadX * 2,
                                       cardArea.getBottom() - synthesisCardStart - innerPadY * 2);

    synthesisSectionLabel.setBounds(bounds.removeFromTop(kSectionLabelHeight));
    bounds.removeFromTop(kSectionLabelGap);

    // Both options stay on one row, sharing it in proportion to how wide each
    // label actually is rather than in half. Measured with GlyphArrangement
    // against the real typeface at the real size, so this holds through a font
    // change, DPI scaling or translation - an estimate would not.
    //
    // Splitting the space left after the two radio circles, rather than the
    // row itself, is what makes the proportion work: each label then gets the
    // same fraction of what it needs, so if the pair cannot fit at full size
    // they shrink together instead of the long one being squashed while the
    // short one keeps its size. RadioButton paints through drawFittedText,
    // which only ever shrinks, so any slack simply renders at full size.
    auto engineRow = bounds.removeFromTop(kRadioRowHeight);
    const auto engineFont = AppFont::getFont(15.0f);
    constexpr int radioInset = 30; // circle plus gap, as paintButton trims

    const auto layOutRadioPair = [&](RadioButton& first, RadioButton& second)
    {
        auto row = engineRow;
        const int firstTextWidth =
            juce::GlyphArrangement::getStringWidthInt(engineFont, first.getButtonText());
        const int secondTextWidth =
            juce::GlyphArrangement::getStringWidthInt(engineFont, second.getButtonText());
        const int totalTextWidth = juce::jmax(1, firstTextWidth + secondTextWidth);

        const int sharedTextWidth =
            juce::jmax(0, row.getWidth() - columnGap - 2 * radioInset);
        const int firstWidth =
            radioInset + (sharedTextWidth * firstTextWidth) / totalTextWidth;

        first.setBounds(row.removeFromLeft(firstWidth));
        row.removeFromLeft(columnGap);
        second.setBounds(row);
    };
    layOutRadioPair(vocoderEngineToggle, psolaEngineToggle);
    layOutRadioPair(harmonicDetectorToggle, guidedDetectorToggle);

    bounds.removeFromTop(rowGap + 1);
    {
        auto inputRow = bounds.removeFromTop(kControlRowHeight);
        analysisModeLabel.setBounds(inputRow.removeFromLeft(
            juce::jmax(52, juce::GlyphArrangement::getStringWidthInt(
                               AppFont::getFont(15.0f), analysisModeLabel.getText()) + 8)));
        analysisModeButton.setBounds(inputRow.reduced(0, 2));
    }

    if (renderDeviceRowVisible)
    {
        bounds.removeFromTop(rowGap + 1);
        auto deviceRow = bounds.removeFromTop(kControlRowHeight);
        renderDeviceLabel.setBounds(deviceRow.removeFromLeft(52));
        renderDeviceButton.setBounds(deviceRow.reduced(0, 2));
    }

    const int synthesisCardBottom = bounds.getY() + innerPadY;
    synthesisCardBounds = juce::Rectangle<int>(
        cardArea.getX(), synthesisCardStart, cardArea.getWidth(),
        synthesisCardBottom - synthesisCardStart);

    // =========================================================================
    // LANGUAGE CARD
    //
    // Sits directly below Rendering and is always present, so its height is
    // part of kPreferredPanelHeight.
    // =========================================================================
    const int languageCardStart = synthesisCardBottom + cardGap;
    bounds = juce::Rectangle<int>(cardArea.getX() + innerPadX,
                                  languageCardStart + innerPadY,
                                  cardArea.getWidth() - innerPadX * 2,
                                  cardArea.getBottom() - languageCardStart - innerPadY * 2);

    languageSectionLabel.setBounds(bounds.removeFromTop(kSectionLabelHeight));
    bounds.removeFromTop(kSectionLabelGap);
    languageSelectorButton.setBounds(bounds.removeFromTop(kLanguageRowHeight));

    const int languageCardBottom = bounds.getY() + innerPadY;
    languageCardBounds = juce::Rectangle<int>(cardArea.getX(), languageCardStart,
                                              cardArea.getWidth(),
                                              languageCardBottom - languageCardStart);

    // =========================================================================
    // TIME CARD
    // =========================================================================
    const int timeCardStart = languageCardBottom + cardGap;
    bounds = juce::Rectangle<int>(cardArea.getX() + innerPadX, timeCardStart + innerPadY,
                                   cardArea.getWidth() - innerPadX * 2, cardArea.getBottom() - timeCardStart - innerPadY * 2);

    timeSectionLabel.setBounds(bounds.removeFromTop(kSectionLabelHeight));
    bounds.removeFromTop(kSectionLabelGap);

    // Timeline mode: Beats | Time
    auto timelineModeRow = bounds.removeFromTop(kTimelineModeRowHeight);
    constexpr int radioButtonWidth = 82;
    beatsTimelineToggle.setBounds(timelineModeRow.removeFromLeft(radioButtonWidth));
    timelineModeRow.removeFromLeft(columnGap);
    timeTimelineToggle.setBounds(timelineModeRow.removeFromLeft(radioButtonWidth));

    bounds.removeFromTop(rowGap + 1);

    // Beat / Tempo row
    auto beatTempoRow = bounds.removeFromTop(kControlRowHeight);
    timelineBeatLabel.setBounds(beatTempoRow.removeFromLeft(38));
    auto beatButtonArea = beatTempoRow.removeFromLeft(44);
    timelineBeatButton.setBounds(beatButtonArea.withSizeKeepingCentre(40, 22));
    beatTempoRow.removeFromLeft(10);
    timelineTempoLabel.setBounds(beatTempoRow.removeFromLeft(50));
    timelineTempoSlider.setBounds(beatTempoRow.reduced(0, 2));

    bounds.removeFromTop(rowGap);

    // Grid / Drag Snap row
    auto gridRow = bounds.removeFromTop(kControlRowHeight);
    timelineGridLabel.setBounds(gridRow.removeFromLeft(38));
    timelineGridButton.setBounds(
        gridRow.removeFromLeft(44).withSizeKeepingCentre(40, 22));
    gridRow.removeFromLeft(10);
    timelineDragSnapToggle.setBounds(gridRow);

    int timeCardBottom = bounds.getY() + innerPadY;
    timeCardBounds = juce::Rectangle<int>(cardArea.getX(), timeCardStart,
                                           cardArea.getWidth(), timeCardBottom - timeCardStart);

    // =========================================================================
    // PITCH CARD
    // =========================================================================
    const int pitchCardStart = timeCardBottom + cardGap;
    bounds = juce::Rectangle<int>(cardArea.getX() + innerPadX, pitchCardStart + innerPadY,
                                  cardArea.getWidth() - innerPadX * 2,
                                  cardArea.getBottom() - pitchCardStart - innerPadY * 2);

    pitchSectionLabel.setBounds(bounds.removeFromTop(kSectionLabelHeight));
    bounds.removeFromTop(kSectionLabelGap);

    // Mode toggles: Chromatic | Scale
    auto modeRow = bounds.removeFromTop(kRadioRowHeight);
    auto chromaticArea = modeRow.removeFromLeft((modeRow.getWidth() - columnGap) / 2);
    modeRow.removeFromLeft(columnGap);
    chromaticToggle.setBounds(chromaticArea);
    scaleToggle.setBounds(modeRow);

    bounds.removeFromTop(rowGap + 1);

    constexpr int pitchLabelWidth = 120;
    constexpr int pitchControlOffsetX = 1;

    // Reference row
    auto referenceRow = bounds.removeFromTop(kControlRowHeight);
    referenceLabel.setBounds(referenceRow.removeFromLeft(pitchLabelWidth));
    referenceSlider.setBounds(referenceRow.translated(pitchControlOffsetX, 0).reduced(0, 2));

    bounds.removeFromTop(rowGap + 1);
    auto dragSnapRow = bounds.removeFromTop(kControlRowHeight);
    snapToSemitonesToggle.setBounds(dragSnapRow.removeFromLeft(pitchLabelWidth));
    dragSnapModeButton.setBounds(dragSnapRow.translated(pitchControlOffsetX, 0));

    bounds.removeFromTop(rowGap + 1);
    auto doubleClickRow = bounds.removeFromTop(kControlRowHeight);
    doubleClickSnapLabel.setBounds(doubleClickRow.removeFromLeft(pitchLabelWidth));
    doubleClickSnapBox.setBounds(doubleClickRow.translated(pitchControlOffsetX, 0));

    const int pitchCardBottom = bounds.getY() + innerPadY;
    pitchCardBounds = kShowPitchCard
        ? juce::Rectangle<int>(cardArea.getX(), pitchCardStart,
                               cardArea.getWidth(), pitchCardBottom - pitchCardStart)
        : juce::Rectangle<int>();

    const int midiReferenceTop = pitchCardBottom + cardGap;
    midiReferenceCardBounds = {cardArea.getX(), midiReferenceTop,
                               cardArea.getWidth(), kMidiReferenceCardHeight};
    bounds = midiReferenceCardBounds.reduced(innerPadX, innerPadY);
    midiReferenceSectionLabel.setBounds(bounds.removeFromTop(kSectionLabelHeight));
    bounds.removeFromTop(kSectionLabelGap);

    midiDragButton.setBounds(bounds.removeFromTop(kMidiButtonHeight));
    bounds.removeFromTop(kMidiExportRowGap);

    auto midiFileRow = bounds.removeFromTop(kMidiButtonHeight);
    const int importWidth = (midiFileRow.getWidth() - columnGap) * 3 / 5;
    midiReferenceFileButton.setBounds(midiFileRow.removeFromLeft(importWidth));
    midiFileRow.removeFromLeft(columnGap);
    midiReferenceTrackButton.setBounds(midiFileRow);

    bounds.removeFromTop(rowGap);
    midiReferenceVisibilityToggle.setBounds(bounds.removeFromTop(kControlRowHeight));
    bounds.removeFromTop(rowGap);
    midiReferenceAlignToSongToggle.setBounds(bounds.removeFromTop(kControlRowHeight));

    // =========================================================================
    // UI CARD
    // =========================================================================
    const int uiCardStart = midiReferenceCardBounds.getBottom() + cardGap;
    bounds = juce::Rectangle<int>(cardArea.getX() + innerPadX,
                                  uiCardStart + innerPadY,
                                  cardArea.getWidth() - innerPadX * 2,
                                  cardArea.getBottom() - uiCardStart - innerPadY * 2);

    uiSectionLabel.setBounds(bounds.removeFromTop(kSectionLabelHeight));
    bounds.removeFromTop(kSectionLabelGap);
    showBreathsAndSibilanceToggle.setBounds(bounds.removeFromTop(kControlRowHeight));
    bounds.removeFromTop(rowGap);
    showChordTrackToggle.setBounds(bounds.removeFromTop(kControlRowHeight));
    bounds.removeFromTop(rowGap);

    auto brightnessRow = bounds.removeFromTop(kControlRowHeight);
    constexpr int minBrightnessSliderWidth = 64;
    const int brightnessLabelWidth = juce::GlyphArrangement::getStringWidthInt(
        brightnessLabel.getFont(), brightnessLabel.getText()) + 12;
    const int labelSpace = juce::jmax(0, brightnessRow.getWidth() - minBrightnessSliderWidth);
    brightnessLabel.setBounds(brightnessRow.removeFromLeft(
        juce::jmin(brightnessLabelWidth, labelSpace)));
    brightnessSlider.setBounds(brightnessRow.reduced(0, 2));
    bounds.removeFromTop(rowGap);
    shortcutsButton.setBounds(bounds.removeFromTop(kControlRowHeight));

    const int uiCardBottom = bounds.getY() + innerPadY;
    uiCardBounds = juce::Rectangle<int>(
        cardArea.getX(), uiCardStart, cardArea.getWidth(),
        uiCardBottom - uiCardStart);

    // The stack is laid out at fixed sizes, so given at least the height it
    // asks for its bottom edge must land exactly where getPreferredHeight()
    // says it will - that value is what the hosting panel scrolls against. A
    // shorter panel is not checked: removeFromTop clamps once the space runs
    // out, which is the very case the scrolling exists to avoid.
    const int preferredHeight = getPreferredHeight();
    jassert(outerBounds.getHeight() < preferredHeight ||
            uiCardBottom + cardPadY - outerBounds.getY() ==
                preferredHeight);
    juce::ignoreUnused(preferredHeight);
}

int ParameterPanel::getPreferredHeight() const
{
    return kPreferredPanelHeight +
           (renderDeviceRowVisible ? kRenderDeviceRowExtraHeight : 0);
}

void ParameterPanel::buttonClicked(juce::Button* button)
{
    if (isUpdating)
        return;

    if (button == &timelineBeatButton)
    {
        showTimelineBeatMenu();
        return;
    }
    if (button == &timelineGridButton)
    {
        showTimelineGridMenu();
        return;
    }
    if (button == &dragSnapModeButton)
    {
        showDragSnapModeMenu();
        return;
    }
    if (button == &languageSelectorButton)
    {
        showLanguageMenu();
        return;
    }
    if (button == &renderDeviceButton)
    {
        showRenderDeviceMenu();
        return;
    }
    if (button == &analysisModeButton)
    {
        showAnalysisModeMenu();
        return;
    }
    if (button == &timelineDragSnapToggle)
    {
        setTimelineDragSnapInternal(timelineDragSnapToggle.getToggleState(), true);
        return;
    }
    if (button == &beatsTimelineToggle)
    {
        if (beatsTimelineToggle.getToggleState())
        {
            setTimelineDisplayModeInternal(TimelineDisplayMode::Beats, true);
        }
        else if (!timeTimelineToggle.getToggleState())
        {
            setTimelineDisplayModeInternal(TimelineDisplayMode::Time, true);
        }
        return;
    }
    if (button == &timeTimelineToggle)
    {
        if (timeTimelineToggle.getToggleState())
        {
            setTimelineDisplayModeInternal(TimelineDisplayMode::Time, true);
        }
        else if (!beatsTimelineToggle.getToggleState())
        {
            setTimelineDisplayModeInternal(TimelineDisplayMode::Beats, true);
        }
        return;
    }

    if (button == &harmonicDetectorToggle || button == &guidedDetectorToggle)
    {
        if (project == nullptr)
            return;
        auto next = project->getAnalysisMode();
        const auto picked = button == &guidedDetectorToggle ? PolyphonicDetector::Guided
                                                            : PolyphonicDetector::Harmonic;
        // Clicking the active one would leave the group empty; put it back.
        refreshAnalysisCard();
        if (picked == next.detector)
            return;
        next.detector = picked;
        requestAnalysisMode(next);
        return;
    }

    if (button == &vocoderEngineToggle || button == &psolaEngineToggle)
    {
        auto picked = synthesisEngine;
        if (button == &vocoderEngineToggle && vocoderEngineToggle.getToggleState())
            picked = SynthesisEngineType::Vocoder;
        else if (button == &psolaEngineToggle && psolaEngineToggle.getToggleState())
            picked = SynthesisEngineType::Psola;

        // Clicking the active one toggles it off; put it back rather than
        // leaving the group with nothing selected.
        if (picked != synthesisEngine)
            setSynthesisEngineInternal(picked, true);
        else
            refreshSynthesisToggles();
        return;
    }

    if (button == &snapToSemitonesToggle)
    {
        setSnapToSemitonesInternal(snapToSemitonesToggle.getToggleState(), true);
        if (onParameterChanged)
            onParameterChanged();
        return;
    }
    if (button == &chromaticToggle)
    {
        if (chromaticToggle.getToggleState())
        {
            setScaleModeInternal(ScaleMode::Chromatic, true);
        }
        else
            refreshModeToggles();

        if (onParameterChanged)
            onParameterChanged();
        return;
    }
    if (button == &scaleToggle)
    {
        if (scaleToggle.getToggleState())
        {
            ScaleMode target = selectedScaleMode;
            if (target == ScaleMode::None || target == ScaleMode::Chromatic)
                target = (lastNonChromaticMode == ScaleMode::None ||
                          lastNonChromaticMode == ScaleMode::Chromatic)
                             ? ScaleMode::Major
                             : lastNonChromaticMode;
            if (selectedScaleRootNote < 0)
                setScaleRootInternal(0, true);
            setScaleModeInternal(target, true);
        }
        else
            refreshModeToggles();

        if (onParameterChanged)
            onParameterChanged();
    }
}

void ParameterPanel::setProject(Project* proj)
{
    project = proj;
    refreshAnalysisModeRow();
    refreshAnalysisCard();
    refreshMidiReference();
    updateGlobalSliders();
    updateFromNote();
    if (onProjectBound)
        onProjectBound(project);
}

void ParameterPanel::refreshLocalisedText()
{
    const auto renderingTitle = TR(showsAnalysisCard ? "panel.analysis" : "panel.rendering");
    const auto pitchTitle = TR("panel.pitch");
    const auto timeTitle = TR("panel.time");
    const auto midiTitle = TR("panel.midi");
    const auto uiTitle = TR("panel.ui");

    languageSectionLabel.setText(TR("panel.language"), juce::dontSendNotification);
    refreshLanguageButtonText();

    pitchSectionLabel.setText(pitchTitle, juce::dontSendNotification);
    timeSectionLabel.setText(timeTitle, juce::dontSendNotification);
    synthesisSectionLabel.setText(renderingTitle, juce::dontSendNotification);
    harmonicDetectorToggle.setButtonText(TR("param.detector_harmonic"));
    guidedDetectorToggle.setButtonText(TR("param.detector_guided"));
    harmonicDetectorToggle.setTitle(renderingTitle + ": " + TR("param.detector_harmonic"));
    guidedDetectorToggle.setTitle(renderingTitle + ": " + TR("param.detector_guided"));
    harmonicDetectorToggle.setTooltip(TR("tooltip.detector_harmonic"));
    guidedDetectorToggle.setTooltip(TR("tooltip.detector_guided"));
    uiSectionLabel.setText(uiTitle, juce::dontSendNotification);
    brightnessLabel.setText(TR("param.brightness"), juce::dontSendNotification);
    brightnessSlider.setName(TR("param.brightness"));
    brightnessSlider.setTitle(uiTitle + ": " + TR("param.brightness"));
    showBreathsAndSibilanceToggle.setButtonText(TR("param.show_breaths_and_sibilance"));
    showBreathsAndSibilanceToggle.setTitle(uiTitle + ": " + TR("param.show_breaths_and_sibilance"));
    showChordTrackToggle.setButtonText(TR("param.show_chord_track"));
    showChordTrackToggle.setTitle(uiTitle + ": " + TR("param.show_chord_track"));
    shortcutsButton.setButtonText(TR("param.navigation_shortcuts"));
    shortcutsButton.setTitle(uiTitle + ": " + TR("param.navigation_shortcuts"));
    shortcutsButton.setTooltip(TR("tooltip.navigation_shortcuts"));
    midiDragButton.setButtonText(TR("param.midi_drag"));
    midiDragButton.setTitle(midiTitle + ": " + TR("param.midi_drag"));
    midiDragButton.setTooltip(TR("tooltip.midi_drag"));
    midiReferenceSectionLabel.setText(midiTitle, juce::dontSendNotification);
    midiReferenceVisibilityToggle.setButtonText(TR("param.show_midi_reference"));
    midiReferenceVisibilityToggle.setTitle(midiTitle + ": " + TR("param.show_midi_reference"));
    midiReferenceAlignToSongToggle.setButtonText(TR("param.midi_reference_align_song"));
    midiReferenceAlignToSongToggle.setTitle(midiTitle + ": " + TR("param.midi_reference_align_song"));
    midiReferenceAlignToSongToggle.setTooltip(TR("tooltip.midi_reference_align_song"));
    refreshMidiReferenceControls();

    chromaticToggle.setButtonText(TR("param.chromatic"));
    chromaticToggle.setTitle(pitchTitle + ": " + TR("param.chromatic"));
    scaleToggle.setButtonText(TR("param.scale"));
    scaleToggle.setTitle(pitchTitle + ": " + TR("param.scale"));

    vocoderEngineToggle.setButtonText(TR("param.engine_vocoder"));
    vocoderEngineToggle.setTitle(renderingTitle + ": " + TR("param.engine_vocoder"));
    psolaEngineToggle.setButtonText(TR("param.engine_psola"));
    psolaEngineToggle.setTitle(renderingTitle + ": " + TR("param.engine_psola"));
    vocoderEngineToggle.setTooltip(TR(aiResynthesisAvailable ? "tooltip.engine_vocoder"
                                                             : "tooltip.engine_vocoder_unavailable"));
    psolaEngineToggle.setTooltip(TR("tooltip.engine_psola"));

    renderDeviceLabel.setText(TR("param.device"), juce::dontSendNotification);
    analysisModeLabel.setText(TR("param.input_type"), juce::dontSendNotification);
    refreshAnalysisModeRow();

    referenceLabel.setText(TR("param.reference_a4"), juce::dontSendNotification);
    referenceSlider.setName(TR("param.pitch_reference"));
    referenceSlider.setTitle(pitchTitle + ": " + TR("param.reference_a4"));

    snapToSemitonesToggle.setButtonText(TR("param.drag_snap"));
    snapToSemitonesToggle.setTitle(pitchTitle + ": " + TR("param.drag_snap"));

    beatsTimelineToggle.setButtonText(TR("param.beats"));
    beatsTimelineToggle.setTitle(timeTitle + ": " + TR("param.beats"));
    timeTimelineToggle.setButtonText(TR("param.time_mode"));
    timeTimelineToggle.setTitle(timeTitle + ": " + TR("param.time_mode"));
    timelineBeatLabel.setText(TR("param.beat"), juce::dontSendNotification);
    timelineTempoLabel.setText(TR("param.tempo"), juce::dontSendNotification);
    timelineTempoSlider.setName(TR("param.tempo"));
    timelineTempoSlider.setTitle(timeTitle + ": " + TR("param.tempo"));
    timelineGridLabel.setText(TR("param.grid"), juce::dontSendNotification);
    timelineDragSnapToggle.setButtonText(TR("param.timeline_drag_snap"));
    timelineDragSnapToggle.setTitle(timeTitle + ": " + TR("param.timeline_drag_snap"));

    // Values whose text is itself a translated word.
    const auto dragSnapLabelText = getDragSnapModeLabel(dragSnapMode);
    dragSnapModeButton.setButtonText(dragSnapLabelText);
    dragSnapModeButton.setTitle(TR("param.drag_snap") + ": " + dragSnapLabelText);
    const auto doubleClickSnapText = TR("param.double_click_snap");
    const auto doubleClickValueText = getDoubleClickSnapModeLabel(
        project ? project->getDoubleClickSnapMode() : DoubleClickSnapMode::PitchCenter);
    doubleClickSnapLabel.setText(doubleClickSnapText, juce::dontSendNotification);
    doubleClickSnapBox.setButtonText(doubleClickValueText);
    doubleClickSnapBox.setTitle(doubleClickSnapText + ": " + doubleClickValueText);
    const auto beatLabelText = getTimelineBeatLabel(timelineBeatNumerator, timelineBeatDenominator);
    timelineBeatButton.setTitle(TR("param.beat") + ": " + beatLabelText);
    const auto gridLabelText = getTimelineGridLabel(timelineGridDivision);
    timelineGridButton.setTitle(TR("param.grid") + ": " + gridLabelText);
    refreshRenderDeviceRow();
    if (!getLocalBounds().isEmpty())
        resized();
}

void ParameterPanel::setMidiReference(juce::String filename,
                                      std::vector<MidiReference::Track> tracks)
{
    auto guide = std::make_shared<MidiReference::Guide>(
        MidiReference::Guide{ std::move(filename), std::move(tracks) });
    // A new file keeps the alignment chosen for the one it replaces.
    const bool alignToSongStart = project && project->getMidiReference().guide
        ? project->getMidiReference().alignToSongStart
        : true;
    editMidiReference({ std::move(guide), 0, true, alignToSongStart });
}

void ParameterPanel::editMidiReference(MidiReference::State state)
{
    if (!project || !project->setMidiReference(std::move(state)))
        return;

    refreshMidiReference();
    if (onMidiReferenceEdited)
        onMidiReferenceEdited();
}

void ParameterPanel::refreshMidiReferenceControls()
{
    const auto state = project ? project->getMidiReference() : MidiReference::State{};
    const bool loaded = state.guide != nullptr;
    midiReferenceFileButton.setEnabled(project != nullptr);
    const auto midiFileText = loaded ? state.guide->filename : TR("param.midi_reference_import");
    midiReferenceFileButton.setButtonText(midiFileText);
    midiReferenceFileButton.setTitle(TR("panel.midi") + ": " + midiFileText);
    midiReferenceFileButton.setTooltip(midiFileText);
    midiReferenceTrackButton.setEnabled(loaded);
    midiReferenceVisibilityToggle.setEnabled(loaded);
    midiReferenceVisibilityToggle.setToggleState(state.visible, juce::dontSendNotification);
    midiReferenceAlignToSongToggle.setEnabled(loaded);
    midiReferenceAlignToSongToggle.setToggleState(state.alignToSongStart, juce::dontSendNotification);

    const auto trackName = loaded
        ? getMidiReferenceTrackLabel(state.guide->tracks[state.selectedTrack])
        : juce::String{};
    midiReferenceTrackButton.setButtonText(trackName);
    midiReferenceTrackButton.setTitle(trackName.isNotEmpty()
                                          ? (TR("panel.midi") + ": " + trackName)
                                          : (TR("panel.midi") + ": " + TR("param.midi_reference_track")));
    midiReferenceTrackButton.setTooltip(trackName);
}

void ParameterPanel::refreshMidiReference()
{
    ++midiReferenceRevision;
    refreshMidiReferenceControls();
    if (!onMidiReferenceChanged)
        return;

    const auto state = project ? project->getMidiReference() : MidiReference::State{};
    if (state.guide)
        onMidiReferenceChanged(state.guide->tracks[state.selectedTrack].notes, state.visible);
    else
        onMidiReferenceChanged({}, false);
}

void ParameterPanel::showMidiReferenceTrackMenu()
{
    const auto state = project ? project->getMidiReference() : MidiReference::State{};
    if (!state.guide)
        return;

    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());
    int selectedId = 0;
    for (size_t index = 0; index < state.guide->tracks.size(); ++index)
    {
        const int id = static_cast<int>(index) + 1;
        const bool selected = index == state.selectedTrack;
        if (selected)
            selectedId = id;
        const auto label = getMidiReferenceTrackLabel(state.guide->tracks[index]);
        menu.addCustomItem(id,
                           std::make_unique<HoverMenuItemComponent>(
                               label, selected),
                           nullptr, label);
    }
    auto options = juce::PopupMenu::Options()
                       .withTargetComponent(&midiReferenceTrackButton)
                       .withMinimumWidth(midiReferenceTrackButton.getWidth());
    if (selectedId > 0)
        options = options.withInitiallySelectedItem(selectedId).withItemThatMustBeVisible(selectedId);
    menu.showMenuAsync(options,
        [safeThis = juce::Component::SafePointer<ParameterPanel>(this),
         revision = midiReferenceRevision](int result)
        {
            if (!safeThis)
                return;
            if (revision != safeThis->midiReferenceRevision || result <= 0)
            {
                if (result == 0 && AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->midiReferenceTrackButton,
                        TR("dialog.cancel") + ", " + safeThis->midiReferenceTrackButton.getTitle());
                return;
            }

            auto selection = safeThis->project->getMidiReference();
            const auto trackIndex = static_cast<size_t>(result - 1);
            if (!selection.guide || trackIndex >= selection.guide->tracks.size())
                return;

            selection.selectedTrack = trackIndex;
            safeThis->editMidiReference(std::move(selection));
            if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                AccessibilityUI::ScreenReaderAnnouncer::announce(
                    safeThis->midiReferenceTrackButton, safeThis->midiReferenceTrackButton.getTitle());
        });
}

void ParameterPanel::refreshLanguageButtonText()
{
    juce::String text = TR("lang.system_default");

    if (selectedLanguageCode != "auto")
    {
        for (const auto& lang : Localization::getInstance().getAvailableLanguages())
        {
            if (lang.code == selectedLanguageCode)
            {
                text = lang.nativeName;
                break;
            }
        }
    }

    languageSelectorButton.setButtonText(text);
    languageSelectorButton.setTitle(TR("panel.language") + ": " + text);
}

void ParameterPanel::showLanguageMenu()
{
    const auto& langs = Localization::getInstance().getAvailableLanguages();

    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());

    const auto autoText = TR("lang.system_default");
    int selectedId = (selectedLanguageCode == "auto") ? kLanguageMenuAutoId : 0;
    menu.addCustomItem(kLanguageMenuAutoId,
                       std::make_unique<HoverMenuItemComponent>(
                           autoText, selectedLanguageCode == "auto"),
                       nullptr, autoText);

    for (int i = 0; i < static_cast<int>(langs.size()); ++i)
    {
        const auto& lang = langs[static_cast<size_t>(i)];
        const bool selected = lang.code == selectedLanguageCode;
        if (selected)
            selectedId = kLanguageMenuBaseId + i;
        menu.addCustomItem(kLanguageMenuBaseId + i,
                           std::make_unique<HoverMenuItemComponent>(
                               lang.nativeName, selected),
                           nullptr, lang.nativeName);
    }

    auto options = juce::PopupMenu::Options()
        .withTargetComponent(&languageSelectorButton)
        .withParentComponent(this)
        .withMinimumWidth(languageSelectorButton.getWidth());
    if (selectedId > 0)
        options = options.withInitiallySelectedItem(selectedId).withItemThatMustBeVisible(selectedId);

    menu.showMenuAsync(
        options,
        [safeThis = juce::Component::SafePointer<ParameterPanel>(this)](int result)
        {
            if (safeThis == nullptr)
                return;
            if (result == 0)
            {
                if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->languageSelectorButton,
                        TR("dialog.cancel") + ", " + safeThis->languageSelectorButton.getTitle());
                return;
            }

            if (result == kLanguageMenuAutoId)
            {
                safeThis->applyLanguageSelection("auto");
                if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->languageSelectorButton, safeThis->languageSelectorButton.getTitle());
                return;
            }

            const auto index = static_cast<size_t>(result - kLanguageMenuBaseId);
            const auto& available =
                Localization::getInstance().getAvailableLanguages();
            if (index < available.size())
            {
                safeThis->applyLanguageSelection(available[index].code);
                if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->languageSelectorButton, safeThis->languageSelectorButton.getTitle());
            }
        });
}

void ParameterPanel::applyLanguageSelection(const juce::String& languageCode)
{
    if (languageCode == selectedLanguageCode)
        return;

    selectedLanguageCode = languageCode;

    if (languageCode == "auto")
        Localization::detectSystemLanguage();
    else
        Localization::getInstance().setLanguage(languageCode);

    // Обновляем подпись кнопки синхронно, чтобы озвучка сразу после выбора говорила новый язык.
    refreshLanguageButtonText();

    // Localization broadcasts the change, so this panel and every other
    // listening component re-read their strings. The owner only persists it.
    if (onLanguageChanged)
        onLanguageChanged(languageCode);
}

void ParameterPanel::setPluginMode(bool pluginMode)
{
    isPluginMode = pluginMode;
    refreshTimelineControlsEnabled();
}

void ParameterPanel::refreshTimelineControlsEnabled()
{
    // Everything below the Beats | Time toggle is about beats: in Time mode
    // there is no grid to show or snap to, so the whole group is disabled.
    // In the plugin the host owns signature and tempo.
    const bool beatsMode = timelineDisplayMode == TimelineDisplayMode::Beats;
    timelineBeatLabel.setEnabled(beatsMode && !isPluginMode);
    timelineBeatButton.setEnabled(beatsMode && !isPluginMode);
    timelineTempoLabel.setEnabled(beatsMode && !isPluginMode);
    timelineTempoSlider.setEnabled(beatsMode && !isPluginMode);
    timelineGridLabel.setEnabled(beatsMode);
    timelineGridButton.setEnabled(beatsMode);
    timelineDragSnapToggle.setEnabled(beatsMode);
}

void ParameterPanel::setUiBrightness(double brightnessPercent)
{
    uiBrightnessPercent = juce::jlimit(75.0, 200.0, brightnessPercent);
    brightnessSlider.setValue(uiBrightnessPercent, juce::dontSendNotification);
}

void ParameterPanel::setNoiseVisibility(bool show)
{
    showBreathsAndSibilanceToggle.setToggleState(show, juce::dontSendNotification);
}

void ParameterPanel::setChordTrackVisibility(bool show)
{
    showChordTrackToggle.setToggleState(show, juce::dontSendNotification);
}

void ParameterPanel::setHostTimelineState(double bpm, int numerator, int denominator)
{
    setTimelineTempoBpmInternal(bpm, false);
    setTimelineBeatSignatureInternal(numerator, denominator, false);
}

void ParameterPanel::setSelectedNote(Note* note)
{
    selectedNote = note;
    updateFromNote();
}

void ParameterPanel::updateFromNote()
{
    // A polyphonic take exports its own notes (MainComponent::midiExportNotes).
    midiDragButton.setEnabled(project != nullptr &&
                              (project->isPolyphonic() ||
                               MidiExporter::hasExportableNotes(project->getNotes())));
}

void ParameterPanel::updateGlobalSliders()
{
    isUpdating = true;
    doubleClickSnapBox.setEnabled(project != nullptr);
    const auto dcLabel = getDoubleClickSnapModeLabel(
        project ? project->getDoubleClickSnapMode() : DoubleClickSnapMode::PitchCenter);
    doubleClickSnapBox.setButtonText(dcLabel);
    doubleClickSnapBox.setTitle(TR("param.double_click_snap") + ": " + dcLabel);
    lastNonChromaticMode = ScaleMode::Major;

    if (project != nullptr)
    {
        selectedScaleRootNote = project->getScaleRootNote();
        if (selectedScaleRootNote < 0)
        {
            selectedScaleRootNote = 0;
            project->setScaleRootNote(selectedScaleRootNote);
        }
        selectedScaleMode = project->getScaleMode();
        if (selectedScaleMode == ScaleMode::None)
        {
            selectedScaleMode = ScaleMode::Chromatic;
            project->setScaleMode(selectedScaleMode);
        }
        lastNonChromaticMode = project->getPreferredScaleMode();
        snapToSemitones = project->getSnapToSemitones();
        dragSnapMode = project->getDragSnapMode();
        pitchReferenceHz = project->getPitchReferenceHz();
        timelineDisplayMode = project->getTimelineDisplayMode();
        timelineBeatNumerator = project->getTimelineBeatNumerator();
        timelineBeatDenominator = project->getTimelineBeatDenominator();
        timelineTempoBpm = project->getTimelineTempoBpm();
        timelineGridDivision = project->getTimelineGridDivision();
        timelineDragSnap = project->getTimelineDragSnap();
    }
    else
    {
        selectedScaleRootNote = 0;
        selectedScaleMode = ScaleMode::Chromatic;
        snapToSemitones = false;
        dragSnapMode = DragSnapMode::Chromatic;
        pitchReferenceHz = 440;
        timelineDisplayMode = TimelineDisplayMode::Beats;
        timelineBeatNumerator = 4;
        timelineBeatDenominator = 4;
        timelineTempoBpm = 120.0;
        timelineGridDivision = TimelineGridDivision::Quarter;
        timelineDragSnap = false;
    }

    referenceSlider.setValue(pitchReferenceHz, juce::dontSendNotification);
    snapToSemitonesToggle.setToggleState(snapToSemitones, juce::dontSendNotification);
    const auto dragSnapText = getDragSnapModeLabel(dragSnapMode);
    dragSnapModeButton.setButtonText(dragSnapText);
    dragSnapModeButton.setTitle(TR("param.drag_snap") + ": " + dragSnapText);
    dragSnapModeButton.setEnabled(snapToSemitones);
    const auto beatText = getTimelineBeatLabel(timelineBeatNumerator, timelineBeatDenominator);
    timelineBeatButton.setButtonText(beatText);
    timelineBeatButton.setTitle(TR("param.beat") + ": " + beatText);
    timelineTempoSlider.setValue(timelineTempoBpm, juce::dontSendNotification);
    const auto gridText = getTimelineGridLabel(timelineGridDivision);
    timelineGridButton.setButtonText(gridText);
    timelineGridButton.setTitle(TR("param.grid") + ": " + gridText);
    timelineDragSnapToggle.setToggleState(timelineDragSnap, juce::dontSendNotification);

    refreshModeToggles();
    refreshTimelineModeToggles();
    isUpdating = false;
}

void ParameterPanel::refreshModeToggles()
{
    const bool isChromatic = selectedScaleMode == ScaleMode::Chromatic;
    const bool isScale =
        selectedScaleMode != ScaleMode::None && selectedScaleMode != ScaleMode::Chromatic;

    chromaticToggle.setToggleState(isChromatic, juce::dontSendNotification);
    scaleToggle.setToggleState(isScale, juce::dontSendNotification);
}

void ParameterPanel::setSynthesisEngine(SynthesisEngineType type)
{
    setSynthesisEngineInternal(type, false);
}

void ParameterPanel::setSynthesisEngineInternal(SynthesisEngineType type, bool notify)
{
    synthesisEngine = type;
    refreshSynthesisToggles();

    if (notify && onSynthesisEngineChanged)
        onSynthesisEngineChanged(synthesisEngine);
}

void ParameterPanel::refreshSynthesisToggles()
{
    vocoderEngineToggle.setToggleState(synthesisEngine == SynthesisEngineType::Vocoder,
                                       juce::dontSendNotification);
    psolaEngineToggle.setToggleState(synthesisEngine == SynthesisEngineType::Psola,
                                     juce::dontSendNotification);
    refreshRenderDeviceRow();
}

void ParameterPanel::setAiResynthesisAvailable(bool available)
{
    aiResynthesisAvailable = available;
    vocoderEngineToggle.setEnabled(available);
    vocoderEngineToggle.setTooltip(TR(available ? "tooltip.engine_vocoder"
                                                : "tooltip.engine_vocoder_unavailable"));
}

void ParameterPanel::setRenderDeviceOptions(const juce::StringArray& deviceNames,
                                            int selectedIndex)
{
    renderDeviceNames = deviceNames;
    renderDeviceIndex = juce::jlimit(0, juce::jmax(0, renderDeviceNames.size() - 1),
                                     selectedIndex);
    refreshRenderDeviceRow();
}

void ParameterPanel::refreshAnalysisModeRow()
{
    const bool classified = project != nullptr && project->getAnalysisMode().classified;
    analysisModeButton.setEnabled(classified);
    if (!classified)
    {
        const auto noneText = TR("param.input_type_none");
        analysisModeButton.setButtonText(noneText);
        analysisModeButton.setTitle(TR("param.input_type") + ": " + noneText);
        analysisModeButton.setTooltip({});
        return;
    }

    const auto& state = project->getAnalysisMode();
    const auto modeText = TR(state.mode == AnalysisMode::Polyphonic
                                 ? "param.input_polyphonic"
                                 : "param.input_vocal");
    analysisModeButton.setButtonText(modeText);
    analysisModeButton.setTitle(TR("param.input_type") + ": " + modeText);

    // Diagnostic detail while the classifier is being tested (English, like
    // the log line in EditorController::classifyInputType).
    juce::String detail;
    detail << (state.userChosen ? "Chosen by the user. " : "Automatic. ")
           << "Detected " << analysismode::id(state.detected) << ": "
           << inputtype::toString(state.reason)
           << (state.confident ? "" : " (not confident)");
    if (state.poly2 >= 0.0f)
        detail << "\nPolyphony " << juce::String(state.poly2, 3) << " (polyphonic at 0.15)";
    if (state.voiceScore >= 0.0f)
        detail << "\nVoice " << juce::String(state.voiceScore, 3) << " (voice above 0.10)";
    if (state.audibleSeconds >= 0.0)
        detail << "\nAudible " << juce::String(state.audibleSeconds, 1) << " s classified";
    analysisModeButton.setTooltip(detail);
}

void ParameterPanel::showAnalysisModeMenu()
{
    if (project == nullptr || !project->getAnalysisMode().classified)
        return;

    const auto& state = project->getAnalysisMode();
    const auto modeName = [](AnalysisMode mode) {
        return TR(mode == AnalysisMode::Polyphonic ? "param.input_polyphonic"
                                                   : "param.input_vocal");
    };

    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());
    const auto addItem = [&menu](int id, const juce::String& text, bool selected) {
        menu.addCustomItem(id, std::make_unique<HoverMenuItemComponent>(text, selected),
                           nullptr, text);
    };
    addItem(kAnalysisModeMenuAutoId,
            TR("param.input_auto") + " (" + modeName(state.detected) + ")",
            !state.userChosen);
    addItem(kAnalysisModeMenuVocalId, modeName(AnalysisMode::Vocal),
            state.userChosen && state.mode == AnalysisMode::Vocal);
    addItem(kAnalysisModeMenuPolyphonicId, modeName(AnalysisMode::Polyphonic),
            state.userChosen && state.mode == AnalysisMode::Polyphonic);

    const int selectedId = !state.userChosen
                               ? kAnalysisModeMenuAutoId
                               : (state.mode == AnalysisMode::Vocal ? kAnalysisModeMenuVocalId
                                                                    : kAnalysisModeMenuPolyphonicId);

    menu.showMenuAsync(
        juce::PopupMenu::Options()
            .withTargetComponent(&analysisModeButton)
            .withParentComponent(this)
            .withMinimumWidth(analysisModeButton.getWidth())
            .withInitiallySelectedItem(selectedId)
            .withItemThatMustBeVisible(selectedId),
        [safeThis = juce::Component::SafePointer<ParameterPanel>(this)](int result)
        {
            if (safeThis == nullptr || safeThis->project == nullptr)
                return;
            if (result == 0)
            {
                if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->analysisModeButton,
                        TR("dialog.cancel") + ", " + safeThis->analysisModeButton.getTitle());
                return;
            }
            auto next = safeThis->project->getAnalysisMode();
            if (result == kAnalysisModeMenuAutoId)
            {
                next.userChosen = false;
                next.mode = next.detected;
            }
            else if (result == kAnalysisModeMenuVocalId ||
                     result == kAnalysisModeMenuPolyphonicId)
            {
                next.userChosen = true;
                next.mode = result == kAnalysisModeMenuVocalId ? AnalysisMode::Vocal
                                                               : AnalysisMode::Polyphonic;
            }
            else
            {
                return;
            }
            safeThis->requestAnalysisMode(next);
            if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                AccessibilityUI::ScreenReaderAnnouncer::announce(
                    safeThis->analysisModeButton, safeThis->analysisModeButton.getTitle());
        });
}

void ParameterPanel::requestAnalysisMode(const AnalysisModeState& next)
{
    if (project == nullptr)
        return;
    if (onAnalysisModeChangeRequested)
    {
        onAnalysisModeChangeRequested(next);
        return;
    }
    project->setAnalysisMode(next);
    refreshAnalysisModeRow();
    refreshAnalysisCard();
}

void ParameterPanel::refreshAnalysisCard()
{
    // Between two analyses of a take (the plugin re-analysing a track, a
    // clip still loading) there is no project: the card stays as it is.
    if (project == nullptr)
        return;
    const bool polyphonic =
        project->isPolyphonic() || project->getPendingPolyphonicRestore() != nullptr;
    const auto detector = project->getAnalysisMode().detector;
    harmonicDetectorToggle.setToggleState(detector == PolyphonicDetector::Harmonic,
                                          juce::dontSendNotification);
    guidedDetectorToggle.setToggleState(detector == PolyphonicDetector::Guided,
                                        juce::dontSendNotification);
    if (polyphonic == showsAnalysisCard)
        return;

    showsAnalysisCard = polyphonic;
    vocoderEngineToggle.setVisible(!polyphonic);
    psolaEngineToggle.setVisible(!polyphonic);
    harmonicDetectorToggle.setVisible(polyphonic);
    guidedDetectorToggle.setVisible(polyphonic);
    synthesisSectionLabel.setText(TR(polyphonic ? "panel.analysis" : "panel.rendering"),
                                  juce::dontSendNotification);
    // The device row belongs to AI Resynthesis, which polyphonic takes do not use.
    refreshRenderDeviceRow();
    repaint();
}


void ParameterPanel::refreshRenderDeviceRow()
{
    // Only PSOLA's counterpart runs a model, and a single-device machine has
    // nothing to pick between, so anything else leaves the row out entirely.
    const bool shouldShow = !showsAnalysisCard &&
                            synthesisEngine == SynthesisEngineType::Vocoder &&
                            renderDeviceNames.size() > 1;

    const auto deviceText = juce::isPositiveAndBelow(renderDeviceIndex, renderDeviceNames.size())
                                ? getRenderDeviceLabel(renderDeviceNames[renderDeviceIndex])
                                : TR("param.default_device");
    renderDeviceButton.setButtonText(deviceText);
    renderDeviceButton.setTitle(TR("param.device") + ": " + deviceText);

    if (shouldShow == renderDeviceRowVisible)
    {
        renderDeviceButton.repaint();
        return;
    }

    renderDeviceRowVisible = shouldShow;
    renderDeviceLabel.setVisible(shouldShow);
    renderDeviceButton.setVisible(shouldShow);

    resized();
    repaint();

    // The Rendering card just grew or shrank, and the hosting panel caches the
    // stack height to decide when to scroll.
    if (onPreferredHeightChanged)
        onPreferredHeightChanged();
}

void ParameterPanel::showRenderDeviceMenu()
{
    if (renderDeviceNames.size() < 2)
        return;

    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());
    int selectedId = 0;
    for (int i = 0; i < renderDeviceNames.size(); ++i)
    {
        const int id = kRenderDeviceMenuBaseId + i;
        const bool selected = i == renderDeviceIndex;
        if (selected)
            selectedId = id;
        const auto label = getRenderDeviceLabel(renderDeviceNames[i]);
        menu.addCustomItem(id,
                           std::make_unique<HoverMenuItemComponent>(
                               label, selected),
                           nullptr, label);
    }

    auto options = juce::PopupMenu::Options()
        .withTargetComponent(&renderDeviceButton)
        .withParentComponent(this)
        .withMinimumWidth(renderDeviceButton.getWidth());
    if (selectedId > 0)
        options = options.withInitiallySelectedItem(selectedId).withItemThatMustBeVisible(selectedId);

    menu.showMenuAsync(
        options,
        [safeThis = juce::Component::SafePointer<ParameterPanel>(this)](int result)
        {
            if (safeThis == nullptr)
                return;
            if (result == 0)
            {
                if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->renderDeviceButton,
                        TR("dialog.cancel") + ", " + safeThis->renderDeviceButton.getTitle());
                return;
            }
            if (result < kRenderDeviceMenuBaseId)
                return;

            const int index = result - kRenderDeviceMenuBaseId;
            if (!juce::isPositiveAndBelow(index, safeThis->renderDeviceNames.size()))
                return;
            if (index != safeThis->renderDeviceIndex)
            {
                safeThis->renderDeviceIndex = index;
                safeThis->refreshRenderDeviceRow();
                if (safeThis->onRenderDeviceChanged)
                    safeThis->onRenderDeviceChanged(index);
            }
            if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                AccessibilityUI::ScreenReaderAnnouncer::announce(
                    safeThis->renderDeviceButton, safeThis->renderDeviceButton.getTitle());
        });
}

void ParameterPanel::refreshTimelineModeToggles()
{
    const bool beatsMode = timelineDisplayMode == TimelineDisplayMode::Beats;
    beatsTimelineToggle.setToggleState(beatsMode, juce::dontSendNotification);
    timeTimelineToggle.setToggleState(!beatsMode, juce::dontSendNotification);
    refreshTimelineControlsEnabled();
}

void ParameterPanel::setScaleRootInternal(int rootNote, bool notify)
{
    const int normalized = juce::jlimit(-1, 11, rootNote);
    const bool changed = selectedScaleRootNote != normalized;
    if (!changed && !notify)
        return;

    selectedScaleRootNote = normalized;
    if (project != nullptr && changed)
        project->setScaleRootNote(normalized);

    if (notify && changed && onScaleRootChanged)
        onScaleRootChanged(normalized);
}

void ParameterPanel::setScaleModeInternal(ScaleMode mode, bool notify)
{
    const bool changed = selectedScaleMode != mode;
    if (!changed && !notify)
        return;

    selectedScaleMode = mode;
    if (mode != ScaleMode::None && mode != ScaleMode::Chromatic)
        lastNonChromaticMode = mode;

    refreshModeToggles();
    if (project != nullptr && changed)
        project->setScaleMode(mode);

    if (notify && changed && onScaleModeChanged)
        onScaleModeChanged(mode);
}

void ParameterPanel::setSnapToSemitonesInternal(bool enabled, bool notify)
{
    const bool changed = snapToSemitones != enabled;
    snapToSemitones = enabled;
    snapToSemitonesToggle.setToggleState(enabled, juce::dontSendNotification);
    dragSnapModeButton.setEnabled(enabled);

    if (project != nullptr && changed)
        project->setSnapToSemitones(enabled);

    if (notify && changed && onSnapToSemitonesChanged)
        onSnapToSemitonesChanged(enabled);
}

void ParameterPanel::setDragSnapModeInternal(DragSnapMode mode, bool notify)
{
    const bool changed = dragSnapMode != mode;
    dragSnapMode = mode;
    const auto dragSnapText = getDragSnapModeLabel(mode);
    dragSnapModeButton.setButtonText(dragSnapText);
    dragSnapModeButton.setTitle(TR("param.drag_snap") + ": " + dragSnapText);

    if (project != nullptr && changed)
        project->setDragSnapMode(mode);

    if (notify && changed && onDragSnapModeChanged)
        onDragSnapModeChanged(mode);
}

void ParameterPanel::setPitchReferenceInternal(int hz, bool notify)
{
    const int normalized = juce::jlimit(420, 450, hz);
    const bool changed = pitchReferenceHz != normalized;
    pitchReferenceHz = normalized;
    referenceSlider.setValue(normalized, juce::dontSendNotification);

    if (project != nullptr && changed)
        project->setPitchReferenceHz(normalized);

    if (notify && changed && onPitchReferenceChanged)
        onPitchReferenceChanged(normalized);
}

void ParameterPanel::setTimelineDisplayModeInternal(TimelineDisplayMode mode, bool notify)
{
    const bool changed = timelineDisplayMode != mode;
    if (!changed && !notify)
        return;

    timelineDisplayMode = mode;
    refreshTimelineModeToggles();

    if (project != nullptr && changed)
        project->setTimelineDisplayMode(mode);

    if (notify && changed && onTimelineDisplayModeChanged)
        onTimelineDisplayModeChanged(mode);
}

void ParameterPanel::setTimelineBeatSignatureInternal(int numerator, int denominator, bool notify)
{
    const int normalizedNumerator = juce::jlimit(1, 32, numerator);
    const int normalizedDenominator = normalizeTimelineBeatDenominator(denominator);
    const bool changed = timelineBeatNumerator != normalizedNumerator ||
                         timelineBeatDenominator != normalizedDenominator;
    if (!changed && !notify)
        return;

    timelineBeatNumerator = normalizedNumerator;
    timelineBeatDenominator = normalizedDenominator;
    const auto beatText = getTimelineBeatLabel(timelineBeatNumerator, timelineBeatDenominator);
    timelineBeatButton.setButtonText(beatText);
    timelineBeatButton.setTitle(TR("param.beat") + ": " + beatText);

    if (project != nullptr && changed)
        project->setTimelineBeatSignature(normalizedNumerator, normalizedDenominator);

    if (notify && changed && onTimelineBeatSignatureChanged)
        onTimelineBeatSignatureChanged(normalizedNumerator, normalizedDenominator);
}

void ParameterPanel::setTimelineTempoBpmInternal(double bpm, bool notify)
{
    const double normalized = juce::jlimit(20.0, 300.0, bpm);
    const bool changed = std::abs(timelineTempoBpm - normalized) > 1.0e-6;
    timelineTempoBpm = normalized;
    timelineTempoSlider.setValue(normalized, juce::dontSendNotification);

    if (project != nullptr && changed)
        project->setTimelineTempoBpm(normalized);

    if (notify && changed && onTimelineTempoChanged)
        onTimelineTempoChanged(normalized);
}

void ParameterPanel::setTimelineGridDivisionInternal(TimelineGridDivision division, bool notify)
{
    const bool changed = timelineGridDivision != division;
    if (!changed && !notify)
        return;

    timelineGridDivision = division;
    const auto gridText = getTimelineGridLabel(division);
    timelineGridButton.setButtonText(gridText);
    timelineGridButton.setTitle(TR("param.grid") + ": " + gridText);

    if (project != nullptr && changed)
        project->setTimelineGridDivision(division);

    if (notify && changed && onTimelineGridDivisionChanged)
        onTimelineGridDivisionChanged(division);
}

void ParameterPanel::setTimelineDragSnapInternal(bool enabled, bool notify)
{
    const bool changed = timelineDragSnap != enabled;
    timelineDragSnap = enabled;
    timelineDragSnapToggle.setToggleState(enabled, juce::dontSendNotification);

    if (project != nullptr && changed)
        project->setTimelineDragSnap(enabled);

    if (notify && changed && onTimelineDragSnapChanged)
        onTimelineDragSnapChanged(enabled);
}

void ParameterPanel::showDragSnapModeMenu()
{
    constexpr int chromaticId = 7301;
    constexpr int scaleId = 7302;
    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());
    const auto chromaticText = TR("param.chromatic");
    const auto scaleText = TR("param.scale");
    menu.addCustomItem(
        chromaticId,
        std::make_unique<HoverMenuItemComponent>(
            chromaticText, dragSnapMode == DragSnapMode::Chromatic),
        nullptr, chromaticText);
    menu.addCustomItem(
        scaleId,
        std::make_unique<HoverMenuItemComponent>(
            scaleText, dragSnapMode == DragSnapMode::Scale),
        nullptr, scaleText);

    const int selectedId = (dragSnapMode == DragSnapMode::Scale) ? scaleId : chromaticId;
    menu.showMenuAsync(
        juce::PopupMenu::Options()
            .withTargetComponent(&dragSnapModeButton)
            .withParentComponent(this)
            .withMinimumWidth(dragSnapModeButton.getWidth())
            .withInitiallySelectedItem(selectedId)
            .withItemThatMustBeVisible(selectedId),
        [safeThis = juce::Component::SafePointer<ParameterPanel>(this)](int result)
        {
            if (safeThis == nullptr)
                return;
            if (result == 0)
            {
                if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->dragSnapModeButton,
                        TR("dialog.cancel") + ", " + safeThis->dragSnapModeButton.getTitle());
                return;
            }
            if (result == 7301)
                safeThis->setDragSnapModeInternal(
                    DragSnapMode::Chromatic, true);
            else if (result == 7302)
                safeThis->setDragSnapModeInternal(DragSnapMode::Scale, true);
            if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                AccessibilityUI::ScreenReaderAnnouncer::announce(
                    safeThis->dragSnapModeButton, safeThis->dragSnapModeButton.getTitle());
        });
}

void ParameterPanel::showDoubleClickSnapModeMenu()
{
    if (project == nullptr)
        return;

    constexpr std::array modes{ DoubleClickSnapMode::PitchCenter, DoubleClickSnapMode::Scale,
                                DoubleClickSnapMode::MidiReference };
    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());
    const auto selectedMode = project->getDoubleClickSnapMode();
    int selectedId = 1;
    for (size_t index = 0; index < modes.size(); ++index)
    {
        const int id = static_cast<int>(index) + 1;
        const bool selected = modes[index] == selectedMode;
        if (selected)
            selectedId = id;
        const auto text = getDoubleClickSnapModeLabel(modes[index]);
        menu.addCustomItem(id,
                           std::make_unique<HoverMenuItemComponent>(text, selected),
                           nullptr, text);
    }

    menu.showMenuAsync(
        juce::PopupMenu::Options()
            .withTargetComponent(&doubleClickSnapBox)
            .withParentComponent(this)
            .withMinimumWidth(doubleClickSnapBox.getWidth())
            .withInitiallySelectedItem(selectedId)
            .withItemThatMustBeVisible(selectedId),
        [safeThis = juce::Component::SafePointer<ParameterPanel>(this),
         openedProject = project, modes](int result)
        {
            if (!safeThis)
                return;
            if (result == 0)
            {
                if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    AccessibilityUI::ScreenReaderAnnouncer::announce(
                        safeThis->doubleClickSnapBox,
                        TR("dialog.cancel") + ", " + safeThis->doubleClickSnapBox.getTitle());
                return;
            }
            if (safeThis->project != openedProject ||
                !juce::isPositiveAndBelow(result - 1, static_cast<int>(modes.size())))
                return;

            const auto mode = modes[static_cast<size_t>(result - 1)];
            if (openedProject->getDoubleClickSnapMode() != mode)
            {
                openedProject->setDoubleClickSnapMode(mode);
                const auto modeLabel = getDoubleClickSnapModeLabel(mode);
                safeThis->doubleClickSnapBox.setButtonText(modeLabel);
                safeThis->doubleClickSnapBox.setTitle(TR("param.double_click_snap") + ": " + modeLabel);
                if (safeThis->onDoubleClickSnapModeChanged)
                    safeThis->onDoubleClickSnapModeChanged();
            }
            if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                AccessibilityUI::ScreenReaderAnnouncer::announce(
                    safeThis->doubleClickSnapBox, safeThis->doubleClickSnapBox.getTitle());
        });
}

void ParameterPanel::showTimelineBeatMenu()
{
    constexpr int menuBaseId = 7500;
    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());

    int selectedId = 0;
    for (size_t i = 0; i < kTimelineBeatOptions.size(); ++i)
    {
        const auto& option = kTimelineBeatOptions[i];
        const bool selected = timelineBeatNumerator == option.numerator &&
                              timelineBeatDenominator == option.denominator;
        const int id = menuBaseId + static_cast<int>(i);
        if (selected)
            selectedId = id;
        menu.addCustomItem(id,
                           std::make_unique<HoverMenuItemComponent>(
                               option.label, selected),
                           nullptr, option.label);
    }

    auto options = juce::PopupMenu::Options()
        .withTargetComponent(&timelineBeatButton)
        .withParentComponent(this)
        .withMinimumWidth(timelineBeatButton.getWidth());
    if (selectedId > 0)
        options = options.withInitiallySelectedItem(selectedId).withItemThatMustBeVisible(selectedId);

    menu.showMenuAsync(options,
                       [safeThis = juce::Component::SafePointer<ParameterPanel>(this)](int result)
                       {
                           if (safeThis == nullptr)
                               return;
                           if (result == 0)
                           {
                               if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                                   AccessibilityUI::ScreenReaderAnnouncer::announce(
                                       safeThis->timelineBeatButton,
                                       TR("dialog.cancel") + ", " + safeThis->timelineBeatButton.getTitle());
                               return;
                           }

                           constexpr int menuBaseId = 7500;
                           const int idx = result - menuBaseId;
                           if (idx >= 0 && idx < static_cast<int>(kTimelineBeatOptions.size()))
                           {
                               const auto& option = kTimelineBeatOptions[static_cast<size_t>(idx)];
                               safeThis->setTimelineBeatSignatureInternal(
                                   option.numerator, option.denominator, true);
                               if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                                   AccessibilityUI::ScreenReaderAnnouncer::announce(
                                       safeThis->timelineBeatButton, safeThis->timelineBeatButton.getTitle());
                           }
                       });
}

void ParameterPanel::showTimelineGridMenu()
{
    constexpr int menuBaseId = 7600;
    juce::PopupMenu menu;
    menu.setLookAndFeel(&getPitchPopupLookAndFeel());

    int selectedId = 0;
    for (size_t i = 0; i < kTimelineGridOptions.size(); ++i)
    {
        const auto& option = kTimelineGridOptions[i];
        const bool selected = timelineGridDivision == option.division;
        const int id = menuBaseId + static_cast<int>(i);
        if (selected)
            selectedId = id;
        menu.addCustomItem(id,
                           std::make_unique<HoverMenuItemComponent>(
                               option.label, selected),
                           nullptr, option.label);
    }

    auto options = juce::PopupMenu::Options()
        .withTargetComponent(&timelineGridButton)
        .withParentComponent(this)
        .withMinimumWidth(timelineGridButton.getWidth());
    if (selectedId > 0)
        options = options.withInitiallySelectedItem(selectedId).withItemThatMustBeVisible(selectedId);

    menu.showMenuAsync(options,
                       [safeThis = juce::Component::SafePointer<ParameterPanel>(this)](int result)
                       {
                           if (safeThis == nullptr)
                               return;
                           if (result == 0)
                           {
                               if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                                   AccessibilityUI::ScreenReaderAnnouncer::announce(
                                       safeThis->timelineGridButton,
                                       TR("dialog.cancel") + ", " + safeThis->timelineGridButton.getTitle());
                               return;
                           }

                           constexpr int menuBaseId = 7600;
                           const int idx = result - menuBaseId;
                           if (idx >= 0 && idx < static_cast<int>(kTimelineGridOptions.size()))
                           {
                               safeThis->setTimelineGridDivisionInternal(
                                   kTimelineGridOptions[static_cast<size_t>(idx)].division, true);
                               if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                                   AccessibilityUI::ScreenReaderAnnouncer::announce(
                                       safeThis->timelineGridButton, safeThis->timelineGridButton.getTitle());
                           }
                       });
}

void ParameterPanel::focusFirstControl()
{
    // Ставим фокус явно на первую видимую радиокнопку верхнего блока (AI Resynthesis / Harmonic),
    // чтобы не зависеть от геометрического порядка getDefaultComponent().
    juce::Component* candidates[] = {
        showsAnalysisCard ? static_cast<juce::Component*>(&harmonicDetectorToggle)
                          : static_cast<juce::Component*>(&vocoderEngineToggle),
        showsAnalysisCard ? static_cast<juce::Component*>(&guidedDetectorToggle)
                          : static_cast<juce::Component*>(&psolaEngineToggle),
        &analysisModeButton,
        &languageSelectorButton
    };
    for (auto* c : candidates)
    {
        if (c != nullptr && c->isShowing() && c->isEnabled() && c->getWantsKeyboardFocus())
        {
            c->grabKeyboardFocus();
            return;
        }
    }
    if (auto traverser = createFocusTraverser())
        if (auto* first = traverser->getDefaultComponent(this))
            first->grabKeyboardFocus();
}
