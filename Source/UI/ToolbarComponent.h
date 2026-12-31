#pragma once

#include "Components/NoteAssignmentSlider.h"
#include "../JuceHeader.h"
#include "../Utils/Constants.h"
#include "../Utils/Localization.h"
#include "../Utils/UI/Theme.h"
#include "Buttons.h"
#include "PolyphonicSelectionBar.h"
#include "ScaleSelectionControl.h"
#include <optional>

// Forward declaration - EditMode is defined in PianoRollComponent.h
enum class EditMode;

// Tool button with hover and active states
class ToolButton : public juce::DrawableButton
{
public:
    ToolButton(const juce::String &name) : juce::DrawableButton(name, juce::DrawableButton::ImageFitted) {}

    void setActive(bool active)
    {
        isActive = active;
        repaint();
    }
    bool getActive() const { return isActive; }

    void paint(juce::Graphics &g) override
    {
        auto bounds = getLocalBounds().toFloat().reduced(2.0f);
        auto corner = 6.0f;

        if (isActive)
        {
            // Solid primary fill with subtle inner brightness
            g.setColour(APP_COLOR_PRIMARY.withAlpha(0.85f));
            g.fillRoundedRectangle(bounds, corner);

            // Soft inner highlight along top edge
            g.setColour(juce::Colour(0x18FFFFFFu));
            g.fillRoundedRectangle(bounds.removeFromTop(bounds.getHeight() * 0.45f), corner);
        }
        else if (isMouseOver())
        {
            g.setColour(APP_COLOR_SURFACE_RAISED.brighter(0.06f));
            g.fillRoundedRectangle(bounds, corner);
            g.setColour(APP_COLOR_BORDER.withAlpha(0.5f));
            g.drawRoundedRectangle(bounds, corner, 0.75f);
        }

        juce::DrawableButton::paint(g);
    }

private:
    bool isActive = false;
};

class ToolbarComponent : public juce::Component,
                         public juce::Button::Listener,
                         public juce::Slider::Listener,
                         public juce::TooltipClient
{
public:
    ToolbarComponent();
    ~ToolbarComponent() override;

    void paint(juce::Graphics &g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent &e) override;
    void mouseDrag(const juce::MouseEvent &e) override;
    void mouseDoubleClick(const juce::MouseEvent &e) override;

    void buttonClicked(juce::Button *button) override;

    /** Re-applies every tooltip and caption after a language change. */
    void refreshLocalisedText();
    void sliderValueChanged(juce::Slider *slider) override;

    /** Shows the app version while the mouse is over the logo. */
    juce::String getTooltip() override;

    void setPlaying(bool playing);
    void setTransportEnabled(bool enabled);
    // False when the plugin cannot drive the host transport (non-ARA plugin
    // mode): play / stop / cycle stay disabled, only capture remains usable.
    void setHostTransportAvailable(bool available);
    bool isHostTransportAvailable() const { return hostTransportAvailable; }
    void setToolGroupEnabled(bool enabled);
    void setCurrentTime(double time);
    void setTotalTime(double time);
    void setEditMode(EditMode mode);
    void setZoom(float pixelsPerSecond); // Update zoom slider without triggering callback
    void setLoopEnabled(bool enabled);
    void setAuditionEnabled(bool enabled);
    void setFollowPlayback(bool follow);
    void setParametersVisible(bool visible);
    void setLeftPanelVisible(bool visible);
    // Left-panel group is ARA only; hidden (and takes no space) otherwise.
    void setLeftPanelAvailable(bool available);
    void setUndoRedoEnabled(bool undoEnabled, bool redoEnabled);
    void setProject(Project* project);
    // Note, Cent and Level of the selected polyphonic notes, shown in the
    // centre while a polyphonic take is shown (in place of the edit tools).
    PolyphonicSelectionBar& getPolyphonicSelectionBar() { return selectionBar; }
    bool isFollowPlayback() const { return followPlayback; }
    bool isLoopEnabled() const { return loopEnabled; }

    // Plugin mode
    void setPluginMode(bool isPlugin);
    void setRecordControlVisible(bool visible);
    void setRecordArmed(bool armed);

    // Progress bar control
    void showProgress(const juce::String &message);
    void hideProgress();
    void setProgress(float progress); // 0.0 to 1.0, or -1 for indeterminate

    void setStatusMessage(const juce::String &message);

    std::function<void()> onPlay;
    std::function<void()> onPause;
    std::function<void()> onStop;
    std::function<void(float)> onZoomChanged;
    std::function<void(EditMode)> onEditModeChanged;
    std::function<void(bool)> onToggleLoop;
    std::function<void()> onUndo;
    std::function<void()> onRedo;
    std::function<void(bool)> onToggleRecord;
    std::function<void(bool)> onToggleAudition;
    std::function<void(bool)> onFollowPlaybackChanged;
    std::function<void()> onCorrectPitchCenter;
    std::function<void()> onQuantizeTime;
    std::function<void()> onLevelNotes;
    std::function<void()> onShapeNotes;
    std::function<void()> onTuningChanged; // the scale menu's master tuning or scale tuning
    // Note assignment mode for a polyphonic take (its button takes the pitch
    // macro's place, which only vocal takes have). true = on.
    std::function<void(bool)> onNoteAssignmentModeChanged;
    void setNoteAssignmentMode(bool enabled);
    // In note assignment mode the centre capsule holds the note assignment
    // slider (NoteAssignmentSlider) in place of the selection's Note/Cent/Level.
    NoteAssignmentSlider& getNoteAssignmentSlider() { return candidateSlider; }
    std::function<void(int)> onScaleRootChanged;
    std::function<void(ScaleMode)> onScaleModeChanged;
    std::function<void(std::optional<int>)> onScaleRootPreviewChanged;
    std::function<void(std::optional<ScaleMode>)> onScaleModePreviewChanged;

    std::function<void(bool)> onToggleParameters; // Called with new visibility state
    std::function<void(bool)> onToggleLeftPanel;  // Called with new left-panel visibility
    // Clip / Track view toggle (ARA only). Hidden until made available.
    void setTrackViewAvailable(bool available);
    void setTrackViewMode(bool track);
    std::function<void(bool)> onTrackViewModeChanged; // true = Track mode
    // Note: Removed onRender - Melodyne-style: edits automatically trigger real-time processing

private:
    void updateTimeDisplay();
    juce::String formatTime(double seconds);

    ToggleButton recordButton;
    ToggleButton playButton;
    Button stopButton;
    ToggleButton loopButton;
    juce::Image logoImage;
    juce::Rectangle<int> getLogoBounds() const;

    bool pluginMode = false;
    bool hostTransportAvailable = true;
    bool transportEnabled = false;
    // Note: Removed renderButton - Melodyne-style: automatic real-time processing

    // Edit mode buttons
    ToggleButton selectModeButton;
    ToggleButton splitModeButton;
    ToggleButton pitchDrawingModeButton;
    ToggleButton timingModeButton;
    // The four edit tools are vocal-only: hidden while a polyphonic take is
    // shown (docs/polyphonic-integration-plan.md, feature review #4-#7).
    bool editToolsVisible = true;
    PolyphonicSelectionBar selectionBar;
    ToggleButton followButton;
    ScaleSelectionControl scaleSelectionButton;
    Button quantizeButton;
    Button timeMacroButton;
    Button levelMacroButton;
    Button shapeButton;
    // Resources/images/assign.png.
    ToggleButton noteAssignButton;
    NoteAssignmentSlider candidateSlider;
    ToggleButton auditionButton;
    Button undoButton;
    Button redoButton;
    ToggleButton parametersButton;
    Button helpButton; // opens the online manual (kOnlineManualUrl)
    ToggleButton leftPanelButton; // sits in its own group between logo and transport
    bool leftPanelAvailable = false;
    ToggleButton trackViewButton;
    bool trackViewAvailable = false;
    void refreshTrackViewTooltip();
    juce::Rectangle<int> toolContainerBounds;    // For drawing container background
    juce::Rectangle<int> assignCapsuleBounds;    // The note assignment toggle's capsule
    juce::Rectangle<int> transportCapsuleBounds; // For drawing transport capsule background
    juce::Rectangle<int> leftPanelCapsuleBounds; // For drawing the left-panel group background
    juce::Rectangle<int> timeCapsuleBounds;      // For drawing centered time capsule

    juce::Label timeLabel;

    juce::Slider zoomSlider;
    juce::Label zoomLabel;

    // Progress components
    double progressValue = 0.0; // Must be declared before progressBar
    juce::ProgressBar progressBar{progressValue};
    juce::Label progressLabel;
    bool showingProgress = false;
    juce::String lastAnnouncedStatusMessage;

    bool parametersVisible = false;

    double currentTime = 0.0;
    double totalTime = 0.0;
    bool isPlaying = false;
    bool followPlayback = true;
    bool loopEnabled = false;
    int currentEditModeInt = 0;

#if JUCE_MAC
    juce::ComponentDragger dragger;
#endif

    // Declared last so it is torn down before the widgets it refreshes.
    LocalisationWatcher languageWatcher{[this]
                                        {
                                            refreshLocalisedText();
                                            resized();
                                            repaint();
                                        }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ToolbarComponent)
};
