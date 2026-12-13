#pragma once

#include <map>
#include <optional>

#include "../Audio/EditorController.h"
#include "../Commands/CommandRunner.h"
#include "../Mcp/AppConnection.h"
#include "../Audio/ResampledLoopAudition.h"
#include "IMainView.h"
#include "../Audio/IO/AudioFileManager.h"
#include "../JuceHeader.h"
#include "../Models/Project.h"
#include "../Undo/UndoActions.h"
#include "CustomMenuBarLookAndFeel.h"
#include "CustomTitleBar.h"
#include "Commands.h"
#include "Components/AppFont.h"
#include "Main/MenuHandler.h"
#include "Main/SettingsManager.h"
#include "ParameterPanel.h"
#include "TrackListPanel.h"
#include "PianoRollComponent.h"
#include "PianoRollWorkspaceView.h"
#include "SettingsOverlay.h"
#include "NavigationShortcutsOverlay.h"
#include "ToolbarComponent.h"
#include "Workspace/WorkspaceComponent.h"

#include <atomic>
#include <cstdint>
#include <cmath>
#include <thread>
#include <vector>


class ProgressBackdrop : public juce::Component {
public:
  ProgressBackdrop() {
    setInterceptsMouseClicks(true, true);
  }

  void paint(juce::Graphics &g) override {
    g.fillAll(juce::Colours::black.withAlpha(0.40f));
  }
};

class ProgressPopup : public juce::Component, private juce::Timer {
public:
  void setTitle(const juce::String &newTitle) {
    if (title != newTitle) {
      title = newTitle;
      repaint();
    }
  }

  // Pass a value in [0.0, 1.0] for determinate progress, or < 0.0 for
  // indeterminate animation.
  void setProgress(double newProgress) {
    if (newProgress < 0.0) {
      indeterminate = true;
      progress = 0.0;
    } else {
      indeterminate = false;
      progress = juce::jlimit(0.0, 1.0, newProgress);
    }
    updateAnimationTimer();
    repaint();
  }

  void visibilityChanged() override {
    updateAnimationTimer();
  }

  void paint(juce::Graphics &g) override {
    auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xFF333333u));
    g.fillRoundedRectangle(bounds, 7.0f);

    const auto displayTitle =
        title.isNotEmpty() ? title : TR("progress.analyzing_title");
    g.setColour(juce::Colour(0xFFEFEFEFu));
    g.setFont(AppFont::getFont(16.0f));
    g.drawText(displayTitle,
               getLocalBounds().withHeight(44).translated(0, 4),
               juce::Justification::centred, false);

    auto bar = juce::Rectangle<float>(29.0f, 53.0f, bounds.getWidth() - 58.0f, 20.0f);
    const auto barRadius = bar.getHeight() * 0.5f;
    g.setColour(juce::Colour(0xFF191717u));
    g.fillRoundedRectangle(bar, barRadius);

    auto fillBounds = bar.reduced(2.0f);
    const auto fillRadius = fillBounds.getHeight() * 0.5f;
    if (indeterminate) {
      const auto time = juce::Time::getMillisecondCounter();
      const auto pos = static_cast<float>(time % 1200) / 1200.0f;
      const auto pillW = fillBounds.getWidth() * 0.3f;
      const auto x0 = fillBounds.getX() + (fillBounds.getWidth() + pillW) * pos - pillW;

      juce::Path clipPath;
      clipPath.addRoundedRectangle(fillBounds, fillRadius);
      g.saveState();
      g.reduceClipRegion(clipPath);
      g.setColour(juce::Colour(0xFF9A9A9Au));
      g.fillRoundedRectangle(x0, fillBounds.getY(), pillW, fillBounds.getHeight(), fillRadius);
      g.restoreState();
    } else {
      auto fill = fillBounds.withWidth(fillBounds.getWidth() * static_cast<float>(progress));
      if (fill.getWidth() > 0.0f) {
        g.setColour(juce::Colour(0xFF9A9A9Au));
        g.fillRoundedRectangle(fill, fillRadius);
      }

      g.setColour(juce::Colour(0xFFEFEFEFu));
      g.setFont(juce::Font(juce::FontOptions(12.0f)).boldened());
      g.drawText(juce::String(static_cast<int>(std::round(progress * 100.0))) + "%",
                 bar.toNearestInt(), juce::Justification::centred, false);
    }
  }

private:
  void timerCallback() override {
    if (isVisible() && indeterminate)
      repaint();
    else
      stopTimer();
  }

  void updateAnimationTimer() {
    if (isVisible() && indeterminate) {
      if (!isTimerRunning())
        startTimerHz(30);
    } else if (isTimerRunning()) {
      stopTimer();
    }
  }

  juce::String title;
  double progress = 0.0;
  bool indeterminate = false;
};

class MainComponent : public juce::Component,
                      public juce::Timer,
                      public juce::FileDragAndDropTarget,
                      public juce::ApplicationCommandTarget,
                      public IMainView,
                      private CommandHost {
public:
  explicit MainComponent(bool enableAudioDevice = true);
  ~MainComponent() override;

  void requestClose(std::function<void()> onClose);

  void paint(juce::Graphics &g) override;
  void paintOverChildren(juce::Graphics &g) override;
  void resized() override;

  void timerCallback() override;

  bool keyPressed(const juce::KeyPress &key) override;

  // ApplicationCommandTarget interface
  juce::ApplicationCommandTarget* getNextCommandTarget() override;
  void getAllCommands(juce::Array<juce::CommandID>& commands) override;
  void getCommandInfo(juce::CommandID commandID, juce::ApplicationCommandInfo& result) override;
  bool perform(const ApplicationCommandTarget::InvocationInfo& info) override;

  // Mouse handling for window dragging on macOS
  void mouseDown(const juce::MouseEvent &e) override;
  void mouseDrag(const juce::MouseEvent &e) override;
  void mouseDoubleClick(const juce::MouseEvent &e) override;

  // FileDragAndDropTarget
  bool isInterestedInFileDrag(const juce::StringArray &files) override;
  void filesDropped(const juce::StringArray &files, int x, int y) override;

  // Opens a project or audio file chosen outside the UI (command line, file
  // manager). Ignored in plugin mode and for files that no longer exist.
  void openFileFromPath(const juce::File &file);

  // Moves initial keyboard focus to the pitch editor when the standalone
  // window finishes opening.
  void focusInitialControl();

  // Plugin mode
  bool isPluginMode() const { return !enableAudioDeviceFlag; }
  // Settings only holds debug options in the plug-in, so release plug-ins
  // never open it.
  bool isReleasePluginBuild() const
  {
#if JUCE_DEBUG
    return false;
#else
    return isPluginMode();
#endif
  }
  juce::Component *getComponent() override { return this; }
  Project *getProject() const override {
    return editorController ? editorController->getProject() : nullptr;
  }
  std::unique_ptr<Project>
  exchangeProject(std::unique_ptr<Project> project) override;
  Vocoder *getVocoder() const override {
    return editorController ? editorController->getVocoder() : nullptr;
  }
  void bindBackendController(EditorController *controller) override;
  void bindUndoManager(PitchUndoManager *manager) override;
  MainViewViewportState getViewportState() const override;
  void restoreViewportState(const MainViewViewportState &state) override;
  bool hasAnalyzedProject() const override;
  void bindRealtimeProcessor(RealtimePitchProcessor &processor) override;
  juce::String serializeProjectJson() const override;
  bool restoreProjectJson(const juce::String &json) override;
  bool restoreProjectSnapshot(const Project &project) override;
  void refreshMidiReference() override { parameterPanel.refreshMidiReference(); }
  void setStatusMessage(const juce::String &message) override {
    toolbar.setStatusMessage(message);
  }
  void showAnalysisProgress(double progress) override;
  void hideAnalysisProgress() override;
  void showBackendRender() override;
  void finishBackendRender(bool success) override;
  void setTrackPitchMacroTargets(
      std::function<std::vector<TrackPitchMacroTarget>()> callback) override {
    pianoRoll.getTrackEditTargets = callback;
    pianoRollView.getTrackPitchMacroTargets = std::move(callback);
  }
  void setOnProjectDataChanged(std::function<void()> callback) override {
    onProjectDataChanged = std::move(callback);
  }
  void setOnPitchEditFinished(std::function<void()> callback) override {
    onPitchEditFinished = std::move(callback);
  }
  void setOnRequestBackendRender(
      std::function<void(const Project &)> callback) override {
    onRequestBackendRender = std::move(callback);
  }
  void setOnOriginalPlaybackChanged(std::function<void(bool)> callback) override {
    onOriginalPlaybackChanged = std::move(callback);
    if (onOriginalPlaybackChanged)
      onOriginalPlaybackChanged(polyphonicAssignmentMode);
  }
  void setTrackAnalysisModeHandlers(
      std::function<void(const AnalysisModeState &)> apply,
      std::function<bool()> hasEdits) override {
    onTrackAnalysisModeChange = std::move(apply);
    trackHasEdits = std::move(hasEdits);
  }
  void setOnRequestBackendPreview(
      std::function<void(const Project &, int, int)> callback) override {
    onRequestBackendPreview = std::move(callback);
  }
  void setOnStopBackendPreview(std::function<void()> callback) override {
    onStopBackendPreview = std::move(callback);
  }
  void setOnRequestDragAudition(
      std::function<void(const juce::AudioBuffer<float> &, double, bool)> callback) override {
    onRequestDragAudition = std::move(callback);
  }
  void setOnStopDragAudition(std::function<void()> callback) override {
    onStopDragAudition = std::move(callback);
  }
  void setOnRequestHostPlayState(
      std::function<void(bool)> callback) override {
    onRequestHostPlayState = std::move(callback);
  }
  void setOnRequestHostStop(std::function<void()> callback) override {
    onRequestHostStop = std::move(callback);
  }
  void setOnRequestHostSeek(
      std::function<void(double)> callback) override {
    onRequestHostSeek = std::move(callback);
  }
  void setOnRequestHostLoopRange(
      std::function<void(double, double, bool, bool)> callback) override {
    onRequestHostLoopRange = std::move(callback);
  }
  void setOnRecordArmChanged(std::function<void(bool)> callback) override {
    onRecordArmChanged = std::move(callback);
  }
  void setRecordControlVisible(bool visible) override {
    toolbar.setRecordControlVisible(visible);
  }
  void setClipAccess(std::function<std::vector<MainViewClipEntry>()> list,
                     std::function<bool(const juce::String &)> open) override {
    listClips = std::move(list);
    openClip = std::move(open);
  }
  void updateTrackList(const std::vector<MainViewTrackEntry> &tracks,
                       const juce::String &activeKey) override;
  void setOnTrackSelected(
      std::function<void(const juce::String &)> callback) override {
    trackListPanel.onTrackSelected = std::move(callback);
  }
  void setOnTrackPinChanged(
      std::function<void(const juce::String &, bool)> callback) override {
    trackListPanel.onTrackPinChanged = std::move(callback);
  }
  bool getUseDawTrackColour() const override {
    return trackListPanel.getUseDawTrackColour();
  }
  void setOnTrackColourModeChanged(std::function<void()> callback) override {
    onTrackColourModeChanged = std::move(callback);
  }
  void updateRegionPreviews(MainViewRegionPreviewList previews) override;
  void setTrackViewModeAvailable(bool available) override;
  bool isTrackViewMode() const override {
    return pianoRollView.isTrackViewMode();
  }
  void setOnTrackViewModeChanged(std::function<void(bool)> callback) override {
    onTrackViewModeChanged = std::move(callback);
  }
  void setOnRegionActivationRequested(
      std::function<void(const juce::String &)> callback) override {
    onRegionActivationRequested = std::move(callback);
  }
  void setHostTransportControlAvailable(bool available) override;
  bool isHostTransportControlAvailable() const {
    return hostTransportControlAvailable;
  }
  void updateRecordArmState(bool armed) override {
    toolbar.setRecordArmed(armed);
  }
  void beginLiveRecording(double sampleRate,
                          double timelineOffsetSeconds) override;
  void appendLiveRecordingAudio(
      const juce::AudioBuffer<float> &buffer) override;
  juce::Point<int> getSavedWindowSize() const;

  // Check if ARA mode is active.
  bool isARAModeActive() const;

  // Plugin mode - host audio handling
  void setHostAudio(const juce::AudioBuffer<float> &buffer,
                    double sampleRate,
                    double timelineOffsetSeconds = 0.0) override;
  void updateHostAudioTimelineOffset(double timelineOffsetSeconds) override;
  void clearHostAudio() override;
  void focusTimelineRange(double startSeconds, double endSeconds) override;
  void fitAnalyzedPitchRangeToView() override;

  // Plugin mode callbacks
  std::function<void()>
      onProjectDataChanged; // Called when project data is ready or changed
  std::function<void()>
      onPitchEditFinished; // Called when pitch editing is finished
                           // (Melodyne-style: triggers real-time update)
  std::function<void(const Project &)> onRequestBackendRender;
  std::function<void(bool)> onOriginalPlaybackChanged; // the plugin's, see IMainView
  std::function<void(const AnalysisModeState &)> onTrackAnalysisModeChange;
  std::function<bool()> trackHasEdits;
  void confirmReanalysis(const juce::String &message, std::function<void(bool)> onAnswer);
  std::function<void(const Project &, int, int)> onRequestBackendPreview;
  std::function<void()> onStopBackendPreview;
  std::function<void(const juce::AudioBuffer<float> &, double, bool)> onRequestDragAudition;
  std::function<void()> onStopDragAudition;

  // Plugin mode - request host transport control (optional; only works if host
  // supports it)
  std::function<void(bool shouldPlay)> onRequestHostPlayState;
  std::function<void()> onRequestHostStop;
  std::function<void(double timeInSeconds)> onRequestHostSeek;
  std::function<void(double startSeconds, double endSeconds, bool enabled,
                     bool hasRange)>
      onRequestHostLoopRange;
  std::function<void(bool armed)> onRecordArmChanged;

  // Plugin mode - update playback position from host
  void updatePlaybackPosition(double timeSeconds) override;
  void updatePlaybackPositionFromRenderer(double timeSeconds) override;
  void setTimelineDisplayOffset(double seconds) override;
  void updateHostPlaybackState(bool isPlaying) override;
  void updateHostTimelineState(double bpm, int numerator,
                               int denominator) override;
  void updateHostMusicalTimeline(bool available, double bpm, int numerator,
                                 int denominator, bool hasSignature) override;
  void updateHostChords(const std::vector<polyphonic::ChordSpan> &chords) override;
  void updateHostLoopRange(double startSeconds, double endSeconds,
                           bool enabled, bool hasRange) override;
  void notifyHostStopped() override; // Called when host stops playback
  void triggerResynthesis() override;
  bool focusInitialAccessibilityTarget() override; // Triggered by DAW parameter automation

private:
  void openFile();
  void exportFile();
  void exportMidiFile();
  void openMidiReference();
  // Writes the notes to a temp .mid for drag-and-drop into a DAW. Returns an
  // empty File when there is nothing to export or the write fails.
  juce::File createMidiDragFile();
  void play();
  void pause();
  void stop();
  // scrollToCursor=false leaves the view where it is (used when stop/finish
  // rewinds the cursor while Auto Scroll is off).
  void seek(double time, bool scrollToCursor = true);
  void previewNoteRegion(int startFrame, int endFrame);
  void finishPreviewRegion(bool restorePosition);
  void auditionDraggedNote(const Note &note);
  // Live audition of a drag on a polyphonic take: the dragged notes, rendered
  // on their own with the drag's edits (EditorController::renderPolyphonicAuditionAsync).
  void auditionPolyphonicNotes(const std::vector<int> &notes);
  // Live Audition in note assignment mode: a held note's own (unedited)
  // sound, or a tone along the pitch of a held candidate or of where a
  // dragged note would snap (PolyphonicNoteLayer::getAssignmentAudition).
  void auditionAssignment();
  // Live Audition of polyphonic notes: the selected notes are rendered once
  // (on selection, before any drag); a pitch drag then plays that render
  // resampled by the drag's shift, at once. Anything else (a stretch, other
  // notes) renders again.
  struct PolyphonicAuditionCache
  {
    std::shared_ptr<const PolyphonicTake> take;
    std::vector<int> notes;                // sorted
    Project::PolyphonicEdits edits;        // those notes' edits it was rendered with
    juce::AudioBuffer<float> buffer;       // mono, trimmed to the notes
    bool ready = false;
    std::shared_ptr<const PolyphonicTake> requestedTake; // the last render asked for
    std::vector<int> requestedNotes;
    Project::PolyphonicEdits requestedEdits;
    float playedShift = 0.0f;
    bool played = false;
  };
  PolyphonicAuditionCache polyphonicAudition;
  void prerenderPolyphonicAudition();
  void requestPolyphonicAuditionRender(std::vector<int> notes, Project::PolyphonicEdits edits);
  bool polyphonicAuditionShift(const std::vector<int> &notes,
                               const Project::PolyphonicEdits &edits, float &shift) const;
  void playPolyphonicAudition(const juce::AudioBuffer<float> &buffer);
  void updatePolyphonicAudition();
  // Every note of the take rendered on its own in the background, before any
  // selection (within a memory budget, notes near the view first); a drag of
  // any notes then mixes their renders and resamples them for its shift.
  struct NoteAudition
  {
    polyphonic::NoteEdit edit; // what it was rendered with
    juce::AudioBuffer<float> buffer;
    double startSeconds = 0.0;
  };
  std::shared_ptr<const PolyphonicTake> noteAuditionTake;
  std::map<int, NoteAudition> noteAuditions;
  size_t noteAuditionSamples = 0;
  std::optional<Project::PolyphonicEdits> noteAuditionRequestedFor;
  void refreshNoteAuditions();
  bool mixNoteAuditions(const std::vector<int> &notes,
                        const Project::PolyphonicEdits &edits,
                        juce::AudioBuffer<float> &mix, float &shift) const;
  // The toolbar's Note / Cent / Level for the selected polyphonic notes.
  void refreshPolyphonicSelectionBar();
  void finishDraggedNoteAudition();
  void dispatchPendingDragAudition();
  void auditionPianoKey(int midiNote);
  void finishPianoKeyAudition();
  void jumpTransport(bool forward);
  void resynthesizeIncremental(); // Incremental synthesis on edit
  void showSettings();
  void showNavigationShortcuts();
  // Space and the play button: play, or stop - returning the cursor to
  // where playback started when Preferences asks for it.
  void togglePlayback();
  // Puts the keyboard shortcuts the user set (NavigationShortcuts) into
  // effect in this editor's command manager.
  void applyStoredKeyMappings();
  void syncAccessibilityCommandRegistration();
  void openRecentFile(const juce::File &file);
  void addRecentFile(const juce::File &file);
  void refreshRecentFilesMenu();

  void onNoteSelected(Note *note);
  void onPitchEdited();
  void onZoomChanged(float pixelsPerSecond);
  void reinterpolateUV(int startFrame,
                       int endFrame); // Re-infer UV regions using FCPE
  void notifyProjectDataChanged();
  void fitAnalyzedPitchRangeToView(Project &project);
  /** Standalone, polyphonic take, tempo not set yet: sets the tempo and bar 1
   *  from the take's note onsets and switches the timeline to Beats. */
  void detectPolyphonicTempo(Project &project);
  void applyUiBrightness(double brightnessPercent);

  void reloadInferenceModels(bool async = false);
  bool isInferenceBusy() const;
  // Keeps the Rendering card's device row in step with the execution provider
  // chosen in Settings - the list is per-provider, and so is the default.
  void refreshRenderDeviceOptions();
  void applyCachedHostLoopRange();
  void checkForUpdatesOnLaunch();
  void showUpdateAvailablePopup(const juce::String &latestVersion,
                                const juce::String &releaseNotes);
  void skipUpdateVersion(const juce::String &version);
  void showAboutPopup();

  void loadAudioFile(const juce::File &file,
                     std::optional<MidiReference::State> reference = std::nullopt);
  void clearProjectForNewLoad(std::optional<MidiReference::State> reference = std::nullopt);
  void openProjectFile(const juce::File &file);
  void analyzeAudio();
  // The Input menu or the Analysis card asked for another mode or detector.
  // A change that needs a new analysis (standalone) asks first when the take
  // has edits, since they are discarded; anything else is just stored.
  void requestAnalysisModeChange(const AnalysisModeState &next);
  void reanalyzeTake(const AnalysisModeState &next);
  // Renders a polyphonic take's edits (EditorController::renderPolyphonicAsync)
  // and hands the result to the audio engine without moving the playhead.
  // showProgress false: a background render nobody asked for (the one after
  // an opened project's masks are rebuilt), which shows nothing.
  void renderPolyphonicEdits(bool showProgress = true);
  // After a project is opened: rebuild its saved polyphonic take
  // (EditorController::restorePolyphonicAsync) and render its edits.
  void restorePolyphonicTake();

  // Note assignment mode for a polyphonic take (the toolbar toggle in the
  // pitch macro's place; Melodyne's Note Assignment Mode): the piano roll
  // shows the take as analysed with its candidates and edits the detection.
  // The standalone app plays the recording as it is meanwhile; edits come
  // back when the mode is left. `reloadPlayback` false: the project is being
  // replaced, so the audio engine is left to the new one.
  void setPolyphonicAssignmentMode(bool enabled, bool reloadPlayback = true);
  bool polyphonicAssignmentMode = false;
  // The editor's tool when the mode was entered, restored when it is left.
  std::optional<EditMode> editModeBeforeAssignment;
  // A change of assignment (or its undo) left the project a restoring take:
  // its masks are rebuilt here, in the background, from the take's own
  // channels (both standalone and plug-in), then its edits are rendered. A
  // newer change cancels the rebuild in flight. Only restores made by note
  // assignment are rebuilt here (assignmentRestores); an opened project's
  // goes through restorePolyphonicTake / the plug-in as before.
  void rebuildPolyphonicAssignment();
  // The note assignment slider's ball follows the shown take's threshold.
  void syncNoteAssignmentSlider();
  void finishPolyphonicAssignmentRebuild(const Project *target,
                                         std::shared_ptr<const PolyphonicRestore> pending,
                                         std::shared_ptr<const PolyphonicTake> restored);
  std::unique_ptr<juce::ThreadPool> assignmentRebuildPool;
  std::shared_ptr<std::atomic<bool>> assignmentRebuildCancel;
  std::shared_ptr<const PolyphonicRestore> assignmentRebuildRunning;
  std::vector<std::weak_ptr<const PolyphonicRestore>> assignmentRestores;
  void analyzeAudio(
      Project &targetProject,
      const std::function<void(double, const juce::String &)> &onProgress,
      std::function<void()> onComplete = nullptr);
  void segmentIntoNotes();
  void segmentIntoNotes(Project &targetProject);

  void showProgressOverlay(const juce::String &title, double progress);
  void hideProgressOverlay();
  bool isFileOperationActive() const { return fileOperationActive.load(); }
  void startFileOperation(const juce::String &title,
                          std::function<void()> work);
  void setFileOperationProgress(double progress);
  void finishFileOperation();

  void saveProject(bool saveAs = false, std::function<void(bool)> onComplete = {});
  void performSaveProject(const juce::File &file, std::function<void(bool)> onComplete);
  void finishOpenProjectFile(const juce::File &file,
                             std::shared_ptr<Project> loadedProject);
  juce::String projectSaveSnapshot() const;
  juce::String savedProjectSnapshot;
  bool closePromptActive = false;
  void restoreProjectPresentation();

  void undo();
  void redo();

  // CommandHost: the commands AI apps call work on this editor
  // (Main/MainComponent_Commands.cpp).
  Project *getCommandProject() override { return getProject(); }
  PitchUndoManager *getCommandHistory() override { return undoManager; }
  juce::String getCommandBusyReason() override;
  bool didLastRenderSucceed() const override { return lastRenderSucceeded; }
  void applyCommandAction(std::unique_ptr<UndoableAction> action) override;
  std::function<void()> getLevelsChangedCallback() override;
  bool splitNoteFromCommand(Note &note, int frame) override;
  bool mergeNotesFromCommand(Note &first, Note &second) override;
  void undoFromCommand() override;
  void redoFromCommand() override;
  std::function<void()> getPolyphonicEditsChangedCallback() override;
  std::function<void()> getDetectionChangedCallback() override;
  std::function<void()> getSettingsChangedCallback() override;
  Chords getCommandChords() override { return pianoRoll.getChords(); }
  MidiReference::Placement getCommandMidiPlacement() override { return pianoRoll.getMidiPlacement(); }
  bool isInHost() const override { return isPluginMode(); }
  bool usesClassicEngine() const override;
  void useClassicEngine(bool classic) override;
  void reanalyzeFromCommand(const AnalysisModeState &next) override { reanalyzeTake(next); }
  bool hasUnsavedEdits() override;
  juce::String openFromCommand(const juce::File &file) override;
  juce::String saveAsFromCommand(const juce::File &file) override;
  juce::String exportAudioFromCommand(const juce::File &file, const AudioExport &settings) override;
  juce::String exportMidiFromCommand(const juce::File &file) override;
  std::vector<Clip> getClips() override;
  bool openClipFromCommand(const juce::String &id) override { return openClip && openClip(id); }
  double getTimelineOffsetSeconds() override { return pianoRoll.projectToTimeline(0.0); }
  Transport getTransport() override;
  void playFromCommand() override { play(); }
  void pauseFromCommand() override { pause(); }
  void stopFromCommand() override { stop(); }
  void seekFromCommand(double seconds) override { seek(seconds); }
  void loopFromCommand(std::optional<std::pair<double, double>> range, bool enabled) override;
  std::vector<juce::int64> getSelectedNoteIds() override;
  void selectNotesFromCommand(const std::vector<juce::int64> &ids) override { pianoRoll.selectNotes(ids); }
  void showRangeFromCommand(double fromSeconds, double toSeconds) override { pianoRoll.showTimeRange(fromSeconds, toSeconds); }
  bool lastRenderSucceeded = true;
  bool backendRenderRunning = false; // the plug-in's renders
  // The plug-in shows another clip: what was read from the last one is out of date.
  void projectReplaced();
  std::function<std::vector<MainViewClipEntry>()> listClips;
  std::function<bool(const juce::String &)> openClip;
  CommandRunner commandRunner{*this};
  std::unique_ptr<AppConnection::Server> aiConnection;
  void setAiAccessAllowed(bool allowed); // and remembers it
  bool openAiConnection();
  void showAiEdit(const juce::String &command, const juce::var &result);
  // Shared by undo, redo and the note Restore menu, so all three process a
  // history change identically.
  void afterHistoryChange(bool requiresResynthesis);
  void setEditMode(EditMode mode);
  void setToolGroupEnabled(bool enabled);
  void cycleLandmarkFocus(bool reverse);

  std::unique_ptr<EditorController> ownedEditorController;
  EditorController *editorController = nullptr;
  std::unique_ptr<PitchUndoManager> ownedUndoManager;
  PitchUndoManager *undoManager = nullptr;
  std::unique_ptr<juce::ApplicationCommandManager> commandManager;
  bool toolGroupEnabled = true;
  bool previewRegionActive = false;
  double previewRegionEndTime = 0.0;
  double previewRegionReturnTime = 0.0;
  double previewRegionStartTime = 0.0;
  double previewRegionWallClockStartMs = 0.0;
  bool previewRegionWasProjectPlaying = false;
  std::unique_ptr<ResampledLoopAudition> resampledLoopAudition;
  bool dragAuditionEnabled = false;
  bool noteDragAuditionActive = false;
  bool noteDragAuditionBackendPreviewStarted = false;
  bool noteDragAuditionPending = false;
  bool noteDragAuditionWasPlaying = false;
  double noteDragAuditionReturnTime = 0.0;
  int noteDragAuditionStartFrame = 0;
  int noteDragAuditionEndFrame = 0;
  juce::int64 noteDragAuditionLastInputMs = 0;
  float pendingNoteDragAuditionShift = 0.0f;
  float pendingNoteDragAuditionMidiNote = 60.0f;
  std::vector<float> pendingNoteDragAuditionSource;
  static constexpr juce::int64 noteDragAuditionDebounceMs = 20;

  // New modular components
  std::unique_ptr<AudioFileManager> fileManager;
  std::unique_ptr<MenuHandler> menuHandler;
  std::unique_ptr<SettingsManager> settingsManager;

  const bool enableAudioDeviceFlag;

  CustomMenuBarLookAndFeel menuBarLookAndFeel;
  juce::MenuBarComponent menuBar;
#if JUCE_MAC
  juce::PopupMenu macExtraAppleMenuItems;
#else
  struct AltMenuKeyListener final : public juce::KeyListener
  {
    std::function<void()> onTrigger;
    bool altWasDown = false;
    bool altArmed = false;

    bool keyPressed(const juce::KeyPress &, juce::Component *) override
    {
      // Disarm solo-Alt if any key combination (Alt+F, Alt+1, Alt+K, etc.) is pressed.
      altArmed = false;
      return false;
    }

    bool keyStateChanged(bool isKeyDown, juce::Component *) override
    {
      const auto mods = juce::ModifierKeys::getCurrentModifiersRealtime();
      const bool altDown = mods.isAltDown();
      const bool onlyAlt = altDown && !mods.isCtrlDown() && !mods.isShiftDown() &&
                           !mods.isCommandDown() && !mods.isAnyMouseButtonDown();

      if (isKeyDown)
      {
        if (onlyAlt && !altWasDown)
          altArmed = true;
        else if (!onlyAlt)
          altArmed = false;
        altWasDown = altDown;
        return false;
      }

      const bool shouldTrigger = altArmed && altWasDown && !altDown &&
                                 !mods.isCtrlDown() && !mods.isShiftDown() &&
                                 !mods.isCommandDown() &&
                                 juce::Process::isForegroundProcess();
      altWasDown = altDown;
      if (shouldTrigger)
      {
        altArmed = false;
        if (onTrigger)
          onTrigger();
        return true;
      }
      if (!altDown)
        altArmed = false;
      return false;
    }
  };

  AltMenuKeyListener altMenuKeyListener;
  juce::Component::SafePointer<juce::Component> preMenuFocusComponent;
#endif
  ToolbarComponent toolbar;
  WorkspaceComponent workspace;
  PianoRollComponent pianoRoll;
  PianoRollWorkspaceView pianoRollView;
  ParameterPanel parameterPanel;
  TrackListPanel trackListPanel; // content of the left side panel
  std::function<void()> onTrackColourModeChanged;
  float uiBrightnessFactor = 1.0f; // 1.0 = unchanged, see applyUiBrightness()
  ProgressBackdrop progressBackdrop;
  ProgressPopup progressPopup;

  // Shared across editors so tooltips can extend beyond their native windows.
  std::shared_ptr<juce::TooltipWindow> tooltipWindow;

  std::unique_ptr<SettingsOverlay> settingsOverlay;
  std::unique_ptr<NavigationShortcutsOverlay> shortcutsOverlay;
  juce::Component::SafePointer<juce::Component> preOverlayFocus;
  int appliedKeyMappingsVersion = -1;
  bool accessibilityCommandsRegistered = false;
  int screenReaderPollCounter = 0;
  // Where playback started, or where the cursor was last set while playing.
  double playbackReturnTime = 0.0;
  // Experimental polyphonic test bench (standalone only), Source/UI/Polyphonic.

  std::unique_ptr<juce::FileChooser> fileChooser;
  juce::StringArray recentFiles;

  bool isPlaying = false;
  bool hostTransportControlAvailable = true;
  std::function<void(const juce::String &)> onRegionActivationRequested;
  std::function<void(bool)> onTrackViewModeChanged;
  // True while a canvas click is switching the active region. The clicked
  // region is already on screen, so its project must not refit the view.
  bool regionActivationFromCanvas = false;
  // A newly opened editor frames the first analyzed project it shows, even in
  // track view (where region switches otherwise keep the current zoom).
  bool autoZoomOnFirstProject = true;
  // A fit was requested before the piano roll had a height; apply it once
  // the editor has been laid out.
  bool autoZoomPendingLayout = false;
  bool liveRecordingActive = false;
  bool pianoKeyAuditionActive = false;
  bool pianoKeyAuditionWasPlaying = false;
  double pianoKeyAuditionReturnTime = 0.0;

  // Sync flag to prevent infinite loops
  bool isSyncingZoom = false;

  // The update worker must finish before networking shuts down.
  std::unique_ptr<juce::WebInputStream> updateRequest;
  std::thread updateCheckThread;
  std::atomic<bool> stoppingUpdateCheck{false};

  // Async load state
  std::atomic<bool> isLoadingAudio{false};
  std::atomic<double> loadingProgress{0.0};
  juce::CriticalSection loadingMessageLock;
  juce::String loadingMessage;
  juce::String lastLoadingMessage;

  // Async file I/O operation state (project save/open, audio export)
  std::atomic<bool> fileOperationActive{false};
  std::atomic<double> fileOperationProgress{0.0};
  juce::String fileOperationTitle;
  std::thread fileOperationThread;

  // Async render state (plugin mode) is managed by EditorController
  // Incremental synthesis coalescing
  std::atomic<bool> pendingIncrementalResynth{false};

  // Cursor update throttling
  std::atomic<double> pendingCursorTime{0.0};
  std::atomic<bool> hasPendingCursorUpdate{false};

  bool hasCachedHostTimelineState = false;
  // ARA musical-context tempo; overrides the playhead tempo while set.
  bool hasAraMusicalTimeline = false;
  double araMusicalTempoBpm = 120.0;
  int araMusicalBeatNumerator = 4;
  int araMusicalBeatDenominator = 4;
  bool araMusicalHasSignature = false;
  void applyHostTimelineState(double bpm, int numerator, int denominator);
  void applyEffectiveHostTimelineState();
  double cachedHostTempoBpm = 120.0;
  int cachedHostBeatNumerator = 4;
  int cachedHostBeatDenominator = 4;

  bool hasCachedHostLoopRange = false;
  double cachedHostLoopStartSeconds = 0.0;
  double cachedHostLoopEndSeconds = 0.0;
  bool cachedHostLoopEnabled = false;
  bool cachedHostLoopHasRange = false;
  double suppressPlaybackFollowUntilMs = 0.0;

  // Host transport reports arrive in bursts (once per host audio block, which
  // in some ARA hosts is large), so while the host plays the cursor is driven
  // by a local clock that is steered toward the latest report rather than
  // jumping to each one.
  bool hostClockValid = false;
  double hostClockReportedTime = 0.0;
  double hostClockReportedMs = 0.0;
  double hostClockDisplayTime = 0.0;
  double hostClockLastTickMs = 0.0;
  void advanceHostPlaybackClock();
  void applyHostPlaybackPosition(double timeSeconds);
  // Last time the editor's own playhead reported a new position. While it is
  // live, renderer reports are ignored so the two sources never fight.
  double directPositionAliveMs = -1.0e9;
  double lastDirectPositionSeconds = 0.0;
  bool hasLastDirectPosition = false;
  // After a seek made inside PitchNet, the host keeps reporting its old
  // position until it has applied the seek. Those stale reports are ignored
  // for a short window so the cursor does not snap back.
  double localSeekTarget = 0.0;
  double localSeekMs = 0.0;
  double localSeekUntilMs = 0.0;
  juce::int64 lastCursorUpdateTime = 0;

#if JUCE_MAC
  juce::ComponentDragger dragger;
#endif

  // Rebuilds the menu bar and command names after a language change; the
  // child components refresh themselves through their own watchers.
  void refreshLocalisedText();

  // Declared last so it is torn down before what it refreshes.
  LocalisationWatcher languageWatcher{[this] { refreshLocalisedText(); }};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};
