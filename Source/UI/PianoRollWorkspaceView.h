#pragma once

#include "Sliders.h"
#include "Accessibility/AccessibleControlHelpers.h"

#include "../JuceHeader.h"
#include "../Models/Project.h"
#include "../Utils/Localization.h"
#include "Buttons.h"
#include "PianoRollComponent.h"
#include "PianoRoll/OverviewPanel.h"
#include "Workspace/RoundedCard.h"
#include <functional>

class PianoRollWorkspaceView : public juce::Component, private juce::Timer {
public:
  explicit PianoRollWorkspaceView(PianoRollComponent &pianoRoll);
  ~PianoRollWorkspaceView() override;

  void paint(juce::Graphics &g) override;
  void resized() override;
  void timerCallback() override;

  void setProject(Project *project);
  void dismissPitchCenterPopup();
  void showPitchCenterPopup();
  std::function<std::vector<TrackPitchMacroTarget>()> getTrackPitchMacroTargets;
  void refreshOverview();
  void repaintOverviewViewport();
  void setOverviewVisible(bool visible);
  // When false (standalone), the overview keeps the app-wide setting and a
  // newly set project adopts it instead of overriding it.
  void setOverviewFollowsProject(bool follows) { overviewFollowsProject = follows; }
  std::function<void(bool)> onOverviewVisibilityChanged;
  void setRegionPreviews(MainViewRegionPreviewList previews);
  // Clip / Track mode (ARA only). The toggle itself lives in the toolbar.
  void setTrackViewModeAvailable(bool available);
  void setTrackViewMode(bool track);
  bool isTrackViewMode() const { return pianoRoll.isTrackViewMode(); }
  void setShowSegmentsDebug(bool show);
  PianoRollComponent &getPianoRoll() { return pianoRoll; }
  std::function<void()> onAutoZoomRequested;

private:
  class FloatingControlBackground final : public juce::Component
  {
  public:
    void paint(juce::Graphics &g) override;
  };

  void updateOverviewVisibility();
  void updateOverviewAnimation();
  PianoRollComponent &pianoRoll;
  OverviewPanel overviewPanel;

  RoundedCard pianoCard;
  RoundedCard overviewCard;

  Button autoZoomButton;
  ToggleButton overviewToggleButton;
  bool trackViewModeAvailable = false;
  bool overviewVisible = false;
  bool overviewFollowsProject = true;
  bool pitchCenterSnapToScale = false;

  struct AccessibleZoomSlider final : public juce::Slider
  {
    AccessibleZoomSlider()
    {
      setWantsKeyboardFocus(true);
      setMouseClickGrabsKeyboardFocus(false);
    }

    bool keyPressed(const juce::KeyPress &key) override
    {
      if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() &&
          AccessibilityUI::handleAccessibleSliderKeyPress(*this, key))
        return true;
      return juce::Slider::keyPressed(key);
    }
  };

  FloatingZoomSliderLookAndFeel floatingZoomSliderLookAndFeel;
  FloatingControlBackground zoomXBackground;
  FloatingControlBackground zoomYBackground;
  FloatingControlBackground blobHeightBackground;
  AccessibleZoomSlider zoomXSlider;
  AccessibleZoomSlider zoomYSlider;
  AccessibleZoomSlider blobHeightSlider;
  juce::Rectangle<float> zoomXBg;
  juce::Rectangle<float> zoomYBg;
  juce::Rectangle<float> toggleBg;
  double lastOverviewCursorTime = -1.0;
  float overviewAnimationProgress = 0.0f;
  float overviewAnimationStartProgress = 0.0f;
  juce::uint32 overviewAnimationStartMs = 0;
  bool overviewAnimationActive = false;

  static constexpr int overviewHeight = 84;
  static constexpr int overviewAnimationMs = 220;
  static constexpr int thumbnailOuterHorizontalPadding = 7;
  static constexpr int thumbnailOuterBottomPadding = 6;
  static constexpr int cardGap = 6;
  static constexpr int thumbnailButtonSize = 21;
  static constexpr int autoZoomButtonSize = 23;
  static constexpr int floatingControlInset = 15;
  static constexpr int floatingSliderThickness = 16;
  static constexpr int zoomSliderWidth = floatingSliderThickness;
  static constexpr int zoomSliderHeight = 88;
  static constexpr int zoomSliderLength = 110;
  static constexpr int blobHeightSliderHeight = 62;
  static constexpr int overlayControlGap = 12;
  static constexpr int overlayVerticalGap = overlayControlGap - 4;

  void refreshLocalisedText();

  LocalisationWatcher languageWatcher{[this] { refreshLocalisedText(); }};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PianoRollWorkspaceView)
};
