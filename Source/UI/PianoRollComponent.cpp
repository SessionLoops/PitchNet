#include "PianoRollComponent.h"
#include "Accessibility/PianoRollAccessibilityController.h"
#include "Accessibility/AccessibleControlHelpers.h"
#include <map>
#include "../Utils/PitchMacroScope.h"
#include "../Utils/CorrectionMacros.h"
#include "../Utils/AppLogger.h"
#include "../Undo/AmplitudeAction.h"
#include "../Undo/GainEditAction.h"
#include "../Undo/PolyphonicAssignmentAction.h"
#include "../Audio/BreathNotes.h"
#include "../Utils/BasePitchCurve.h"
#include "../Utils/CurveResampler.h"
#include "../Utils/Constants.h"
#include "../Utils/Localization.h"
#include "../Utils/NavigationShortcuts.h"
#include "../Utils/UI/TimecodeFont.h"
#include "../Utils/UI/Theme.h"
#include "../Utils/PitchCurveProcessor.h"
#include "../Utils/ScaleUtils.h"
#include "../Utils/TimingRegionUtils.h"
#include "PianoRoll/BreathSibilanceRenderer.h"
#include "PianoRoll/PianoRollViewHelpers.h"
#include "PianoRoll/VisualWaveformEnvelope.h"
#include "PianoRoll/States/LoopDragHandler.h"
#include "PianoRoll/States/SelectHandler.h"
#include "PianoRoll/States/SplitHandler.h"
#include "PianoRoll/States/PitchDrawingHandler.h"
#include "PianoRoll/States/TimingHandler.h"
#include "PianoRoll/PitchDrawingConfirmationPanel.h"
#include "Components/PitchPopupMenu.h"
#include "Components/CanvasPopupMenu.h"
#include "../Undo/ChordBoundariesAction.h"

namespace
{
// The chord being edited looks like its chord in the lane: the same
// rounded box, with only its outline in another colour.
class ChordValueBoxLookAndFeel final : public juce::LookAndFeel_V4
{
public:
  void fillTextEditorBackground(juce::Graphics &g, int width, int height,
                                juce::TextEditor &editor) override
  {
    g.setColour(editor.findColour(juce::TextEditor::backgroundColourId));
    g.fillRoundedRectangle(area(width, height), 3.0f);
  }

  void drawTextEditorOutline(juce::Graphics &g, int width, int height,
                             juce::TextEditor &editor) override
  {
    g.setColour(editor.findColour(juce::TextEditor::focusedOutlineColourId));
    g.drawRoundedRectangle(area(width, height), 3.0f, 1.0f);
  }

private:
  static juce::Rectangle<float> area(int width, int height)
  {
    return juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height))
        .reduced(0.5f);
  }
};

ChordValueBoxLookAndFeel &chordValueBoxLookAndFeel()
{
  static ChordValueBoxLookAndFeel lookAndFeel;
  return lookAndFeel;
}
} // namespace
#include "BinaryData.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace
{
  juce::Image createSplitCursorImage()
  {
    auto image = juce::ImageFileFormat::loadFrom(
        BinaryData::splitcursor_png,
        static_cast<size_t>(BinaryData::splitcursor_pngSize));
    return image.rescaled(image.getWidth() / 2, image.getHeight() / 2,
                          juce::Graphics::highResamplingQuality);
  }

  juce::Image createMergeCursorImage()
  {
    auto image = juce::ImageFileFormat::loadFrom(
        BinaryData::mergecursor_png,
        static_cast<size_t>(BinaryData::mergecursor_pngSize));
    return image.rescaled(image.getWidth() / 2, (image.getHeight() + 1) / 2,
                          juce::Graphics::highResamplingQuality);
  }

  juce::Image createZoomCursorImage()
  {
    auto image = juce::ImageFileFormat::loadFrom(
        BinaryData::zoom_png,
        static_cast<size_t>(BinaryData::zoom_pngSize));
    return image.rescaled(image.getWidth() / 2, (image.getHeight() + 1) / 2,
                          juce::Graphics::highResamplingQuality);
  }

  using pianoRollView::getScaleAccentColour;
  using pianoRollView::isBlackKey;
  using pianoRollView::ScaleToneState;
  using pianoRollView::getScaleToneState;
  using pianoRollView::isMultipleOf;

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

  double gridDivisionToQuarterNotes(TimelineGridDivision division)
  {
    switch (division)
    {
    case TimelineGridDivision::Whole:
      return 4.0;
    case TimelineGridDivision::Half:
      return 2.0;
    case TimelineGridDivision::Quarter:
      return 1.0;
    case TimelineGridDivision::Eighth:
      return 0.5;
    case TimelineGridDivision::Sixteenth:
      return 0.25;
    case TimelineGridDivision::ThirtySecond:
      return 0.125;
    }
    return 1.0;
  }

  struct NoteEditState
  {
    float midiNote;
    float pitchOffset;
    float volumeDb;
    float sibilantBalance;
    float formantShift;
    float tiltLeft;
    float tiltRight;
    float vibrato;
    float pitchDrift;
    int smoothLeftFrames;
    int smoothRightFrames;
    float deltaScale;
    float deltaOffset;
    std::vector<float> bakedDeltaPitch;
    std::vector<float> deltaPitch;
    NoteShape shape;

    static NoteEditState capture(const Note& note)
    {
      return {note.getMidiNote(), note.getPitchOffset(), note.getVolumeDb(),
              note.getSibilantBalance(), note.getFormantShift(),
              note.getTiltLeft(), note.getTiltRight(), note.getVibrato(), note.getPitchDrift(),
              note.getSmoothLeftFrames(), note.getSmoothRightFrames(),
              note.getDeltaScale(), note.getDeltaOffset(),
              note.getBakedDeltaPitch(), note.getDeltaPitch(), note.getShape()};
    }

    static NoteEditState defaultsFor(const Note& note)
    {
      return {note.getOriginalMidiNote(), 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f,
              0, 0, 1.0f, 0.0f, {}, note.getOriginalDeltaPitch(), {}};
    }

    void applyTo(Note& note) const
    {
      note.setMidiNote(midiNote);
      note.setPitchOffset(pitchOffset);
      note.setVolumeDb(volumeDb);
      note.setSibilantBalance(sibilantBalance);
      note.setFormantShift(formantShift);
      note.setTiltLeft(tiltLeft);
      note.setTiltRight(tiltRight);
      note.setVibrato(vibrato);
      note.setPitchDrift(pitchDrift);
      note.setSmoothLeftFrames(smoothLeftFrames);
      note.setSmoothRightFrames(smoothRightFrames);
      note.setDeltaScale(deltaScale);
      note.setDeltaOffset(deltaOffset);
      note.setBakedDeltaPitch(bakedDeltaPitch);
      note.setDeltaPitch(deltaPitch);
      note.setShape(shape);
      note.markDirty();
      note.markSynthDirty();
    }
  };

  // Note::deltaPitch is only the active contour when the note has no
  // analysed originalDeltaPitch (legacy projects). Otherwise it is a scratch
  // copy that stays empty after a fresh scan and is filled from the global
  // curve when a drag starts, so comparing it to the original would flag
  // every untouched note as pitch-edited. Real contour edits live in
  // bakedDeltaPitch, which is compared separately.
  bool hasUnrenderedDeltaEdit(const Note& note, const NoteEditState& current,
                              const NoteEditState& defaults)
  {
    if (note.hasOriginalDeltaPitch())
      return false;
    return current.deltaPitch != defaults.deltaPitch;
  }

  bool hasPitchEdits(const Note& note)
  {
    const auto current = NoteEditState::capture(note);
    const auto defaults = NoteEditState::defaultsFor(note);
    return current.midiNote != defaults.midiNote ||
           current.pitchOffset != defaults.pitchOffset ||
           current.tiltLeft != defaults.tiltLeft ||
           current.tiltRight != defaults.tiltRight ||
           current.vibrato != defaults.vibrato ||
           current.pitchDrift != defaults.pitchDrift ||
           current.smoothLeftFrames != defaults.smoothLeftFrames ||
           current.smoothRightFrames != defaults.smoothRightFrames ||
           current.deltaScale != defaults.deltaScale ||
           current.deltaOffset != defaults.deltaOffset ||
           current.bakedDeltaPitch != defaults.bakedDeltaPitch ||
           hasUnrenderedDeltaEdit(note, current, defaults);
  }

  bool hasFormantEdits(const Note& note) { return note.getFormantShift() != 0.0f; }
  bool hasAmplitudeEdits(const Note& note)
  {
    return note.getVolumeDb() != 0.0f || note.getSibilantBalance() != 0.0f || !note.getShape().isFlat();
  }
  bool hasTimingEdits(const Note& note)
  {
    return note.getStartFrame() != note.getSrcStartFrame() ||
           note.getEndFrame() != note.getSrcEndFrame();
  }

  class ResetNoteEditsAction final : public UndoableAction
  {
  public:
    ResetNoteEditsAction(Project& project, const std::vector<Note*>& notes,
                         bool pitch, bool formant, bool amplitude,
                         juce::String name, std::unique_ptr<UndoableAction> timing = {})
        : project(project), noteRefs(notes), name(std::move(name)),
          timing(std::move(timing))
    {
      before.reserve(notes.size());
      after.reserve(notes.size());
      for (const auto* note : notes)
      {
        before.push_back(NoteEditState::capture(*note));
        auto state = pitch ? NoteEditState::defaultsFor(*note) : before.back();
        state.formantShift = formant ? 0.0f : before.back().formantShift;
        state.volumeDb = amplitude ? 0.0f : before.back().volumeDb;
        state.shape = amplitude ? NoteShape{} : before.back().shape;
        state.sibilantBalance = amplitude ? 0.0f : before.back().sibilantBalance;
        after.push_back(std::move(state));
      }
    }

    void undo() override { if (timing) timing->undo(); apply(before); }
    void redo() override { apply(after); if (timing) timing->redo(); }
    juce::String getName() const override { return name; }

  private:
    void apply(const std::vector<NoteEditState>& states)
    {
      int dirtyStart = std::numeric_limits<int>::max();
      int dirtyEnd = std::numeric_limits<int>::min();
      const auto notes = noteRefs.get(project);
      for (size_t i = 0; i < notes.size() && i < states.size(); ++i)
      {
        if (!notes[i])
          continue;
        states[i].applyTo(*notes[i]);
        dirtyStart = std::min(dirtyStart, notes[i]->getStartFrame());
        dirtyEnd = std::max(dirtyEnd, notes[i]->getEndFrame());
      }
      project.setModified(true);
      PitchCurveProcessor::rebuildBaseFromNotes(project);
      // Same range the edit and its undo mark (Project::markNoteEditDirtyRange).
      project.markNoteEditDirtyRange(dirtyStart, dirtyEnd);
    }

    Project& project;
    NoteRefs noteRefs;
    std::vector<NoteEditState> before;
    std::vector<NoteEditState> after;
    juce::String name;
    std::unique_ptr<UndoableAction> timing;
  };
}

PianoRollComponent::PianoRollComponent()
    : splitMouseCursor(createSplitCursorImage(), 10, 8),
      mergeMouseCursor(createMergeCursorImage(), 10, 8),
      zoomMouseCursor(createZoomCursorImage(), 6, 6)
{
  // Initialize modular components
  coordMapper = std::make_unique<CoordinateMapper>();
  pianoKeysRenderer = std::make_unique<PianoKeysRenderer>();
  gridRenderer = std::make_unique<GridRenderer>();
  timelineRenderer = std::make_unique<TimelineRenderer>();
  waveformBackgroundRenderer = std::make_unique<WaveformBackgroundRenderer>();
  noteRenderer = std::make_unique<NoteRenderer>();
  pitchCurveRenderer = std::make_unique<PitchCurveRenderer>();
  // Track mode draws inactive regions with their own renderer instances. They
  // get no interaction handlers, so drags, hovers and selections on the
  // active region can never show up in them.
  previewNoteRenderer = std::make_unique<NoteRenderer>();
  previewCurveRenderer = std::make_unique<PitchCurveRenderer>();
  previewNoteRenderer->setGreyscale(false);
  scrollZoomController = std::make_unique<ScrollZoomController>();
  pitchEditor = std::make_unique<PitchEditor>();
  boxSelector = std::make_unique<BoxSelector>();
  noteSplitter = std::make_unique<NoteSplitter>();
  pitchToolHandles = std::make_unique<PitchToolHandles>();
  pitchToolController = std::make_unique<PitchToolController>();
  interactionContext = std::make_unique<PianoRollInteractionContext>(*this);

  // Initialize interaction handlers
  loopDragHandler_ = std::make_unique<LoopDragHandler>(*this);
  selectHandler_ = std::make_unique<SelectHandler>(*this);
  splitHandler_ = std::make_unique<SplitHandler>(*this);
  pitchDrawingHandler_ = std::make_unique<PitchDrawingHandler>(*this);
  timingHandler_ = std::make_unique<TimingHandler>(*this);
  currentHandler_ = selectHandler_.get();

  // Wire up components
  pianoKeysRenderer->setCoordinateMapper(coordMapper.get());
  gridRenderer->setCoordinateMapper(coordMapper.get());
  timelineRenderer->setCoordinateMapper(coordMapper.get());
  waveformBackgroundRenderer->setCoordinateMapper(coordMapper.get());
  // The background waveform shows a gain edit while it is dragged: a breath
  // note's level, or a gain handle.
  waveformBackgroundRenderer->gainPreview =
      [this]() -> const VisualWaveformEnvelope::GainCurve *
  {
    if (!project)
      return nullptr;
    if (breathDragging)
      return breathGainPreview();
    return pitchToolController ? pitchToolController->getGainPreview(*project)
                               : nullptr;
  };
  // Lets the waveform renderer request a full-quality rebuild once a zoom settles.
  waveformBackgroundRenderer->onRepaintRequested = [this] { repaint(); };
  noteRenderer->setCoordinateMapper(coordMapper.get());
  noteRenderer->setSelectHandler(selectHandler_.get());
  noteRenderer->setSplitHandler(splitHandler_.get());
  noteRenderer->setPitchEditor(pitchEditor.get());
  noteRenderer->setPitchToolController(pitchToolController.get());
  noteRenderer->setBoxSelector(boxSelector.get());
  pitchCurveRenderer->setCoordinateMapper(coordMapper.get());
  polyphonicLayer->setCoordinateMapper(coordMapper.get());
  chordLane->setCoordinateMapper(coordMapper.get());
  polyphonicLayer->setDoubleClickTarget(
      [this](float pitch, double startSeconds, double endSeconds) {
        return getDoubleClickSnapTarget(pitch, startSeconds, endSeconds);
      });
  polyphonicLayer->onEditsChanging = [this]() {
    if (onPolyphonicDragAudition)
      onPolyphonicDragAudition(polyphonicLayer->getDraggedNotes());
  };
  polyphonicLayer->onEditsCommitted =
      [this](const PolyphonicNoteLayer::Edits &before,
             const PolyphonicNoteLayer::Edits &after, const juce::String &name) {
        if (undoManager && project)
        {
          juce::Component::SafePointer<PianoRollComponent> safeThis(this);
          undoManager->addAction(std::make_unique<PolyphonicEditAction>(
              *project, before, after, name, [safeThis]() {
                if (safeThis != nullptr)
                {
                  // An undone paste: its notes leave the selection.
                  safeThis->polyphonicLayer->dropMissingCopies();
                  safeThis->repaint();
                  if (safeThis->onPolyphonicSelectionChanged)
                    safeThis->onPolyphonicSelectionChanged();
                }
              }));
        }
        repaint();
        if (onPolyphonicSelectionChanged)
          onPolyphonicSelectionChanged(); // the Level field shows the new gain
        if (onPitchEditFinished)
          onPitchEditFinished(); // renders the take (resynthesizeIncremental)
      };
  polyphonicLayer->onSelectionChanged = [this]() {
    if (onPolyphonicSelectionChanged)
      onPolyphonicSelectionChanged();
  };
  polyphonicLayer->onAssignmentAuditionChanged = [this]() {
    if (onPolyphonicAssignmentAudition)
      onPolyphonicAssignmentAudition();
  };
  polyphonicLayer->onAssignmentCommitted =
      [this](const PolyphonicNoteLayer::AssignmentChange &change) {
        const auto take = project != nullptr ? project->getPolyphonicTake() : nullptr;
        if (take == nullptr || take->analysis == nullptr)
          return;
        PolyphonicAssignmentAction::State before{take->analysis->notes,
                                                 project->getPolyphonicEdits(),
                                                 polyphonicassignment::thresholdOf(*project),
                                                 noteLevels(*take)};
        const auto pending = polyphonicassignment::apply(
            *project, change.notesAfter, change.editsAfter, change.thresholdAfter,
            change.levelsAfter);
        if (pending == nullptr)
          return;
        PolyphonicAssignmentAction::State after{pending->notes, project->getPolyphonicEdits(),
                                                change.thresholdAfter, pending->levels};
        juce::Component::SafePointer<PianoRollComponent> safeThis(this);
        const auto changed = [safeThis]() {
          if (safeThis == nullptr)
            return;
          safeThis->repaint();
          if (safeThis->onPolyphonicSelectionChanged)
            safeThis->onPolyphonicSelectionChanged();
          if (safeThis->onPolyphonicAssignmentChanged)
            safeThis->onPolyphonicAssignmentChanged();
        };
        if (undoManager)
          undoManager->addAction(std::make_unique<PolyphonicAssignmentAction>(
              *project, std::move(before), std::move(after), change.name, changed));
        changed();
      };
  previewNoteRenderer->setCoordinateMapper(coordMapper.get());
  previewCurveRenderer->setCoordinateMapper(coordMapper.get());
  previewPolyphonicLayer->setCoordinateMapper(coordMapper.get());
  pitchCurveRenderer->setSelectHandler(selectHandler_.get());
  pitchCurveRenderer->setPitchEditor(pitchEditor.get());
  scrollZoomController->setCoordinateMapper(coordMapper.get());
  pitchEditor->setCoordinateMapper(coordMapper.get());
  noteSplitter->setCoordinateMapper(coordMapper.get());

  // Setup scrollZoomController callbacks
  scrollZoomController->onRepaintNeeded = [this]()
  { repaint(); };
  scrollZoomController->onZoomChanged = [this](float pps)
  {
    if (onZoomChanged)
      onZoomChanged(pps);
  };
  scrollZoomController->onScrollChanged = [this](double x)
  {
    if (onScrollChanged)
      onScrollChanged(x);
  };

  // Setup pitchEditor callbacks
  pitchEditor->onNoteSelected = [this](Note *note)
  {
    if (onNoteSelected)
      onNoteSelected(note);
  };
  pitchEditor->onPitchEdited = [this]()
  {
    repaint();
    if (onPitchEdited)
      onPitchEdited();
  };
  pitchEditor->onPitchEditFinished = [this]()
  {
    if (onPitchEditFinished)
      onPitchEditFinished();
  };
  pitchEditor->onBasePitchCacheInvalidated = [this]()
  {
    invalidateBasePitchCache();
  };

  // Setup pitchToolController callbacks
  pitchToolController->onPitchEdited = [this]()
  {
    invalidateWaveformCache();
    updatePitchToolHandlesFromSelection();
    updatePreviewButtonBounds();
    repaint();
    if (onPitchEdited)
      onPitchEdited();
  };

  pitchToolController->onAmplitudeEdited = [this]()
  {
    invalidateWaveformCache();
    updatePitchToolHandlesFromSelection();
    updatePreviewButtonBounds();
    repaint();
    if (onAmplitudeEdited) onAmplitudeEdited();
  };

  // Setup noteSplitter callbacks
  noteSplitter->onNoteSplit = [this]()
  {
    noteListChanged();
    invalidateBasePitchCache();
    repaint();
  };

  addAndMakeVisible(horizontalScrollBar);
  addAndMakeVisible(verticalScrollBar);

  // Use scrollZoomController's scrollbars
  addAndMakeVisible(scrollZoomController->getHorizontalScrollBar());
  addAndMakeVisible(scrollZoomController->getVerticalScrollBar());

  horizontalScrollBar.addListener(this);
  verticalScrollBar.addListener(this);

  // Style scrollbars to match theme
  styleCanvasScrollBar(horizontalScrollBar);
  styleCanvasScrollBar(verticalScrollBar);

  // Set initial scroll range
  verticalScrollBar.setRangeLimits(0, (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) *
                                          pixelsPerSemitone);
  verticalScrollBar.setCurrentRange(0, 500);

  // Default view centered on C3-C4 (MIDI 48-60)
  centerOnPitchRange(48.0f, 60.0f);

  // Enable keyboard focus for shortcuts
  setWantsKeyboardFocus(true);
  setMouseClickGrabsKeyboardFocus(true);

  // No extra controls here; overview lives outside the piano roll.
  int previewImageSize = 0;
  if (const auto *previewImageData =
          BinaryData::getNamedResource("preview_png", previewImageSize))
  {
    previewButton.setImage(
        juce::ImageFileFormat::loadFrom(previewImageData, previewImageSize));
    previewButtonWidth = std::max(1, previewButton.getWidth());
    previewButtonHeight = std::max(1, previewButton.getHeight());
  }
  previewButton.setTooltip(TR("tooltip.context_audition"));
  previewButton.setTitle(TR("tooltip.context_audition"));
  previewButton.setVisible(false);
  previewButton.onClick = [this]()
  {
    if (hoveredNote)
      triggerPreviewForNote(*hoveredNote);
  };
  addAndMakeVisible(previewButton);

  int resetImageSize = 0;
  if (const auto *resetImageData =
          BinaryData::getNamedResource("reset_png", resetImageSize))
  {
    resetButton.setImage(
        juce::ImageFileFormat::loadFrom(resetImageData, resetImageSize));
    resetButtonWidth = std::max(1, resetButton.getWidth());
    resetButtonHeight = std::max(1, resetButton.getHeight());
  }
  resetButton.setTooltip(TR("tooltip.restore_original"));
  resetButton.setTitle(TR("tooltip.restore_original"));
  resetButton.setVisible(false);
  resetButton.onClick = [this]()
  {
    if (hoveredNote)
      showResetMenu(*hoveredNote);
  };
  addAndMakeVisible(resetButton);

  pitchDrawingConfirmationPanel = std::make_unique<PitchDrawingConfirmationPanel>();
  pitchDrawingConfirmationPanel->onApply = [this]
  {
    if (!pitchDrawingHandler_ || !pitchDrawingHandler_->apply())
      return;

    // The preview has already been rendered. Confirmation only promotes the
    // current transient state into undo history and persistent project state.
    invalidateBasePitchCache();
    if (onPitchEdited)
      onPitchEdited();
    if (onPitchEditCommitted)
      onPitchEditCommitted();
  };
  pitchDrawingConfirmationPanel->onCancel = [this]
  {
    if (pitchDrawingHandler_)
      pitchDrawingHandler_->cancel();
  };
  addAndMakeVisible(*pitchDrawingConfirmationPanel);
  pitchDrawingConfirmationPanel->setVisible(false);

  accessibilityController =
      std::make_unique<AccessibilityUI::PianoRollAccessibilityController>(*this);
}

PianoRollComponent::~PianoRollComponent()
{
  horizontalScrollBar.removeListener(this);
  verticalScrollBar.removeListener(this);
}

int PianoRollComponent::getVisibleContentWidth() const
{
  constexpr int verticalScrollBarSize = APP_SCROLLBAR_THICKNESS;
  return std::max(0, getWidth() - pianoKeysWidth - verticalScrollBarSize);
}

int PianoRollComponent::getHeaderHeight() const
{
  return coordMapper != nullptr ? coordMapper->getHeaderHeight() : rulerHeight;
}

void PianoRollComponent::syncChordLaneVisibility()
{
  // The host's chord track shows in any mode, so a monophonic vocal can be
  // tuned against the harmony (#43); it is read-only, edited in the host.
  // Chords PitchNet detects need a polyphonic take, and the plug-in shows
  // only the host's.
  const bool visible = chordTrackEnabled &&
                       (chordLane->showsHostChords() ||
                        (isPolyphonicActive() && !chordTrackHostOnly));
  if (coordMapper == nullptr || coordMapper->isChordLaneVisible() == visible)
    return;
  if (!visible)
  {
    // nothing of the lane's left behind
    closeChordEditor(false);
    chordEdgeDragging = false;
    chordLane->setHover(std::nullopt, std::nullopt);
  }
  coordMapper->setChordLaneVisible(visible);
  // The canvas, its scroll bar and its visible pitch range move with it.
  resized();
  repaint();
}

ChordLane::Grid PianoRollComponent::getChordGrid() const
{
  ChordLane::Grid grid;
  if (timelineDisplayMode == TimelineDisplayMode::Beats && coordMapper != nullptr)
  {
    grid.beatSeconds = getTimelineBeatSeconds();
    grid.originProjectSeconds = coordMapper->beatGridToProject(0.0);
  }
  return grid;
}

int PianoRollComponent::getVisibleContentHeight() const
{
  constexpr int horizontalScrollBarSize = APP_SCROLLBAR_THICKNESS;
  return std::max(0, getHeight() - getHeaderHeight() -
                         (showHorizontalScrollBar ? horizontalScrollBarSize : 0));
}

void PianoRollComponent::setHorizontalScrollBarVisible(bool shouldShow)
{
  if (showHorizontalScrollBar == shouldShow)
    return;

  showHorizontalScrollBar = shouldShow;
  horizontalScrollBar.setVisible(showHorizontalScrollBar);
  resized();
  repaint();
}

void PianoRollComponent::paint(juce::Graphics &g)
{
  updatePitchToolHandlesFromSelection();
  // A take that became polyphonic after it was bound (an analysis or a
  // restore finishing) gets its chord track here.
  syncChordLaneVisibility();

  // Background (solid to keep grid clean)
  g.fillAll(APP_COLOR_BACKGROUND);
  g.setColour(juce::Colour(0xFF232323u));
  g.fillRect(0, 0, getWidth(), getHeaderHeight());

  const int horizontalScrollBarSize =
      showHorizontalScrollBar ? APP_SCROLLBAR_THICKNESS : 0;
  constexpr int verticalScrollBarSize = APP_SCROLLBAR_THICKNESS;
  auto contentBounds = getLocalBounds();

  g.setColour(APP_COLOR_SCROLLBAR_TRACK);
  g.fillRect(getWidth() - verticalScrollBarSize, 0, verticalScrollBarSize,
             getHeaderHeight());
  g.fillRect(getWidth() - verticalScrollBarSize, getHeaderHeight(),
             verticalScrollBarSize,
             getHeight() - getHeaderHeight() - horizontalScrollBarSize);
  if (showHorizontalScrollBar)
  {
    g.fillRect(0, getHeight() - horizontalScrollBarSize, pianoKeysWidth,
               horizontalScrollBarSize);
    g.fillRect(pianoKeysWidth, getHeight() - horizontalScrollBarSize,
               getWidth() - pianoKeysWidth - verticalScrollBarSize,
               horizontalScrollBarSize);
    g.fillRect(getWidth() - verticalScrollBarSize,
               getHeight() - horizontalScrollBarSize,
               verticalScrollBarSize, horizontalScrollBarSize);
  }

  // Create clipping region for main area (below timelines)
  auto mainArea = contentBounds
                      .withTrimmedLeft(pianoKeysWidth)
                      .withTrimmedTop(getHeaderHeight())
                      .withTrimmedBottom(horizontalScrollBarSize)
                      .withTrimmedRight(verticalScrollBarSize);

  // Draw row backgrounds first, then waveform, then grid lines/content.
  {
    juce::Graphics::ScopedSaveState saveState(g);
    g.reduceClipRegion(mainArea);
    g.setOrigin(pianoKeysWidth - static_cast<int>(scrollX),
                getHeaderHeight() - static_cast<int>(scrollY));
    drawGrid(g, true, false);
  }

  {
    juce::Graphics::ScopedSaveState saveState(g);
    g.reduceClipRegion(mainArea);
    drawBackgroundWaveform(g, mainArea);
  }

  // Draw scrolled content (grid lines, notes, pitch curves, handles)
  {
    juce::Graphics::ScopedSaveState saveState(g);
    g.reduceClipRegion(mainArea);
    g.setOrigin(pianoKeysWidth - static_cast<int>(scrollX),
                getHeaderHeight() - static_cast<int>(scrollY));

    drawGrid(g, false, true);
    drawRegionPreviews(g);
    drawInactiveRegionEdits(g, mainArea);
    drawPinnedTrackNotes(g, mainArea);
    drawAudioSourceRegionOverlay(g);
    drawLoopOverlay(g);

    // Track mode shows the active modification only through its region's
    // window; the rest of the take would sit on top of the other regions.
    std::optional<juce::Graphics::ScopedSaveState> trackClip;
    if (const auto span = getTrackModeActiveSpan())
    {
      trackClip.emplace(g);
      const float height =
          (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
      g.reduceClipRegion(juce::Rectangle<float>(
                             timeToX(span->first), 0.0f,
                             timeToX(span->second) - timeToX(span->first),
                             height)
                             .getSmallestIntegerContainer());
    }

    drawMidiReference(g);
    if (isPolyphonicActive())
    {
      // A polyphonic take: its own notes; no vocal tools or handles (#4-#12).
      polyphonicLayer->draw(g, getWidth());
    }
    else
    {
      drawGameChunksDebugOverlay(g);
      drawBreathNotes(g);
      drawNotes(g, NoteRenderPass::Body);
      drawNotes(g, NoteRenderPass::HoverShadow);
      drawNotes(g, NoteRenderPass::HoveredBody);
      drawPitchCurves(g);
      if (currentHandler_)
        currentHandler_->draw(g);
      drawNotes(g, NoteRenderPass::Overlay);
      drawGameValuesDebugOverlay(g);
      drawSelectionRect(g);

      // Draw pitch tool handles in world space (transform applied by g.setOrigin above)
      if (editMode == EditMode::Select && pitchToolHandles && !pitchToolHandles->isEmpty())
      {
        pitchToolHandles->draw(g);
      }
    }
  }

  if (trackGestureActive && trackBoxSelecting) {
    const auto rect = juce::Rectangle<float>(trackGestureStart, trackGestureEnd);
    g.setColour(juce::Colours::white.withAlpha(0.05f)); g.fillRect(rect);
    g.setColour(juce::Colours::white.withAlpha(0.25f)); g.drawRect(rect);
  }
  // Draw timeline (above grid, scrolls horizontally)
  drawTimeline(g);
  drawLoopTimeline(g);
  if (coordMapper->isChordLaneVisible())
    chordLane->draw(g, getWidth(), verticalScrollBarSize, getChordGrid());

  // Timing boundaries use the full canvas height. Hide the stationary
  // playhead in Timing mode so it cannot be mistaken for an editable edge.
  if (editMode != EditMode::Timing || playbackActive)
  {
    float x = static_cast<float>(pianoKeysWidth) + timeToX(cursorTime) -
              static_cast<float>(scrollX);
    float cursorTop = static_cast<float>(getHeaderHeight());
    float cursorBottom =
        static_cast<float>(getHeight() -
                           horizontalScrollBarSize); // Exclude scrollbar

    // Only draw if cursor is in visible area
    if (x >= pianoKeysWidth && x < getWidth() - verticalScrollBarSize)
    {
      g.setColour(APP_COLOR_PITCH_CURVE);
      g.fillRect(x - 0.5f, cursorTop, 1.0f, cursorBottom - cursorTop);
    }
  }

  // Draw piano keys
  drawPianoKeys(g);

  g.setColour(juce::Colour(0xFF0D0B0Bu));
  g.drawVerticalLine(pianoKeysWidth, 0.0f,
                     static_cast<float>(getHeight() - horizontalScrollBarSize));

  const auto canvasBorderBounds = getLocalBounds()
                                      .withTrimmedRight(verticalScrollBarSize)
                                      .withTrimmedBottom(horizontalScrollBarSize);
  g.setColour(juce::Colour(0xFF3C3C3Cu));
  g.drawRect(canvasBorderBounds, 1);
}

void PianoRollComponent::resized()
{
  auto bounds = getLocalBounds();
  const int horizontalScrollBarSize =
      showHorizontalScrollBar ? APP_SCROLLBAR_THICKNESS : 0;
  constexpr int verticalScrollBarSize = APP_SCROLLBAR_THICKNESS;

  if (showHorizontalScrollBar)
  {
    horizontalScrollBar.setBounds(
        pianoKeysWidth, bounds.getHeight() - horizontalScrollBarSize,
        bounds.getWidth() - pianoKeysWidth - verticalScrollBarSize,
        horizontalScrollBarSize);
  }
  else
  {
    horizontalScrollBar.setBounds({});
  }

  verticalScrollBar.setBounds(
      bounds.getWidth() - verticalScrollBarSize, getHeaderHeight(),
      verticalScrollBarSize,
      bounds.getHeight() - horizontalScrollBarSize - getHeaderHeight());

  updateScrollBars();
  updatePreviewButtonBounds();
  updatePitchDrawingConfirmationPopup();
}

void PianoRollComponent::drawBackgroundWaveform(
    juce::Graphics &g, const juce::Rectangle<int> &visibleArea)
{
  // Cheap when unchanged; picks up a region resize restamping the span.
  waveformBackgroundRenderer->setProjectDrawRange(getTrackModeActiveSpan());
  waveformBackgroundRenderer->draw(g, visibleArea);
}

void PianoRollComponent::invalidateWaveformCache()
{
  waveformBackgroundRenderer->invalidateCache();
}

void PianoRollComponent::beginMacroCurvePreview(const std::vector<Note*>& notes)
{
  pitchCurveRenderer->beginMacroPreview(notes);
}

void PianoRollComponent::beginInactiveMacroPreview(
    const std::vector<TrackPitchMacroTarget>& targets)
{
  if (!trackViewMode || !regionPreviews || !inactiveMacroPreviews.empty()) return;
  for (const auto& region : *regionPreviews) {
    if (region.active || region.pinned || !region.project) continue;
    auto target = std::find_if(targets.begin(), targets.end(), [&](const auto& item)
        { return item.project == region.sourceProject; });
    if (target == targets.end() || (target->isValid && !target->isValid())) continue;
    InactiveMacroPreview preview;
    preview.project = region.project;
    preview.isValid = target->isValid;
    std::multimap<int, const Note*> sourceNotes;
    for (const auto& note : target->project->getNotes())
      sourceNotes.emplace(note.getStartFrame(), &note);
    for (auto& display : region.project->getNotes()) {
      const auto matches = sourceNotes.equal_range(display.getStartFrame() + region.sourceFirstFrame);
      for (auto it = matches.first; it != matches.second; ++it)
        if (it->second->getEndFrame() == display.getEndFrame() + region.sourceFirstFrame) {
          preview.bindings.push_back({&display, it->second,
                                     display.getMidiNote(), display.getPitchDrift()});
          break;
        }
    }
    inactiveMacroPreviews.push_back(std::move(preview));
  }
  lastInactiveMacroUpdate = 0.0;
}

void PianoRollComponent::endMacroCurvePreview()
{
  pitchCurveRenderer->endMacroPreview();
  for (auto& preview : inactiveMacroPreviews)
    for (const auto& binding : preview.bindings) {
      binding.display->setMidiNoteFromPitchCorrection(binding.originalMidi);
      binding.display->setPitchDrift(binding.originalDrift);
    }
  inactiveMacroPreviews.clear();
  inactiveLayer = {};
}

void PianoRollComponent::invalidateBasePitchCache()
{
  pitchCurveRenderer->invalidateBasePitchCache();
}

void PianoRollComponent::drawGrid(juce::Graphics &g, bool drawRowBackgrounds,
                                  bool drawGridLines)
{
  GridRenderer::Params params;
  const bool scaleViewActive =
      selectedScaleMode != ScaleMode::None &&
      selectedScaleMode != ScaleMode::Chromatic;
  params.scaleMode = scaleViewActive
                         ? previewScaleMode.value_or(selectedScaleMode)
                         : selectedScaleMode;
  params.scaleRootNote = previewScaleRootNote.value_or(selectedScaleRootNote);
  params.pitchAxisOffsetSemitones =
      ScaleUtils::getReferenceOffsetSemitones(pitchReferenceHz);
  params.timelineDisplayMode = timelineDisplayMode;
  params.gridSeconds = getTimelineGridSeconds();
  params.beatSeconds = getTimelineBeatSeconds();
  params.barSeconds = getTimelineBarSeconds();
  params.timelineDuration = getTimelineDuration();
  params.componentWidth = getWidth();
  params.visibleContentWidth = getVisibleContentWidth();
  params.visibleContentHeight = getVisibleContentHeight();
  params.drawRowBackgrounds = drawRowBackgrounds;
  params.drawGridLines = drawGridLines;
  gridRenderer->draw(g, params);
}

void PianoRollComponent::drawAudioSourceRegionOverlay(juce::Graphics &g)
{
  if (trackViewMode) return;
  if (!project)
    return;

  const auto &audioData = project->getAudioData();
  const double duration = static_cast<double>(audioData.getDuration());
  if (audioData.waveform.getNumSamples() <= 0 || duration <= 0.0)
    return;

  const float height =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
  auto drawRange = [&](double startSeconds, double endSeconds,
                       bool drawBoundaries) {
    startSeconds = std::max(0.0, startSeconds);
    endSeconds = std::max(startSeconds, endSeconds);
    if (endSeconds <= startSeconds)
      return;
    const float startX = timeToX(startSeconds);
    const float endX = timeToX(endSeconds);
    g.setColour(juce::Colours::white.withAlpha(0.04f));
    g.fillRect(startX, 0.0f, endX - startX, height);
    if (drawBoundaries) {
      g.setColour(juce::Colours::white.withAlpha(0.25f));
      g.fillRect(startX - 0.5f, 0.0f, 1.0f, height);
      g.fillRect(endX - 0.5f, 0.0f, 1.0f, height);
    }
  };

  if (!audioData.playbackRegionRanges.empty()) {
    for (const auto &[start, end] : audioData.playbackRegionRanges)
      drawRange(start, end, true);
  } else {
    // Standalone is one continuous source: shade all visible bars as its
    // region and do not show a false audio-end boundary in the canvas.
    const double visibleEndSeconds =
        xToTime(static_cast<float>(scrollX + getVisibleContentWidth()));
    drawRange(audioData.timelineOffsetSeconds,
              std::max(duration, visibleEndSeconds), false);
  }
}

void PianoRollComponent::setRegionPreviews(MainViewRegionPreviewList previews)
{
  regionPreviews = std::move(previews);
  waveformBackgroundRenderer->setRegionPreviews(
      withoutPinnedRegions(regionPreviews));
  regionPreviewsEndSeconds = 0.0;
  if (regionPreviews)
    for (const auto &region : *regionPreviews)
      regionPreviewsEndSeconds =
          std::max(regionPreviewsEndSeconds, region.endSeconds);

  // The pointer may now sit over a region that changed state.
  if (swallowGestureUntilMouseUp && !isMouseButtonDown())
    swallowGestureUntilMouseUp = false;

  updateScrollBars();
  repaint();
}

const MainViewRegionPreview *PianoRollComponent::findActiveRegionPreview() const
{
  if (!regionPreviews)
    return nullptr;
  for (const auto &region : *regionPreviews)
    if (region.active)
      return &region;
  return nullptr;
}

bool PianoRollComponent::previewContains(const MainViewRegionPreview &region,
                                         double projectSeconds) const
{
  // Previews are placed in host-timeline seconds; the canvas is in the active
  // modification's time.
  return region.contains(projectToTimeline(projectSeconds));
}

const MainViewRegionPreview* PianoRollComponent::findTrackRegionAtPointer(
    juce::Point<float> point, bool notesOnly) const
{
  if (!trackViewMode || !regionPreviews) return nullptr;
  const double hostTime = projectToTimeline(xToTime(point.x - pianoKeysWidth + scrollX));
  const float worldY = point.y - getHeaderHeight() + scrollY;
  const MainViewRegionPreview* background = nullptr;
  // Stable drawing order, with actual note hits before empty region space.
  // The routing/bound-region flag must not influence interaction priority.
  for (auto it = regionPreviews->rbegin(); it != regionPreviews->rend(); ++it) {
    const auto& region = *it;
    if (region.pinned || !region.contains(hostTime)) continue;
    if (!background) background = &region;
    const bool live = region.sourceProject && region.sourceProject == project;
    const Project* display = live ? project : region.project.get();
    if (!display) continue;
    const double offset = region.projectHostOffsetSeconds -
        (live ? framesToSeconds(region.sourceFirstFrame) : 0.0);
    for (const auto& note : display->getNotes()) {
      if (note.isRest()) continue;
      const double start = framesToSeconds(note.getVisualStartFrame()) + offset;
      const double end = framesToSeconds(note.getVisualEndFrame()) + offset;
      const float top = coordMapper->midiToY(note.getAdjustedMidiNote());
      if (hostTime >= start && hostTime < end && worldY >= top && worldY < top + pixelsPerSemitone)
        return &region;
    }
  }
  return notesOnly ? nullptr : background;
}

bool PianoRollComponent::prepareTrackPointer(juce::Point<float> point, bool notesOnly)
{
  if (!trackViewMode || !onInactiveRegionClicked || trackGestureActive || isMouseButtonDown()) return false;
  const float worldX = point.x - pianoKeysWidth + scrollX;
  const float worldY = point.y - getHeaderHeight() + scrollY;
  if (hoveredNote && pitchToolHandles && pitchToolHandles->containsLayoutPoint(worldX, worldY))
    return false;
  if (pitchDrawingHandler_ && pitchDrawingHandler_->hasAnchors()) return false;
  const auto* region = findTrackRegionAtPointer(point, notesOnly);
  if (!region) return false;
  const double offset = region->projectHostOffsetSeconds - framesToSeconds(region->sourceFirstFrame);
  const auto* boundWindow = findActiveRegionPreview();
  if (region->sourceProject == project && juce::approximatelyEqual(offset, projectToTimeline(0.0)) &&
      boundWindow && boundWindow->key == region->key)
    return false;
  const auto key = region->key;
  const auto* before = project;
  onInactiveRegionClicked(key);
  return before != project || !juce::approximatelyEqual(offset, projectToTimeline(0.0));
}

void PianoRollComponent::drawInactiveRegionEdits(
    juce::Graphics &g, const juce::Rectangle<int> &mainArea)
{
  if (!trackViewMode || !regionPreviews || regionPreviews->empty() ||
      mainArea.isEmpty() || pixelsPerSecond <= 0.0f)
    return;

  // Preserve the active region's waveform geometry with a light-centred grey
  // note gradient, then desaturate the remaining edits in the cached layer.
  // Playhead and hover repaints only blit it.
  InactiveLayerKey key;
  key.scrollX = scrollX;
  key.scrollY = scrollY;
  key.pixelsPerSecond = pixelsPerSecond;
  key.pixelsPerSemitone = pixelsPerSemitone;
  key.blobHeightScale = coordMapper->getBlobHeightScale();
  key.width = mainArea.getWidth();
  key.height = mainArea.getHeight();
  key.previews = regionPreviews.get();
  key.displayOffset = projectToTimeline(0.0);
  key.showDeltaPitch = showDeltaPitch;
  key.showBasePitch = showBasePitch;

  const double now = juce::Time::getMillisecondCounterHiRes();
  const bool updateMacro = !inactiveMacroPreviews.empty() &&
                          now - lastInactiveMacroUpdate >= 33.0;
  if (updateMacro) lastInactiveMacroUpdate = now;
  if (!inactiveLayer.isValid() || !(key == inactiveLayerKey) || updateMacro)
  {
    inactiveLayerKey = key;
    inactiveLayer = juce::Image(juce::Image::ARGB, key.width, key.height, true);
    juce::Graphics lg(inactiveLayer);

    const double visibleHostStart =
        projectToTimeline(scrollX / pixelsPerSecond);
    const double visibleHostEnd = projectToTimeline(
        (scrollX + key.width) / pixelsPerSecond);
    const float height =
        (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
    const double savedScrollX = coordMapper->getScrollX();

    for (const auto &region : *regionPreviews)
    {
      if (region.active || region.pinned || region.project == nullptr ||
          region.endSeconds <= visibleHostStart ||
          region.startSeconds >= visibleHostEnd)
        continue;

      // Draw the region's window as if the canvas were scrolled onto it: the
      // window project's zero sits at this canvas time.
      const double zero = timelineToProject(region.projectHostOffsetSeconds);
      const double localScrollX = scrollX - zero * pixelsPerSecond;
      coordMapper->setScrollX(localScrollX);

      juce::Graphics::ScopedSaveState state(lg);
      lg.addTransform(juce::AffineTransform::translation(
          static_cast<float>(-localScrollX), static_cast<float>(-scrollY)));
      const double windowStart =
          region.startSeconds - region.projectHostOffsetSeconds;
      const double windowEnd =
          region.endSeconds - region.projectHostOffsetSeconds;
      lg.reduceClipRegion(
          juce::Rectangle<float>(
              static_cast<float>(windowStart * pixelsPerSecond), 0.0f,
              static_cast<float>((windowEnd - windowStart) * pixelsPerSecond),
              height)
              .getSmallestIntegerContainer());

      if (region.project->isPolyphonic())
      {
        previewPolyphonicLayer->setOutlineColour(std::nullopt);
        previewPolyphonicLayer->setProject(region.project.get());
        previewPolyphonicLayer->draw(lg, getWidth());
        continue;
      }

      auto* curveRenderer = previewCurveRenderer.get();
      auto macro = std::find_if(inactiveMacroPreviews.begin(), inactiveMacroPreviews.end(),
          [&](const auto& item) { return item.project == region.project; });
      if (macro != inactiveMacroPreviews.end() &&
          (!macro->isValid || macro->isValid())) {
        if (!macro->renderer) {
          macro->renderer = std::make_unique<PitchCurveRenderer>();
          macro->renderer->setCoordinateMapper(coordMapper.get());
          macro->renderer->setProject(region.project.get());
          std::vector<Note*> notes;
          for (const auto& binding : macro->bindings) notes.push_back(binding.display);
          macro->renderer->beginMacroPreview(notes);
        }
        for (const auto& binding : macro->bindings) {
          binding.display->setMidiNoteFromPitchCorrection(binding.source->getMidiNote());
          binding.display->setPitchDrift(binding.source->getPitchDrift());
        }
        curveRenderer = macro->renderer.get();
      } else {
        previewCurveRenderer->setProject(region.project.get());
      }
      previewNoteRenderer->setProject(region.project.get());
      previewNoteRenderer->draw(lg, NoteRenderer::Pass::Body, false, getWidth());

      PitchCurveRenderer::Params params;
      params.showDeltaPitch = showDeltaPitch;
      params.showBasePitch = showBasePitch;
      params.showUvInterpolationDebug = false;
      params.showActualF0Debug = false;
      params.showCleanedF0Debug = false;
      params.showVocoderF0Debug = false;
      params.componentWidth = getWidth();
      curveRenderer->draw(lg, params);
    }

    coordMapper->setScrollX(savedScrollX);
    previewNoteRenderer->setProject(nullptr);
    previewCurveRenderer->setProject(nullptr);
    previewPolyphonicLayer->setProject(nullptr);

  }

  // World coordinates: the graphics origin is already scrolled. JUCE draws
  // images with the current colour's opacity, and the region outlines just
  // set a faint one - so set it explicitly. Slightly below full opacity to
  // keep inactive regions a step darker than the active one.
  constexpr float inactiveLayerOpacity = 1.0f;
  juce::Graphics::ScopedSaveState opaque(g);
  g.setOpacity(inactiveLayerOpacity);
  g.drawImageAt(inactiveLayer, static_cast<int>(scrollX),
                static_cast<int>(scrollY));
}

void PianoRollComponent::drawPinnedTrackNotes(
    juce::Graphics &g, const juce::Rectangle<int> &mainArea)
{
  if (!trackViewMode || !regionPreviews || regionPreviews->empty() ||
      mainArea.isEmpty() || pixelsPerSecond <= 0.0f)
    return;

  bool anyPinned = false;
  for (const auto &region : *regionPreviews)
    anyPinned = anyPinned || (region.pinned && region.project != nullptr);
  if (!anyPinned)
    return;

  InactiveLayerKey key;
  key.scrollX = scrollX;
  key.scrollY = scrollY;
  key.pixelsPerSecond = pixelsPerSecond;
  key.pixelsPerSemitone = pixelsPerSemitone;
  key.blobHeightScale = coordMapper->getBlobHeightScale();
  key.width = mainArea.getWidth();
  key.height = mainArea.getHeight();
  key.previews = regionPreviews.get();
  key.displayOffset = projectToTimeline(0.0);

  if (!pinnedLayer.isValid() || !(key == pinnedLayerKey))
  {
    pinnedLayerKey = key;
    // Bodies first, into their own image, so they can be dimmed exactly like
    // inactive regions; the outlines then go on top at full strength.
    juce::Image bodies(juce::Image::ARGB, key.width, key.height, true);
    pinnedLayer = juce::Image(juce::Image::ARGB, key.width, key.height, true);

    const double visibleHostStart =
        projectToTimeline(scrollX / pixelsPerSecond);
    const double visibleHostEnd = projectToTimeline(
        (scrollX + key.width) / pixelsPerSecond);
    const float height =
        (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
    const double savedScrollX = coordMapper->getScrollX();

    const auto drawPass = [&](juce::Image &target, bool outlines)
    {
      juce::Graphics lg(target);
      for (const auto &region : *regionPreviews)
      {
        if (!region.pinned || region.project == nullptr ||
            region.endSeconds <= visibleHostStart ||
            region.startSeconds >= visibleHostEnd)
          continue;

        // Same placement as drawInactiveRegionEdits().
        const double zero = timelineToProject(region.projectHostOffsetSeconds);
        const double localScrollX = scrollX - zero * pixelsPerSecond;
        coordMapper->setScrollX(localScrollX);

        juce::Graphics::ScopedSaveState state(lg);
        lg.addTransform(juce::AffineTransform::translation(
            static_cast<float>(-localScrollX), static_cast<float>(-scrollY)));
        const double windowStart =
            region.startSeconds - region.projectHostOffsetSeconds;
        const double windowEnd =
            region.endSeconds - region.projectHostOffsetSeconds;
        lg.reduceClipRegion(
            juce::Rectangle<float>(
                static_cast<float>(windowStart * pixelsPerSecond) - 2.0f, 0.0f,
                static_cast<float>((windowEnd - windowStart) * pixelsPerSecond) + 4.0f,
                height)
                .getSmallestIntegerContainer());

        if (region.project->isPolyphonic())
        {
          previewPolyphonicLayer->setOutlineColour(
              outlines ? std::optional<juce::Colour>(region.outlineColour)
                       : std::nullopt);
          previewPolyphonicLayer->setProject(region.project.get());
          previewPolyphonicLayer->draw(lg, getWidth());
          continue;
        }
        previewNoteRenderer->setProject(region.project.get());
        previewNoteRenderer->setFillBodies(!outlines);
        previewNoteRenderer->setOutlineColour(
            outlines ? std::optional<juce::Colour>(region.outlineColour)
                     : std::nullopt);
        previewNoteRenderer->draw(lg, NoteRenderer::Pass::Body, false,
                                  getWidth());
      }
    };

    drawPass(bodies, false);
    bodies.desaturate();
    {
      // Darker than inactive regions (0.6), so pinned notes read as
      // background reference; the outline stays at full strength.
      constexpr float pinnedBodyOpacity = 0.35f;
      juce::Graphics lg(pinnedLayer);
      lg.setOpacity(pinnedBodyOpacity);
      lg.drawImageAt(bodies, 0, 0);
    }
    drawPass(pinnedLayer, true);

    coordMapper->setScrollX(savedScrollX);
    previewPolyphonicLayer->setProject(nullptr);
    previewPolyphonicLayer->setOutlineColour(std::nullopt);
    previewNoteRenderer->setProject(nullptr);
    previewNoteRenderer->setFillBodies(true);
    previewNoteRenderer->setOutlineColour(std::nullopt);
  }

  juce::Graphics::ScopedSaveState opaque(g);
  g.setOpacity(1.0f);
  g.drawImageAt(pinnedLayer, static_cast<int>(scrollX),
                static_cast<int>(scrollY));
}

void PianoRollComponent::drawRegionPreviews(juce::Graphics &g)
{
  if (!regionPreviews || regionPreviews->empty())
    return;

  const float height =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
  // Previews carry host-timeline seconds; compare in host time and place
  // them on the canvas through the active modification's display offset.
  const double visibleStart =
      projectToTimeline(xToTime(static_cast<float>(scrollX)));
  const double visibleEnd = projectToTimeline(
      xToTime(static_cast<float>(scrollX + getVisibleContentWidth())));
  const auto hx = [this](double hostSeconds) {
    return timeToX(timelineToProject(hostSeconds));
  };

  // drawAudioSourceRegionOverlay() paints the active backdrop from the canvas
  // project. While that project is missing (analysis pending) the active
  // region still gets its backdrop from the preview.
  const bool projectDrawsActiveBackdrop =
      project != nullptr &&
      project->getAudioData().waveform.getNumSamples() > 0 &&
      project->getAudioData().getDuration() > 0.0f;

  for (const auto &region : *regionPreviews)
  {
    // Pinned tracks draw notes only; their region edges would clutter this
    // track's own boundaries.
    if (region.pinned)
      continue;
    if (region.endSeconds <= visibleStart || region.startSeconds >= visibleEnd ||
        region.endSeconds <= region.startSeconds)
      continue;

    const float x1 = hx(region.startSeconds);
    const float x2 = hx(region.endSeconds);

    g.setColour(juce::Colours::white.withAlpha(0.04f));
    g.fillRect(x1, 0.0f, x2 - x1, height);
    g.setColour(juce::Colours::white.withAlpha(0.25f));
    g.fillRect(x1 - 0.5f, 0.0f, 1.0f, height);
    g.fillRect(x2 - 0.5f, 0.0f, 1.0f, height);

  }
}

void PianoRollComponent::drawLoopOverlay(juce::Graphics &g)
{
  if (!project)
    return;

  double loopStartSeconds = 0.0;
  double loopEndSeconds = 0.0;
  bool loopEnabled = false;
  if (loopDragHandler_ && loopDragHandler_->isDragging())
  {
    loopStartSeconds = loopDragHandler_->getDragStartSeconds();
    loopEndSeconds = loopDragHandler_->getDragEndSeconds();
    loopEnabled = true;
  }
  else
  {
    const auto &loopRange = project->getLoopRange();
    loopStartSeconds = loopRange.startSeconds;
    loopEndSeconds = loopRange.endSeconds;
    loopEnabled = loopRange.enabled;
  }

  if (loopStartSeconds > loopEndSeconds)
    std::swap(loopStartSeconds, loopEndSeconds);

  if (loopEndSeconds <= loopStartSeconds)
    return;

  if (!loopEnabled)
    return;

  const float startX = timeToX(loopStartSeconds);
  const float endX = timeToX(loopEndSeconds);

  const float height =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;

  g.setColour(juce::Colours::white.withAlpha(0.04f));
  g.fillRect(startX, 0.0f, endX - startX, height);
}

void PianoRollComponent::setNoiseVisibility(bool show)
{
  showBreathsAndSibilance = show;
  if (!showBreathsAndSibilance && hoveredBreath >= 0)
  {
    hoveredBreath = -1;
    setMouseCursor(juce::MouseCursor::NormalCursor);
  }
  noteRenderer->setNoiseVisibility(show);
  previewNoteRenderer->setNoiseVisibility(show);
  inactiveLayer = {};
  pinnedLayer = {};
  repaint();
}

void PianoRollComponent::setMidiReferenceNotes(const std::vector<MidiReference::Note>& notes,
                                             bool visible)
{
  midiReferenceNotes = notes;
  midiReferenceVisible = visible;
  repaint();
}

MidiReference::Placement PianoRollComponent::getMidiReferencePlacement() const
{
  const auto& audio = project->getAudioData();
  double clipStart = audio.timelineOffsetSeconds;
  double clipEnd = audio.getDuration();
  if (!audio.playbackRegionRanges.empty())
  {
    // A trimmed ARA region begins inside its audio modification.
    clipStart = audio.playbackRegionRanges.front().first;
    clipEnd = std::min(clipEnd, audio.playbackRegionRanges.front().second);
  }
  // Host timeline = project time + display offset, so the song start (host
  // time 0) is at minus the offset: 0 in the standalone app and non-ARA
  // captures, the active region's own mapping in ARA (as for the chord lane).
  const double songStart = coordMapper ? -coordMapper->getTimelineDisplayOffset() : 0.0;
  return MidiReference::place(project->getMidiReference().alignToSongStart, songStart,
                              clipStart, clipEnd);
}

float PianoRollComponent::getDoubleClickSnapTarget(const Note& note) const
{
  return getDoubleClickSnapTarget(note.getAdjustedMidiNote(),
                                  framesToSeconds(note.getStartFrame()),
                                  framesToSeconds(note.getEndFrame()));
}

float PianoRollComponent::getDoubleClickSnapTarget(float pitch, double noteStartSeconds,
                                                   double noteEndSeconds) const
{
  switch (project->getDoubleClickSnapMode())
  {
    case DoubleClickSnapMode::Scale:
      return CorrectionMacros::pitchTarget(pitch, true, *project);
    case DoubleClickSnapMode::MidiReference:
    {
      const auto placement = getMidiReferencePlacement();
      const double startSeconds = std::max<double>(placement.start, noteStartSeconds);
      const double endSeconds = std::min<double>(placement.end, noteEndSeconds);
      const auto target = MidiReference::findPitchWithGreatestOverlap(
          midiReferenceNotes, startSeconds - placement.origin, endSeconds - placement.origin);
      return target ? static_cast<float>(*target) + ScaleUtils::getReferenceOffsetSemitones(pitchReferenceHz)
                    : pitch;
    }
    case DoubleClickSnapMode::PitchCenter:
      return CorrectionMacros::pitchTarget(pitch, false, *project);
  }
  return pitch;
}

void PianoRollComponent::drawMidiReference(juce::Graphics &g) const
{
  if (!midiReferenceVisible || midiReferenceNotes.empty() || project == nullptr)
    return;

  const auto [origin, start, end] = getMidiReferencePlacement();
  const auto clip = g.getClipBounds();
  const double visibleStart = std::max(start, xToTime(static_cast<float>(clip.getX())));
  const double visibleEnd = std::min(end, xToTime(static_cast<float>(clip.getRight())));
  const float referenceOffset = ScaleUtils::getReferenceOffsetSemitones(pitchReferenceHz);
  // Flat, square blocks in one shade: stacked chord voicings stay readable,
  // and the reference never looks like one of the rounded, shaded vocal
  // notes it guides (#43).
  const auto fillColour = juce::Colour(0xFF73D3E8u).withAlpha(0.28f);
  g.setColour(fillColour);
  for (const auto& note : midiReferenceNotes)
  {
    const double noteStart = std::max(start, origin + note.startSeconds);
    const double stop = std::min(end, origin + note.endSeconds);
    if (stop <= visibleStart || noteStart >= visibleEnd || stop <= noteStart)
      continue;

    const float x = timeToX(noteStart);
    const float y = midiToY(static_cast<float>(note.midiPitch) + referenceOffset);
    const juce::Rectangle<float> bounds(x, y, timeToX(stop) - x, pixelsPerSemitone);
    if (!clip.toFloat().intersects(bounds))
      continue;

    g.fillRect(bounds);
  }
}

void PianoRollComponent::drawBreathNotes(juce::Graphics &g)
{
  if (!showBreathsAndSibilance || !project || !coordMapper || pixelsPerSecond <= 0.0f)
    return;

  const double visibleStartSeconds = scrollX / pixelsPerSecond;
  const double visibleEndSeconds = (scrollX + getWidth()) / pixelsPerSecond;
  BreathSibilanceRenderer::BreathView view;
  view.noteColour = [this](const Note &note)
  { return noteRenderer ? noteRenderer->bodyColour(note) : juce::Colours::white; };
  // The breath under the pointer is highlighted, and the one being dragged
  // stays so while the pointer leaves it.
  view.hovered = breathDragging ? breathDragGrabbed
                 : editMode == EditMode::Select ? hoveredBreath
                                                : -1;
  if (breathDragging)
  {
    view.draggedDb = [this](int key) -> std::optional<float>
    {
      for (const auto &item : breathDragItems)
        if (item.key == key)
          return item.db;
      return std::nullopt;
    };
    view.labelled = breathDragGrabbed;
  }
  BreathSibilanceRenderer::drawOutsideNotes(g, *project, *coordMapper,
                                            visibleStartSeconds,
                                            visibleEndSeconds, view);
}

int PianoRollComponent::findBreathAt(float x, float y) const
{
  if (!showBreathsAndSibilance || !project || !coordMapper || editMode != EditMode::Select)
    return -1;
  return BreathSibilanceRenderer::breathAt(*project, *coordMapper, x, y);
}

void PianoRollComponent::beginBreathDrag(int key, float worldY)
{
  breathDragItems.clear();
  breathDragging = false;
  breathDragGrabbed = -1;
  if (!project || key < 0)
    return;
  const auto placements = breathnotes::place(*project);
  const auto *placement = breathnotes::find(placements, key);
  if (placement == nullptr)
    return;
  BreathDragItem item;
  item.key = key;
  item.sourceFirst = std::max(
      0, static_cast<int>(std::floor(placement->left - placement->shift + 0.5f)));
  item.sourceLast =
      static_cast<int>(std::floor(placement->right - placement->shift + 0.5f));
  item.firstSample = static_cast<int>(std::lround(placement->left * HOP_SIZE));
  item.lastSample = static_cast<int>(std::lround(placement->right * HOP_SIZE));
  item.startDb = item.db =
      breathnotes::gainDb(project->getAudioData(), *placement);
  breathDragItems.push_back(item);
  breathDragging = true;
  breathDragStartY = worldY;
  breathDragGrabbed = key;
  breathPreviewValid = false;
  repaint();
}

const VisualWaveformEnvelope::GainCurve *
PianoRollComponent::breathGainPreview() const
{
  if (!project || !breathDragging || breathDragItems.empty())
    return nullptr;
  if (!breathPreviewValid)
  {
    breathPreviewValid = true;
    breathPreview = {};
    const auto &item = breathDragItems.front();
    const auto &audioData = project->getAudioData();
    if (item.db != item.startDb)
    {
      // The level is stored only when the drag ends: the gain from the
      // stored level to the dragged one, smoothed as the edit will apply it.
      auto [start, gains] = projectgain::changeRatioAround(
          audioData, projectgain::regions(*project),
          projectgain::regions(*project, {}, {item.key, item.db}),
          item.firstSample, item.lastSample);
      breathPreview.startSample = start;
      breathPreview.curveRate = SAMPLE_RATE;
      breathPreview.waveformRate = audioData.sampleRate;
      breathPreview.gains = std::move(gains);
    }
  }
  return breathPreview.gains.empty() ? nullptr : &breathPreview;
}

void PianoRollComponent::dragBreaths(float worldY)
{
  if (!breathDragging)
    return;
  // Ten pixels per dB, as the amplitude handle.
  const float deltaDb = -(worldY - breathDragStartY) / 10.0f;
  bool changed = false;
  for (auto &item : breathDragItems)
  {
    const float db = juce::jlimit(
        -60.0f, 24.0f, std::round((item.startDb + deltaDb) * 10.0f) / 10.0f);
    changed = changed || db != item.db;
    item.db = db;
  }
  if (!changed)
    return;
  // The background waveform follows the level as it is dragged.
  breathPreviewValid = false;
  invalidateWaveformCache();
  repaint();
}

void PianoRollComponent::releaseBreaths()
{
  if (!breathDragging)
    return;
  std::vector<gainedit::BreathChange> changes;
  for (const auto &item : breathDragItems)
    if (item.db != item.startDb)
      changes.push_back({item.sourceFirst, item.sourceLast, item.firstSample,
                         item.lastSample, item.startDb, item.db});
  breathDragging = false;
  breathDragGrabbed = -1;
  breathDragItems.clear();
  if (project && !changes.empty())
  {
    auto action = gainedit::breathGains(
        *project, std::move(changes),
        pitchToolController ? pitchToolController->onAmplitudeEdited
                            : std::function<void()>{},
        "Change Breath Level");
    action->redo();
    if (undoManager)
      undoManager->addAction(std::move(action));
  }
  repaint();
}

void PianoRollComponent::resetBreathLevel(int key)
{
  if (!project)
    return;
  const auto placements = breathnotes::place(*project);
  const auto *placement = breathnotes::find(placements, key);
  if (placement == nullptr)
    return;
  const float db = breathnotes::gainDb(project->getAudioData(), *placement);
  if (db == 0.0f)
    return;
  gainedit::BreathChange change{
      std::max(0, static_cast<int>(
                      std::floor(placement->left - placement->shift + 0.5f))),
      static_cast<int>(std::floor(placement->right - placement->shift + 0.5f)),
      static_cast<int>(std::lround(placement->left * HOP_SIZE)),
      static_cast<int>(std::lround(placement->right * HOP_SIZE)), db, 0.0f};
  auto action = gainedit::breathGains(
      *project, {change},
      pitchToolController ? pitchToolController->onAmplitudeEdited
                          : std::function<void()>{},
      "Reset Breath Level");
  action->redo();
  if (undoManager)
    undoManager->addAction(std::move(action));
  repaint();
}

void PianoRollComponent::drawGameChunksDebugOverlay(juce::Graphics &g)
{
  if (!showSegmentsDebug || !project)
    return;

  const auto &audioData = project->getAudioData();
  if (audioData.segmentChunkRanges.empty())
    return;

  const float height =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;

  g.setColour(juce::Colours::orange.withAlpha(0.10f));
  for (const auto &range : audioData.segmentChunkRanges)
  {
    int startFrame = std::max(0, range.first);
    int endFrame = std::max(startFrame, range.second);
    if (endFrame <= startFrame)
      continue;

    const float x1 = framesToSeconds(startFrame) * pixelsPerSecond;
    const float x2 = framesToSeconds(endFrame) * pixelsPerSecond;
    g.fillRect(x1, 0.0f, std::max(1.0f, x2 - x1), height);
  }

  g.setColour(juce::Colours::orange.withAlpha(0.75f));
  for (const auto &range : audioData.segmentChunkRanges)
  {
    int startFrame = std::max(0, range.first);
    int endFrame = std::max(startFrame, range.second);
    if (endFrame <= startFrame)
      continue;

    const float x = framesToSeconds(startFrame) * pixelsPerSecond;
    g.drawVerticalLine(static_cast<int>(x), 0.0f, height);
  }
}

void PianoRollComponent::drawGameValuesDebugOverlay(juce::Graphics &g)
{
  if (!showGameValuesDebug || !project)
    return;

  const auto &audioData = project->getAudioData();
  if (audioData.segmentDebugChunks.empty())
    return;

  const int totalFrames = static_cast<int>(audioData.f0.size());
  if (totalFrames <= 0)
    return;

  const int visibleStartFrame = std::max(
      0, static_cast<int>(scrollX / pixelsPerSecond * audioData.sampleRate /
                          HOP_SIZE));
  const int visibleEndFrame = std::min(
      totalFrames, static_cast<int>((scrollX + getVisibleContentWidth()) /
                                    pixelsPerSecond * audioData.sampleRate /
                                    HOP_SIZE) +
                       1);
  if (visibleEndFrame <= visibleStartFrame)
    return;

  const float contentHeight =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
  g.setFont(juce::FontOptions(10.5f));
  const int maxChunks = 60;
  int chunksDrawn = 0;

  for (const auto &chunk : audioData.segmentDebugChunks)
  {
    const int startFrame = std::max(0, chunk.startFrame);
    const int endFrame = std::max(startFrame, chunk.endFrame);
    if (endFrame <= startFrame)
      continue;
    if (endFrame <= visibleStartFrame || startFrame >= visibleEndFrame)
      continue;

    int noteCount = 0;
    int restCount = 0;
    int eventLabelsInChunk = 0;

    const float x1 = framesToSeconds(startFrame) * pixelsPerSecond;
    const float x2 = framesToSeconds(endFrame) * pixelsPerSecond;
    const float width = x2 - x1;
    if (width < 8.0f)
      continue;

    const float chunkSeconds =
        static_cast<float>(endFrame - startFrame) * HOP_SIZE /
        static_cast<float>(audioData.sampleRate);

    // Chunk boundary and chunk-level debug label.
    g.setColour(juce::Colours::orange.withAlpha(0.78f));
    g.drawVerticalLine(static_cast<int>(x1), 0.0f, contentHeight);

    // Raw GAME event markers/labels inside this chunk.
    for (size_t i = 0; i < chunk.events.size(); ++i)
    {
      const auto &ev = chunk.events[i];
      if (ev.endFrame <= startFrame || ev.startFrame >= endFrame)
        continue;

      const int overlapStart = std::max(startFrame, ev.startFrame);
      const int overlapEnd = std::min(endFrame, ev.endFrame);
      if (overlapEnd <= overlapStart)
        continue;

      const float ex1 = framesToSeconds(overlapStart) * pixelsPerSecond;
      const float ex2 = framesToSeconds(overlapEnd) * pixelsPerSecond;
      const float ew = std::max(1.0f, ex2 - ex1);

      if (ev.isRest)
      {
        ++restCount;
        // Red: rest segments placed on nearby note lane (not at top).
        float anchorMidi = 60.0f;
        bool foundAnchor = false;
        for (int k = static_cast<int>(i) - 1; k >= 0; --k)
        {
          if (!chunk.events[static_cast<size_t>(k)].isRest)
          {
            anchorMidi = chunk.events[static_cast<size_t>(k)].midiNote;
            foundAnchor = true;
            break;
          }
        }
        if (!foundAnchor)
        {
          for (size_t k = i + 1; k < chunk.events.size(); ++k)
          {
            if (!chunk.events[k].isRest)
            {
              anchorMidi = chunk.events[k].midiNote;
              foundAnchor = true;
              break;
            }
          }
        }
        anchorMidi = juce::jlimit(static_cast<float>(MIN_MIDI_NOTE),
                                  static_cast<float>(MAX_MIDI_NOTE),
                                  anchorMidi);
        const float yCenter =
            midiToY(anchorMidi) + pixelsPerSemitone * 0.5f;
        const float restBandHeight = std::max(6.0f, pixelsPerSemitone * 0.62f);
        const float restBandTop = yCenter - restBandHeight * 0.5f;
        g.setColour(juce::Colours::red.withAlpha(0.55f));
        g.fillRect(ex1, restBandTop, ew, restBandHeight);
        g.setColour(juce::Colours::red.withAlpha(0.95f));
        g.drawVerticalLine(static_cast<int>(ex1), restBandTop,
                           restBandTop + restBandHeight);

        if (ew > 40.0f)
        {
          juce::String restTag = "rest";
          if (i == 0)
            restTag = "pre-rest";
          else if (i + 1 == chunk.events.size())
            restTag = "post-rest";
          g.setColour(juce::Colours::white.withAlpha(0.95f));
          g.drawFittedText(restTag + " d:" + juce::String(overlapEnd - overlapStart),
                           static_cast<int>(ex1) + 2,
                           static_cast<int>(restBandTop),
                           static_cast<int>(ew) - 3,
                           static_cast<int>(restBandHeight),
                           juce::Justification::centredLeft, 1, 0.85f);
        }
        else if (ew > 12.0f)
        {
          g.setColour(juce::Colours::white.withAlpha(0.95f));
          g.drawFittedText("R", static_cast<int>(ex1) + 1,
                           static_cast<int>(restBandTop),
                           static_cast<int>(ew) - 1,
                           static_cast<int>(restBandHeight),
                           juce::Justification::centredLeft, 1, 1.0f);
        }
        continue;
      }

      ++noteCount;

      // Black: midi segments (placed on their pitch row).
      const float noteMidi = juce::jlimit(static_cast<float>(MIN_MIDI_NOTE),
                                          static_cast<float>(MAX_MIDI_NOTE),
                                          ev.midiNote);
      const float yCenter = midiToY(noteMidi) + pixelsPerSemitone * 0.5f;
      const float h = std::max(6.0f, pixelsPerSemitone * 0.72f);
      const float ny = yCenter - h * 0.5f;
      g.setColour(juce::Colours::black.withAlpha(0.84f));
      g.fillRoundedRectangle(ex1, ny, ew, h, 2.0f);

      if (ew > 60.0f && eventLabelsInChunk < 80)
      {
        const juce::String noteLabel =
            "ev#" + juce::String(static_cast<int>(i)) + " m:" +
            juce::String(ev.midiNote, 2) + " f:" + juce::String(overlapStart) +
            "-" + juce::String(overlapEnd) + " d:" +
            juce::String(overlapEnd - overlapStart) + " att:" +
            juce::String(ev.attachedStartFrame) + " durS:" +
            juce::String(ev.durationSeconds, 3);
        g.setColour(juce::Colours::white.withAlpha(0.95f));
        g.drawFittedText(noteLabel, static_cast<int>(ex1) + 3,
                         static_cast<int>(ny) - 15,
                         static_cast<int>(std::min(320.0f, ew)), 13,
                         juce::Justification::centredLeft, 1, 0.70f);
        ++eventLabelsInChunk;
      }
      else if (ew > 22.0f)
      {
        g.setColour(juce::Colours::white.withAlpha(0.95f));
        g.drawFittedText("m:" + juce::String(ev.midiNote, 1),
                         static_cast<int>(ex1) + 2, static_cast<int>(ny),
                         static_cast<int>(ew) - 3, static_cast<int>(h),
                         juce::Justification::centredLeft, 1, 0.9f);
      }
      else if (ew > 8.0f)
      {
        g.setColour(juce::Colours::white.withAlpha(0.95f));
        g.drawVerticalLine(static_cast<int>(ex1 + 0.5f), ny, ny + h);
      }
    }

    const juce::String label =
        "S" + juce::String(chunk.chunkIndex) + " f:" +
        juce::String(startFrame) + "-" + juce::String(endFrame) + " len:" +
        juce::String(endFrame - startFrame) + "f/" +
        juce::String(chunkSeconds, 2) + "s n:" + juce::String(noteCount) +
        " r:" + juce::String(restCount) + " ev:" +
        juce::String(static_cast<int>(chunk.events.size())) + " rstTh:" +
        juce::String(chunk.shortRestThreshold);

    const int textX = static_cast<int>(x1 + 3.0f);
    const int textY = 16;
    const int textWidth = std::max(40, static_cast<int>(width - 6.0f));
    const int textHeight = 14;

    g.setColour(juce::Colours::black.withAlpha(0.55f));
    g.fillRect(static_cast<float>(textX), static_cast<float>(textY),
               static_cast<float>(textWidth), static_cast<float>(textHeight));
    g.setColour(juce::Colours::white.withAlpha(0.96f));
    g.drawFittedText(label, textX + 2, textY, textWidth - 4, textHeight,
                     juce::Justification::centredLeft, 1, 0.8f);

    ++chunksDrawn;
    if (chunksDrawn >= maxChunks)
      break;
  }
}

void PianoRollComponent::drawTimeline(juce::Graphics &g)
{
  TimelineRenderer::TimelineParams params;
  params.displayMode = timelineDisplayMode;
  params.beatNumerator = timelineBeatNumerator;
  params.beatSeconds = getTimelineBeatSeconds();
  params.barSeconds = getTimelineBarSeconds();
  params.componentWidth = getWidth();
  timelineRenderer->drawTimeline(g, params);
}

void PianoRollComponent::drawLoopTimeline(juce::Graphics &g)
{
  TimelineRenderer::LoopParams params;
  params.displayMode = timelineDisplayMode;
  params.beatNumerator = timelineBeatNumerator;
  params.beatSeconds = getTimelineBeatSeconds();
  params.barSeconds = getTimelineBarSeconds();
  params.componentWidth = getWidth();
  params.loopStartSeconds = 0.0;
  params.loopEndSeconds = 0.0;
  params.loopEnabled = false;
  // Match prior behaviour: if there's no project, draw only the empty gutter.
  if (project)
  {
    if (loopDragHandler_ && loopDragHandler_->isDragging())
    {
      params.loopStartSeconds = loopDragHandler_->getDragStartSeconds();
      params.loopEndSeconds = loopDragHandler_->getDragEndSeconds();
      params.loopEnabled = true;
    }
    else
    {
      const auto &loopRange = project->getLoopRange();
      params.loopStartSeconds = loopRange.startSeconds;
      params.loopEndSeconds = loopRange.endSeconds;
      params.loopEnabled = loopRange.enabled;
    }
  }
  timelineRenderer->drawLoopTimeline(g, params);
}

void PianoRollComponent::drawNotes(juce::Graphics &g, NoteRenderPass pass)
{
  auto rendererPass = NoteRenderer::Pass::Overlay;
  if (pass == NoteRenderPass::Body)
    rendererPass = NoteRenderer::Pass::Body;
  else if (pass == NoteRenderPass::HoverShadow)
    rendererPass = NoteRenderer::Pass::HoverShadow;
  else if (pass == NoteRenderPass::HoveredBody)
    rendererPass = NoteRenderer::Pass::HoveredBody;

  const bool splitModeActive = editMode == EditMode::Split;
  noteRenderer->setHoveredNote(hoveredNote);
  noteRenderer->setShowNoteFramesDebug(showNoteFramesDebug);
  noteRenderer->setPreviewPlaybackState(previewPlaybackActive,
                                        previewPlaybackStartFrame,
                                        previewPlaybackEndFrame,
                                        previewPlaybackCurrentTime);
  noteRenderer->draw(g, rendererPass, splitModeActive, getWidth());
}

void PianoRollComponent::drawPitchCurves(juce::Graphics &g)
{
  PitchCurveRenderer::Params params;
  params.showDeltaPitch = showDeltaPitch;
  params.showBasePitch = showBasePitch;
  params.showUvInterpolationDebug = showUvInterpolationDebug;
  params.showActualF0Debug = showActualF0Debug;
  params.showCleanedF0Debug = showCleanedF0Debug;
  params.showVocoderF0Debug = showVocoderF0Debug;
  params.hidePitchCurves = false;
  params.componentWidth = getWidth();

  if (editMode == EditMode::PitchDrawing && pitchDrawingHandler_ &&
      pitchDrawingHandler_->hasAnchors())
  {
    auto oldParams = params;
    oldParams.showDeltaPitch = true;
    oldParams.showBasePitch = false;
    oldParams.showUvInterpolationDebug = false;
    oldParams.showActualF0Debug = false;
    oldParams.showCleanedF0Debug = false;
    oldParams.showVocoderF0Debug = false;
    oldParams.pitchCurveAlpha = 0.24f;
    oldParams.midiCurveOverride = &pitchDrawingHandler_->getOriginalMidiCurve();
    pitchCurveRenderer->draw(g, oldParams);

    params.showDeltaPitch = true;
    params.pitchCurveAlpha = 1.0f;
    params.midiCurveOverride = &pitchDrawingHandler_->getPreviewMidiCurve();
    // Keep the line being placed whole: within the drawn stretch,
    // breath/sibilance frames are dashed now and left out once the drawing
    // is applied. The rest of the curve leaves them out as usual.
    const auto drawnFrames = pitchDrawingHandler_->getDrawnFrameRange();
    params.dashNoiseFirstFrame = drawnFrames.first;
    params.dashNoiseLastFrame = drawnFrames.second;
  }
  pitchCurveRenderer->draw(g, params);
}

void PianoRollComponent::drawPianoKeys(juce::Graphics &g)
{
  ScaleMode activeScaleMode = ScaleMode::Chromatic;
  if (snapToSemitoneDrag && dragSnapMode == DragSnapMode::Scale)
  {
    const ScaleMode preferredMode =
        project != nullptr ? project->getPreferredScaleMode() : ScaleMode::Major;
    activeScaleMode = previewScaleMode.value_or(preferredMode);
  }
  const int activeScaleRootNote = previewScaleRootNote.value_or(selectedScaleRootNote);
  const int horizontalScrollBarSize =
      showHorizontalScrollBar ? APP_SCROLLBAR_THICKNESS : 0;
  pianoKeysRenderer->draw(g, getHeight(), horizontalScrollBarSize,
                          activeScaleMode, activeScaleRootNote,
                          ScaleUtils::getReferenceOffsetSemitones(
                              pitchReferenceHz));
}

float PianoRollComponent::midiToY(float midiNote) const
{
  return (MAX_MIDI_NOTE - midiNote) * pixelsPerSemitone;
}

float PianoRollComponent::yToMidi(float y) const
{
  return MAX_MIDI_NOTE - y / pixelsPerSemitone;
}

float PianoRollComponent::timeToX(double time) const
{
  return static_cast<float>(time * pixelsPerSecond);
}

double PianoRollComponent::xToTime(float x) const
{
  return x / pixelsPerSecond;
}

double PianoRollComponent::getTimelineQuarterNoteSeconds() const
{
  const double bpm = juce::jlimit(20.0, 300.0, timelineTempoBpm);
  return bpm > 0.0 ? 60.0 / bpm : (60.0 / 120.0);
}

double PianoRollComponent::getTimelineBeatSeconds() const
{
  const int denominator = normalizeTimelineBeatDenominator(timelineBeatDenominator);
  return getTimelineQuarterNoteSeconds() * (4.0 / static_cast<double>(denominator));
}

double PianoRollComponent::getTimelineBarSeconds() const
{
  const int numerator = juce::jmax(1, timelineBeatNumerator);
  return getTimelineBeatSeconds() * static_cast<double>(numerator);
}

double PianoRollComponent::getTimelineGridSeconds() const
{
  const double quarterNotes = gridDivisionToQuarterNotes(timelineGridDivision);
  return getTimelineQuarterNoteSeconds() * quarterNotes;
}

double PianoRollComponent::getGridQuarterNotes() const
{
  return gridDivisionToQuarterNotes(timelineGridDivision);
}

void PianoRollComponent::setQuantizeReferences(std::vector<QuantizeReference> references)
{
  quantizeReferences = std::move(references);
  quantizeHits.assign(quantizeReferences.size(), {});
}

std::function<double(double)> PianoRollComponent::toTimeGrid(const TimeGrid &grid) const
{
  if (grid.track >= 0 && grid.track < static_cast<int>(quantizeReferences.size()))
  {
    auto &hits = quantizeHits[static_cast<size_t>(grid.track)];
    if (!hits)
      hits = std::make_shared<const std::vector<double>>(quantizeReferences[static_cast<size_t>(grid.track)].hits());
    return [hits = hits](double t) { return TimeGrid::nearestHit(*hits, t); };
  }
  const double interval = getTimelineQuarterNoteSeconds() * grid.quarterNotes;
  return [this, interval](double t) { return coordMapper->snapProjectTimeToTimelineGrid(t, interval); };
}

std::vector<NoteTimingState> PianoRollComponent::quantizedTiming(float amount, const TimeGrid &grid) const
{
  std::vector<NoteTimingState> states;
  if (project == nullptr || coordMapper == nullptr)
    return states;
  std::vector<Note *> notes;
  bool selected = false;
  for (auto &note : project->getNotes())
    if (!note.isRest())
    {
      notes.push_back(&note);
      selected = selected || note.isSelected();
    }
  std::stable_sort(notes.begin(), notes.end(),
                   [](const Note *a, const Note *b) { return a->getStartFrame() < b->getStartFrame(); });
  std::vector<double> starts;
  std::vector<CorrectionMacros::Span> spans;
  for (const auto *note : notes)
  {
    CorrectionMacros::Span span{note->getStartFrame(), note->getEndFrame(), !selected || note->isSelected(), 0, 0};
    const auto region = timingRegions::getSourceRegion(*project, *note);
    if (timingRegions::isFirstNote(*project, *note))
      span.lead = std::max(0, note->getSrcStartFrame() - region.start);
    if (timingRegions::isLastNote(*project, *note))
      span.tail = std::max(0, region.end - note->getSrcEndFrame());
    spans.push_back(span);
    starts.push_back(framesToSeconds(note->getStartFrame()));
  }
  auto move = CorrectionMacros::quantizeStarts(starts, toTimeGrid(grid), amount / 100.0, 0.0);
  for (auto &m : move)
    m = m * SAMPLE_RATE / HOP_SIZE;
  const auto placed = CorrectionMacros::quantizeSpans(spans, move, project->getAudioData().getNumFrames());
  for (size_t i = 0; i < notes.size(); ++i)
    states.push_back({notes[i], placed[i].start, placed[i].end});
  return states;
}

void PianoRollComponent::previewTimeQuantize(float amount, const TimeGrid &grid)
{
  if (project == nullptr)
    return;
  if (isPolyphonicActive())
    polyphonicLayer->previewTimeQuantize(amount, toTimeGrid(grid));
  else
    for (const auto &state : quantizedTiming(amount, grid))
    {
      state.note->setTimingPreviewStartFrame(static_cast<float>(state.startFrame));
      state.note->setTimingPreviewEndFrame(static_cast<float>(state.endFrame));
    }
  repaint();
}

void PianoRollComponent::finishTimeQuantize(bool accepted, float amount, const TimeGrid &grid)
{
  if (project == nullptr)
    return;
  if (isPolyphonicActive())
  {
    polyphonicLayer->endPreview();
    if (accepted && amount > 0.0f)
      polyphonicLayer->commitTimeQuantize(amount, toTimeGrid(grid));
    repaint();
    return;
  }
  for (auto &note : project->getNotes())
    note.clearTimingPreview();
  if (accepted && amount > 0.0f)
  {
    const auto after = quantizedTiming(amount, grid);
    std::vector<NoteTimingState> before;
    bool changed = false;
    for (const auto &state : after)
    {
      before.push_back(NoteTimingState::capture(*state.note));
      changed = changed || before.back().startFrame != state.startFrame || before.back().endFrame != state.endFrame;
    }
    if (changed)
    {
      applyNoteTimingStates(*project, after);
      invalidateBasePitchCache();
      if (undoManager)
        undoManager->addAction(std::make_unique<TimingAction>(*project, before, after, "Quantize Time"));
      if (onPitchEditFinished)
        onPitchEditFinished();
    }
  }
  repaint();
}

NoteShape PianoRollComponent::getSelectedShape() const
{
  if (project == nullptr)
    return {};
  if (isPolyphonicActive())
    return polyphonicLayer->getSelectionShape();
  const auto notes = collectPitchMacroNotes(*project, false, {});
  return notes.empty() ? NoteShape{} : notes.front()->getShape();
}

void PianoRollComponent::previewShape(const NoteShape &shape)
{
  if (project != nullptr && isPolyphonicActive())
    polyphonicLayer->previewShape(shape);
  repaint();
}

void PianoRollComponent::finishShape(bool accepted, const NoteShape &shape)
{
  if (project == nullptr)
    return;
  if (isPolyphonicActive())
  {
    polyphonicLayer->endPreview();
    if (accepted)
      polyphonicLayer->commitShape(shape);
    repaint();
    return;
  }
  const auto notes = collectPitchMacroNotes(*project, false, {});
  if (!accepted || notes.empty())
    return;
  std::vector<float> volumes, balances;
  std::vector<NoteShape> was, is(notes.size(), shape);
  for (const auto *note : notes)
  {
    volumes.push_back(note->getVolumeDb());
    balances.push_back(note->getSibilantBalance());
    was.push_back(note->getShape());
  }
  if (was != is)
    applyAction(gainedit::noteGains(*project, notes, volumes, volumes, balances, balances,
                                           pitchToolController->onAmplitudeEdited, "Note Fades", was, is));
}

std::vector<float> PianoRollComponent::leveledVolumes(float quietUp, float loudDown) const
{
  const auto &audio = project->getAudioData().originalWaveform;
  std::vector<float> levels;
  for (size_t i = 0; i < levelingNotes.size(); ++i)
  {
    const int from = juce::jlimit(0, audio.getNumSamples(), levelingNotes[i]->getSrcStartFrame() * HOP_SIZE);
    const int to = juce::jlimit(from, audio.getNumSamples(), levelingNotes[i]->getSrcEndFrame() * HOP_SIZE);
    const float rms = to > from && audio.getNumChannels() > 0 ? audio.getRMSLevel(0, from, to - from) : 0.0f;
    levels.push_back(juce::Decibels::gainToDecibels(rms, -80.0f) + levelingVolumes[i]);
  }
  auto volumes = CorrectionMacros::levelChanges(levels, quietUp / 100.0f, loudDown / 100.0f);
  for (size_t i = 0; i < volumes.size(); ++i)
    volumes[i] = juce::jlimit(-24.0f, 12.0f, levelingVolumes[i] + volumes[i]);
  return volumes;
}

void PianoRollComponent::previewLeveling(float quietUp, float loudDown)
{
  if (project == nullptr)
    return;
  if (isPolyphonicActive())
  {
    polyphonicLayer->previewLeveling(quietUp, loudDown);
    repaint();
    return;
  }
  if (levelingNotes.empty())
  {
    levelingNotes = collectPitchMacroNotes(*project, false, {});
    levelingVolumes.clear();
    for (const auto *note : levelingNotes)
      levelingVolumes.push_back(note->getVolumeDb());
  }
  const auto volumes = leveledVolumes(quietUp, loudDown);
  for (size_t i = 0; i < levelingNotes.size(); ++i)
    levelingNotes[i]->setVolumeDb(volumes[i]);
  repaint();
}

void PianoRollComponent::finishLeveling(bool accepted, float quietUp, float loudDown)
{
  if (project == nullptr)
    return;
  if (isPolyphonicActive())
  {
    polyphonicLayer->endPreview();
    if (accepted && (quietUp > 0.0f || loudDown > 0.0f))
      polyphonicLayer->commitLeveling(quietUp, loudDown);
    repaint();
    return;
  }
  if (!levelingNotes.empty())
  {
    const auto after = leveledVolumes(quietUp, loudDown);
    for (size_t i = 0; i < levelingNotes.size(); ++i)
      levelingNotes[i]->setVolumeDb(levelingVolumes[i]);
    if (accepted && after != levelingVolumes)
    {
      std::vector<float> balances;
      for (const auto *note : levelingNotes)
        balances.push_back(note->getSibilantBalance());
      applyAction(gainedit::noteGains(*project, levelingNotes, levelingVolumes, after, balances, balances,
                                             pitchToolController->onAmplitudeEdited, "Level Notes"));
    }
  }
  levelingNotes.clear();
  levelingVolumes.clear();
  repaint();
}

bool PianoRollComponent::canSnapTimeToTimelineGrid() const
{
  // Time mode has no grid, so nothing snaps there (Alt included).
  return timelineDisplayMode == TimelineDisplayMode::Beats &&
         getTimelineGridSeconds() > 1.0e-6;
}

bool PianoRollComponent::shouldSnapTimeDrag(const juce::ModifierKeys &mods) const
{
  return canSnapTimeToTimelineGrid() && timelineDragSnap != mods.isAltDown();
}

double PianoRollComponent::snapDragTime(double timeSeconds,
                                        const juce::ModifierKeys &mods) const
{
  if (!shouldSnapTimeDrag(mods))
    return timeSeconds;
  return coordMapper->snapProjectTimeToTimelineGrid(timeSeconds,
                                                    getTimelineGridSeconds());
}

double PianoRollComponent::snapTimeToTimelineGrid(
    double timeSeconds, const juce::ModifierKeys &mods) const
{
  return std::max(getTimelineStart(), snapDragTime(timeSeconds, mods));
}

bool PianoRollComponent::altControlsDragSnap(float worldX, float worldY)
{
  if (isPolyphonicActive())
    return polyphonicLayer->noteAt(worldX, worldY) != -1 ||
           polyphonicLayer->isOverStretchEdge(worldX, worldY);
  if (editMode == EditMode::Select)
    return findNoteAt(worldX, worldY) != nullptr;
  if (editMode == EditMode::Timing && timingHandler_)
    return timingHandler_->isOverBoundary(worldX, worldY);
  return false;
}

bool PianoRollComponent::altPansCanvas() const
{
  return hoveredNote == nullptr && !hasMultiSelectableSelection();
}

void PianoRollComponent::updateTiltHandleSwap(bool altDown, float worldX,
                                              float worldY)
{
  if (!pitchToolHandles || isMouseButtonDown())
    return;

  const bool showTilt = altDown && editMode == EditMode::Select &&
                        !pitchToolHandles->isEmpty();
  if (showTilt == pitchToolHandles->isShowingTilt())
    return;

  pitchToolHandles->setShowTilt(showTilt);
  updatePitchToolHandlesFromSelection();
  hoveredPitchToolHandle = pitchToolHandles->hitTest(worldX, worldY);
  pitchToolHandles->setHoveredHandleIndex(hoveredPitchToolHandle);
  repaint();
}

bool PianoRollComponent::isCanvasPoint(const juce::MouseEvent &e) const
{
  return e.x >= pianoKeysWidth && e.y >= getHeaderHeight() &&
         e.x < pianoKeysWidth + getVisibleContentWidth() &&
         e.y < getHeaderHeight() + getVisibleContentHeight();
}

bool PianoRollComponent::hasMultiSelectableSelection() const
{
  if (isPolyphonicActive())
    return !polyphonicLayer->getSelection().empty();
  if (editMode != EditMode::Select)
    return false;
  if (project)
    for (const auto &note : project->getNotes())
      if (note.isSelected())
        return true;
  if (trackViewMode && getTrackEditTargets)
    for (const auto &target : getTrackEditTargets())
      if (target.project && (!target.isValid || target.isValid()))
        for (const auto &note : target.project->getNotes())
          if (note.isSelected())
            return true;
  return false;
}

bool PianoRollComponent::isZoomModifierDown(const juce::ModifierKeys &mods) const
{
#if JUCE_MAC
  const bool down = mods.isCommandDown();
#else
  const bool down = mods.isCtrlDown();
#endif
  // With notes already selected, Cmd/Ctrl adds to (or removes from) the
  // selection instead of zooming.
  return down && !hasMultiSelectableSelection();
}

bool PianoRollComponent::isModifierZoomDrag(const juce::MouseEvent &e) const
{
  return isZoomModifierDown(e.mods);
}

void PianoRollComponent::applyModifierZoomDrag(const juce::MouseEvent &e)
{
  const float deltaX = e.position.x - modifierZoomLastPosition.x;
  const float deltaY = modifierZoomLastPosition.y - e.position.y;
  modifierZoomLastPosition = e.position;

  if (std::abs(deltaX) < 0.01f && std::abs(deltaY) < 0.01f)
    return;

  const float mouseX = static_cast<float>(e.x - pianoKeysWidth);
  const float mouseY = static_cast<float>(e.y - getHeaderHeight());

  if (std::abs(deltaX) >= 0.01f)
  {
    const float zoomFactorX = std::pow(1.0065f, deltaX);
    const double timeAtMouse = xToTime(mouseX + static_cast<float>(scrollX));
    const int visibleWidth = getVisibleContentWidth();
    const double totalTime = getTimelineLength();
    const float minPpsX =
        (visibleWidth > 0 && totalTime > 0.0)
            ? std::max(MIN_PIXELS_PER_SECOND,
                       static_cast<float>(visibleWidth / totalTime))
            : MIN_PIXELS_PER_SECOND;
    const float newPpsX = juce::jlimit(minPpsX, MAX_PIXELS_PER_SECOND,
                                       pixelsPerSecond * zoomFactorX);

    pixelsPerSecond = newPpsX;
    coordMapper->setPixelsPerSecond(newPpsX);

    const float newMouseX = static_cast<float>(timeAtMouse * newPpsX);
    scrollX = clampScrollX(static_cast<double>(newMouseX - mouseX));
    coordMapper->setScrollX(scrollX);
  }

  if (std::abs(deltaY) >= 0.01f)
  {
    const float zoomFactorY = std::pow(1.0065f, deltaY);
    setPixelsPerSemitone(pixelsPerSemitone * zoomFactorY, mouseY);
  }

  updateScrollBars();
  repaint();

  if (std::abs(deltaX) >= 0.01f && onZoomChanged)
    onZoomChanged(pixelsPerSecond);
}

bool PianoRollComponent::isModifierPanDrag(const juce::MouseEvent &e) const
{
  return e.mods.isAltDown();
}

void PianoRollComponent::applyModifierPanDrag(const juce::MouseEvent &e)
{
  const float deltaX = e.position.x - modifierPanLastPosition.x;
  const float deltaY = e.position.y - modifierPanLastPosition.y;
  modifierPanLastPosition = e.position;

  if (std::abs(deltaX) < 0.01f && std::abs(deltaY) < 0.01f)
    return;

  const double previousScrollX = scrollX;
  setScrollX(scrollX - static_cast<double>(deltaX));
  setScrollY(scrollY - static_cast<double>(deltaY));

  if (std::abs(scrollX - previousScrollX) >= 0.01 && onScrollChanged)
    onScrollChanged(scrollX);
}

std::vector<juce::Rectangle<float>> PianoRollComponent::trackNoteBounds(const Note& note, const Project& owner) const
{
  std::vector<juce::Rectangle<float>> result;
  if (!regionPreviews) return result;
  for (const auto& region : *regionPreviews) {
    if (region.pinned || region.sourceProject != &owner) continue;
    const double offset = region.projectHostOffsetSeconds - framesToSeconds(region.sourceFirstFrame);
    const double start = framesToSeconds(note.getVisualStartFrame()) + offset;
    const double end = framesToSeconds(note.getVisualEndFrame()) + offset;
    if (end <= region.startSeconds || start >= region.endSeconds) continue;
    const float left = pianoKeysWidth + timeToX(timelineToProject(std::max(start, region.startSeconds))) - scrollX;
    const float right = pianoKeysWidth + timeToX(timelineToProject(std::min(end, region.endSeconds))) - scrollX;
    const float y = getHeaderHeight() + coordMapper->midiToY(note.getAdjustedMidiNote()) - scrollY;
    result.emplace_back(left, y, std::max(4.0f, right - left), pixelsPerSemitone);
  }
  return result;
}

void PianoRollComponent::syncTrackPreviewSelection()
{
  if (regionPreviews)
    for (const auto& region : *regionPreviews) {
      if (region.active || region.pinned || !region.project || !region.sourceProject) continue;
      auto target = std::find_if(trackGestureTargets.begin(), trackGestureTargets.end(),
          [&](const auto& item) { return item.project == region.sourceProject; });
      if (target == trackGestureTargets.end() || (target->isValid && !target->isValid())) continue;
      for (auto& copy : region.project->getNotes())
        for (const auto& note : target->project->getNotes())
          if (note.getStartFrame() == copy.getStartFrame() + region.sourceFirstFrame &&
              note.getEndFrame() == copy.getEndFrame() + region.sourceFirstFrame) {
            copy.setSelected(note.isSelected());
            break;
          }
    }
  inactiveLayer = {};
  repaint();
}

bool PianoRollComponent::beginTrackGesture(const juce::MouseEvent& e)
{
  if (!trackViewMode || editMode != EditMode::Select || !getTrackEditTargets ||
      !e.mods.isLeftButtonDown() || !isCanvasPoint(e)) return false;
  trackGestureTargets = getTrackEditTargets();
  if (trackGestureTargets.empty()) return false;
  const float worldX = e.x - pianoKeysWidth + scrollX;
  const float worldY = e.y - getHeaderHeight() + scrollY;
  if ((hoveredNote && pitchToolHandles && pitchToolHandles->containsLayoutPoint(worldX, worldY)) ||
      findPreviewButtonNoteAt(worldX, worldY)) return false;
  Note* hit = nullptr;
  std::vector<Project*> selectedOwners;
  trackGestureNotes.clear();
  for (auto& target : trackGestureTargets) {
    for (auto* note : collectPitchMacroNotes(*target.project, true, target.frames)) {
      for (const auto& bounds : trackNoteBounds(*note, *target.project))
        if (bounds.contains(e.position)) hit = note;
      if (note->isSelected()) {
        trackGestureNotes.push_back({note, target.project, note->getMidiNote(), note->getMidiNote()});
        if (std::find(selectedOwners.begin(), selectedOwners.end(), target.project) == selectedOwners.end())
          selectedOwners.push_back(target.project);
      }
    }
  }
  const bool additive = e.mods.isCommandDown() || e.mods.isCtrlDown() || e.mods.isShiftDown();
  if (hit && additive) {
    hit->setSelected(!hit->isSelected());
    syncTrackPreviewSelection();
    trackGestureNotes.clear();
  } else if (hit && hit->isSelected() && selectedOwners.size() > 1) {
    std::vector<Note*> activeNotes;
    for (const auto& item : trackGestureNotes)
      if (item.owner == project) activeNotes.push_back(item.note);
    beginMacroCurvePreview(activeNotes);
    beginInactiveMacroPreview(trackGestureTargets);
  } else if (!hit) {
    trackBoxSelecting = true;
    trackBoxInitialSelection.clear();
    if (additive)
      for (const auto& item : trackGestureNotes) trackBoxInitialSelection.push_back(item.note);
    if (!additive)
      for (auto& target : trackGestureTargets)
        for (auto& note : target.project->getNotes()) note.setSelected(false);
    trackGestureNotes.clear();
    syncTrackPreviewSelection();
  } else {
    if (!hit->isSelected())
      for (auto& target : trackGestureTargets)
        for (auto& note : target.project->getNotes()) note.setSelected(false);
    syncTrackPreviewSelection();
    return false;
  }
  trackGestureActive = true;
  trackGestureStart = trackGestureEnd = e.position;
  return true;
}

void PianoRollComponent::updateTrackGesture(const juce::MouseEvent& e)
{
  trackGestureEnd = e.position;
  if (trackBoxSelecting) {
    const auto rect = juce::Rectangle<float>(trackGestureStart, trackGestureEnd);
    for (auto& target : trackGestureTargets) {
      if (target.isValid && !target.isValid()) continue;
      for (auto* note : collectPitchMacroNotes(*target.project, true, target.frames)) {
        bool selected = std::find(trackBoxInitialSelection.begin(), trackBoxInitialSelection.end(), note)
                        != trackBoxInitialSelection.end();
        for (const auto& bounds : trackNoteBounds(*note, *target.project))
          selected |= rect.intersects(bounds);
        note->setSelected(selected);
      }
    }
    syncTrackPreviewSelection();
  } else {
    float delta = (trackGestureStart.y - e.position.y) / pixelsPerSemitone;
    if (snapToSemitoneDrag != e.mods.isAltDown()) delta = std::round(delta);
    for (auto& item : trackGestureNotes) {
      auto target = std::find_if(trackGestureTargets.begin(), trackGestureTargets.end(),
          [&](const auto& target) { return target.project == item.owner; });
      if (target != trackGestureTargets.end() && (!target->isValid || target->isValid()))
        item.note->setMidiNote(item.midi + delta);
    }
    repaint();
  }
}

void PianoRollComponent::finishTrackGesture()
{
  trackGestureActive = false;
  trackBoxSelecting = false;
  endMacroCurvePreview();
  auto notes = trackGestureNotes;
  auto targets = trackGestureTargets;
  notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const auto& item) {
    auto target = std::find_if(targets.begin(), targets.end(), [&](const auto& target)
        { return target.project == item.owner; });
    return target == targets.end() || (target->isValid && !target->isValid());
  }), notes.end());
  for (auto& item : notes) item.finalMidi = item.note->getMidiNote();
  if (std::none_of(notes.begin(), notes.end(), [](const auto& item) {
      return std::abs(item.finalMidi - item.midi) > 0.0001f; })) { repaint(); return; }
  // The undo step keeps its notes by id; see NoteRef.
  struct DraggedNote {
    NoteRef note;
    Project* owner;
    float midi, finalMidi;
  };
  std::vector<DraggedNote> dragged;
  for (const auto& item : notes)
    dragged.push_back({item.note, item.owner, item.midi, item.finalMidi});
  auto safe = juce::Component::SafePointer<PianoRollComponent>(this);
  auto apply = [safe, dragged, targets](bool redo) {
    if (!safe) return;
    for (const auto& target : targets) {
      if (target.isValid && !target.isValid()) continue;
      int first = std::numeric_limits<int>::max(), last = -1;
      for (const auto& item : dragged) {
        if (item.owner != target.project) continue;
        auto* note = item.note.get(*target.project);
        if (note == nullptr) continue;
        note->setMidiNote(redo ? item.finalMidi : item.midi);
        note->markDirty(); note->markSynthDirty();
        first = std::min(first, note->getStartFrame());
        last = std::max(last, note->getEndFrame());
      }
      if (last < first) continue;
      PitchCurveProcessor::rebuildBaseFromNotes(*target.project);
      target.project->markNoteEditDirtyRange(first, last);
      target.project->setModified(true);
      if (target.project == safe->project) {
        if (safe->onPitchEdited) safe->onPitchEdited();
        if (safe->onPitchEditFinished) safe->onPitchEditFinished();
      } else if (target.onChanged) target.onChanged(true);
    }
    safe->invalidateBasePitchCache(); safe->repaint();
  };
  class TrackDragAction final : public UndoableAction {
  public:
    explicit TrackDragAction(std::function<void(bool)> apply) : apply(std::move(apply)) {}
    void undo() override { apply(false); }
    void redo() override { apply(true); }
    juce::String getName() const override { return "Drag Track Notes"; }
    bool ownsProjectContext() const override { return true; }
    bool requiresAudioResynthesis() const override { return false; }
  private: std::function<void(bool)> apply;
  };
  apply(true);
  if (undoManager) undoManager->addAction(std::make_unique<TrackDragAction>(apply));
}

void PianoRollComponent::mouseDown(const juce::MouseEvent &e)
{
  flushPendingAccessibilityCommit();
  swallowGestureUntilMouseUp = false;

  if (!project)
  {
    // The active region may still be analysing; the other regions stay
    // clickable so the user can move on to one that is ready.
    if (e.mods.isLeftButtonDown() && isCanvasPoint(e) && onInactiveRegionClicked)
    {
      if (const auto *region = findTrackRegionAtPointer(e.position))
      {
        const juce::String key = region->key;
        swallowGestureUntilMouseUp = true;
        onInactiveRegionClicked(key);
        repaint();
      }
    }
    return;
  }

  float adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
  float adjustedY = e.y - getHeaderHeight() + static_cast<float>(scrollY);

  // A polyphonic take has its own menu: Cut, Copy, Delete, Paste, Select All
  // and Restore Original (#19). A right-click on an unselected note selects
  // it first.
  if (e.mods.isPopupMenu() && isCanvasPoint(e) && isPolyphonicActive())
  {
    showPolyphonicMenu(adjustedX, adjustedY);
    return;
  }

  if (e.mods.isPopupMenu() && isCanvasPoint(e))
  {
    juce::PopupMenu menu;
    menu.setLookAndFeel(&canvasPopupMenu::getLookAndFeel());
    auto choice = std::make_shared<int>(0);
    menu.addCustomItem(1, std::make_unique<canvasPopupMenu::Content>(
        choice, undoManager && undoManager->canUndo() && bool(onUndoRequested),
        undoManager && undoManager->canRedo() && bool(onRedoRequested)));
    juce::Component::SafePointer<PianoRollComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options()
                          .withTargetScreenArea(canvasPopupMenu::Content::getTargetArea(
                              e.getScreenPosition()))
                          .withDeletionCheck(*this),
                      [safeThis, choice](int result)
    {
      if (safeThis == nullptr)
        return;
      if (!safeThis->project || result == 0)
      {
        AccessibilityUI::restoreAccessibilityFocusAfterPopup(
            *safeThis, result == 0 ? TR("dialog.cancel") : juce::String{});
        return;
      }
      if (*choice == 1)
      {
        safeThis->project->selectAllNotes();
        safeThis->updatePitchToolHandlesFromSelection();
        safeThis->updatePreviewButtonBounds();
        safeThis->repaint();
      }
      else if (*choice == 6 && safeThis->onUndoRequested)
        safeThis->onUndoRequested();
      else if (*choice == 7 && safeThis->onRedoRequested)
        safeThis->onRedoRequested();
      else if (*choice >= 2 && *choice <= 5)
      {
        const EditMode modes[] = { EditMode::Select, EditMode::Split,
                                   EditMode::PitchDrawing, EditMode::Timing };
        const auto mode = modes[*choice - 2];
        if (safeThis->onEditModeRequested)
          safeThis->onEditModeRequested(mode);
        else
          safeThis->setEditMode(mode);
      }
      if (safeThis != nullptr)
        AccessibilityUI::restoreAccessibilityFocusAfterPopup(*safeThis);
    });
    return;
  }

  // Middle-button drag is the hand tool when the shortcuts ask for it: the
  // view follows the pointer, over the keys and rulers too.
  if (e.mods.isMiddleButtonDown() &&
      NavigationShortcuts::get().middleDrag ==
          NavigationShortcuts::MiddleDragAction::Pan)
  {
    modifierPanDragActive = true;
    modifierPanLastPosition = e.position;
    setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    return;
  }

  // Middle-mouse scrub: click-and-drag anywhere in the timeline/canvas
  // (ruler or note area) to move the playback cursor, mirroring Reaper's
  // own middle-button scrub. Takes priority over every other gesture so
  // held modifier keys never redirect it into zoom/pan.
  if (e.mods.isMiddleButtonDown() && e.x >= pianoKeysWidth)
  {
    middleButtonScrubActive = true;
    double time = std::max(getTimelineStart(), xToTime(adjustedX));
    setCursorTime(time);
    if (onSeek)
      onSeek(time);
    return;
  }

  // The chord track: a chord's name edits it (and the notes follow), a click
  // elsewhere on a chord splits it, a click where two meet merges them. The
  // host's chord track is only shown: its chords are edited in the host.
  if (coordMapper->isChordLaneVisible() && e.x >= pianoKeysWidth &&
      e.y >= rulerHeight && e.y < getHeaderHeight())
  {
    swallowGestureUntilMouseUp = true;
    if (chordLane->showsHostChords())
      return;
    const double time = xToTime(adjustedX);
    if (e.mods.isPopupMenu())
    {
      if (chordLane->isSegmentedByUser())
      {
        juce::PopupMenu menu;
        menu.setLookAndFeel(&canvasPopupMenu::getLookAndFeel());
        menu.addItem(1, TR("chord_track.detect_again"));
        juce::Component::SafePointer<PianoRollComponent> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withDeletionCheck(*this),
                           [safeThis](int result) {
                             if (safeThis == nullptr)
                               return;
                             if (result == 1)
                               safeThis->setChordSegmentation({}, TR("chord_track.detect_again"));
                             if (safeThis != nullptr)
                               AccessibilityUI::restoreAccessibilityFocusAfterPopup(
                                   *safeThis, result == 0 ? TR("dialog.cancel") : juce::String{});
                           });
      }
      return;
    }
    if (!e.mods.isLeftButtonDown() || polyphonicLayer->isAssignmentMode())
      return;
    const auto hit = chordLaneHit(e.x);
    if (hit.kind == ChordLane::Hit::Kind::StartEdge ||
        hit.kind == ChordLane::Hit::Kind::EndEdge)
    {
      swallowGestureUntilMouseUp = false; // the drag follows
      beginChordEdgeDrag(hit.kind == ChordLane::Hit::Kind::StartEdge, hit.boundarySeconds);
      return;
    }
    if (hit.kind == ChordLane::Hit::Kind::Name)
      showChordEditor(time);
    else if (hit.kind == ChordLane::Hit::Kind::Chord)
      splitChordAt(time);
    else if (hit.kind == ChordLane::Hit::Kind::Boundary)
      mergeChordsAt(hit.boundarySeconds);
    return;
  }

  if (isCanvasPoint(e) && isModifierZoomDrag(e))
  {
    modifierZoomDragActive = true;
    modifierZoomLastPosition = e.position;
    return;
  }

  if (isCanvasPoint(e) && e.mods.isAltDown() && trackViewMode)
  {
    if (const auto* region = findTrackRegionAtPointer(e.position, true)) {
      const double offset = region->projectHostOffsetSeconds - framesToSeconds(region->sourceFirstFrame);
      const auto* boundWindow = findActiveRegionPreview();
      if (onInactiveRegionClicked && (region->sourceProject != project ||
          !juce::approximatelyEqual(offset, projectToTimeline(0.0)) ||
          !boundWindow || boundWindow->key != region->key)) {
        const auto key = region->key;
        onInactiveRegionClicked(key);
        adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
        adjustedY = e.y - getHeaderHeight() + static_cast<float>(scrollY);
      }
    }
  }
  // Alt inverts drag snapping over a note, a note end or a timing boundary.
  // Keep Alt-drag panning available when the gesture begins anywhere else,
  // unless a note is hovered or selected.
  const bool altNoteDrag = altControlsDragSnap(adjustedX, adjustedY) ||
                           !altPansCanvas();
  if (isCanvasPoint(e) && isModifierPanDrag(e) && !altNoteDrag)
  {
    modifierPanDragActive = true;
    modifierPanLastPosition = e.position;
    setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    return;
  }

  // Handle timeline clicks - seek to position
  if (e.y < timelineHeight && e.x >= pianoKeysWidth)
  {
    double time = std::max(getTimelineStart(), xToTime(adjustedX));
    setCursorTime(time);
    if (onSeek)
      onSeek(time);
    return;
  }

  // Clicking a note name auditions its labelled pitch without changing the
  // current edit or transport state.
  if (e.x < pianoKeysWidth && e.y >= rulerHeight &&
      e.y < getHeight() - (showHorizontalScrollBar ? 8 : 0))
  {
    const float referenceOffset =
        ScaleUtils::getReferenceOffsetSemitones(pitchReferenceHz);
    // yToMidi() returns the note at the row's top edge and descends across
    // the row. Ceiling keeps every pixel in this rendered row mapped to its
    // label; rounding would switch to the adjacent note halfway down.
    const int midiNote = static_cast<int>(
        std::ceil(yToMidi(adjustedY) - referenceOffset));
    if (midiNote >= MIN_MIDI_NOTE && midiNote <= MAX_MIDI_NOTE &&
        onPianoKeyAudition)
    {
      pianoKeyAuditionMouseDown = true;
      onPianoKeyAudition(midiNote);
    }
    return;
  }

  // Handle loop timeline drag (always active, priority over edit modes)
  if (loopDragHandler_->mouseDown(e, adjustedX, adjustedY))
    return;

  // Ignore clicks outside main area
  if (e.y < getHeaderHeight() || e.x < pianoKeysWidth)
    return;

  // A polyphonic take: the note layer's own gestures (section 5 of the
  // plan): drag notes, drag their ends, click or band-select.
  if (isPolyphonicActive())
  {
    if (e.mods.isLeftButtonDown())
    {
      grabKeyboardFocus();
      polyphonicLayer->setDragSnap(
          snapToSemitoneDrag, [this](float raw, float anchorMidi) {
            return pitchEditor->getSnappedDragOffset(raw, anchorMidi);
          });
      polyphonicLayer->setTimeSnap(
          [this](double seconds, const juce::ModifierKeys &mods) {
            return snapDragTime(seconds, mods);
          });
      polyphonicLayer->mouseDown(adjustedX, adjustedY, e.mods);
      // Pressing a note (or its end) plays it at once with Live Audition on,
      // before any drag. (Assignment mode reports its own audition.)
      if (polyphonicLayer->isDragging() && !polyphonicLayer->isAssignmentMode() &&
          onPolyphonicDragAudition)
        if (const auto notes = polyphonicLayer->getDraggedNotes(); !notes.empty())
          onPolyphonicDragAudition(notes);
      repaint();
    }
    return;
  }

  if (beginTrackGesture(e)) return;

  // Bind the project owning this pointer hit internally, then deliver the
  // same event to its tool. Routing does not privilege the bound region.
  if (e.mods.isLeftButtonDown() && onInactiveRegionClicked && isCanvasPoint(e))
  {
    const auto* region = findTrackRegionAtPointer(e.position);
    const bool handleHit = hoveredNote && pitchToolHandles &&
        pitchToolHandles->containsLayoutPoint(adjustedX, adjustedY);
    const double regionOffset = region ? region->projectHostOffsetSeconds -
        framesToSeconds(region->sourceFirstFrame) : projectToTimeline(0.0);
    const auto* boundWindow = findActiveRegionPreview();
    if (region && !handleHit && (region->sourceProject != project ||
        !juce::approximatelyEqual(regionOffset, projectToTimeline(0.0)) ||
        !boundWindow || boundWindow->key != region->key))
    {
      const juce::String key = region->key; // previews may be replaced below
      const auto* requestedProject = region->sourceProject;
      const double previousHostScroll = getHostScrollSeconds();
      const double previousScrollY = scrollY;

      onInactiveRegionClicked(key);
      repaint();

      // The new region may belong to another modification (new project) or be
      // a sibling of this one (same project, new window and offset). Either
      // way the host view must not have moved for the click to carry on.
      const bool viewStill =
          std::abs(getHostScrollSeconds() - previousHostScroll) * pixelsPerSecond < 0.5 &&
          juce::approximatelyEqual(scrollY, previousScrollY);
      const bool continuesIntoRegion = project != nullptr && project == requestedProject &&
          viewStill && juce::approximatelyEqual(projectToTimeline(0.0), regionOffset);
      if (!continuesIntoRegion)
      {
        swallowGestureUntilMouseUp = true;
        return;
      }

      // Same screen point, now in the new region's time.
      adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
      adjustedY = e.y - getHeaderHeight() + static_cast<float>(scrollY);
      setHoveredNote(nullptr);
    }
    else if (trackViewMode && project != nullptr && !region && !handleHit)
    {
      // Outside every region in Track mode: the active take's audio there is
      // hidden, so nothing may be edited.
      swallowGestureUntilMouseUp = true;
      return;
    }
  }

  if (editMode == EditMode::Select)
  {
    if (auto *note = findPreviewButtonNoteAt(adjustedX, adjustedY))
    {
      triggerPreviewForNote(*note);
      return;
    }
  }

  // Delegate to current mode handler
  if (currentHandler_)
  {
    currentHandler_->mouseDown(e, adjustedX, adjustedY);
    updatePreviewButtonBounds();
  }
}

void PianoRollComponent::mouseDrag(const juce::MouseEvent &e)
{
  if (trackGestureActive) { updateTrackGesture(e); return; }
  if (chordEdgeDragging) { dragChordEdge(e); return; }
  if (e.mods.isPopupMenu())
    return;
  if (swallowGestureUntilMouseUp)
    return;
  if (middleButtonScrubActive)
  {
    float adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
    double time = std::max(getTimelineStart(), xToTime(adjustedX));
    setCursorTime(time);
    if (onSeek)
      onSeek(time);
    return;
  }

  if (modifierZoomDragActive)
  {
    applyModifierZoomDrag(e);
    return;
  }

  if (modifierPanDragActive)
  {
    applyModifierPanDrag(e);
    return;
  }

  // Throttle repaints during drag to ~60fps max
  juce::int64 now = juce::Time::getMillisecondCounter();
  bool shouldRepaint = (now - lastDragRepaintTime) >= minDragRepaintInterval;
  juce::ignoreUnused(shouldRepaint);

  float adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
  float adjustedY = e.y - getHeaderHeight() + static_cast<float>(scrollY);

  // Loop drag has priority (always active)
  if (loopDragHandler_->mouseDrag(e, adjustedX, adjustedY))
  {
    if (shouldRepaint)
    {
      repaint();
      lastDragRepaintTime = now;
    }
    return;
  }

  if (isPolyphonicActive())
  {
    if (polyphonicLayer->isDragging())
    {
      polyphonicLayer->mouseDrag(adjustedX, adjustedY, e.mods);
      if (shouldRepaint)
      {
        repaint();
        lastDragRepaintTime = now;
      }
    }
    return;
  }

  // Delegate to current mode handler
  if (currentHandler_ && currentHandler_->mouseDrag(e, adjustedX, adjustedY))
  {
    updatePreviewButtonBounds();
    if (shouldRepaint)
    {
      repaint();
      lastDragRepaintTime = now;
    }
  }
}

void PianoRollComponent::mouseUp(const juce::MouseEvent &e)
{
  if (trackGestureActive) { finishTrackGesture(); return; }
  if (chordEdgeDragging) { finishChordEdgeDrag(); return; }
  if (e.mods.isPopupMenu())
    return;
  if (swallowGestureUntilMouseUp)
  {
    swallowGestureUntilMouseUp = false;
    return;
  }
  if (middleButtonScrubActive)
  {
    middleButtonScrubActive = false;
    return;
  }

  if (pianoKeyAuditionMouseDown)
  {
    pianoKeyAuditionMouseDown = false;
    if (onPianoKeyAuditionFinished)
      onPianoKeyAuditionFinished();
    return;
  }

  if (modifierZoomDragActive)
  {
    modifierZoomDragActive = false;
    return;
  }

  if (modifierPanDragActive)
  {
    modifierPanDragActive = false;
    if (!e.mods.isAltDown())
      updateMouseCursorForEditMode();
    return;
  }

  float adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
  float adjustedY = e.y - getHeaderHeight() + static_cast<float>(scrollY);

  // Loop drag has priority (always active)
  if (loopDragHandler_->mouseUp(e, adjustedX, adjustedY))
    return;

  if (isPolyphonicActive())
  {
    if (polyphonicLayer->isDragging())
    {
      polyphonicLayer->mouseUp();
      if (onPolyphonicDragFinished)
        onPolyphonicDragFinished();
      repaint();
    }
    return;
  }

  // Delegate to current mode handler
  if (currentHandler_)
  {
    currentHandler_->mouseUp(e, adjustedX, adjustedY);
    updatePreviewButtonBounds();
  }
}

void PianoRollComponent::mouseMove(const juce::MouseEvent &e)
{
  if (isCanvasPoint(e) && !isModifierZoomDrag(e)) prepareTrackPointer(e.position, true);
  const bool showZoomCursor = isCanvasPoint(e) && isModifierZoomDrag(e);
  const float adjustedX =
      e.x - pianoKeysWidth + static_cast<float>(scrollX);
  const float adjustedY =
      e.y - getHeaderHeight() + static_cast<float>(scrollY);
  updateTiltHandleSwap(e.mods.isAltDown() && isCanvasPoint(e), adjustedX,
                       adjustedY);

  if (isPolyphonicActive())
  {
    updateChordLaneHover(e);
    loopDragHandler_->mouseMove(e, adjustedX, adjustedY);
    // Assignment mode highlights the note or candidate under the pointer,
    // with the note's harmonics and candidates.
    if (polyphonicLayer->isAssignmentMode() &&
        polyphonicLayer->setHoverPoint(isCanvasPoint(e)
                                           ? std::optional<juce::Point<float>>(
                                                 juce::Point<float>(adjustedX, adjustedY))
                                           : std::nullopt))
      repaint();
    // The resize cursor over a note end is how its stretch is found; the
    // note itself does not change (no hover state).
    const bool overEdge = !showZoomCursor && e.y >= getHeaderHeight() &&
                          e.x >= pianoKeysWidth &&
                          polyphonicLayer->isOverStretchEdge(adjustedX, adjustedY);
    // Assignment mode's Split tool: the vocal Split tool's cursors.
    const bool canvas = !showZoomCursor && isCanvasPoint(e);
    if (canvas && polyphonicLayer->isOverMergeBoundary())
      setMouseCursor(mergeMouseCursor);
    else if (canvas && polyphonicLayer->isOverSplitPoint())
      setMouseCursor(splitMouseCursor);
    else if (coordMapper->isChordLaneVisible() && !polyphonicLayer->isAssignmentMode() &&
             e.x >= pianoKeysWidth && e.y >= rulerHeight && e.y < getHeaderHeight())
    {
      // The chord track: the name edits, the rest splits, a boundary merges;
      // nothing of the host's chord track.
      const auto hit = chordLaneHit(e.x);
      const bool host = chordLane->showsHostChords();
      if (host)
        setMouseCursor(juce::MouseCursor::NormalCursor);
      else if (hit.kind == ChordLane::Hit::Kind::Name)
        setMouseCursor(juce::MouseCursor::IBeamCursor);
      else if (hit.kind == ChordLane::Hit::Kind::Boundary && !host)
        setMouseCursor(mergeMouseCursor);
      else if ((hit.kind == ChordLane::Hit::Kind::StartEdge ||
                hit.kind == ChordLane::Hit::Kind::EndEdge) && !host)
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
      else if (hit.kind == ChordLane::Hit::Kind::Chord && !host)
        setMouseCursor(splitMouseCursor);
      else
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
    else
      setMouseCursor(showZoomCursor ? getMouseCursor()
                     : loopDragHandler_->isHoveringHandle() || overEdge
                         ? juce::MouseCursor::LeftRightResizeCursor
                         : juce::MouseCursor::NormalCursor);
    return;
  }

  Note *noteAtPointer = nullptr;
  if (e.y >= getHeaderHeight() && e.x >= pianoKeysWidth)
    noteAtPointer = findNoteAt(adjustedX, adjustedY);

  const bool altControlsNoteSnap =
      (editMode == EditMode::Select && noteAtPointer != nullptr) ||
      altControlsDragSnap(adjustedX, adjustedY) || !altPansCanvas();
  if (!showZoomCursor && isCanvasPoint(e) && e.mods.isAltDown() &&
      !altControlsNoteSnap)
  {
    setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    return;
  }

  // Hide the bound take outside the track's playback windows, rather than
  // treating any one region as the interaction boundary.
  const bool overHoverControls = hoveredNote &&
      ((pitchToolHandles && pitchToolHandles->containsLayoutPoint(adjustedX, adjustedY)) ||
       findPreviewButtonNoteAt(adjustedX, adjustedY));
  if (!showZoomCursor && isCanvasPoint(e) && trackViewMode && !overHoverControls &&
      findTrackRegionAtPointer(e.position) == nullptr)
  {
    setHoveredNote(nullptr);
    loopDragHandler_->mouseMove(e, adjustedX, adjustedY);
    setMouseCursor(loopDragHandler_->isHoveringHandle()
                       ? juce::MouseCursor::LeftRightResizeCursor
                       : juce::MouseCursor::NormalCursor);
    return;
  }

  // Handle rows (including their gaps) keep their owner. Everywhere else,
  // a note directly under the pointer takes priority over the old layout.
  const bool overCurrentHandleArea = hoveredNote && pitchToolHandles &&
      pitchToolHandles->containsLayoutPoint(adjustedX, adjustedY);
  Note *noteUnderMouse = overCurrentHandleArea ? hoveredNote : noteAtPointer;
  if (!noteUnderMouse && hoveredNote)
  {
    auto hoverLayoutBounds = getPreviewHoverBounds(*hoveredNote);
    if (pitchToolHandles && !pitchToolHandles->isEmpty())
      hoverLayoutBounds = hoverLayoutBounds.getUnion(
          pitchToolHandles->getLayoutBounds());

    // Keep controls reachable across empty canvas without masking other notes.
    if (hoverLayoutBounds.expanded(4.0f).contains(adjustedX, adjustedY))
      noteUnderMouse = hoveredNote;
  }
  if (!noteUnderMouse)
    noteUnderMouse = findPreviewButtonNoteAt(adjustedX, adjustedY);
  if (!noteUnderMouse && hoveredNote && pitchToolHandles &&
      !pitchToolHandles->isEmpty() &&
      pitchToolHandles->hitTest(adjustedX, adjustedY) >= 0)
  {
    // Keep the note's hover controls visible while moving onto a handle.
    noteUnderMouse = hoveredNote;
  }
  if (!noteUnderMouse && hoveredNote &&
      getPreviewHoverBounds(*hoveredNote).contains(adjustedX, adjustedY))
  {
    noteUnderMouse = hoveredNote;
  }
  // Pitch Drawing mode uses its own point hover treatment. Split mode must wait until
  // its handler has resolved merge-boundary hover before changing hoveredNote.
  // Otherwise the preview/reset child components are shown and hidden again
  // during the same mouse event, which can stall the Windows mouse-message
  // loop while a custom cursor is active over a boundary.
  if (editMode != EditMode::Split)
    setHoveredNote(editMode == EditMode::PitchDrawing ? nullptr : noteUnderMouse);

  // A breath note under the pointer, where no note or note control is.
  {
    const int breath =
        !noteUnderMouse && e.y >= getHeaderHeight() && e.x >= pianoKeysWidth
            ? findBreathAt(adjustedX, adjustedY)
            : -1;
    if (breath != hoveredBreath)
    {
      hoveredBreath = breath;
      repaint();
    }
  }

  // Loop timeline cursor handling (always active)
  loopDragHandler_->mouseMove(e, adjustedX, adjustedY);

  // Delegate to current mode handler
  if (currentHandler_)
    currentHandler_->mouseMove(e, adjustedX, adjustedY);

  // A merge boundary draws its own two-note hover treatment. Resolve the
  // split-mode hover once, after boundary hit-testing, so child controls never
  // enter a transient visible state over the boundary.
  if (editMode == EditMode::Split)
    setHoveredNote(splitHandler_ && splitHandler_->isHoveringMergeBoundary()
                       ? nullptr
                       : noteUnderMouse);

  // The hover above may have just shown a note's handles with Alt held.
  updateTiltHandleSwap(e.mods.isAltDown() && isCanvasPoint(e), adjustedX,
                       adjustedY);

  // Pitch tool handle hover (uses raw event coordinates, not world-adjusted)
  if (editMode == EditMode::Select && pitchToolHandles && !pitchToolHandles->isEmpty() &&
      e.y >= getHeaderHeight() && e.x >= pianoKeysWidth)
  {
    int hitIndex = pitchToolHandles->hitTest(adjustedX, adjustedY);
    if (hitIndex != hoveredPitchToolHandle)
    {
      hoveredPitchToolHandle = hitIndex;
      pitchToolHandles->setHoveredHandleIndex(hitIndex);
      repaint();
    }
  }
  else if (hoveredPitchToolHandle != -1)
  {
    hoveredPitchToolHandle = -1;
    if (pitchToolHandles)
      pitchToolHandles->setHoveredHandleIndex(-1);
    repaint();
  }

  // Cycle handles take priority over every edit-mode cursor. Once the pointer
  // leaves a handle, the active tool immediately restores its canvas cursor.
  if (loopDragHandler_ && loopDragHandler_->isHoveringHandle())
  {
    setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
  }
  else if (showZoomCursor)
  {
    setMouseCursor(zoomMouseCursor);
  }
  else if (editMode == EditMode::Select)
  {
    // A breath note's level is dragged up and down.
    setMouseCursor(hoveredBreath >= 0 ? juce::MouseCursor::UpDownResizeCursor
                                      : juce::MouseCursor::NormalCursor);
  }
  else if (editMode == EditMode::Split)
  {
    if (!isCanvasPoint(e))
      setMouseCursor(juce::MouseCursor::NormalCursor);
    else
    {
      const bool hoveringMergeBoundary =
          splitHandler_ && splitHandler_->isHoveringMergeBoundary();
      const bool hoveringNote =
          splitHandler_ && splitHandler_->getSplitGuideNote() != nullptr;
      setMouseCursor(hoveringMergeBoundary
                         ? mergeMouseCursor
                         : (hoveringNote ? splitMouseCursor
                                         : juce::MouseCursor::NormalCursor));
    }
  }
  else if (editMode == EditMode::PitchDrawing)
  {
    if (!isCanvasPoint(e) || !pitchDrawingHandler_)
      setMouseCursor(juce::MouseCursor::NormalCursor);
    else if (pitchDrawingHandler_->isHoveringAnchor())
      setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    else
      setMouseCursor(pitchDrawingHandler_->isPointerOverPitchRegion()
                         ? juce::MouseCursor::CrosshairCursor
                         : juce::MouseCursor::NormalCursor);
  }
  else if (editMode == EditMode::Timing)
  {
    // TimingHandler owns edge-specific cursor arbitration.
  }
}

void PianoRollComponent::mouseEnter(const juce::MouseEvent &e)
{
  // The pointer may enter from a toolbar child whose pointing-hand cursor was
  // active when the edit mode changed. Re-run canvas cursor arbitration on
  // entry instead of waiting for a later move event.
  mouseMove(e);
}

void PianoRollComponent::modifierKeysChanged(
    const juce::ModifierKeys &modifiers)
{
  const auto mousePosition = getMouseXYRelative();
  const bool mouseOverCanvas =
      mousePosition.x >= pianoKeysWidth && mousePosition.y >= getHeaderHeight() &&
      mousePosition.x < pianoKeysWidth + getVisibleContentWidth() &&
      mousePosition.y < getHeaderHeight() + getVisibleContentHeight();
  const float worldX = mousePosition.x - pianoKeysWidth +
                       static_cast<float>(scrollX);
  const float worldY = mousePosition.y - getHeaderHeight() +
                       static_cast<float>(scrollY);
  updateTiltHandleSwap(modifiers.isAltDown() && mouseOverCanvas, worldX, worldY);
  // A drag in progress keeps its cursor while Alt toggles its snapping.
  const bool pointerOverNote =
      mouseOverCanvas &&
      (isMouseButtonDown() || altControlsDragSnap(worldX, worldY) ||
       !altPansCanvas());

  const bool zoomModifierDown = isZoomModifierDown(modifiers);

  if (zoomModifierDown && mouseOverCanvas)
    setMouseCursor(zoomMouseCursor);
  else if (modifierPanDragActive ||
           (modifiers.isAltDown() && mouseOverCanvas && !pointerOverNote))
    setMouseCursor(juce::MouseCursor::DraggingHandCursor);
  else
    updateMouseCursorForEditMode();
}

void PianoRollComponent::mouseExit(const juce::MouseEvent &)
{
  if (chordLane->setHover(std::nullopt, std::nullopt))
    repaint();
  if (polyphonicLayer->setHoverPoint(std::nullopt))
    repaint();

  if (editMode == EditMode::PitchDrawing && pitchDrawingHandler_)
    pitchDrawingHandler_->clearHover();

  if (previewButton.isMouseOverOrDragging() ||
      resetButton.isMouseOverOrDragging())
    return;

  setHoveredNote(nullptr);
}

juce::String PianoRollComponent::getTooltip()
{
  const auto mousePosition = getMouseXYRelative();
  if (!pitchToolHandles || pitchToolHandles->isEmpty())
    return {};

  const float adjustedX = mousePosition.x - pianoKeysWidth +
                          static_cast<float>(scrollX);
  const float adjustedY = mousePosition.y - getHeaderHeight() +
                          static_cast<float>(scrollY);
  const int handleIndex = pitchToolHandles->hitTest(adjustedX, adjustedY);
  if (handleIndex < 0)
    return {};

#if JUCE_MAC
  const juce::String holdForSlopes = TR("handle.hold_option_for_slopes");
#else
  const juce::String holdForSlopes = TR("handle.hold_alt_for_slopes");
#endif

  switch (pitchToolHandles->getHandle(handleIndex).type)
  {
    case PitchToolHandles::HandleType::TiltLeft: return TR("handle.tilt_left");
    case PitchToolHandles::HandleType::Vibrato: return TR("handle.vibrato");
    case PitchToolHandles::HandleType::PitchDrift:
      return TR("handle.pitch_drift") + "\n" + holdForSlopes;
    case PitchToolHandles::HandleType::FinePitch:
      return TR("handle.fine_pitch") + "\n" + holdForSlopes;
    case PitchToolHandles::HandleType::SibilantBalance: return TR("handle.sibilant_balance");
    case PitchToolHandles::HandleType::Amplitude: return TR("handle.amplitude");
    case PitchToolHandles::HandleType::Formant: return TR("handle.formant");
    case PitchToolHandles::HandleType::TiltRight: return TR("handle.tilt_right");
    default: return {};
  }
}

void PianoRollComponent::mouseDoubleClick(const juce::MouseEvent &e)
{
  flushPendingAccessibilityCommit();
  // JUCE dispatches double-clicks after mouseUp clears the scrub state.
  // Keep repeated middle clicks from triggering transport or edit actions.
  if (e.mods.isMiddleButtonDown() || e.mods.isPopupMenu())
    return;

  if (!project)
    return;

  if (e.y >= timelineHeight && e.y < rulerHeight && e.x >= pianoKeysWidth)
  {
    auto loopRange = project->getLoopRange();
    if (loopRange.endSeconds > loopRange.startSeconds)
    {
      project->setLoopEnabled(false);
      if (onLoopRangeChanged)
        onLoopRangeChanged(project->getLoopRange());
      repaint();
    }
    return;
  }

  // Ignore double-clicks outside main area
  if (e.y < getHeaderHeight() || e.x < pianoKeysWidth)
    return;

  float adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
  float adjustedY = e.y - getHeaderHeight() + static_cast<float>(scrollY);

  // A polyphonic note tunes to its double-click target; empty space keeps the
  // canvas's own double-click.
  if (isPolyphonicActive())
  {
    if (polyphonicLayer->mouseDoubleClick(adjustedX, adjustedY))
      repaint();
    else if (onCanvasEmptyDoubleClick)
      onCanvasEmptyDoubleClick(std::max(getTimelineStart(), xToTime(adjustedX)));
    return;
  }

  // An empty-space double click works uniformly across track regions.
  const auto* pointerRegion = findTrackRegionAtPointer(e.position);
  if (pointerRegion && pointerRegion->sourceProject != project) {
    bool overNote = false;
    if (getTrackEditTargets)
      for (const auto& target : getTrackEditTargets())
        for (auto* note : collectPitchMacroNotes(*target.project, true, target.frames))
          for (const auto& bounds : trackNoteBounds(*note, *target.project))
            overNote |= bounds.contains(e.position);
    if (!overNote && onCanvasEmptyDoubleClick)
      onCanvasEmptyDoubleClick(std::max(getTimelineStart(), xToTime(adjustedX)));
    return;
  }

  // Anchors may be placed vertically outside their owning note rectangle, so
  // give Pitch Drawing mode first chance to remove one before the empty-canvas
  // double-click transport behavior runs.
  if (editMode == EditMode::PitchDrawing && pitchDrawingHandler_ &&
      pitchDrawingHandler_->removeAnchorAt(adjustedX, adjustedY))
    return;

  // The sibilant balance and fine pitch handles and breath notes have
  // double-click actions of their own: mute or restore the sibilants (as in
  // Melodyne), centre the note on its semitone, and reset a breath's level.
  if (editMode == EditMode::Select && currentHandler_)
  {
    const int handle =
        pitchToolHandles ? pitchToolHandles->hitTest(adjustedX, adjustedY) : -1;
    const auto handleType = handle >= 0
        ? pitchToolHandles->getHandle(handle).type
        : PitchToolHandles::HandleType::None;
    const bool sibilantHandle =
        handleType == PitchToolHandles::HandleType::SibilantBalance ||
        handleType == PitchToolHandles::HandleType::FinePitch;
    if (sibilantHandle || (!findNoteAt(adjustedX, adjustedY) &&
                           findBreathAt(adjustedX, adjustedY) >= 0))
    {
      currentHandler_->mouseDoubleClick(e, adjustedX, adjustedY);
      return;
    }
  }

  // Keep note-specific double-click interactions with their edit handlers.
  // Everywhere else on the canvas, a double-click controls transport at the
  // clicked time rather than changing the current edit selection.
  if (!findNoteAt(adjustedX, adjustedY))
  {
    if (onCanvasEmptyDoubleClick)
      onCanvasEmptyDoubleClick(std::max(getTimelineStart(), xToTime(adjustedX)));
    return;
  }

  // Delegate to current mode handler
  if (currentHandler_)
    currentHandler_->mouseDoubleClick(e, adjustedX, adjustedY);
}

void PianoRollComponent::mouseWheelMove(const juce::MouseEvent &e,
                                        const juce::MouseWheelDetails &wheel)
{
  closeChordEditor(false); // it would stay over a chord that scrolled away
  const float scrollMultiplier = wheel.isSmooth ? 200.0f : 80.0f;
  const auto &shortcuts = NavigationShortcuts::get();

  int modifierFlags = NavigationShortcuts::None;
  if (e.mods.isCommandDown() || e.mods.isCtrlDown())
    modifierFlags |= NavigationShortcuts::Command;
  if (e.mods.isShiftDown())
    modifierFlags |= NavigationShortcuts::Shift;
  if (e.mods.isAltDown())
    modifierFlags |= NavigationShortcuts::Alt;

  // A zoom follows the dominant wheel axis: macOS turns Shift+wheel into a
  // sideways scroll, so a zoom bound to Shift arrives in deltaX.
  const float zoomDelta =
      (std::abs(wheel.deltaY) >= std::abs(wheel.deltaX) ? wheel.deltaY
                                                         : wheel.deltaX) *
      (shortcuts.invertZoom ? -1.0f : 1.0f);
  const float zoomFactor = 1.0f + zoomDelta * 0.3f;
  const float mouseX = static_cast<float>(e.x - pianoKeysWidth);
  const float mouseY = static_cast<float>(e.y - getHeaderHeight());

  // Hover zoom: a bare wheel over the piano keys zooms pitch, over the time
  // ruler zooms time.
  if (modifierFlags == NavigationShortcuts::None &&
      shortcuts.wheelOverRulersZooms)
  {
    if (e.x < pianoKeysWidth)
    {
      zoomPitchFromWheel(zoomFactor, mouseY);
      return;
    }
    if (e.y < getHeaderHeight())
    {
      zoomTimeFromWheel(zoomFactor, mouseX);
      return;
    }
  }

  const auto action = NavigationShortcuts::resolveWheel(shortcuts, modifierFlags);
  if (!action)
    return;

  switch (*action)
  {
    case NavigationShortcuts::WheelAction::ScrollVertical:
    {
      // A trackpad scrolls both ways at once.
      if (std::abs(wheel.deltaX) > 0.001f)
        horizontalScrollBar.setCurrentRangeStart(
            clampScrollX(scrollX - wheel.deltaX * scrollMultiplier));
      if (std::abs(wheel.deltaY) > 0.001f)
        verticalScrollBar.setCurrentRangeStart(
            scrollY - wheel.deltaY * scrollMultiplier);
      return;
    }
    case NavigationShortcuts::WheelAction::ScrollHorizontal:
    {
      const float delta =
          std::abs(wheel.deltaX) > 0.001f ? wheel.deltaX : wheel.deltaY;
      if (std::abs(delta) > 0.001f)
        horizontalScrollBar.setCurrentRangeStart(
            clampScrollX(scrollX - delta * scrollMultiplier));
      return;
    }
    case NavigationShortcuts::WheelAction::ZoomHorizontal:
      zoomTimeFromWheel(zoomFactor, mouseX);
      return;
    case NavigationShortcuts::WheelAction::ZoomVertical:
      zoomPitchFromWheel(zoomFactor, mouseY);
      return;
    case NavigationShortcuts::WheelAction::Count:
      return;
  }
}

void PianoRollComponent::zoomTimeFromWheel(float zoomFactor, float mouseX)
{
  const int visibleWidth = getVisibleContentWidth();
  const double totalTime = getTimelineDuration();
  const float minPpsX =
      (visibleWidth > 0 && totalTime > 0.0)
          ? std::max(MIN_PIXELS_PER_SECOND,
                     static_cast<float>(visibleWidth / totalTime))
          : MIN_PIXELS_PER_SECOND;

  // Keep the time under the pointer where it is.
  const double timeAtMouse = xToTime(mouseX + static_cast<float>(scrollX));
  const float newPps =
      juce::jlimit(minPpsX, MAX_PIXELS_PER_SECOND, pixelsPerSecond * zoomFactor);
  pixelsPerSecond = newPps;
  coordMapper->setPixelsPerSecond(newPps);
  scrollX = clampScrollX(static_cast<double>(timeAtMouse * newPps - mouseX));
  coordMapper->setScrollX(scrollX);

  updateScrollBars();
  repaint();
  if (onZoomChanged)
    onZoomChanged(pixelsPerSecond);
}

void PianoRollComponent::zoomPitchFromWheel(float zoomFactor, float mouseY)
{
  const int visibleHeight = getVisibleContentHeight();
  const float minPpsForFill =
      visibleHeight > 0
          ? static_cast<float>(visibleHeight) / (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1)
          : MIN_PIXELS_PER_SEMITONE;
  const float minPps = std::max(MIN_PIXELS_PER_SEMITONE, minPpsForFill);

  if (zoomFactor < 1.0f)
  {
    // Elastic resistance near the smallest zoom.
    const float range = minPps * 0.35f;
    const float t = range > 0.0f
        ? juce::jlimit(0.0f, 1.0f, (pixelsPerSemitone - minPps) / range)
        : 0.0f;
    zoomFactor = 1.0f + (zoomFactor - 1.0f) * t;
  }
  setPixelsPerSemitone(juce::jlimit(minPps, MAX_PIXELS_PER_SEMITONE,
                                    pixelsPerSemitone * zoomFactor),
                       mouseY);
}

void PianoRollComponent::mouseMagnify(const juce::MouseEvent &e,
                                      float scaleFactor)
{
  // Pinch-to-zoom on trackpad - horizontal zoom, center on mouse position
  const int visibleWidth = getVisibleContentWidth();
  const double totalTime = getTimelineLength();
  const float minPpsX =
      (visibleWidth > 0 && totalTime > 0.0)
          ? std::max(MIN_PIXELS_PER_SECOND,
                     static_cast<float>(visibleWidth / totalTime))
          : MIN_PIXELS_PER_SECOND;
  float mouseX = static_cast<float>(e.x - pianoKeysWidth);
  double timeAtMouse = xToTime(mouseX + static_cast<float>(scrollX));

  float newPps = pixelsPerSecond * scaleFactor;
  newPps = juce::jlimit(minPpsX, MAX_PIXELS_PER_SECOND, newPps);

  // Adjust scroll to keep mouse position stable
  pixelsPerSecond = newPps;
  coordMapper->setPixelsPerSecond(newPps);
  float newMouseX = static_cast<float>(timeAtMouse * newPps);
  scrollX = clampScrollX(static_cast<double>(newMouseX - mouseX));
  coordMapper->setScrollX(scrollX);

  coordMapper->setPixelsPerSecond(newPps);
  updateScrollBars();
  repaint();

  if (onZoomChanged)
    onZoomChanged(pixelsPerSecond);
}

void PianoRollComponent::scrollBarMoved(juce::ScrollBar *scrollBar,
                                        double newRangeStart)
{
  if (scrollBar == &horizontalScrollBar)
  {
    scrollX = clampScrollX(newRangeStart);
    coordMapper->setScrollX(scrollX);

    // Notify scroll changed for synchronization
    if (onScrollChanged)
      onScrollChanged(scrollX);
  }
  else if (scrollBar == &verticalScrollBar)
  {
    scrollY = newRangeStart;
    coordMapper->setScrollY(newRangeStart);
  }
  updatePreviewButtonBounds();
  repaint();
}

void PianoRollComponent::setProject(Project *proj)
{
  if (accessibilityController)
    accessibilityController->flushPendingCommit();
  if (pitchDrawingHandler_)
    pitchDrawingHandler_->cancel();
  liveTimelineEndSeconds = 0.0;
  liveRecordingSampleRate = 0.0;
  project = proj;
  if (accessibilityController)
    accessibilityController->onProjectChanged();
  hoveredNote = nullptr;
  hoveredNoteId = 0;
  hoveredBreath = -1;
  breathDragging = false;
  breathDragGrabbed = -1;
  breathDragItems.clear();
  setPreviewPlaybackState(false, 0, 0);
  selectedScaleMode =
      project != nullptr ? project->getScaleMode() : ScaleMode::Chromatic;
  selectedScaleRootNote = project != nullptr ? project->getScaleRootNote() : 0;
  pitchReferenceHz = project != nullptr ? project->getPitchReferenceHz() : 440;
  snapToSemitoneDrag = project != nullptr ? project->getSnapToSemitones() : false;
  dragSnapMode = project != nullptr
                     ? project->getDragSnapMode()
                     : DragSnapMode::Chromatic;
  timelineDisplayMode = project != nullptr
                            ? project->getTimelineDisplayMode()
                            : TimelineDisplayMode::Beats;
  timelineBeatNumerator = project != nullptr ? project->getTimelineBeatNumerator() : 4;
  timelineBeatDenominator =
      project != nullptr ? project->getTimelineBeatDenominator() : 4;
  timelineTempoBpm = project != nullptr ? project->getTimelineTempoBpm() : 120.0;
  timelineGridDivision = project != nullptr
                             ? project->getTimelineGridDivision()
                             : TimelineGridDivision::Quarter;
  timelineDragSnap = project != nullptr ? project->getTimelineDragSnap() : false;
  refreshBeatGridOrigin();
  previewScaleRootNote.reset();
  previewScaleMode.reset();

  // Update modular components
  gridRenderer->setProject(proj);
  timelineRenderer->setProject(proj);
  waveformBackgroundRenderer->setProject(proj); // also clears its cache
  noteRenderer->setProject(proj);
  pitchCurveRenderer->setProject(proj); // also clears its cache
  polyphonicLayer->setProject(proj);
  chordLane->setProject(proj);
  closeChordEditor(false);
  chordEdgeDragging = false;
  syncChordLaneVisibility();
  // A new take starts with nothing selected; the Level field follows.
  if (onPolyphonicSelectionChanged)
    onPolyphonicSelectionChanged();
  scrollZoomController->setProject(proj);
  pitchEditor->setProject(proj);
  pitchEditor->setSnapToSemitoneDragEnabled(snapToSemitoneDrag);
  pitchEditor->setDragSnapMode(dragSnapMode);
  pitchEditor->setPitchReferenceHz(pitchReferenceHz);
  noteSplitter->setProject(proj);
  pitchToolController->setProject(proj);

  // Note: waveform and base-pitch caches are cleared by their renderers'
  // setProject calls above.

  updatePitchToolHandlesFromSelection();

  updateScrollBars();
  repaint();
}

void PianoRollComponent::beginLiveRecordingWaveform(
    double sampleRate, double timelineOffsetSeconds)
{
  waveformBackgroundRenderer->beginLiveWaveform(sampleRate,
                                                timelineOffsetSeconds);
  liveRecordingSampleRate = sampleRate;
  liveTimelineEndSeconds = std::max(0.0, timelineOffsetSeconds);
  updateScrollBars();
  repaint();
}

void PianoRollComponent::appendLiveRecordingWaveform(
    const juce::AudioBuffer<float> &buffer)
{
  waveformBackgroundRenderer->appendLiveWaveform(buffer);
  if (liveRecordingSampleRate > 0.0)
    liveTimelineEndSeconds +=
        static_cast<double>(buffer.getNumSamples()) / liveRecordingSampleRate;
  updateScrollBars();
  repaint();
}

bool PianoRollComponent::extendTimelineTo(double endSeconds)
{
  const double newEndSeconds = std::max(0.0, endSeconds);
  if (newEndSeconds <= hostTimelineEndSeconds)
    return false;

  hostTimelineEndSeconds = newEndSeconds;
  updateScrollBars();
  repaint();
  return true;
}

void PianoRollComponent::refreshScaleFromProject()
{
  selectedScaleRootNote = project ? project->getScaleRootNote() : 0;
  selectedScaleMode = project ? project->getScaleMode() : ScaleMode::Chromatic;
  previewScaleRootNote.reset();
  previewScaleMode.reset();
  repaint();
}

void PianoRollComponent::setScaleMode(ScaleMode mode)
{
  if (selectedScaleMode == mode && !previewScaleMode.has_value())
    return;

  selectedScaleMode = mode;
  if (project != nullptr)
    project->setScaleMode(mode);
  previewScaleMode.reset();
  repaint();
}

void PianoRollComponent::setScaleRootNote(int noteInOctave)
{
  const int normalized = juce::jlimit(-1, 11, noteInOctave);
  const bool changed = selectedScaleRootNote != normalized;
  if (!changed && !previewScaleRootNote.has_value())
    return;

  selectedScaleRootNote = normalized;
  if (project != nullptr && changed)
    project->setScaleRootNote(normalized);
  previewScaleRootNote.reset();
  repaint();
}

void PianoRollComponent::setScaleRootPreview(std::optional<int> noteInOctave)
{
  std::optional<int> normalizedPreview;
  if (noteInOctave.has_value())
    normalizedPreview = juce::jlimit(-1, 11, *noteInOctave);

  if (previewScaleRootNote == normalizedPreview)
    return;

  previewScaleRootNote = normalizedPreview;
  repaint();
}

void PianoRollComponent::setScaleModePreview(std::optional<ScaleMode> mode)
{
  if (mode.has_value() &&
      (selectedScaleMode == ScaleMode::Chromatic ||
       selectedScaleMode == ScaleMode::None) &&
      !(snapToSemitoneDrag && dragSnapMode == DragSnapMode::Scale))
    mode.reset();

  if (previewScaleMode == mode)
    return;

  previewScaleMode = mode;
  repaint();
}

void PianoRollComponent::setSnapToSemitoneDrag(bool enabled)
{
  if (snapToSemitoneDrag == enabled)
    return;

  snapToSemitoneDrag = enabled;
  if (project != nullptr)
    project->setSnapToSemitones(enabled);
  pitchEditor->setSnapToSemitoneDragEnabled(enabled);
  repaint();
}

void PianoRollComponent::setDragSnapMode(DragSnapMode mode)
{
  if (dragSnapMode == mode)
    return;

  dragSnapMode = mode;
  if (project != nullptr)
    project->setDragSnapMode(mode);
  pitchEditor->setDragSnapMode(mode);
  repaint();
}

void PianoRollComponent::setPitchReferenceHz(int hz)
{
  const int normalized = juce::jlimit(420, 450, hz);
  if (pitchReferenceHz == normalized)
    return;

  pitchReferenceHz = normalized;
  if (project != nullptr)
    project->setPitchReferenceHz(normalized);
  pitchEditor->setPitchReferenceHz(normalized);
  repaint();
}

void PianoRollComponent::setTimelineDisplayMode(TimelineDisplayMode mode)
{
  if (timelineDisplayMode == mode)
    return;

  timelineDisplayMode = mode;
  if (project != nullptr)
    project->setTimelineDisplayMode(mode);
  repaint();
}

void PianoRollComponent::setTimelineBeatSignature(int numerator, int denominator)
{
  const int normalizedNumerator = juce::jlimit(1, 32, numerator);
  const int normalizedDenominator = normalizeTimelineBeatDenominator(denominator);
  if (timelineBeatNumerator == normalizedNumerator &&
      timelineBeatDenominator == normalizedDenominator)
    return;

  timelineBeatNumerator = normalizedNumerator;
  timelineBeatDenominator = normalizedDenominator;
  if (project != nullptr)
    project->setTimelineBeatSignature(normalizedNumerator, normalizedDenominator);
  repaint();
}

void PianoRollComponent::setTimelineTempoBpm(double bpm)
{
  const double normalized = juce::jlimit(20.0, 300.0, bpm);
  if (std::abs(timelineTempoBpm - normalized) < 1.0e-6)
    return;

  timelineTempoBpm = normalized;
  if (project != nullptr)
    project->setTimelineTempoBpm(normalized);
  repaint();
}

void PianoRollComponent::setTimelineBeatOrigin(double seconds)
{
  if (project != nullptr)
    project->setTimelineBeatOriginSeconds(seconds);
  refreshBeatGridOrigin();
  repaint();
}

void PianoRollComponent::refreshBeatGridOrigin()
{
  if (coordMapper)
    coordMapper->setBeatGridOrigin(
        project != nullptr && !trackViewMode
            ? project->getTimelineBeatOriginSeconds()
            : 0.0);
}

void PianoRollComponent::setTimelineGridDivision(TimelineGridDivision division)
{
  if (timelineGridDivision == division)
    return;

  timelineGridDivision = division;
  if (project != nullptr)
    project->setTimelineGridDivision(division);
  repaint();
}

void PianoRollComponent::setTimelineDragSnap(bool enabled)
{
  if (timelineDragSnap == enabled)
    return;

  timelineDragSnap = enabled;
  if (project != nullptr)
    project->setTimelineDragSnap(enabled);
}

void PianoRollComponent::setCycleEditEnabled(bool enabled)
{
  if (cycleEditEnabled == enabled)
    return;

  cycleEditEnabled = enabled;
  if (!enabled && loopDragHandler_)
    loopDragHandler_->cancel();
  setMouseCursor(juce::MouseCursor::NormalCursor);
  repaint();
}

void PianoRollComponent::setUndoManager(PitchUndoManager *manager)
{
  undoManager = manager;
  pitchEditor->setUndoManager(manager);
  noteSplitter->setUndoManager(manager);
}

namespace
{
float stepMidiInScale(float currentMidi, int stepDirection, ScaleMode mode,
                      int rootNote, int referenceHz)
{
  if (mode == ScaleMode::Chromatic || mode == ScaleMode::None || stepDirection == 0)
    return currentMidi + static_cast<float>(stepDirection);

  const float refOffset = ScaleUtils::getReferenceOffsetSemitones(referenceHz);
  const int currentNearest = static_cast<int>(std::lround(currentMidi - refOffset));
  const float fractionalRemainder =
      (currentMidi - refOffset) - static_cast<float>(currentNearest);

  const int sign = stepDirection > 0 ? 1 : -1;
  int remainingSteps = std::abs(stepDirection);
  int candidate = currentNearest;

  for (int guard = 0; guard < 48 && remainingSteps > 0; ++guard)
  {
    candidate += sign;
    if (ScaleUtils::isPitchClassInScale(mode, candidate, rootNote))
      --remainingSteps;
  }

  return static_cast<float>(candidate) + fractionalRemainder + refOffset;
}
} // namespace

bool PianoRollComponent::nudgeSelectedNotesBySemitones(float semitoneDelta,
                                                       bool useScaleSteps,
                                                       bool commitNow)
{
  if (project == nullptr || std::abs(semitoneDelta) < 1.0e-6f)
    return false;

  auto selectedNotes = project->getSelectedNotes();
  if (selectedNotes.empty())
    return false;

  constexpr float minMidi = static_cast<float>(MIN_MIDI_NOTE);
  constexpr float maxMidi = static_cast<float>(MAX_MIDI_NOTE);
  const int refHz = project->getPitchReferenceHz();

  std::vector<Note *> notesToMove;
  std::vector<float> oldMidis;
  std::vector<float> newMidis;
  notesToMove.reserve(selectedNotes.size());
  oldMidis.reserve(selectedNotes.size());
  newMidis.reserve(selectedNotes.size());

  int dirtyStartFrame = std::numeric_limits<int>::max();
  int dirtyEndFrame = std::numeric_limits<int>::min();

  for (auto *note : selectedNotes)
  {
    if (!note || note->isRest())
      continue;

    const float oldMidi = note->getMidiNote();
    const float offset = note->getPitchOffset();
    const float oldAdjustedMidi = oldMidi + offset;
    const float targetAdjustedMidi =
        useScaleSteps
            ? stepMidiInScale(oldAdjustedMidi, semitoneDelta > 0.0f ? 1 : -1,
                              selectedScaleMode, selectedScaleRootNote, refHz)
            : (oldAdjustedMidi + semitoneDelta);
    const float movedAdjustedMidi =
        juce::jlimit(minMidi, maxMidi, targetAdjustedMidi);
    const float movedMidi = movedAdjustedMidi - offset;

    if (std::abs(movedMidi - oldMidi) <= 1.0e-6f)
      continue;

    notesToMove.push_back(note);
    oldMidis.push_back(oldMidi);
    newMidis.push_back(movedMidi);
    dirtyStartFrame = std::min(dirtyStartFrame, note->getStartFrame());
    dirtyEndFrame = std::max(dirtyEndFrame, note->getEndFrame());
  }

  if (notesToMove.empty())
    return false;

  if (commitNow && undoManager)
  {
    auto *projectPtr = project;
    auto action = std::make_unique<MultiNoteMidiNudgeAction>(
        *project, notesToMove, oldMidis, newMidis,
        [projectPtr, dirtyStartFrame,
         dirtyEndFrame](const std::vector<Note *> &notes)
        {
          if (!projectPtr)
            return;
          PitchCurveProcessor::rebuildBaseFromNotes(*projectPtr);
          for (auto *note : notes)
            if (note)
              note->markSynthDirty();
          projectPtr->markNoteEditDirtyRange(dirtyStartFrame, dirtyEndFrame);
        });
    undoManager->addAction(std::move(action));
  }

  for (size_t i = 0; i < notesToMove.size(); ++i)
  {
    notesToMove[i]->setMidiNote(newMidis[i]);
    notesToMove[i]->markDirty();
    if (commitNow)
      notesToMove[i]->markSynthDirty();
  }

  PitchCurveProcessor::rebuildBaseFromNotes(*project);
  invalidateBasePitchCache();
  project->markNoteEditDirtyRange(dirtyStartFrame, dirtyEndFrame);
  updatePitchToolHandlesFromSelection();
  updatePreviewButtonBounds();

  if (onPitchEdited)
    onPitchEdited();
  if (commitNow && onPitchEditFinished)
    onPitchEditFinished();

  repaint();
  return true;
}

std::unique_ptr<juce::AccessibilityHandler>
PianoRollComponent::createAccessibilityHandler()
{
  if (accessibilityController)
    return accessibilityController->createAccessibilityHandler();
  return juce::Component::createAccessibilityHandler();
}

void PianoRollComponent::flushPendingAccessibilityCommit()
{
  if (accessibilityController)
    accessibilityController->flushPendingCommit();
}

bool PianoRollComponent::keyPressed(const juce::KeyPress &key)
{
  // Yield to user-configurable ApplicationCommandManager mappings first so
  // remapped shortcuts in Preferences -> Shortcuts are never swallowed here.
  if (isCommandKeyMapped && isCommandKeyMapped(key))
    return false;

  if (accessibilityController &&
      AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() &&
      accessibilityController->handleKeyPress(key))
    return true;

  const auto mods = key.getModifiers();
  if (mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown())
    return false;

  const int keyCode = key.getKeyCode();
  // Delete mutes a polyphonic selection (or unmutes it when it is all muted);
  // muted notes stay drawn and selectable.
  if (isPolyphonicActive())
  {
    if (keyCode == juce::KeyPress::deleteKey || keyCode == juce::KeyPress::backspaceKey)
    {
      if (polyphonicLayer->getSelection().empty())
        return false;
      polyphonicLayer->toggleMuteSelection();
      repaint();
      return true;
    }
    // Up and down move the selected notes, as in the vocal editor: a semitone, an octave with Shift.
    if ((keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey) &&
        !polyphonicLayer->isAssignmentMode() && !polyphonicLayer->getSelection().empty())
    {
      polyphonicLayer->shiftSelectionSemitones(
          (keyCode == juce::KeyPress::upKey ? 1.0f : -1.0f) * (mods.isShiftDown() ? 12.0f : 1.0f), "Transpose Notes");
      repaint();
      return true;
    }
    return false;
  }
  if (keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey)
  {
    const int direction = keyCode == juce::KeyPress::upKey ? 1 : -1;
    const int step = mods.isShiftDown() ? 12 : 1;
    return nudgeSelectedNotesBySemitones(static_cast<float>(direction * step));
  }

  return false;
}

bool PianoRollComponent::keyPressed(const juce::KeyPress &key,
                                    juce::Component *)
{
  return keyPressed(key);
}

void PianoRollComponent::focusLost(FocusChangeType cause)
{
  juce::ignoreUnused(cause);
  flushPendingAccessibilityCommit();
  // Don't automatically re-grab focus - let the host manage focus normally
  // Focus will be re-acquired when user clicks on the piano roll
}

void PianoRollComponent::focusGained(FocusChangeType cause)
{
  juce::ignoreUnused(cause);
  // Focus gained - nothing special needed
}

void PianoRollComponent::setTimelineDisplayOffset(double seconds)
{
  if (!coordMapper ||
      juce::approximatelyEqual(coordMapper->getTimelineDisplayOffset(), seconds))
    return;

  const double previous = coordMapper->getTimelineDisplayOffset();
  coordMapper->setTimelineDisplayOffset(seconds);

  if (trackViewMode)
  {
    // The canvas is in the active modification's time, so a new offset (a
    // different region became active, or it moved) shifts where the host
    // timeline sits on it. Move the scroll with it so the track itself stays
    // still on screen.
    scrollX -= (seconds - previous) * pixelsPerSecond;
    coordMapper->setViewStartSeconds(getTimelineStart());
    coordMapper->setScrollX(scrollX);
    updateScrollBars();
  }

  // Region previews and the Track-mode clip are placed through the offset.
  waveformBackgroundRenderer->setProjectDrawRange(getTrackModeActiveSpan());
  invalidateWaveformCache();
  updatePreviewButtonBounds();
  repaint();
}

double PianoRollComponent::getHostScrollSeconds() const
{
  return projectToTimeline(scrollX / std::max(1.0e-6, (double)pixelsPerSecond));
}

double PianoRollComponent::projectToTimeline(double projectSeconds) const
{
  return coordMapper ? coordMapper->projectToTimeline(projectSeconds)
                     : projectSeconds;
}

double PianoRollComponent::timelineToProject(double timelineSeconds) const
{
  return coordMapper ? coordMapper->timelineToProject(timelineSeconds)
                     : timelineSeconds;
}

void PianoRollComponent::setCursorTime(double time)
{
  if (std::abs(cursorTime - time) < 0.0001)
    return; // Skip if no change

  // Calculate dirty rectangle for cursor position
  // Include full height so the old and new cursor lines are fully repainted.
  auto getCursorRect = [this](double t) -> juce::Rectangle<int>
  {
    float x =
        static_cast<float>(t * pixelsPerSecond - scrollX) + pianoKeysWidth;
    constexpr int cursorHalfWidth = 2;
    int rectX = static_cast<int>(x) - cursorHalfWidth;
    int rectWidth = cursorHalfWidth * 2 + 1;
    return juce::Rectangle<int>(rectX, 0, rectWidth, getHeight());
  };

  const auto oldCursorRect = getCursorRect(cursorTime);
  cursorTime = time;
  const auto cursorDirtyArea =
      oldCursorRect.getUnion(getCursorRect(cursorTime))
          .getIntersection(getLocalBounds());

  // Erase the old playhead and draw the new one in a single paint operation.
  // Separate invalidations can be presented independently when the positions
  // no longer overlap at high horizontal zoom, producing a visible blink.
  if (!cursorDirtyArea.isEmpty())
    repaint(cursorDirtyArea);

  if (onCursorMoved)
    onCursorMoved();
}

void PianoRollComponent::setPlaybackActive(bool active)
{
  if (playbackActive == active)
    return;

  playbackActive = active;
  repaint();
}

void PianoRollComponent::setPixelsPerSecond(float pps, bool centerOnCursor)
{
  float oldPps = pixelsPerSecond;
  const int visibleWidth = getVisibleContentWidth();
  const double totalTime = getTimelineLength();
  const float minPpsX =
      (visibleWidth > 0 && totalTime > 0.0)
          ? std::max(MIN_PIXELS_PER_SECOND,
                     static_cast<float>(visibleWidth / totalTime))
          : MIN_PIXELS_PER_SECOND;
  float newPps =
      juce::jlimit(minPpsX, MAX_PIXELS_PER_SECOND, pps);

  if (std::abs(oldPps - newPps) < 0.01f)
    return; // No significant change

  if (centerOnCursor)
  {
    // Calculate cursor position relative to view
    float cursorX = static_cast<float>(cursorTime * oldPps);
    float cursorRelativeX = cursorX - static_cast<float>(scrollX);

    // Calculate new scroll position to keep cursor at same relative position
    float newCursorX = static_cast<float>(cursorTime * newPps);
    pixelsPerSecond = newPps;
    coordMapper->setPixelsPerSecond(newPps);
    scrollX = clampScrollX(static_cast<double>(newCursorX - cursorRelativeX));
    coordMapper->setScrollX(scrollX);
  }

  pixelsPerSecond = newPps;
  coordMapper->setPixelsPerSecond(newPps);
  updateScrollBars();
  updatePreviewButtonBounds();
  repaint();

  // Don't call onZoomChanged here to avoid infinite recursion
  // The caller is responsible for synchronizing other components
}

void PianoRollComponent::setBlobHeightScale(float scale)
{
  const float old = coordMapper->getBlobHeightScale();
  coordMapper->setBlobHeightScale(scale);
  if (std::abs(old - coordMapper->getBlobHeightScale()) > 0.0001f)
    repaint();
}

float PianoRollComponent::getBlobHeightScale() const
{
  return coordMapper->getBlobHeightScale();
}

void PianoRollComponent::setPixelsPerSemitone(float pps, float anchorContentY)
{
  const float oldPps = pixelsPerSemitone;
  const int visibleHeight = getVisibleContentHeight();
  const float minPpsForFill =
      visibleHeight > 0
          ? static_cast<float>(visibleHeight) / (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1)
          : MIN_PIXELS_PER_SEMITONE;
  const float minPps = std::max(MIN_PIXELS_PER_SEMITONE, minPpsForFill);

  const float newPps = juce::jlimit(minPps, MAX_PIXELS_PER_SEMITONE, pps);
  if (std::abs(oldPps - newPps) < 0.01f)
    return;

  float effectiveAnchorY = anchorContentY;
  if (effectiveAnchorY < 0.0f)
    effectiveAnchorY = static_cast<float>(visibleHeight) * 0.5f;
  effectiveAnchorY = juce::jlimit(0.0f, static_cast<float>(visibleHeight),
                                  effectiveAnchorY);

  const float midiAtAnchor =
      MAX_MIDI_NOTE -
      (effectiveAnchorY + static_cast<float>(scrollY)) / oldPps;

  pixelsPerSemitone = newPps;
  coordMapper->setPixelsPerSemitone(pixelsPerSemitone);

  const double totalHeight =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
  const double maxScrollY =
      std::max(0.0, totalHeight - static_cast<double>(visibleHeight));
  const double anchoredScrollY =
      (MAX_MIDI_NOTE - midiAtAnchor) * pixelsPerSemitone - effectiveAnchorY;
  scrollY = juce::jlimit(0.0, maxScrollY, anchoredScrollY);
  coordMapper->setScrollY(scrollY);

  updateScrollBars();
  updatePreviewButtonBounds();
  repaint();
}

void PianoRollComponent::setScrollX(double x)
{
  const double clampedX = clampScrollX(x);

  if (std::abs(scrollX - clampedX) < 0.01)
    return; // No significant change

  scrollX = clampedX;
  coordMapper->setScrollX(clampedX);
  horizontalScrollBar.setCurrentRangeStart(clampedX);

  // Don't call onScrollChanged here to avoid infinite recursion
  // The caller is responsible for synchronizing other components

  repaint();
  updatePreviewButtonBounds();
}

void PianoRollComponent::setScrollY(double y)
{
  const double totalHeight =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
  const double maxScrollY = std::max(
      0.0, totalHeight - static_cast<double>(getVisibleContentHeight()));
  const double clampedY = juce::jlimit(0.0, maxScrollY, y);

  if (std::abs(scrollY - clampedY) < 0.01)
    return;

  scrollY = clampedY;
  coordMapper->setScrollY(clampedY);
  verticalScrollBar.setCurrentRangeStart(clampedY);
  updatePreviewButtonBounds();
  repaint();
}

void PianoRollComponent::centerOnPitchRange(float minMidi, float maxMidi)
{
  // Calculate center MIDI note
  float centerMidi = (minMidi + maxMidi) / 2.0f;

  // Calculate Y position for center
  float centerY = midiToY(centerMidi);

  // Get visible height
  int visibleHeight = getHeight() - 8; // scrollbar height

  // Calculate scroll position to center the pitch range
  double newScrollY = centerY - visibleHeight / 2.0;

  // Clamp to valid range
  double totalHeight = (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
  newScrollY =
      juce::jlimit(0.0, std::max(0.0, totalHeight - visibleHeight), newScrollY);

  scrollY = newScrollY;
  coordMapper->setScrollY(newScrollY);
  verticalScrollBar.setCurrentRangeStart(newScrollY);
  updatePreviewButtonBounds();
  repaint();
}

bool PianoRollComponent::centerOnCurrentPitchRange()
{
  if (project == nullptr)
    return false;

  float minMidi = std::numeric_limits<float>::max();
  float maxMidi = std::numeric_limits<float>::lowest();
  bool hasNotePitch = false;

  for (const auto &note : project->getNotes())
  {
    if (note.isRest())
      continue;

    const float midi = note.getAdjustedMidiNote();
    minMidi = std::min(minMidi, midi);
    maxMidi = std::max(maxMidi, midi);
    hasNotePitch = true;

    for (const float delta : note.getActiveDeltaPitch())
    {
      minMidi = std::min(minMidi, midi + delta);
      maxMidi = std::max(maxMidi, midi + delta);
    }
  }

  if (!hasNotePitch)
    return false;

  minMidi -= 1.0f;
  maxMidi += 1.0f;
  if (maxMidi - minMidi < 2.0f)
  {
    const float centerMidi = (minMidi + maxMidi) * 0.5f;
    minMidi = centerMidi - 1.0f;
    maxMidi = centerMidi + 1.0f;
  }

  centerOnPitchRange(minMidi, maxMidi);
  return true;
}

void PianoRollComponent::fitPitchRangeToView(float minMidi, float maxMidi)
{
  if (!std::isfinite(minMidi) || !std::isfinite(maxMidi))
    return;

  if (minMidi > maxMidi)
    std::swap(minMidi, maxMidi);

  minMidi = juce::jlimit(static_cast<float>(MIN_MIDI_NOTE),
                         static_cast<float>(MAX_MIDI_NOTE), minMidi);
  maxMidi = juce::jlimit(static_cast<float>(MIN_MIDI_NOTE),
                         static_cast<float>(MAX_MIDI_NOTE), maxMidi);

  const int visibleHeight = getVisibleContentHeight();
  if (visibleHeight <= 0)
    return;

  const float rangeSemitones = std::max(1.0f, maxMidi - minMidi + 1.0f);
  const float minPpsForFill =
      static_cast<float>(visibleHeight) / (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1);
  const float minPps = std::max(MIN_PIXELS_PER_SEMITONE, minPpsForFill);
  pixelsPerSemitone = juce::jlimit(
      minPps, MAX_PIXELS_PER_SEMITONE,
      static_cast<float>(visibleHeight) / rangeSemitones);
  coordMapper->setPixelsPerSemitone(pixelsPerSemitone);

  const double totalHeight =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;
  const double maxScrollY =
      std::max(0.0, totalHeight - static_cast<double>(visibleHeight));
  const double lowestNoteBottomY =
      (static_cast<double>(MAX_MIDI_NOTE) - static_cast<double>(minMidi) +
       1.0) *
      static_cast<double>(pixelsPerSemitone);

  scrollY = juce::jlimit(
      0.0, maxScrollY,
      lowestNoteBottomY - static_cast<double>(visibleHeight));
  coordMapper->setScrollY(scrollY);

  updateScrollBars();
  updatePreviewButtonBounds();
  repaint();
}

void PianoRollComponent::setEditMode(EditMode mode)
{
  flushPendingAccessibilityCommit();
  const EditMode previousMode = editMode;
  if (previousMode == EditMode::PitchDrawing && mode != EditMode::PitchDrawing &&
      pitchDrawingHandler_)
  {
    pitchDrawingHandler_->cancel();
  }
  if (previousMode == EditMode::Timing && mode != EditMode::Timing &&
      timingHandler_)
    timingHandler_->cancel();
  editMode = mode;
  // Note assignment mode has the Select and Split tools (the others select).
  polyphonicLayer->setSplitTool(mode == EditMode::Split);

  if (mode == EditMode::PitchDrawing)
    setHoveredNote(nullptr);

  // Clear split guide when leaving split mode
  if (mode != EditMode::Split && splitHandler_)
  {
    splitHandler_->clearGuide();
  }

  updateMouseCursorForEditMode();

  // Update currentHandler_ based on the new mode
  switch (mode)
  {
  case EditMode::Select:
    currentHandler_ = selectHandler_.get();
    break;
  case EditMode::Split:
    currentHandler_ = splitHandler_.get();
    break;
  case EditMode::PitchDrawing:
    currentHandler_ = pitchDrawingHandler_.get();
    break;
  case EditMode::Timing:
    currentHandler_ = timingHandler_.get();
    break;
  }

  if (mode != EditMode::Select)
  {
    hoveredPitchToolHandle = -1;
    if (pitchToolHandles)
      pitchToolHandles->setHoveredHandleIndex(-1);
  }
  updatePitchToolHandlesFromSelection();
  updatePitchDrawingConfirmationPopup();

  repaint();
}

void PianoRollComponent::updateMouseCursorForEditMode()
{
  if (editMode == EditMode::Split)
  {
    setMouseCursor(juce::MouseCursor::NormalCursor);
  }
  else if (editMode == EditMode::PitchDrawing)
  {
    const auto pointer = getMouseXYRelative();
    const bool overCanvas = pointer.x >= pianoKeysWidth &&
                            pointer.y >= getHeaderHeight() &&
                            pointer.x < pianoKeysWidth + getVisibleContentWidth() &&
                            pointer.y < getHeaderHeight() + getVisibleContentHeight();
    const float worldX = pointer.x - pianoKeysWidth +
                         static_cast<float>(scrollX);
    if (overCanvas && pitchDrawingHandler_ &&
        pitchDrawingHandler_->isPitchRegionAtWorldX(worldX))
      setMouseCursor(pitchDrawingHandler_->isHoveringAnchor()
                         ? juce::MouseCursor::DraggingHandCursor
                         : juce::MouseCursor::CrosshairCursor);
    else
      setMouseCursor(juce::MouseCursor::NormalCursor);
  }
  else if (editMode == EditMode::Timing)
  {
    setMouseCursor(juce::MouseCursor::NormalCursor);
  }
  else
  {
    setMouseCursor(juce::MouseCursor::NormalCursor);
  }
}

std::vector<Note *> PianoRollComponent::getSelectedNotes() const
{
  if (!project)
    return {};

  std::vector<Note *> selected;
  for (auto &note : project->getNotes())
  {
    if (note.isSelected())
      selected.push_back(&note);
  }
  return selected;
}

void PianoRollComponent::updatePitchToolHandlesFromSelection()
{
  if (!pitchToolHandles || !coordMapper)
    return;

  const bool isChangingPitch =
      (selectHandler_ && (selectHandler_->isSingleNoteDragging() ||
                          selectHandler_->getIsDeltaScaleDragging() ||
                          selectHandler_->getIsDeltaOffsetDragging())) ||
      (pitchToolController && pitchToolController->isDragging()) ||
      (pitchEditor && (pitchEditor->isDraggingNote() ||
                       pitchEditor->isDraggingMultiNotes()));

  if (!project || editMode != EditMode::Select)
  {
    pitchToolHandles->clear();
    pitchToolHandles->setShowTilt(false);
    hoveredPitchToolHandle = -1;
    pitchToolHandles->setHoveredHandleIndex(-1);
    return;
  }

  if (isChangingPitch)
  {
    pitchToolHandles->clear();
    hoveredPitchToolHandle = -1;
    pitchToolHandles->setHoveredHandleIndex(-1);
    return;
  }

  // Vibrato is a hover control: no hovered note means no visible handle.
  std::vector<Note *> targetNotes;
  if (hoveredNote)
    targetNotes.push_back(hoveredNote);

  const auto hoverBounds = hoveredNote ? getNoteHoverShadowBounds(*hoveredNote)
                                       : juce::Rectangle<float>();
  pitchToolHandles->updateHandles(targetNotes, *coordMapper, hoverBounds);
  if (hoveredPitchToolHandle >=
      static_cast<int>(pitchToolHandles->getHandles().size()))
  {
    hoveredPitchToolHandle = -1;
    pitchToolHandles->setHoveredHandleIndex(-1);
  }
}

Note *PianoRollComponent::findNoteAt(float x, float y)
{
  if (!project)
    return nullptr;

  for (auto &note : project->getNotes())
  {
    // Skip rest notes
    if (note.isRest())
      continue;

    float noteX = framesToSeconds(note.getStartFrame()) * pixelsPerSecond;
    float noteW = framesToSeconds(note.getDurationFrames()) * pixelsPerSecond;
    float noteY = midiToY(note.getAdjustedMidiNote());
    float noteH = pixelsPerSemitone;

    if (x >= noteX && x < noteX + noteW && y >= noteY && y < noteY + noteH)
    {
      return &note;
    }
  }

  return nullptr;
}

juce::Rectangle<float>
PianoRollComponent::getNoteHoverShadowBounds(const Note &note) const
{
  if (!project)
    return {};

  const auto &audioData = project->getAudioData();
  const float noteStartTime = static_cast<float>(framesToSeconds(note.getStartFrame()));
  const float noteEndTime = static_cast<float>(framesToSeconds(note.getEndFrame()));
  const float x = noteStartTime * pixelsPerSecond;
  const float w = (noteEndTime - noteStartTime) * pixelsPerSecond;
  const float renderedWidth = std::max(w, 4.0f);
  const float h = pixelsPerSemitone;
  const float y = midiToY(note.getAdjustedMidiNote());

  juce::Rectangle<float> shadowBounds(x, y, renderedWidth, h);
  const float *samples = nullptr;
  int totalSamples = 0;
  int startSample = 0;
  int endSample = 0;
  if (audioData.waveform.getNumSamples() > 0)
  {
    samples = audioData.waveform.getReadPointer(0);
    totalSamples = audioData.waveform.getNumSamples();
    startSample = static_cast<int>(noteStartTime * audioData.sampleRate);
    endSample = static_cast<int>(noteEndTime * audioData.sampleRate);
    startSample = std::max(0, std::min(startSample, totalSamples - 1));
    endSample = std::max(startSample + 1, std::min(endSample, totalSamples));
  }

  if (samples && totalSamples > 0 && w > 2.0f && endSample > startSample)
  {
    const int pointCount =
        std::max(2, std::min(512, static_cast<int>(std::ceil(w)) + 1));
    const auto envelope = VisualWaveformEnvelope::build(
        samples, totalSamples, startSample, endSample, pointCount,
        renderedWidth, audioData.sampleRate, pixelsPerSecond, true, 1.0f, {},
        pitchToolController && project
            ? pitchToolController->getGainPreview(*project)
            : nullptr);
    const float maxSample =
        envelope.empty()
            ? 0.0f
            : *std::max_element(envelope.begin(), envelope.end());

    const float centreY = y + h * 0.5f;
    const float waveHeight = h * 3.0f * coordMapper->getBlobHeightScale();
    shadowBounds = juce::Rectangle<float>(x, centreY - maxSample * waveHeight * 0.5f,
                                          renderedWidth, maxSample * waveHeight);
  }

  shadowBounds = shadowBounds.expanded(4.0f, 4.0f);
  if (shadowBounds.getWidth() < PitchToolHandles::buttonGroupWidth)
  {
    const float centreX = shadowBounds.getCentreX();
    shadowBounds.setX(centreX - PitchToolHandles::buttonGroupWidth * 0.5f);
    shadowBounds.setWidth(PitchToolHandles::buttonGroupWidth);
  }

  return shadowBounds;
}

juce::Rectangle<float>
PianoRollComponent::getPreviewButtonBounds(const Note &note) const
{
  const auto shadowBounds = getNoteHoverShadowBounds(note);

  constexpr float buttonGap = 4.0f;
  const float buttonWidth = static_cast<float>(previewButtonWidth);
  const float buttonHeight = static_cast<float>(previewButtonHeight);
  const float buttonGroupWidth =
      buttonWidth + buttonGap + static_cast<float>(resetButtonWidth);
  const float buttonX = shadowBounds.getCentreX() - buttonGroupWidth * 0.5f;
  const float buttonY = shadowBounds.getBottom() + 7.0f +
      (editMode == EditMode::Select ? PitchToolHandles::buttonHeight + 10.0f : 0.0f);
  return {buttonX, buttonY, buttonWidth, buttonHeight};
}

juce::Rectangle<float>
PianoRollComponent::getPreviewHoverBounds(const Note &note) const
{
  const float noteStartTime =
      static_cast<float>(framesToSeconds(note.getStartFrame()));
  const float noteEndTime =
      static_cast<float>(framesToSeconds(note.getEndFrame()));
  const float noteX = noteStartTime * pixelsPerSecond;
  const float noteW = std::max((noteEndTime - noteStartTime) * pixelsPerSecond,
                               4.0f);
  const float noteY = midiToY(note.getAdjustedMidiNote());
  const juce::Rectangle<float> noteBounds(noteX, noteY, noteW,
                                          pixelsPerSemitone);

  return noteBounds.getUnion(getPreviewButtonBounds(note))
      .getUnion(getResetButtonBounds(note))
      .expanded(4.0f);
}

juce::Rectangle<float>
PianoRollComponent::getResetButtonBounds(const Note &note) const
{
  constexpr float buttonGap = 4.0f;
  auto bounds = getPreviewButtonBounds(note);
  return {bounds.getRight() + buttonGap, bounds.getY(),
          static_cast<float>(resetButtonWidth),
          static_cast<float>(resetButtonHeight)};
}

juce::Rectangle<int>
PianoRollComponent::getPreviewButtonLocalBounds(const Note &note) const
{
  const auto bounds =
      getPreviewButtonBounds(note)
          .translated(static_cast<float>(pianoKeysWidth) -
                          static_cast<float>(scrollX),
                      static_cast<float>(getHeaderHeight()) -
                          static_cast<float>(scrollY));
  return {static_cast<int>(std::round(bounds.getX())),
          static_cast<int>(std::round(bounds.getY())), previewButtonWidth,
          previewButtonHeight};
}

juce::Rectangle<int>
PianoRollComponent::getResetButtonLocalBounds(const Note &note) const
{
  const auto bounds =
      getResetButtonBounds(note)
          .translated(static_cast<float>(pianoKeysWidth) -
                          static_cast<float>(scrollX),
                      static_cast<float>(getHeaderHeight()) -
                          static_cast<float>(scrollY));
  return {static_cast<int>(std::round(bounds.getX())),
          static_cast<int>(std::round(bounds.getY())), resetButtonWidth,
          resetButtonHeight};
}

void PianoRollComponent::updatePreviewButtonBounds()
{
  const bool isChangingPitch =
      (selectHandler_ && (selectHandler_->isSingleNoteDragging() ||
                          selectHandler_->getIsDeltaScaleDragging() ||
                          selectHandler_->getIsDeltaOffsetDragging())) ||
      (pitchToolController && pitchToolController->isDragging()) ||
      (pitchEditor && (pitchEditor->isDraggingNote() ||
                       pitchEditor->isDraggingMultiNotes()));

  const bool supportsNoteHoverControls =
      editMode == EditMode::Select || editMode == EditMode::Split ||
      editMode == EditMode::Timing;
  if (!hoveredNote || !project || !supportsNoteHoverControls ||
      isChangingPitch)
  {
    previewButton.setVisible(false);
    resetButton.setVisible(false);
    return;
  }

  const auto previewBounds = getPreviewButtonLocalBounds(*hoveredNote);
  const auto resetBounds = getResetButtonLocalBounds(*hoveredNote);
  const int horizontalScrollBarSize =
      showHorizontalScrollBar ? APP_SCROLLBAR_THICKNESS : 0;
  constexpr int verticalScrollBarSize = APP_SCROLLBAR_THICKNESS;
  const auto mainArea = getLocalBounds()
                            .withTrimmedLeft(pianoKeysWidth)
                            .withTrimmedTop(getHeaderHeight())
                            .withTrimmedBottom(horizontalScrollBarSize)
                            .withTrimmedRight(verticalScrollBarSize);

  previewButton.setBounds(previewBounds);
  previewButton.setVisible(previewBounds.intersects(mainArea));
  resetButton.setBounds(resetBounds);
  resetButton.setVisible(resetBounds.intersects(mainArea));
}

Note *PianoRollComponent::findPreviewButtonNoteAt(float x, float y) const
{
  if (!hoveredNote || !project)
    return nullptr;

  return (getPreviewButtonBounds(*hoveredNote).contains(x, y) ||
          getResetButtonBounds(*hoveredNote).contains(x, y))
             ? hoveredNote
             : nullptr;
}

std::vector<Note *> PianoRollComponent::getResetTargetNotes(Note &note) const
{
  std::vector<Note *> targets{&note};
  if (!project || editMode != EditMode::Select)
    return targets;

  std::vector<Note *> selected;
  for (auto &candidate : project->getNotes())
    if (!candidate.isRest() && candidate.isSelected())
      selected.push_back(&candidate);
  return note.isSelected() && selected.size() > 1 ? selected : targets;
}

void PianoRollComponent::resetNoteEdits(Note &note, NoteRestoreMode mode)
{
  if (!project)
    return;

  const auto targets = getResetTargetNotes(note);
  if (mode == NoteRestoreMode::Amplitude)
  {
    // Volume and sibilant balance are both level edits.
    std::vector<float> volumes, balances, zeros(targets.size(), 0.0f);
    std::vector<NoteShape> shapes, flat(targets.size());
    for (const auto* target : targets)
    {
      volumes.push_back(target->getVolumeDb());
      balances.push_back(target->getSibilantBalance());
      shapes.push_back(target->getShape());
    }
    if (volumes == zeros && balances == zeros && shapes == flat) return;
    applyAction(gainedit::noteGains(
        *project, targets, volumes, zeros, balances, zeros,
        pitchToolController->onAmplitudeEdited, "Restore Amplitude", shapes, flat));
    return;
  }

  const bool all = mode == NoteRestoreMode::All;
  applyAction(std::make_unique<ResetNoteEditsAction>(
      *project, targets, all || mode == NoteRestoreMode::Pitch,
      all || mode == NoteRestoreMode::Formant, all,
      all ? "Restore All Edits" : mode == NoteRestoreMode::Formant
          ? "Restore Formant" : "Restore Pitch",
      all ? createResetTimingAction(note) : nullptr));
}

bool PianoRollComponent::hasUnappliedDrawing() const
{
  return pitchDrawingHandler_ != nullptr && pitchDrawingHandler_->isActive();
}

CommandHost::Chords PianoRollComponent::getChords()
{
  const auto grid = getChordGrid();
  CommandHost::Chords chords;
  chords.shown = chordLane->getChords(grid);
  chords.fromHost = chordLane->showsHostChords();
  if (project != nullptr && project->isPolyphonic() && !chords.fromHost)
  {
    chords.detected = chordLane->getDetectedChords(grid);
    chords.boundaries = chordLane->isSegmentedByUser() ? project->getChordBoundaries()
                                                       : chordLane->getShownBoundaries(grid);
  }
  chords.flats = chordLane->prefersFlats();
  return chords;
}

void PianoRollComponent::polyphonicEditsChanged()
{
  polyphonicLayer->dropMissingCopies();
  chordLane->setHover(std::nullopt, std::nullopt);
  repaint();
  if (onPolyphonicSelectionChanged)
    onPolyphonicSelectionChanged();
}

void PianoRollComponent::selectNotes(const std::vector<juce::int64> &ids)
{
  if (project == nullptr)
    return;
  if (project->isPolyphonic())
  {
    polyphonicLayer->clearSelection();
    for (const auto id : ids)
      polyphonicLayer->select(static_cast<int>(id), true);
  }
  else
  {
    project->deselectAllNotes();
    Note *only = nullptr;
    for (const auto id : ids)
      if (auto *note = project->findNoteById(id))
      {
        note->setSelected(true);
        only = ids.size() == 1 ? note : nullptr;
      }
    if (onNoteSelected)
      onNoteSelected(only);
    updatePitchToolHandlesFromSelection();
    updatePreviewButtonBounds();
  }
  repaint();
}

void PianoRollComponent::showTimeRange(double fromSeconds, double toSeconds)
{
  const double width = std::max(1, getVisibleContentWidth());
  // A little room either side.
  const double margin = (toSeconds - fromSeconds) * 0.05;
  setPixelsPerSecond(static_cast<float>(width / (toSeconds - fromSeconds + 2.0 * margin)));
  setScrollX((fromSeconds - margin) * pixelsPerSecond);
  if (onZoomChanged)
    onZoomChanged(pixelsPerSecond);
  if (onScrollChanged)
    onScrollChanged(scrollX);
}

void PianoRollComponent::applyAction(std::unique_ptr<UndoableAction> action)
{
  if (!action)
    return;

  // Same order as MainComponent::undo(): drop any transient drawing preview,
  // change the data, record history, then let the shared post-history path
  // refresh the UI and trigger the render.
  cancelPitchDrawingPreview();
  const bool requiresResynthesis = action->requiresAudioResynthesis();
  LOG("history: apply " + action->getName());
  action->redo();
  if (undoManager)
    undoManager->addAction(std::move(action));

  updatePitchToolHandlesFromSelection();
  updatePreviewButtonBounds();

  if (onHistoryActionApplied)
  {
    onHistoryActionApplied(requiresResynthesis);
    return;
  }

  // No host wiring (e.g. a bare component): keep the old behaviour.
  invalidateBasePitchCache();
  if (onPitchEdited)
    onPitchEdited();
  if (requiresResynthesis && onPitchEditFinished)
    onPitchEditFinished();
  repaint();
}

void PianoRollComponent::refreshLocalisedText()
{
  previewButton.setTooltip(TR("tooltip.context_audition"));
  previewButton.setTitle(TR("tooltip.context_audition"));
  resetButton.setTooltip(TR("tooltip.restore_original"));
  resetButton.setTitle(TR("tooltip.restore_original"));
}

bool PianoRollComponent::hasResettableEdits(Note &note) const
{
  const auto targets = getResetTargetNotes(note);
  return std::any_of(targets.begin(), targets.end(), [](const Note* n)
  {
    return n != nullptr &&
           (hasPitchEdits(*n) || hasFormantEdits(*n) ||
            hasAmplitudeEdits(*n) || hasTimingEdits(*n));
  });
}

void PianoRollComponent::showResetMenu(Note &note)
{
  juce::PopupMenu menu;
  menu.setLookAndFeel(&pitchPopupMenu::getLookAndFeel());
  const auto targets = getResetTargetNotes(note);
  const auto anyTarget = [&targets](bool (*predicate)(const Note&))
  {
    return std::any_of(targets.begin(), targets.end(),
                       [predicate](const Note* n) { return n && predicate(*n); });
  };
  const bool pitchChanged = anyTarget(hasPitchEdits);
  const bool formantChanged = anyTarget(hasFormantEdits);
  const bool amplitudeChanged = anyTarget(hasAmplitudeEdits);
  const bool timingChanged = anyTarget(hasTimingEdits);
  const bool anyChanged =
      pitchChanged || formantChanged || amplitudeChanged || timingChanged;

  const auto addItem = [&menu](int id, const juce::String& label, bool enabled)
  {
    juce::PopupMenu::Item item(label);
    item.itemID = id;
    item.isEnabled = enabled;
    item.customComponent = std::make_unique<pitchPopupMenu::MenuItemComponent>(
        label, false, std::function<void()>{}, false).release();
    menu.addItem(std::move(item));
  };
  addItem(1, TR("restore.pitch"), pitchChanged);
  addItem(3, TR("restore.formant"), formantChanged);
  addItem(4, TR("restore.amplitude"), amplitudeChanged);
  addItem(2, TR("restore.timing"), timingChanged);
  menu.addSeparator();
  addItem(5, TR("restore.all"), anyChanged);

  juce::Component::SafePointer<PianoRollComponent> safeThis(this);
  Note* notePtr = &note;
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&resetButton),
                     [safeThis, notePtr](int result)
  {
    if (safeThis == nullptr)
      return;
    if (!safeThis->project || result == 0)
    {
      AccessibilityUI::restoreAccessibilityFocusAfterPopup(
          *safeThis, result == 0 ? TR("dialog.cancel") : juce::String{});
      return;
    }
    auto& notes = safeThis->project->getNotes();
    if (std::none_of(notes.begin(), notes.end(),
                     [notePtr](const Note& candidate)
                     { return &candidate == notePtr; }))
    {
      AccessibilityUI::restoreAccessibilityFocusAfterPopup(*safeThis);
      return;
    }
    if (result == 1)
      safeThis->resetNoteEdits(*notePtr);
    else if (result == 2)
      safeThis->resetNoteTiming(*notePtr);
    else if (result == 3)
      safeThis->resetNoteEdits(*notePtr, NoteRestoreMode::Formant);
    else if (result == 4)
      safeThis->resetNoteEdits(*notePtr, NoteRestoreMode::Amplitude);
    else if (result == 5)
      safeThis->resetNoteEdits(*notePtr, NoteRestoreMode::All);
    if (safeThis != nullptr)
      AccessibilityUI::restoreAccessibilityFocusAfterPopup(*safeThis);
  });
}

std::unique_ptr<UndoableAction> PianoRollComponent::createResetTimingAction(Note &note)
{
  if (!project)
    return {};

  auto& notes = project->getNotes();
  const auto targets = getResetTargetNotes(note);
  std::unordered_set<Note*> targetSet(targets.begin(), targets.end());
  std::unordered_map<Note*, NoteTimingState> desired;
  auto ensureDesired = [&](Note* candidate) -> NoteTimingState&
  {
    auto [it, inserted] = desired.emplace(
        candidate, NoteTimingState::capture(*candidate));
    juce::ignoreUnused(inserted);
    return it->second;
  };

  // Selected notes restore their own immutable ranges. Shared-boundary
  // companions outside the selection follow the restored selected edge.
  for (auto* target : targets)
  {
    if (!target)
      continue;

    Note* previous = nullptr;
    Note* next = nullptr;
    for (auto& candidate : notes)
    {
      if (&candidate == target || candidate.isRest())
        continue;
      if (candidate.getEndFrame() <= target->getStartFrame() &&
          (!previous || candidate.getEndFrame() > previous->getEndFrame()))
        previous = &candidate;
      if (candidate.getStartFrame() >= target->getEndFrame() &&
          (!next || candidate.getStartFrame() < next->getStartFrame()))
        next = &candidate;
    }

    const bool sharesLeftBoundary =
        previous && previous->getEndFrame() == target->getStartFrame();
    const bool sharesRightBoundary =
        next && next->getStartFrame() == target->getEndFrame();

    auto& targetState = ensureDesired(target);
    targetState.startFrame = target->getSrcStartFrame();
    targetState.endFrame = target->getSrcEndFrame();
    if (sharesLeftBoundary && targetSet.count(previous) == 0)
      ensureDesired(previous).endFrame = targetState.startFrame;
    if (sharesRightBoundary && targetSet.count(next) == 0)
      ensureDesired(next).startFrame = targetState.endFrame;
  }

  std::vector<NoteTimingState> before;
  std::vector<NoteTimingState> after;
  before.reserve(desired.size());
  after.reserve(desired.size());
  for (const auto& [affectedNote, targetState] : desired)
  {
    before.push_back(NoteTimingState::capture(*affectedNote));
    after.push_back(targetState);
  }

  return std::make_unique<TimingAction>(
      *project, std::move(before), std::move(after), "Restore Timing");
}

void PianoRollComponent::resetNoteTiming(Note &note)
{
  applyAction(createResetTimingAction(note));
}

void PianoRollComponent::triggerPreviewForNote(Note &note)
{
  if (!project)
    return;

  auto &notes = project->getNotes();
  auto it = std::find_if(notes.begin(), notes.end(),
                         [&note](const Note &candidate)
                         { return &candidate == &note; });
  if (it == notes.end())
    return;

  const auto sourceRegion = timingRegions::getSourceRegion(*project, note);

  auto isInSameRegion = [&](const Note &candidate)
  {
    return timingRegions::belongsTo(candidate, sourceRegion);
  };

  Note *startNote = &note;
  Note *endNote = &note;

  for (auto prev = it; prev != notes.begin();)
  {
    --prev;
    if (!prev->isRest() && isInSameRegion(*prev))
    {
      startNote = &(*prev);
      break;
    }
  }

  for (auto next = std::next(it); next != notes.end(); ++next)
  {
    if (!next->isRest() && isInSameRegion(*next))
    {
      endNote = &(*next);
      break;
    }
  }

  const int startFrame = std::max(0, startNote->getStartFrame());
  const int endFrame = std::max(startFrame, endNote->getEndFrame());
  setPreviewPlaybackState(endFrame > startFrame, startFrame, endFrame);

  if (endFrame > startFrame && onPreviewRegionRequested)
    onPreviewRegionRequested(startFrame, endFrame);
}

void PianoRollComponent::setPreviewPlaybackState(bool active, int startFrame,
                                                 int endFrame)
{
  previewPlaybackActive = active && endFrame > startFrame;
  previewPlaybackStartFrame = previewPlaybackActive ? startFrame : 0;
  previewPlaybackEndFrame = previewPlaybackActive ? endFrame : 0;
  previewPlaybackCurrentTime =
      previewPlaybackActive ? framesToSeconds(startFrame) : 0.0;
  repaint();
}

void PianoRollComponent::setPreviewPlaybackPosition(double timeSeconds)
{
  if (!previewPlaybackActive)
    return;

  if (std::abs(previewPlaybackCurrentTime - timeSeconds) < 0.0001)
    return;

  previewPlaybackCurrentTime = timeSeconds;
  repaint();
}

void PianoRollComponent::setHoveredNote(Note *note)
{
  if (hoveredNote == note)
    return;

  hoveredNote = note;
  hoveredNoteId = note != nullptr ? note->getId() : 0;
  updatePitchToolHandlesFromSelection();
  updatePreviewButtonBounds();
  repaint();
}

bool PianoRollComponent::splitNote(Note &note, int frame)
{
  cancelPitchDrawingPreview();
  return noteSplitter->splitNoteAtFrame(&note, frame);
}

bool PianoRollComponent::mergeNotes(Note &first, Note &second)
{
  cancelPitchDrawingPreview();
  return noteSplitter->mergeNotes(&first, &second);
}

void PianoRollComponent::levelsChanged()
{
  if (pitchToolController && pitchToolController->onAmplitudeEdited)
    pitchToolController->onAmplitudeEdited();
}

void PianoRollComponent::noteListChanged()
{
  // Notes were added or removed, so the others moved in memory: the pointers
  // kept between mouse events are stale and must not be read, only replaced.
  hoveredNote = project != nullptr && hoveredNoteId != 0
                    ? project->findNoteById(hoveredNoteId)
                    : nullptr;
  if (hoveredNote == nullptr)
    hoveredNoteId = 0;
  if (splitHandler_)
    splitHandler_->cancel();
  updatePitchToolHandlesFromSelection();
  updatePreviewButtonBounds();
}

void PianoRollComponent::updateScrollBars()
{
  if (project)
  {
    float totalHeight = (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * pixelsPerSemitone;

    int visibleWidth = getVisibleContentWidth();
    int visibleHeight = getVisibleContentHeight();
    scrollX = clampScrollX(scrollX);
    coordMapper->setScrollX(scrollX);

    horizontalScrollBar.setRangeLimits(
        getTimelineStart() * pixelsPerSecond,
        std::max(getTimelineStart() * pixelsPerSecond +
                     static_cast<double>(visibleWidth),
                 getTimelineDuration() * pixelsPerSecond));
    horizontalScrollBar.setCurrentRange(scrollX, visibleWidth);

    verticalScrollBar.setRangeLimits(0, totalHeight);
    verticalScrollBar.setCurrentRange(scrollY, visibleHeight);
  }
}

double PianoRollComponent::getTimelineStart() const
{
  // Clip mode: the canvas starts at the modification's own time zero.
  // Track mode: it starts at the host's time zero, which in the active
  // modification's time can be negative (a region placed later in the song
  // than its offset in the take) or positive.
  return trackViewMode ? timelineToProject(0.0) : 0.0;
}

double PianoRollComponent::getTimelineDuration() const
{
  if (trackViewMode)
  {
    // The track's extent: every region on it plus the active region. The
    // rest of the active take is hidden in Track mode, so it does not extend
    // the timeline.
    double end = std::max(liveTimelineEndSeconds, hostTimelineEndSeconds);
    if (regionPreviewsEndSeconds > 0.0)
      end = std::max(end, timelineToProject(regionPreviewsEndSeconds));
    if (const auto span = getTrackModeActiveSpan())
      end = std::max(end, span->second);
    else if (project != nullptr)
      end = std::max(end, static_cast<double>(
                              project->getAudioData().getDuration()));
    end += getTimelineBarSeconds();
    return std::max(end, getTimelineStart() + getTimelineBarSeconds());
  }

  const double projectDuration =
      project ? static_cast<double>(project->getAudioData().getDuration()) : 0.0;
  double timelineDuration =
      std::max({projectDuration, liveTimelineEndSeconds, hostTimelineEndSeconds});

  // ARA region projects contain a playback range; give the editor one full bar
  // of writable-looking canvas after the real project end without extending
  // the underlying audio or playback range. A polyphonic take gets the same
  // bar, as room to lengthen a note past the end of the recording (the
  // render then makes the take longer).
  if (project != nullptr &&
      (!project->getAudioData().playbackRegionRanges.empty() ||
       project->isPolyphonic()))
    timelineDuration += getTimelineBarSeconds();

  return timelineDuration;
}

double PianoRollComponent::getTimelineLength() const
{
  return std::max(0.0, getTimelineDuration() - getTimelineStart());
}

double PianoRollComponent::clampScrollX(double x) const
{
  const double minScrollX = getTimelineStart() * pixelsPerSecond;
  const double maxScrollX =
      std::max(minScrollX, getTimelineDuration() * pixelsPerSecond -
                               static_cast<double>(getVisibleContentWidth()));
  return juce::jlimit(minScrollX, maxScrollX, x);
}

std::optional<std::pair<double, double>>
PianoRollComponent::getTrackModeActiveSpan() const
{
  if (!trackViewMode || project == nullptr)
    return std::nullopt;
  const auto &ranges = project->getAudioData().playbackRegionRanges;
  if (ranges.empty() || ranges.front().second <= ranges.front().first)
    return std::nullopt;
  return ranges.front();
}

void PianoRollComponent::setTrackViewMode(bool shouldShowTrack)
{
  if (trackViewMode == shouldShowTrack)
    return;

  trackViewMode = shouldShowTrack;
  refreshBeatGridOrigin();
  if (coordMapper)
    coordMapper->setViewStartSeconds(getTimelineStart());
  waveformBackgroundRenderer->setProjectDrawRange(getTrackModeActiveSpan());
  invalidateWaveformCache();
  setHoveredNote(nullptr);
  updateScrollBars();
  updatePreviewButtonBounds();
  repaint();
}

void PianoRollComponent::reapplyBasePitchForNote(Note *note)
{
  if (!note || !project)
    return;

  auto &audioData = project->getAudioData();
  int startFrame = note->getStartFrame();
  int endFrame = note->getEndFrame();
  int f0Size = static_cast<int>(audioData.f0.size());

  // Reapply base + delta from dense curves
  for (int i = startFrame; i < endFrame && i < f0Size; ++i)
  {
    float base = (i < static_cast<int>(audioData.basePitch.size()))
                     ? audioData.basePitch[static_cast<size_t>(i)]
                     : 0.0f;
    float delta = (i < static_cast<int>(audioData.deltaPitch.size()))
                      ? audioData.deltaPitch[static_cast<size_t>(i)]
                      : 0.0f;
    audioData.f0[i] = midiToFreq(base + delta);
  }

  // Always set F0 dirty range for synthesis (needed for undo/redo to trigger
  // resynthesis)
  project->markNoteEditDirtyRange(startFrame, endFrame);

  // Trigger repaint
  repaint();
}

void PianoRollComponent::cancelPitchDrawingPreview()
{
  if (pitchDrawingHandler_ && pitchDrawingHandler_->isActive())
    pitchDrawingHandler_->cancel();
}

void PianoRollComponent::updatePitchDrawingConfirmationPopup()
{
  if (!pitchDrawingConfirmationPanel)
    return;

  const bool shouldShow = editMode == EditMode::PitchDrawing && pitchDrawingHandler_ &&
                          pitchDrawingHandler_->hasAnchors();
  pitchDrawingConfirmationPanel->setVisible(shouldShow);
  if (!shouldShow)
    return;

  constexpr int popupWidth = 213;
  constexpr int popupHeight = 30;
  const int canvasWidth = getVisibleContentWidth();
  const int popupX = pianoKeysWidth + std::max(0, (canvasWidth - popupWidth) / 2);
  pitchDrawingConfirmationPanel->setBounds(popupX, getHeaderHeight() + 10,
                                     std::min(popupWidth, canvasWidth),
                                     popupHeight);
  pitchDrawingConfirmationPanel->toFront(false);
}

void PianoRollComponent::showPolyphonicMenu(float worldX, float worldY)
{
  auto &layer = *polyphonicLayer;
  const int hit = layer.noteAt(worldX, worldY);
  if (hit != -1 && layer.getSelection().count(hit) == 0)
  {
    layer.select(hit, false);
    repaint();
  }

  enum MenuItem
  {
    restoreOriginal = 1, // All Edits
    deactivateNotes,
    cutNotes,
    copyNotes,
    pasteNotes,
    deleteNotes,
    selectAllNotes,
    restorePitch,
    restoreAmplitude,
    restoreTiming,
    restoreFormant
  };
  using Aspect = PolyphonicNoteLayer::RestoreAspect;

  // The vocal editor's popup look (pitchPopupMenu, as its Restore Original
  // menu): its rounded panel, rows and highlight, with the keys shown.
  const auto primary = juce::ModifierKeys(
#if JUCE_MAC
      juce::ModifierKeys::commandModifier
#else
      juce::ModifierKeys::ctrlModifier
#endif
  );
  const auto addItem = [](juce::PopupMenu &to, int id, const juce::String &text, bool enabled,
                          std::optional<juce::KeyPress> key = std::nullopt,
                          std::unique_ptr<juce::PopupMenu> subMenu = nullptr) {
    juce::PopupMenu::Item entry(text);
    entry.itemID = id;
    entry.isEnabled = enabled;
    entry.subMenu = std::move(subMenu);
    auto row = std::make_unique<pitchPopupMenu::MenuItemComponent>(
        text, false, std::function<void()>{}, false);
    if (key)
      row->setShortcutText(key->getTextDescriptionWithIcons());
    entry.customComponent = row.release();
    to.addItem(std::move(entry));
  };

  const bool hasSelection = !layer.getSelection().empty();
  // Only deleted (muted) notes selected: Delete becomes Resume (as the
  // Delete key, it brings them back with their other edits) and there is
  // nothing to restore.
  bool allDeleted = hasSelection;
  {
    const auto &edits = layer.currentEdits();
    for (int key : layer.getSelection())
    {
      const auto it = edits.find(key);
      allDeleted = allDeleted && it != edits.end() && it->second.mute;
    }
  }
  juce::PopupMenu menu;
  menu.setLookAndFeel(&pitchPopupMenu::getLookAndFeel());
  // Assignment mode edits the detection: the selection can be deactivated
  // (edits are hidden there, so there is nothing to copy, paste or restore).
  if (layer.isAssignmentMode())
  {
    addItem(menu, deactivateNotes, TR("polyphonic.deactivate_notes"), hasSelection,
            juce::KeyPress(juce::KeyPress::deleteKey));
    menu.addSeparator();
    addItem(menu, selectAllNotes, TR("canvas.select_all"), true, juce::KeyPress('a', primary, 0));
  }
  else
  {
    // Paste puts copies of the copied notes at the playhead (snapped with
    // Drag Snap, as a dragged note's start is), on top of the
    // take (the originals stay); Cut copies and deletes. Delete, as the
    // Delete key: pasted notes go, other notes are muted (or unmuted when the
    // selection is all muted).
    addItem(menu, cutNotes, TR("polyphonic.cut"), layer.canCopySelection(),
            juce::KeyPress('x', primary, 0));
    addItem(menu, copyNotes, TR("polyphonic.copy"), layer.canCopySelection(),
            juce::KeyPress('c', primary, 0));
    addItem(menu, deleteNotes, allDeleted ? TR("polyphonic.resume") : TR("polyphonic.delete"),
            hasSelection, juce::KeyPress(juce::KeyPress::deleteKey));
    addItem(menu, pasteNotes, TR("polyphonic.paste"), layer.canPaste(),
            juce::KeyPress('v', primary, 0));
    menu.addSeparator();
    addItem(menu, selectAllNotes, TR("canvas.select_all"), true, juce::KeyPress('a', primary, 0));

    // Restore Original, by what the selected notes have changed (as the
    // vocal editor's restore menu). Kept, but inactive, for deleted notes only.
    const bool pitch = layer.selectionHasEdits(Aspect::pitch);
    const bool amplitude = layer.selectionHasEdits(Aspect::amplitude);
    const bool timing = layer.selectionHasEdits(Aspect::timing);
    const bool any = layer.selectionHasEdits(Aspect::all);
    auto restore = std::make_unique<juce::PopupMenu>();
    restore->setLookAndFeel(&pitchPopupMenu::getLookAndFeel());
    addItem(*restore, restorePitch, TR("restore.pitch"), pitch);
    addItem(*restore, restoreFormant, TR("restore.formant"), layer.selectionHasEdits(Aspect::formant));
    addItem(*restore, restoreAmplitude, TR("restore.amplitude"), amplitude);
    addItem(*restore, restoreTiming, TR("restore.timing"), timing);
    restore->addSeparator();
    addItem(*restore, restoreOriginal, TR("restore.all"), any);
    addItem(menu, 0, TR("tooltip.restore_original"), any && !allDeleted, std::nullopt,
            std::move(restore));
  }

  juce::Component::SafePointer<PianoRollComponent> safeThis(this);
  menu.showMenuAsync(juce::PopupMenu::Options().withDeletionCheck(*this),
                     [safeThis](int result) {
                       if (safeThis == nullptr)
                         return;
                       if (result == 0 || !safeThis->isPolyphonicActive())
                       {
                         AccessibilityUI::restoreAccessibilityFocusAfterPopup(
                             *safeThis, result == 0 ? TR("dialog.cancel") : juce::String{});
                         return;
                       }
                       auto &l = *safeThis->polyphonicLayer;
                       switch (result)
                       {
                         case deactivateNotes:  l.deactivateSelection(); break;
                         case cutNotes:         l.cutSelection(); break;
                         case copyNotes:        l.copySelection(); break;
                         case pasteNotes:       l.pasteAt(safeThis->polyphonicPasteTime()); break;
                         case deleteNotes:      l.toggleMuteSelection(); break;
                         case selectAllNotes:   l.selectAll(); break;
                         case restorePitch:     l.restoreSelection(Aspect::pitch); break;
                         case restoreFormant:   l.restoreSelection(Aspect::formant); break;
                         case restoreAmplitude: l.restoreSelection(Aspect::amplitude); break;
                         case restoreTiming:    l.restoreSelection(Aspect::timing); break;
                         case restoreOriginal:  l.restoreSelection(Aspect::all); break;
                         default: break;
                       }
                       if (safeThis != nullptr)
                       {
                         safeThis->repaint();
                         AccessibilityUI::restoreAccessibilityFocusAfterPopup(*safeThis);
                       }
                     });
}

ChordLane::Hit PianoRollComponent::chordLaneHit(int screenX)
{
  return chordLane->hitTest(screenX, getWidth(), APP_SCROLLBAR_THICKNESS, getChordGrid());
}

std::optional<double> PianoRollComponent::chordSplitTime(double projectSeconds,
                                                         const polyphonic::ChordSpan &span) const
{
  double t = projectSeconds;
  if (canSnapTimeToTimelineGrid())
    t = coordMapper->snapProjectTimeToTimelineGrid(t, getTimelineGridSeconds());
  // A split on (or next to) an edge would make an empty chord.
  constexpr double minimum = 0.02;
  if (!(t > span.startSeconds + minimum && t < span.endSeconds - minimum))
    return std::nullopt;
  return t;
}

void PianoRollComponent::splitChordAt(double projectSeconds)
{
  const auto grid = getChordGrid();
  const auto *span = chordLane->chordAt(projectSeconds, grid);
  if (span == nullptr || chordLane->showsHostChords())
    return;
  const auto t = chordSplitTime(projectSeconds, *span);
  if (!t)
    return;
  auto boundaries = chordLane->isSegmentedByUser() ? project->getChordBoundaries()
                                                   : chordLane->getShownBoundaries(grid);
  boundaries.insert(std::upper_bound(boundaries.begin(), boundaries.end(), *t), *t);
  setChordSegmentation(std::move(boundaries), TR("chord_track.split"));
}

void PianoRollComponent::mergeChordsAt(double boundarySeconds)
{
  if (chordLane->showsHostChords())
    return;
  const auto grid = getChordGrid();
  auto boundaries = chordLane->isSegmentedByUser() ? project->getChordBoundaries()
                                                   : chordLane->getShownBoundaries(grid);
  const auto it = std::find(boundaries.begin(), boundaries.end(), boundarySeconds);
  // Only where two chords meet: not the first chord's start or the last one's end.
  if (it == boundaries.end() || it == boundaries.begin() || std::next(it) == boundaries.end())
    return;
  boundaries.erase(it);
  setChordSegmentation(std::move(boundaries), TR("chord_track.merge"));
}

void PianoRollComponent::setChordSegmentation(std::vector<double> boundaries,
                                              const juce::String &name)
{
  if (project == nullptr)
    return;
  auto before = project->getChordBoundaries();
  project->setChordBoundaries(std::move(boundaries));
  auto after = project->getChordBoundaries();
  if (after == before)
    return;
  if (undoManager)
  {
    juce::Component::SafePointer<PianoRollComponent> safeThis(this);
    undoManager->addAction(std::make_unique<ChordBoundariesAction>(
        *project, std::move(before), std::move(after), name, [safeThis]() {
          if (safeThis != nullptr)
            safeThis->repaint();
        }));
  }
  chordLane->setHover(std::nullopt, std::nullopt);
  repaint();
}

void PianoRollComponent::beginChordEdgeDrag(bool start, double edgeSeconds)
{
  if (project == nullptr)
    return;
  chordEdgeBefore = project->getChordBoundaries();
  chordEdgeBase = chordLane->isSegmentedByUser() ? chordEdgeBefore
                                                 : chordLane->getShownBoundaries(getChordGrid());
  const auto it = std::find(chordEdgeBase.begin(), chordEdgeBase.end(), edgeSeconds);
  if (chordEdgeBase.size() < 2 || it == chordEdgeBase.end())
    return;
  chordEdgeIndex = static_cast<size_t>(it - chordEdgeBase.begin());
  // The chord lies after its start, before its end.
  if ((start && chordEdgeIndex + 1 >= chordEdgeBase.size()) || (!start && chordEdgeIndex == 0))
    return;
  chordEdgeDragging = true;
  chordEdgeIsStart = start;
  chordLane->setHover(std::nullopt, std::nullopt);
}

void PianoRollComponent::dragChordEdge(const juce::MouseEvent &e)
{
  if (project == nullptr || chordEdgeBase.size() < 2)
    return;
  const float adjustedX = e.x - pianoKeysWidth + static_cast<float>(scrollX);
  const double t = snapDragTime(xToTime(adjustedX), e.mods);
  constexpr double minimum = 0.05; // the chord keeps some length
  const size_t i = chordEdgeIndex;
  auto working = chordEdgeBase;
  if (chordEdgeIsStart)
  {
    // As far back as the gap before it goes (closing it), or the track's start.
    const double lo = i > 0 ? working[i - 1] : getTimelineStart();
    working[i] = std::min(working[i + 1] - minimum, std::max(lo, t));
  }
  else
  {
    const double hi = i + 1 < working.size() ? working[i + 1]
                                             : std::numeric_limits<double>::max();
    working[i] = std::max(working[i - 1] + minimum, std::min(hi, t));
  }
  // A gap closed: its two ends are one boundary now.
  working.erase(std::unique(working.begin(), working.end()), working.end());
  project->setChordBoundaries(std::move(working));
  repaint();
}

void PianoRollComponent::finishChordEdgeDrag()
{
  chordEdgeDragging = false;
  if (project == nullptr)
    return;
  auto after = project->getChordBoundaries();
  if (after != chordEdgeBefore && undoManager)
  {
    juce::Component::SafePointer<PianoRollComponent> safeThis(this);
    undoManager->addAction(std::make_unique<ChordBoundariesAction>(
        *project, chordEdgeBefore, std::move(after), TR("chord_track.resize"), [safeThis]() {
          if (safeThis != nullptr)
            safeThis->repaint();
        }));
  }
  repaint();
}

void PianoRollComponent::updateChordLaneHover(const juce::MouseEvent &e)
{
  std::optional<double> split, merge;
  if (coordMapper->isChordLaneVisible() && !chordLane->showsHostChords() &&
      !polyphonicLayer->isAssignmentMode() && e.x >= pianoKeysWidth &&
      e.y >= rulerHeight && e.y < getHeaderHeight())
  {
    const auto hit = chordLaneHit(e.x);
    const double time = xToTime(static_cast<float>(e.x - pianoKeysWidth) + static_cast<float>(scrollX));
    if (hit.kind == ChordLane::Hit::Kind::Boundary)
      merge = hit.boundarySeconds;
    else if (hit.kind == ChordLane::Hit::Kind::Chord)
      if (const auto *span = chordLane->chordAt(time, getChordGrid()))
        split = chordSplitTime(time, *span);
  }
  if (chordLane->setHover(split, merge))
    repaint();
}

void PianoRollComponent::showChordEditor(double projectSeconds)
{
  if (!isPolyphonicActive() || polyphonicLayer->isAssignmentMode() || project == nullptr ||
      chordLane->showsHostChords())
    return;

  const auto grid = getChordGrid();
  const auto *shownSpan = chordLane->chordAt(projectSeconds, grid);
  if (shownSpan == nullptr)
    return;
  const polyphonic::ChordSpan shown = *shownSpan;

  // The notes must play a chord there for anything to move (in host mode
  // the host's chord can sit over notes that play none).
  bool playing = false;
  for (const auto &span : chordLane->getDetectedChords(grid))
    playing = playing || (span.endSeconds > shown.startSeconds &&
                          span.startSeconds < shown.endSeconds);
  if (!playing)
  {
    showChordMessage(shown.startSeconds, shown.endSeconds, TR("chord_track.no_chord_played"));
    return;
  }

  if (chordEditor == nullptr)
  {
    chordEditor = std::make_unique<juce::TextEditor>();
    addChildComponent(*chordEditor);
    chordEditor->setLookAndFeel(&chordValueBoxLookAndFeel());
    chordEditor->setFont(AppFont::getFont(ChordLane::getNameFontHeight()));
    chordEditor->setJustification(juce::Justification::centredLeft);
    chordEditor->setBorder({});
    chordEditor->setIndents(4, 0); // the name where the lane writes it
    const auto text = chordLane->getNameColour();
    chordEditor->setColour(juce::TextEditor::textColourId, text);
    chordEditor->setColour(juce::TextEditor::highlightedTextColourId, text);
    chordEditor->setColour(juce::TextEditor::highlightColourId, juce::Colour(0xFF7A7D8Bu));
    // its outline in the name's colour: the one difference from the chord box
    chordEditor->setColour(juce::TextEditor::outlineColourId, text);
    chordEditor->setColour(juce::TextEditor::focusedOutlineColourId, text);
    chordEditor->setColour(juce::CaretComponent::caretColourId, text);
    chordEditor->setSelectAllWhenFocused(true);
    juce::Component::SafePointer<PianoRollComponent> safeThis(this);
    chordEditor->onReturnKey = [safeThis] {
      if (safeThis != nullptr)
        safeThis->commitChordEditor();
    };
    chordEditor->onEscapeKey = [safeThis] {
      if (safeThis != nullptr)
        safeThis->closeChordEditor(true);
    };
    chordEditor->onFocusLost = [safeThis] {
      if (safeThis != nullptr)
        safeThis->closeChordEditor(false);
    };
  }
  chordEditor->setTextToShowWhenEmpty(TR("chord_track.type_hint"), APP_COLOR_TEXT_MUTED);
  chordEditor->setTitle(TR("a11y.edit_chord_prompt"));

  chordEditStart = shown.startSeconds;
  chordEditEnd = shown.endSeconds;
  chordEditInitial = juce::String::fromUTF8(shown.name.c_str());
  chordEditor->setText(chordEditInitial, juce::dontSendNotification);
  layOutChordEditor();
  chordEditor->setVisible(true);
  chordEditor->grabKeyboardFocus();
  chordEditor->selectAll();
}

void PianoRollComponent::layOutChordEditor()
{
  if (chordEditor == nullptr)
    return;
  // Exactly over the chord's box, where it is in view.
  chordEditor->setColour(juce::TextEditor::backgroundColourId, chordLane->getChordFill());
  const auto lane = juce::Rectangle<float>(static_cast<float>(pianoKeysWidth),
                                           static_cast<float>(rulerHeight),
                                           static_cast<float>(getVisibleContentWidth()),
                                           static_cast<float>(chordLaneHeight));
  const double t = std::isfinite(chordEditStart)
                       ? chordEditStart
                       : (std::isfinite(chordEditEnd) ? chordEditEnd - 1.0e-6 : 0.0);
  auto box = chordLane->getChordBox(t, getWidth(), APP_SCROLLBAR_THICKNESS, getChordGrid());
  if (!box && std::isfinite(chordEditEnd))
    box = chordLane->getChordBox(chordEditEnd - 1.0e-6, getWidth(), APP_SCROLLBAR_THICKNESS,
                                 getChordGrid());
  const auto area = box ? box->getIntersection(lane) : lane.reduced(1.0f, 2.0f);
  chordEditor->setBounds(area.getSmallestIntegerContainer());
}

void PianoRollComponent::closeChordEditor(bool refocus)
{
  if (chordEditor == nullptr || !chordEditor->isVisible())
    return;
  chordEditor->setVisible(false);
  if (refocus && isShowing())
    grabKeyboardFocus(); // the piano roll's shortcuts again
}

void PianoRollComponent::commitChordEditor()
{
  if (chordEditor == nullptr || !chordEditor->isVisible())
    return;
  const auto text = chordEditor->getText().trim();
  const double start = chordEditStart, end = chordEditEnd;
  closeChordEditor(true);

  // Return on the name it showed: nothing to do.
  if (text.isEmpty() || text == chordEditInitial)
    return;

  const auto chord = polyphonic::parseChord(text.toStdString());
  if (!chord)
  {
    showChordMessage(start, end, TR("chord_track.unreadable").replace("{text}", text));
    return;
  }
  // As typed, bass included: "Cm" is root position, "Cm/Eb" keeps the inversion.
  retuneChordSpan(start, end, *chord,
                  juce::String::fromUTF8(
                      polyphonic::chordName(*chord, chordLane->prefersFlats()).c_str()));
}

void PianoRollComponent::retuneChordSpan(double startSeconds, double endSeconds,
                                         const polyphonic::Chord &to,
                                         const juce::String &chordName)
{
  if (project == nullptr || !isPolyphonicActive())
    return;
  const auto take = project->getPolyphonicTake();
  if (take == nullptr || take->analysis == nullptr)
    return;

  const auto before = project->getPolyphonicEdits();
  auto after = before;
  int moved = 0;
  std::uint16_t missing = 0;
  // Each detected chord in the span maps its own tones to the new chord.
  const auto spans = chordLane->getDetectedChords(getChordGrid());
  for (const auto &span : spans)
  {
    const double s = std::max(startSeconds, span.startSeconds);
    const double e = std::min(endSeconds, span.endSeconds);
    if (!(e > s))
      continue;
    const auto r = polyphonic::retuneToChord(*take->analysis, after, s, e, span.chord, to);
    after = r.edits;
    moved += r.movedNotes;
    missing = static_cast<std::uint16_t>(missing | r.missing);
  }

  if (after != before)
  {
    project->setPolyphonicEdits(after);
    const auto &now = project->getPolyphonicEdits();
    if (now != before && polyphonicLayer->onEditsCommitted)
      // one undo step and a render, as a note drag commits
      polyphonicLayer->onEditsCommitted(before, now,
                                        TR("chord_track.change_chord") + " " + chordName);
  }

  // Say what the recording could not give.
  if (missing != 0 && to.root >= 0)
  {
    juce::StringArray tones;
    for (int i = 0; i < 12; ++i)
      if ((missing >> i) & 1u)
        tones.add(juce::String::fromUTF8(
            polyphonic::pitchClassName(to.root + i, chordLane->prefersFlats()).c_str()));
    showChordMessage(startSeconds, endSeconds,
                     TR("chord_track.missing_tones").replace("{tones}", tones.joinIntoString(", ")));
  }
  else if (moved == 0)
  {
    showChordMessage(startSeconds, endSeconds,
                     TR("chord_track.already_fits").replace("{chord}", chordName));
  }
  else if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
  {
    // Queue the applied chord announcement so it does not interrupt focus restoration.
    AccessibilityUI::ScreenReaderAnnouncer::announce(*this, chordName, false);
  }
  repaint();
}

void PianoRollComponent::showChordMessage(double startSeconds, double endSeconds,
                                          const juce::String &text)
{
  if (text.isNotEmpty() && AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
    AccessibilityUI::ScreenReaderAnnouncer::announce(*this, text, false);
  if (chordMessage == nullptr)
  {
    chordMessage = std::make_unique<juce::BubbleMessageComponent>(300);
    addChildComponent(*chordMessage);
  }
  // Under the chord, where it is in view.
  const float left = static_cast<float>(pianoKeysWidth);
  const float right = static_cast<float>(pianoKeysWidth + getVisibleContentWidth());
  const auto toScreen = [&](double t) {
    if (!std::isfinite(t))
      return t < 0.0 ? left : right;
    return juce::jlimit(left, right, static_cast<float>(pianoKeysWidth) + timeToX(t) -
                                         static_cast<float>(scrollX));
  };
  const float x0 = toScreen(startSeconds), x1 = toScreen(endSeconds);
  juce::AttributedString message;
  message.append(text, AppFont::getFont(13.0f), APP_COLOR_TEXT_PRIMARY);
  chordMessage->showAt(juce::Rectangle<int>(static_cast<int>(x0), rulerHeight,
                                            std::max(1, static_cast<int>(x1 - x0)),
                                            chordLaneHeight),
                       message, 3500, true, false);
}

void PianoRollComponent::drawSelectionRect(juce::Graphics &g)
{
  if (!boxSelector || !boxSelector->isSelecting())
    return;

  auto rect = boxSelector->getSelectionRect();

  // Draw semi-transparent fill
  g.setColour(juce::Colours::white.withAlpha(0.05f));
  g.fillRect(rect);

  // Draw border
  g.setColour(juce::Colours::white.withAlpha(0.25f));
  g.drawRect(rect, 1.0f);
}
