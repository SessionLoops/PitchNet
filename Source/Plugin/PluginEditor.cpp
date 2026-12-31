#include "PluginEditor.h"
#include "HostCompatibility.h"
#include "../Models/PolyphonicTake.h"
#include "../Models/Project.h"
#include "../Utils/AppLogger.h"
#include "../Utils/Constants.h"
#include "../Undo/ContextUndoAction.h"
#include "../Undo/PitchUndoManager.h"

#include <algorithm>
#include <cmath>

#if JucePlugin_Enable_ARA
#include "ARADocumentController.h"
#include "PitchNetAudioModification.h"
#endif

namespace
{
#if JucePlugin_Enable_ARA
// How often the Regions card re-reads the host's region list.
constexpr int kRegionListRefreshHz = 8;
juce::String araTrackKey(juce::ARARegionSequence*);
#endif

#if JucePlugin_Enable_ARA
// A copy of the part of `source` between windowStart and windowEnd
// (modification seconds), rebased so its time zero is the window's first
// analysis frame, and holding only what the note and pitch-curve renderers read:
// notes, pitch arrays and the window's audio (for the notes' inline waveform).
// No mel spectrogram or original audio, so its size follows the region, not
// the take. windowZeroSeconds receives the window zero in modification time.
std::shared_ptr<Project> makeRegionWindowProject(const Project &source,
                                                 double windowStart,
                                                 double windowEnd,
                                                 double &windowZeroSeconds)
{
  windowZeroSeconds = 0.0;
  const auto &src = source.getAudioData();
  // A polyphonic take is drawn whole, in modification time (the canvas clips
  // it to the region): its notes and levels only, never its masks, so a
  // preview keeps no analysis alive. A take not yet restored is drawn from
  // its saved notes.
  if (source.isPolyphonic() || source.getPendingPolyphonicRestore() != nullptr)
  {
    std::shared_ptr<const PolyphonicTake> drawing;
    if (const auto take = source.getPolyphonicTake(); take != nullptr && take->hasAnalysis())
      drawing = makeDrawingTake(*take);
    else if (const auto pending = source.getPendingPolyphonicRestore())
    {
      int numSamples = src.originalWaveform.getNumSamples();
      for (const auto &note : pending->notes)
        numSamples = std::max(numSamples, (note.endFrame + 1) * pending->params.hop);
      drawing = makeRestoringTake(*pending, numSamples);
    }
    if (drawing == nullptr)
      return nullptr;
    auto window = std::make_shared<Project>();
    window->setPitchReferenceHz(source.getPitchReferenceHz());
    window->setAnalysisMode(source.getAnalysisMode());
    window->setPolyphonicTake(std::move(drawing));
    window->setPolyphonicEdits(source.getPolyphonicEdits());
    auto &dst = window->getAudioData();
    dst.sampleRate = src.sampleRate;
    // The notes are scaled against the mix (PolyphonicNoteLayer).
    if (src.waveform.getNumSamples() > 0)
    {
      dst.waveform.setSize(1, src.waveform.getNumSamples());
      dst.waveform.copyFrom(0, 0, src.waveform, 0, 0, src.waveform.getNumSamples());
    }
    return window;
  }
  const int frameCount = static_cast<int>(src.f0.size());
  if (frameCount <= 0 || windowEnd <= windowStart)
    return nullptr;

  const double framesPerSecond =
      static_cast<double>(SAMPLE_RATE) / static_cast<double>(HOP_SIZE);
  int firstFrame = juce::jlimit(
      0, frameCount, static_cast<int>(std::floor(windowStart * framesPerSecond)));
  int lastFrame = juce::jlimit(
      firstFrame, frameCount,
      static_cast<int>(std::ceil(windowEnd * framesPerSecond)) + 1);
  if (lastFrame <= firstFrame)
    return nullptr;
  // Keep notes whole: widen the window to every note it touches, so no note
  // starts before the copy's frame zero (the canvas clips to the region).
  {
    const int windowFirst = firstFrame;
    const int windowLast = lastFrame;
    for (const auto &note : source.getNotes())
      if (note.getEndFrame() > windowFirst && note.getStartFrame() < windowLast)
      {
        firstFrame = std::min(firstFrame, note.getStartFrame());
        lastFrame = std::max(lastFrame, note.getEndFrame());
      }
    firstFrame = juce::jlimit(0, frameCount, firstFrame);
    lastFrame = juce::jlimit(firstFrame, frameCount, lastFrame);
  }
  windowZeroSeconds = framesToSeconds(firstFrame);

  auto window = std::make_shared<Project>();
  window->setPitchReferenceHz(source.getPitchReferenceHz());
  auto &dst = window->getAudioData();
  dst.sampleRate = src.sampleRate;

  const auto sliceFloats = [&](const std::vector<float> &from,
                               std::vector<float> &to) {
    const int end = std::min(lastFrame, static_cast<int>(from.size()));
    if (end > firstFrame)
      to.assign(from.begin() + firstFrame, from.begin() + end);
  };
  const auto sliceBools = [&](const std::vector<bool> &from,
                              std::vector<bool> &to) {
    const int end = std::min(lastFrame, static_cast<int>(from.size()));
    if (end > firstFrame)
      to.assign(from.begin() + firstFrame, from.begin() + end);
  };
  sliceFloats(src.rawF0, dst.rawF0);
  sliceFloats(src.cleanedF0, dst.cleanedF0);
  sliceFloats(src.denseF0, dst.denseF0);
  sliceFloats(src.f0, dst.f0);
  sliceFloats(src.baseF0, dst.baseF0);
  sliceFloats(src.basePitch, dst.basePitch);
  sliceFloats(src.deltaPitch, dst.deltaPitch);
  sliceBools(src.voicedMask, dst.voicedMask);
  sliceBools(src.vadMask, dst.vadMask);
  {
    const int end =
        std::min(lastFrame, static_cast<int>(src.breathSibilance.size()));
    if (end > firstFrame)
      dst.breathSibilance.assign(src.breathSibilance.begin() + firstFrame,
                                 src.breathSibilance.begin() + end);
  }
  {
    // Stored only as far as the last edited breath.
    dst.breathGainDb.clear();
    const int end =
        std::min(lastFrame, static_cast<int>(src.breathGainDb.size()));
    if (end > firstFrame)
      dst.breathGainDb.assign(src.breathGainDb.begin() + firstFrame,
                              src.breathGainDb.begin() + end);
  }

  const int numSamples = src.waveform.getNumSamples();
  if (numSamples > 0 && src.sampleRate > 0 && src.waveform.getNumChannels() > 0)
  {
    const int firstSample = juce::jlimit(
        0, numSamples,
        static_cast<int>(std::llround(windowZeroSeconds * src.sampleRate)));
    const int lastSample = juce::jlimit(
        firstSample, numSamples,
        static_cast<int>(std::ceil(framesToSeconds(lastFrame) * src.sampleRate)));
    if (lastSample > firstSample)
    {
      dst.waveform.setSize(1, lastSample - firstSample);
      dst.waveform.copyFrom(0, 0, src.waveform, 0, firstSample,
                            lastSample - firstSample);
    }
  }

  auto &notes = window->getNotes();
  for (const auto &note : source.getNotes())
  {
    // Every note touching the region was covered by widening the window; a
    // note starting before it lies wholly outside the region and is skipped.
    if (note.getStartFrame() < firstFrame || note.getStartFrame() >= lastFrame)
      continue;
    Note copy = note;
    copy.setStartFrame(copy.getStartFrame() - firstFrame);
    copy.setEndFrame(copy.getEndFrame() - firstFrame);
    copy.setSrcStartFrame(copy.getSrcStartFrame() - firstFrame);
    copy.setSrcEndFrame(copy.getSrcEndFrame() - firstFrame);
    copy.setSelected(note.isSelected()); // Track selection spans all projects
    notes.push_back(std::move(copy));
  }
  return window;
}

// Snapshot of one playback region's window onto its modification's Project,
// as plain drawing data placed at the region's host-timeline position.
// Projects are stored in MODIFICATION time (PR #8), so the window starts at
// the region's start in the modification and is shifted by
// (host start - modification start) onto the timeline.
MainViewRegionPreview buildRegionPreview(const Project &project,
                                         double regionStart, double regionEnd,
                                         double startInModificationSeconds)
{
  MainViewRegionPreview preview;
  preview.hasContent = true;

  const auto &audioData = project.getAudioData();
  const double shift = regionStart - std::max(0.0, startInModificationSeconds);
  const double localStart = regionStart - shift;
  const double localEnd = regionEnd - shift;

  // A polyphonic take's notes, where their edits put them (for the overview).
  if (const auto take = project.getPolyphonicTake(); take != nullptr && take->hasAnalysis())
  {
    const auto &analysis = *take->analysis;
    const auto &edits = project.getPolyphonicEdits();
    // pasted notes (copies) too, where they play
    polyphonic::forEachNoteAsEdited(analysis, edits, [&](int, int i, const polyphonic::NoteEdit &edit) {
      const auto &note = analysis.notes[static_cast<size_t>(i)];
      if (edit.mute)
        return;
      const auto map = polyphonic::stretchMap(analysis, i, edit);
      const double lastOut =
          map.cuts() ? map.end + 1.0 : map.outputFrame(note.endFrame + 1.0);
      const double start = std::max(
          regionStart, analysis.frameToSeconds(note.startFrame) + edit.timeOffsetSeconds + shift);
      const double end = std::min(
          regionEnd, analysis.frameToSeconds(lastOut) + edit.timeOffsetSeconds + shift);
      if (end > start)
        preview.notes.push_back({start, end, note.medianMidi() + edit.semitones});
    });
  }

  for (const auto &note : project.getNotes())
  {
    if (note.isRest())
      continue;
    const double start =
        std::max(regionStart, framesToSeconds(note.getVisualStartFrame()) + shift);
    const double end =
        std::min(regionEnd, framesToSeconds(note.getVisualEndFrame()) + shift);
    if (end <= start)
      continue;
    preview.notes.push_back({start, end, note.getAdjustedMidiNote()});
  }

  preview.project = makeRegionWindowProject(
      project, localStart, localEnd, preview.projectHostOffsetSeconds);
  preview.sourceProject = &project;
  preview.sourceFirstFrame = static_cast<int>(std::llround(
      preview.projectHostOffsetSeconds * SAMPLE_RATE / HOP_SIZE));
  if (preview.project != nullptr)
    preview.projectHostOffsetSeconds += shift;

  const auto &waveform = audioData.waveform;
  const int numSamples = waveform.getNumSamples();
  const double sampleRate = static_cast<double>(audioData.sampleRate);
  if (numSamples > 0 && sampleRate > 0.0 && waveform.getNumChannels() > 0)
  {
    const int firstSample = juce::jlimit(
        0, numSamples, static_cast<int>(std::floor(localStart * sampleRate)));
    const int lastSample = juce::jlimit(
        firstSample, numSamples,
        static_cast<int>(std::ceil(localEnd * sampleRate)));
    if (lastSample > firstSample)
    {
      const float *data = waveform.getReadPointer(0);
      preview.waveformSamples = std::make_shared<const std::vector<float>>(
          data + firstSample, data + lastSample);
      preview.waveformSampleRate = sampleRate;
      preview.waveformStartSeconds = firstSample / sampleRate + shift;
    }
  }

  return preview;
}
#endif

bool isLunaHostProcess()
{
#if JUCE_WINDOWS
  const auto host = juce::File::getSpecialLocation(
      juce::File::hostApplicationPath);
  return host.getFileNameWithoutExtension().equalsIgnoreCase("LUNA");
#else
  return false;
#endif
}
} // namespace

PitchNetAudioProcessorEditor::PitchNetAudioProcessorEditor(
    PitchNetAudioProcessor &p)
    : AudioProcessorEditor(&p), audioProcessor(p)
#if JucePlugin_Enable_ARA
      ,
      AudioProcessorEditorARAExtension(&p)
#endif
{
  // Fonts must exist before MainComponent constructs labels that retain them.
  initializeUiResources();
  mainView = createMainView(false);

  // Enable keyboard focus for the editor and the main view. This is required so
  // that when the host forwards a key event (see the IPlugView::onKeyDown patch
  // in juce_audio_plugin_client_VST3.cpp), MainComponent is the focused
  // component and its command-key mappings sit in the dispatch chain.
  setTitle("PitchNet");
  // The root editor and MainComponent should not be separate Tab stops;
  // keyboard focus belongs on the piano roll and real interactive controls.
  setWantsKeyboardFocus(false);
  setMouseClickGrabsKeyboardFocus(false);

  addAndMakeVisible(*mainView->getComponent());
  mainView->getComponent()->setTitle("PitchNet");
  mainView->getComponent()->setWantsKeyboardFocus(false);
  mainView->getComponent()->setMouseClickGrabsKeyboardFocus(false);
  audioProcessor.setMainComponent(mainView.get());
  addMouseListener(this, true);

#if JucePlugin_Enable_ARA
  setupARAMode();
#else
  setupNonARAMode();
#endif

  setupCallbacks();

  auto size = audioProcessor.getLastEditorSize();
  if (auto *project = mainView->getProject();
      project && project->uiWidth > 0 && project->uiHeight > 0)
    size = {project->uiWidth, project->uiHeight};
  if (size.x <= 0 || size.y <= 0)
    size = getDefaultMainViewSize(this);
  setSize(size.x, size.y);
  setResizable(true, true);

  // Grab keyboard focus once the host has actually shown the editor.
  requestMainViewKeyboardFocusAsync();
}

#if JucePlugin_Enable_ARA
juce::AudioProcessorEditorARAExtension *
PitchNetAudioProcessorEditor::getARAClientExtensions() {
  return this;
}
#endif

PitchNetAudioProcessorEditor::~PitchNetAudioProcessorEditor() {
  stopTimer();

  // Some ARA hosts briefly overlap editor instances while rebuilding the plug-
  // in view.  Only the editor that still owns the processor binding may tear
  // down shared callbacks; an older editor's destructor must not detach the
  // newer visible editor.
  const bool ownsProcessorMainView =
      audioProcessor.getMainComponent() == mainView.get();
#if JucePlugin_Enable_ARA
  if (auto *araEditorView = getARAEditorView()) {
    araEditorView->removeListener(this);
    if (auto *araDocController = araEditorView->getDocumentController()) {
      if (auto *pitchDocController = juce::ARADocumentControllerSpecialisation::
              getSpecialisedDocumentController<PitchNetDocumentController>(
                  araDocController)) {
        // Do NOT clear the realtime-processor binding or persistence callbacks
        // here: both are owned by the processor and must stay live so ARA
        // playback and project restore keep working headlessly after the editor
        // closes. The processor detaches them in its destructor.
        if (pitchDocController->getMainComponent() == mainView.get()) {
          pitchDocController->releaseEditorProcessor(&audioProcessor);
          pitchDocController->setMainComponent(nullptr);
        }
      }
    }
  }
#endif

  removeMouseListener(this);
  if (ownsProcessorMainView) {
    // Preview/audition is editor-owned in non-ARA mode. Do not leave its
    // per-sample rendering path active after the controls that stop it are gone.
    audioProcessor.stopPluginAudition();
    // Note assignment mode lives in the editor: with it gone the clip plays
    // its edited result again.
    audioProcessor.setOriginalPlayback(false);
    audioProcessor.getTransportController().clearCallbacks();
    audioProcessor.setMainComponent(nullptr);
  }

  // Destroy all components (and their retained Font/Typeface objects) before
  // releasing the final shared UI resources. This is especially important for
  // DirectWrite memory fonts when a Windows host unloads the plugin DLL.
  mainView.reset();
  shutdownUiResources();
}

void PitchNetAudioProcessorEditor::setupARAMode() {
#if JucePlugin_Enable_ARA
  auto *editorView = getARAEditorView();
  if (!editorView) {
    setupNonARAMode();
    return;
  }

  auto *docController = editorView->getDocumentController();
  if (!docController) {
    setupNonARAMode();
    return;
  }

  auto *pitchDocController = juce::ARADocumentControllerSpecialisation::
      getSpecialisedDocumentController<PitchNetDocumentController>(
          docController);

  if (!pitchDocController) {
    setupNonARAMode();
    return;
  }

  mainView->setRecordControlVisible(false);
  mainView->setOnRecordArmChanged(nullptr);
  // ARA gives us a host link: transport controls and cycle editing are live.
  mainView->setHostTransportControlAvailable(true);

  // Listen for host selection changes to switch the canvas to the clicked
  // region (per-region Projects).
  editorView->addListener(this);

  auto safeEditorForHistory = juce::Component::SafePointer<PitchNetAudioProcessorEditor>(this);
  audioProcessor.onAraUndoManagerRequested = [safeEditorForHistory](const juce::String& key) -> PitchUndoManager* {
    if (!safeEditorForHistory) return nullptr;
    auto* editor = safeEditorForHistory.getComponent();
    for (auto* region : editor->collectAraPlaybackRegions()) {
      if (pitchnetRegionKey(*region) != key ||
          pitchnetRegionSelector(*region) != editor->audioProcessor.getActiveAraRegionSelector()) continue;
      auto* sequence = region->getRegionSequence();
      if (!sequence) return nullptr;
      auto* manager = editor->audioProcessor.getTrackUndoManager(araTrackKey(sequence));
      // ARA names are UTF-8; juce::String(const char*) would read them as
      // Latin-1 and garble non-ASCII clip names in the Undo/Redo labels.
      const char* rawRegionName = region->getName();
      const juce::String regionName =
          rawRegionName ? juce::String::fromUTF8(rawRegionName).trim() : juce::String();
      const juce::String label = regionName.isNotEmpty() ? regionName : "Clip";
      const auto trackKey = araTrackKey(sequence);
      manager->decorateAction = [safeEditorForHistory, key, label, trackKey](std::unique_ptr<UndoableAction> action) {
        if (action->ownsProjectContext()) return action;
        auto* editor = safeEditorForHistory.getComponent();
        if (!editor) return std::unique_ptr<UndoableAction>{};
        Project* expected = editor->mainView->getProject();
        auto prepare = [safeEditorForHistory, key, expected, trackKey] {
          if (!safeEditorForHistory) return false;
          auto* editor = safeEditorForHistory.getComponent();
          for (auto* live : editor->collectAraPlaybackRegions()) {
            if (pitchnetRegionKey(*live) != key || araTrackKey(live->getRegionSequence()) != trackKey) continue;
            std::uint64_t revision = 0; bool canvas = false;
            if (editor->audioProcessor.getAraProjectForPreview(
                live->getAudioModification<PitchNetAudioModification>(), revision, canvas) != expected)
              return false;
            editor->activateAraRegion(live, false);
            return true;
          }
          return false;
        };
        return std::unique_ptr<UndoableAction>(new ContextUndoAction(
            std::move(action), key, label, std::move(prepare)));
      };
      return manager;
    }
    return nullptr;
  };

  mainView->setTrackPitchMacroTargets([this, pitchDocController] {
    std::vector<TrackPitchMacroTarget> targets;
    const auto regions = collectAraPlaybackRegions();
    juce::ARARegionSequence* sequence = nullptr;
    for (auto* region : regions)
      if (pitchnetRegionSelector(*region) == audioProcessor.getActiveAraRegionSelector())
        sequence = region->getRegionSequence();
    if (!sequence) return targets;
    std::map<juce::String, size_t> indices;
    for (auto* region : regions) {
      if (region->getRegionSequence() != sequence) continue;
      auto* modification = region->getAudioModification<PitchNetAudioModification>();
      if (!modification) continue;
      const auto key = pitchnetModificationKey(*modification);
      std::uint64_t revision = 0;
      bool fromCanvas = false;
      auto* project = const_cast<Project*>(audioProcessor.getAraProjectForPreview(
          modification, revision, fromCanvas));
      if (project && audioProcessor.araRegionProjectNeedsSourceHydration(key)) {
        pitchDocController->requestRegionCanvasAnalysis(region);
        project = const_cast<Project*>(audioProcessor.getAraProjectForPreview(
            modification, revision, fromCanvas));
      }
      if (!project || audioProcessor.araRegionProjectNeedsSourceHydration(key)) {
        mainView->setStatusMessage("Wait for all regions in this track to finish analysis.");
        return std::vector<TrackPitchMacroTarget>{};
      }
      auto found = indices.find(key);
      if (found == indices.end()) {
        const size_t index = targets.size();
        indices.emplace(key, index);
        TrackPitchMacroTarget target;
        target.project = project;
        // Resolve the current project by key rather than retaining a host object
        // in undo history. A split/replacement invalidates this action safely.
        auto safeEditor = juce::Component::SafePointer<PitchNetAudioProcessorEditor>(this);
        target.isValid = [safeEditor, key, project] {
          if (!safeEditor) return false;
          auto* editor = safeEditor.getComponent();
          for (auto* live : editor->collectAraPlaybackRegions())
            if (pitchnetRegionKey(*live) == key) {
              std::uint64_t rev = 0; bool canvas = false;
              return editor->audioProcessor.getAraProjectForPreview(
                  live->getAudioModification<PitchNetAudioModification>(), rev, canvas) == project;
            }
          return false;
        };
        target.onChanged = [safeEditor, key, project](bool render) {
          if (!safeEditor) return;
          auto* editor = safeEditor.getComponent();
          for (auto* live : editor->collectAraPlaybackRegions())
            if (pitchnetRegionKey(*live) == key) {
              auto* mod = live->getAudioModification<PitchNetAudioModification>();
              if (render) {
                juce::MemoryBlock archive;
                if (editor->audioProcessor.serializeAraRegionProject(key, archive))
                  mod->setProjectArchive(archive.getData(), archive.getSize());
                editor->audioProcessor.requestPluginProjectRender(*project, mod);
              }
              editor->regionPreviewCache.clear();
              editor->lastPublishedPreviewSignature.clear();
              editor->refreshAraRegionList();
              return;
            }
        };
        target.onCommit = [safeEditor, key] {
          if (!safeEditor) return;
          auto* editor = safeEditor.getComponent();
          for (auto* live : editor->collectAraPlaybackRegions())
            if (pitchnetRegionKey(*live) == key) {
              juce::MemoryBlock archive;
              if (editor->audioProcessor.serializeAraRegionProject(key, archive))
                live->getAudioModification<PitchNetAudioModification>()->setProjectArchive(
                    archive.getData(), archive.getSize());
              return;
            }
        };
        targets.push_back(std::move(target));
        found = indices.find(key);
      }
      const auto* source = modification->getAudioSource();
      const double rate = source ? source->getSampleRate() : 0.0;
      if (rate > 0.0) {
        const double framesPerSample = project->getAudioData().sampleRate / (rate * HOP_SIZE);
        const int first = static_cast<int>(std::floor(
            region->getStartInAudioModificationSamples() * framesPerSample));
        const int last = static_cast<int>(std::ceil(
            region->getEndInAudioModificationSamples() * framesPerSample));
        targets[found->second].frames.emplace_back(first, last);
      }
    }
    return targets;
  });

  // The timing macro's grid can be the hits of any other track PitchNet is on: its notes as edited, where it has been
  // analysed, otherwise the attacks in its recording.
  mainView->setQuantizeReferences([this] {
    std::vector<QuantizeReference> references;
    juce::ARAPlaybackRegion *active = nullptr;
    for (auto *region : collectAraPlaybackRegions())
      if (pitchnetRegionSelector(*region) == audioProcessor.getActiveAraRegionSelector())
        active = region;
    auto *editorView = getARAEditorView();
    auto *docController = editorView != nullptr ? editorView->getDocumentController() : nullptr;
    auto *document = docController != nullptr ? static_cast<juce::ARADocument *>(docController->getDocument()) : nullptr;
    if (active == nullptr || document == nullptr)
      return references;
    // the canvas is in the active clip's own time
    const double toCanvas = active->getStartInAudioModificationTime() - active->getStartInPlaybackTime();
    auto sequences = document->getRegionSequences<juce::ARARegionSequence>();
    std::stable_sort(sequences.begin(), sequences.end(), [](auto *a, auto *b) { return a->getOrderIndex() < b->getOrderIndex(); });
    int index = 0;
    for (auto *sequence : sequences) {
      ++index;
      if (sequence == nullptr || sequence == active->getRegionSequence() ||
          sequence->getPlaybackRegions<juce::ARAPlaybackRegion>().empty())
        continue;
      juce::String name = sequence->getName() != nullptr ? juce::String::fromUTF8(sequence->getName()).trim() : juce::String();
      if (name.isEmpty())
        name = "Track " + juce::String(index);
      const auto key = araTrackKey(sequence);
      auto safeEditor = juce::Component::SafePointer<PitchNetAudioProcessorEditor>(this);
      references.push_back({name.toStdString(), [safeEditor, key, toCanvas] {
                              return safeEditor ? safeEditor->hitsOfAraTrack(key, toCanvas) : std::vector<double>{};
                            }});
    }
    return references;
  });

  // Commands from outside the window reach every clip of the document.
  mainView->setClipAccess([this] { return listAraClips(); },
                          [this](const juce::String &key) {
                            auto *region = findAraClip(key);
                            if (region != nullptr)
                              activateAraRegion(region, true);
                            return region != nullptr;
                          });

  // Clicking inside an inactive region on the canvas makes it active in place.
  mainView->setOnRegionActivationRequested(
      [this](const juce::String &regionKey) {
        activateAraRegionByKey(regionKey, false);
      });
  // Clicking an inactive track in the left side panel switches to it.
  mainView->setOnTrackSelected([this](const juce::String &trackKey) {
    activateAraTrackByKey(trackKey);
  });
  // Pinning a track draws its notes on the canvas (Track mode).
  mainView->setOnTrackPinChanged([this](const juce::String &trackKey,
                                        bool pinned) {
    if (pinned)
      pinnedTrackKeys.insert(trackKey);
    else
      pinnedTrackKeys.erase(trackKey);
    lastPublishedTrackSignature.clear();
    lastPublishedPreviewSignature.clear();
    refreshAraRegionList();
  });
  // Pinned notes are outlined in the track colour, which this switch changes.
  mainView->setOnTrackColourModeChanged([this] {
    lastPublishedPreviewSignature.clear();
    refreshAraRegionList();
  });
  // Clip / Track toggle. Track mode needs the other regions' previews; Clip
  // mode drops them. Republish right away rather than on the next poll.
  mainView->setOnTrackViewModeChanged([this](bool) {
    lastPublishedPreviewSignature.clear();
    lastPublishedRegionSignature.clear();
    refreshAraRegionList();
  });
  mainView->setTrackViewModeAvailable(true);

  // Connect ARA controller to UI
  pitchDocController->setMainComponent(mainView.get());
  // Bind via the processor so the realtime-processor link outlives the editor:
  // ARA playback/bounce must keep working after the UI is closed.
  audioProcessor.setAraDocumentController(pitchDocController);
  pitchDocController->setEditorProcessor(&audioProcessor);
  audioProcessor.bindAraUndoManager(nullptr);
  // Persistence callbacks are owned by the processor (set in didBindToARA) so
  // that saved-project restore works with the UI closed; the editor must not
  // install editor-capturing callbacks that would dangle on close.
  mainView->setOnRequestBackendRender([this](const Project &project) {
    audioProcessor.requestPluginProjectRender(project);
  });
  mainView->setOnOriginalPlaybackChanged(
      [this](bool enabled) { audioProcessor.setOriginalPlayback(enabled); });
  // One analysis mode per track: a choice re-analyses the track's clips.
  mainView->setTrackAnalysisModeHandlers(
      [this](const AnalysisModeState &next) {
        audioProcessor.changeAraTrackAnalysisMode(next);
      },
      [this] { return audioProcessor.activeAraTrackHasEdits(); });
  mainView->setOnRequestBackendPreview(
      [pitchDocController](const Project &project, int startFrame,
                           int endFrame) {
        const auto &audioData = project.getAudioData();
        const double sampleRate =
            audioData.sampleRate > 0 ? static_cast<double>(audioData.sampleRate)
                                     : static_cast<double>(SAMPLE_RATE);
        pitchDocController->startPreviewRange(
            static_cast<double>(startFrame) * HOP_SIZE / sampleRate,
            static_cast<double>(endFrame) * HOP_SIZE / sampleRate);
      });
  mainView->setOnStopBackendPreview(
      [pitchDocController]() { pitchDocController->stopPreview(); });
  mainView->setOnRequestDragAudition(
      [pitchDocController](const juce::AudioBuffer<float> &buffer,
                           double sampleRate, bool loop) {
        pitchDocController->startPreviewAudio(buffer, sampleRate, loop);
      });
  mainView->setOnStopDragAudition(
      [pitchDocController]() { pitchDocController->stopPreview(); });

  mainView->setOnRequestHostPlayState([this](bool shouldPlay) {
    if (auto *araEditorView = getARAEditorView()) {
      if (auto *araDocController = araEditorView->getDocumentController()) {
        if (auto *playbackController =
                araDocController->getHostPlaybackController()) {
          if (shouldPlay)
            playbackController->requestStartPlayback();
          else
            playbackController->requestStopPlayback();
          return;
        }
      }
    }

    audioProcessor.requestHostPlayState(shouldPlay);
  });

  mainView->setOnRequestHostStop([this]() {
    if (auto *araEditorView = getARAEditorView()) {
      if (auto *araDocController = araEditorView->getDocumentController()) {
        if (auto *playbackController =
                araDocController->getHostPlaybackController()) {
          playbackController->requestStopPlayback();
          playbackController->requestSetPlaybackPosition(0.0);
          return;
        }
      }
    }

    audioProcessor.requestHostStop();
  });

  mainView->setOnRequestHostSeek([this](double timeInSeconds) {
    if (auto *araEditorView = getARAEditorView()) {
      if (auto *araDocController = araEditorView->getDocumentController()) {
        if (auto *playbackController =
                araDocController->getHostPlaybackController()) {
          playbackController->requestSetPlaybackPosition(timeInSeconds);
          return;
        }
      }
    }

    audioProcessor.requestHostSeek(timeInSeconds);
  });

  mainView->setOnRequestHostLoopRange(
      [this](double startSeconds, double endSeconds, bool enabled,
             bool hasRange) {
        if (auto *araEditorView = getARAEditorView()) {
          if (auto *araDocController = araEditorView->getDocumentController()) {
            if (auto *playbackController =
                    araDocController->getHostPlaybackController()) {
              if (hasRange && endSeconds > startSeconds)
                playbackController->requestSetCycleRange(
                    startSeconds, endSeconds - startSeconds);

              playbackController->requestEnableCycle(enabled);
              return;
            }
          }
        }

        juce::ignoreUnused(startSeconds, endSeconds, enabled, hasRange);
      });

  setupHostTransportUiSync(true);
  // VocalNet's working Studio One Event FX path reads the editor view's
  // current selection directly instead of waiting for a future listener
  // callback. Studio One can open the editor with a region already selected
  // without subsequently announcing a selection change.
  if (audioProcessor.wrapperType == juce::AudioProcessor::wrapperType_AAX)
    startTimerHz(60);
  else
    // Hosts announce region add/remove through the document controller, not to
    // the editor, so the Regions card polls for its list. Slow enough to be
    // free, fast enough that dropping a region in feels immediate.
    startTimerHz(kRegionListRefreshHz);

  refreshAraRegionList();

  if (syncInitialARASelectionFromHost())
    return;

  // The playback renderer contains the regions assigned to this plugin
  // instance. Use that set to select the correct track/region sequence rather
  // than guessing from the first source in the shared ARA document.
  if (auto *renderer = audioProcessor.getPlaybackRenderer()) {
    if (pitchDocController->processPlaybackRegions(
            renderer->getPlaybackRegions(), audioProcessor.getSampleRate())) {
      // Hosts are not required to send a selection-change notification when
      // an ARA editor first opens. Activate the region discovered from this
      // instance's renderer immediately instead of relying on onNewSelection().
      audioProcessor.setActiveAraRegion(
          pitchDocController->getCurrentPlaybackRegion());
      return;
    }
  }

  // Check for existing audio sources
  auto *juceDocument = docController->getDocument();
  if (pitchDocController->processExistingAudioSources(
          static_cast<juce::ARADocument *>(juceDocument))) {
    audioProcessor.setActiveAraRegion(
        pitchDocController->getCurrentPlaybackRegion());
    return;
  }
#endif
}

void PitchNetAudioProcessorEditor::timerCallback() {
  syncAAXARAPlayheadStateFromHost();

#if JucePlugin_Enable_ARA
  // The AAX playhead sync needs 60 Hz; the region list does not. Divide down
  // rather than running a second timer.
  if (--regionListRefreshCountdown <= 0) {
    const int interval = juce::jmax(1, getTimerInterval());
    regionListRefreshCountdown =
        juce::jmax(1, (1000 / kRegionListRefreshHz) / interval);
    refreshAraRegionList();
  }
#endif
}

void PitchNetAudioProcessorEditor::syncAAXARAPlayheadStateFromHost() {
#if JucePlugin_Enable_ARA
  if (audioProcessor.wrapperType != juce::AudioProcessor::wrapperType_AAX)
    return;

  if (!getARAEditorView() || !mainView)
    return;

  auto *playHead = audioProcessor.getPlayHead();
  if (!playHead)
    return;

  const auto positionInfo = playHead->getPosition();
  if (!positionInfo.hasValue()) {
    if (lastSyncedHostPlayState) {
      lastSyncedHostPlayState = false;
      mainView->updateHostPlaybackState(false);
    }
    return;
  }

  double timeInSeconds = 0.0;
  if (auto time = positionInfo->getTimeInSeconds())
    timeInSeconds = *time;
  else if (auto samples = positionInfo->getTimeInSamples()) {
    const double sampleRate = audioProcessor.getHostSampleRate();
    if (sampleRate > 0.0)
      timeInSeconds = static_cast<double>(*samples) / sampleRate;
  }

  const bool isPlaying = positionInfo->getIsPlaying();
  const bool positionChanged = !hasSyncedHostPlayhead ||
                               !juce::approximatelyEqual(
                                   lastSyncedHostPlayheadSeconds,
                                   timeInSeconds);
  const bool playStateChanged =
      !hasSyncedHostPlayhead || lastSyncedHostPlayState != isPlaying;

  if (positionChanged) {
    lastSyncedHostPlayheadSeconds = timeInSeconds;
    mainView->updatePlaybackPosition(timeInSeconds);
  }

  if (playStateChanged) {
    lastSyncedHostPlayState = isPlaying;
    mainView->updateHostPlaybackState(isPlaying);
  }

  hasSyncedHostPlayhead = true;
#endif
}

#if JucePlugin_Enable_ARA
bool PitchNetAudioProcessorEditor::syncInitialARASelectionFromHost() {
  auto *editorView = getARAEditorView();
  if (editorView == nullptr)
    return false;

  const auto &viewSelection = editorView->getViewSelection();
  const auto regions =
      viewSelection.getPlaybackRegions<juce::ARAPlaybackRegion>();
  if (regions.empty() || regions.front() == nullptr)
    return false;

  onNewSelection(viewSelection);
  return true;
}

size_t PitchNetAudioProcessorEditor::documentControllerRegionCount() const {
  if (auto *editorView = getARAEditorView()) {
    if (auto *docController = editorView->getDocumentController()) {
      if (auto *pitchDocController = juce::ARADocumentControllerSpecialisation::
              getSpecialisedDocumentController<PitchNetDocumentController>(
                  docController))
        return pitchDocController->getCurrentPlaybackRegions().size();
    }
  }
  return 0;
}

size_t PitchNetAudioProcessorEditor::documentRegionCount() const {
  size_t count = 0;
  if (auto *editorView = getARAEditorView()) {
    if (auto *docController = editorView->getDocumentController()) {
      if (auto *document =
              static_cast<juce::ARADocument *>(docController->getDocument())) {
        for (auto *sequence :
             document->getRegionSequences<juce::ARARegionSequence>())
          if (sequence != nullptr)
            count += sequence->getPlaybackRegions<juce::ARAPlaybackRegion>().size();
      }
    }
  }
  return count;
}

std::vector<juce::ARAPlaybackRegion *>
PitchNetAudioProcessorEditor::collectAraPlaybackRegions() const {
  // A union, not a first-hit lookup. Hosts disagree about what a plug-in
  // instance "owns": some assign every region of the track to the renderer,
  // some assign only the one being played, and per-event hosts assign exactly
  // one. Taking the first non-empty source therefore listed a single region
  // and hid the rest of the track. Instead: gather regions from every source
  // we have, then expand to the full region sequence (track) each of them
  // belongs to, so every clip on the track is selectable no matter which one
  // the host handed us.
  std::vector<juce::ARAPlaybackRegion *> regions;
  std::vector<juce::ARARegionSequence *> sequences;

  const auto isUsable = [](juce::ARAPlaybackRegion *region) {
    return region != nullptr && region->getAudioModification() != nullptr &&
           region->getAudioModification()->getAudioSource() != nullptr;
  };

  const auto addSequence = [&sequences](juce::ARARegionSequence *sequence) {
    if (sequence != nullptr &&
        std::find(sequences.begin(), sequences.end(), sequence) ==
            sequences.end())
      sequences.push_back(sequence);
  };

  const auto addRegions =
      [&](const std::vector<juce::ARAPlaybackRegion *> &candidates) {
        for (auto *candidate : candidates) {
          if (!isUsable(candidate))
            continue;
          if (std::find(regions.begin(), regions.end(), candidate) ==
              regions.end())
            regions.push_back(candidate);
          addSequence(candidate->getRegionSequence());
        }
      };

  // Regions this instance renders.
  if (auto *renderer = audioProcessor.getPlaybackRenderer())
    addRegions(renderer->getPlaybackRegions<juce::ARAPlaybackRegion>());
  if (auto *editorRenderer = audioProcessor.getEditorRenderer())
    addRegions(editorRenderer->getPlaybackRegions<juce::ARAPlaybackRegion>());

  auto *editorView = getARAEditorView();
  if (editorView == nullptr)
    return regions;

  // What the host currently has selected, including the track when only a
  // track is selected.
  const auto &viewSelection = editorView->getViewSelection();
  addRegions(viewSelection.getPlaybackRegions<juce::ARAPlaybackRegion>());
  addRegions(viewSelection.getEffectivePlaybackRegions<juce::ARAPlaybackRegion>());
  for (auto *sequence :
       viewSelection.getRegionSequences<juce::ARARegionSequence>())
    addSequence(sequence);

  auto *docController = editorView->getDocumentController();
  if (docController == nullptr)
    return regions;

  auto *pitchDocController = juce::ARADocumentControllerSpecialisation::
      getSpecialisedDocumentController<PitchNetDocumentController>(
          docController);

  // What the document controller has been working with.
  if (pitchDocController != nullptr) {
    addRegions(pitchDocController->getCurrentPlaybackRegions());
    if (auto *current = pitchDocController->getCurrentPlaybackRegion())
      addRegions({current});
  }

  auto *document =
      static_cast<juce::ARADocument *>(docController->getDocument());

  // Every clip on each track we touched. This is what makes the other regions
  // of a track appear when the host only told us about one of them.
  for (size_t i = 0; i < sequences.size(); ++i)
    addRegions(sequences[i]->getPlaybackRegions<juce::ARAPlaybackRegion>());

  // Nothing anywhere: fall back to the whole document, so the card still lists
  // what PitchNet has detected even before a selection reaches us.
  if (regions.empty() && document != nullptr) {
    for (auto *sequence :
         document->getRegionSequences<juce::ARARegionSequence>())
      if (sequence != nullptr)
        addRegions(sequence->getPlaybackRegions<juce::ARAPlaybackRegion>());
  }

  // Timeline order, so the list reads the way the arrangement does.
  std::stable_sort(regions.begin(), regions.end(),
                   [](juce::ARAPlaybackRegion *a, juce::ARAPlaybackRegion *b) {
                     return a->getStartInPlaybackTime() <
                            b->getStartInPlaybackTime();
                   });
  return regions;
}

std::vector<juce::ARAPlaybackRegion *>
PitchNetAudioProcessorEditor::collectDocumentClips() const {
  std::vector<juce::ARAPlaybackRegion *> clips;
  auto *editorView = getARAEditorView();
  auto *docController =
      editorView != nullptr ? editorView->getDocumentController() : nullptr;
  if (docController == nullptr)
    return clips;
  auto *document = static_cast<juce::ARADocument *>(docController->getDocument());
  if (document == nullptr)
    return clips;
  for (auto *sequence : document->getRegionSequences<juce::ARARegionSequence>())
    if (sequence != nullptr)
      for (auto *region : sequence->getPlaybackRegions<juce::ARAPlaybackRegion>())
        if (region != nullptr && region->getAudioModification() != nullptr &&
            region->getAudioModification()->getAudioSource() != nullptr)
          clips.push_back(region);
  std::stable_sort(clips.begin(), clips.end(),
                   [](juce::ARAPlaybackRegion *a, juce::ARAPlaybackRegion *b) {
                     const int trackA = a->getRegionSequence()->getOrderIndex();
                     const int trackB = b->getRegionSequence()->getOrderIndex();
                     return trackA != trackB ? trackA < trackB
                                             : a->getStartInPlaybackTime() <
                                                   b->getStartInPlaybackTime();
                   });
  return clips;
}

std::vector<MainViewClipEntry> PitchNetAudioProcessorEditor::listAraClips() const {
  std::vector<MainViewClipEntry> entries;
  const auto activeSelector = audioProcessor.getActiveAraRegionSelector();
  for (auto *region : collectDocumentClips()) {
    MainViewClipEntry entry;
    entry.key = pitchnetRegionSelector(*region);
    if (const char *name = region->getEffectiveName())
      entry.name = juce::String::fromUTF8(name).trim();
    if (const char *track = region->getRegionSequence()->getName())
      entry.track = juce::String::fromUTF8(track).trim();
    entry.startSeconds = region->getStartInPlaybackTime();
    entry.endSeconds = region->getEndInPlaybackTime();
    entry.active = entry.key == activeSelector;
    entries.push_back(std::move(entry));
  }
  return entries;
}

juce::ARAPlaybackRegion *
PitchNetAudioProcessorEditor::findAraClip(const juce::String &key) const {
  for (auto *region : collectDocumentClips())
    if (pitchnetRegionSelector(*region) == key)
      return region;
  return nullptr;
}

void PitchNetAudioProcessorEditor::refreshAraRegionList() {
  if (mainView == nullptr || getARAEditorView() == nullptr)
    return;

  const auto regions = collectAraPlaybackRegions();

  std::vector<MainViewRegionEntry> entries;
  entries.reserve(regions.size());

  int index = 0;
  for (auto *region : regions) {
    ++index;

    juce::String name;
    // getEffectiveName() falls back through modification to audio source, so
    // this is the name the host shows for the clip wherever it set one.
    if (const char *effectiveName = region->getEffectiveName())
      name = juce::String::fromUTF8(effectiveName).trim();
    if (name.isEmpty())
      name = "Region " + juce::String(index);

    // Two clips of the same take share a name; number the repeats so the list
    // stays usable.
    int duplicates = 0;
    for (const auto &existing : entries)
      if (existing.name == name || existing.name.startsWith(name + " ("))
        ++duplicates;
    if (duplicates > 0)
      name << " (" << (duplicates + 1) << ")";

    // The list selects a playback region, so it is keyed by the region
    // selector. Keying it by the modification would give every sibling of a
    // split clip the same entry key: none of them could be told apart, and all
    // of them would render as active.
    entries.push_back({pitchnetRegionSelector(*region), name});
  }

  const auto activeSelector = audioProcessor.getActiveAraRegionSelector();

  audioProcessor.updateAraTrackAnalysisQueue(regions);
  publishAraRegionPreviews(regions, entries, activeSelector);
  publishAraTrackList(regions, entries, activeSelector);

  juce::String signature = activeSelector;
  for (const auto &entry : entries)
    signature << "\n" << entry.key << "\t" << entry.name;

  if (regionListPublished && signature == lastPublishedRegionSignature)
    return;

  regionListPublished = true;
  lastPublishedRegionSignature = signature;

  // Only fires when the list actually changes, so this stays quiet - one line
  // per change saying what the region list holds and where it came from.
  juce::String diagnostic;
  diagnostic << "ARA region list: " << static_cast<int>(entries.size())
             << " region(s), active='" << activeSelector << "'";
  if (auto *renderer = audioProcessor.getPlaybackRenderer())
    diagnostic << " renderer="
               << static_cast<int>(
                      renderer->getPlaybackRegions<juce::ARAPlaybackRegion>()
                          .size());
  if (auto *editorRenderer = audioProcessor.getEditorRenderer())
    diagnostic << " editorRenderer="
               << static_cast<int>(
                      editorRenderer
                          ->getPlaybackRegions<juce::ARAPlaybackRegion>()
                          .size());
  diagnostic << " docController="
             << static_cast<int>(documentControllerRegionCount())
             << " document=" << static_cast<int>(documentRegionCount());
  for (size_t i = 0; i < entries.size() && i < regions.size(); ++i)
    diagnostic << "\n    [" << static_cast<int>(i) << "] '" << entries[i].name
               << "' " << juce::String(regions[i]->getStartInPlaybackTime(), 3)
               << "s key=" << entries[i].key;
  LOG(diagnostic);
}

namespace {
// Session-local identity of a track (region sequence) for the track list.
// Never stored; resolved by re-walking the document's live sequences.
juce::String araTrackKey(juce::ARARegionSequence *sequence) {
  return juce::String::toHexString(static_cast<juce::int64>(
      reinterpret_cast<std::uintptr_t>(sequence)));
}

// The track colour the DAW sends through ARA. Hosts set it on the region
// sequence (the track) itself; some only colour the clips, so fall back to the
// first clip's colour on that track. hasHostColour is false when the DAW sent
// neither; the UI then uses its default colour.
juce::Colour araTrackColour(juce::ARARegionSequence &sequence,
                            bool &hasHostColour,
                            const char **source = nullptr) {
  const auto toColour = [](const ARA::ARAColor *araColour) {
    return juce::Colour::fromFloatRGBA(araColour->r, araColour->g,
                                       araColour->b, 1.0f);
  };
  hasHostColour = true;
  if (const ARA::ARAColor *araColour = sequence.getColor()) {
    if (source != nullptr)
      *source = "track";
    return toColour(araColour);
  }
  for (auto *region : sequence.getPlaybackRegions<juce::ARAPlaybackRegion>())
    if (region != nullptr)
      if (const ARA::ARAColor *regionColour = region->getColor()) {
        if (source != nullptr)
          *source = "clip";
        return toColour(regionColour);
      }
  hasHostColour = false;
  if (source != nullptr)
    *source = "none";
  return {};
}
} // namespace

void PitchNetAudioProcessorEditor::activateAraTrackByKey(
    const juce::String &trackKey) {
  if (trackKey.isEmpty())
    return;

  auto *editorView = getARAEditorView();
  auto *docController =
      editorView != nullptr ? editorView->getDocumentController() : nullptr;
  auto *document =
      docController != nullptr
          ? static_cast<juce::ARADocument *>(docController->getDocument())
          : nullptr;
  if (document == nullptr)
    return;

  // Resolve against live sequences: the track may have been removed since the
  // list was published.
  juce::ARARegionSequence *sequence = nullptr;
  for (auto *candidate :
       document->getRegionSequences<juce::ARARegionSequence>())
    if (candidate != nullptr && araTrackKey(candidate) == trackKey) {
      sequence = candidate;
      break;
    }

  if (sequence == nullptr) {
    lastPublishedTrackSignature.clear();
    return;
  }

  std::vector<juce::ARAPlaybackRegion *> candidates;
  for (auto *region : sequence->getPlaybackRegions<juce::ARAPlaybackRegion>())
    if (region != nullptr && region->getAudioModification() != nullptr &&
        region->getAudioModification()->getAudioSource() != nullptr)
      candidates.push_back(region);

  // A track with no usable clip has nothing to put on the canvas.
  if (candidates.empty())
    return;

  juce::ARAPlaybackRegion *target = nullptr;
  if (const auto remembered = lastActiveRegionByTrack.find(trackKey);
      remembered != lastActiveRegionByTrack.end())
    for (auto *region : candidates)
      if (pitchnetRegionSelector(*region) == remembered->second) {
        target = region;
        break;
      }

  if (target == nullptr)
    target = *std::min_element(
        candidates.begin(), candidates.end(),
        [](juce::ARAPlaybackRegion *a, juce::ARAPlaybackRegion *b) {
          return a->getStartInPlaybackTime() < b->getStartInPlaybackTime();
        });

  activateAraRegion(target, true);
}

std::vector<double> PitchNetAudioProcessorEditor::hitsOfAraTrack(const juce::String &trackKey, double offset) {
  std::vector<double> hits;
  auto *editorView = getARAEditorView();
  auto *docController = editorView != nullptr ? editorView->getDocumentController() : nullptr;
  auto *document = docController != nullptr ? static_cast<juce::ARADocument *>(docController->getDocument()) : nullptr;
  if (document == nullptr)
    return hits;
  for (auto *sequence : document->getRegionSequences<juce::ARARegionSequence>()) {
    if (sequence == nullptr || araTrackKey(sequence) != trackKey)
      continue;
    for (auto *region : sequence->getPlaybackRegions<juce::ARAPlaybackRegion>()) {
      auto *modification = region != nullptr ? region->getAudioModification<PitchNetAudioModification>() : nullptr;
      auto *source = modification != nullptr ? modification->getAudioSource() : nullptr;
      if (source == nullptr || source->getSampleRate() <= 0.0)
        continue;
      std::vector<double> starts; // in the clip's own time
      std::uint64_t revision = 0;
      bool fromCanvas = false;
      if (const auto *project = audioProcessor.getAraProjectForPreview(modification, revision, fromCanvas)) {
        const auto take = project->getPolyphonicTake();
        if (project->isPolyphonic() && take != nullptr && take->analysis != nullptr) {
          const auto &analysis = *take->analysis;
          polyphonic::forEachNoteAsEdited(analysis, project->getPolyphonicEdits(), [&](int, int note, const polyphonic::NoteEdit &edit) {
            const auto &n = analysis.notes[static_cast<size_t>(note)];
            if (!edit.mute)
              starts.push_back(analysis.startSeconds(n) + edit.timeOffsetSeconds);
          });
        } else
          for (const auto &note : project->getNotes())
            if (!note.isRest())
              starts.push_back(framesToSeconds(note.getStartFrame()));
      }
      const double from = region->getStartInAudioModificationTime(), length = region->getDurationInAudioModificationTime();
      if (starts.empty()) {
        const double rate = source->getSampleRate();
        const auto first = static_cast<juce::int64>(std::llround(from * rate));
        const int count = static_cast<int>(std::min<double>(length * rate, 3600.0 * rate));
        if (count <= 0)
          continue;
        juce::ARAAudioSourceReader reader(source);
        juce::AudioBuffer<float> audio(juce::jmax(1, source->getChannelCount()), count);
        audio.clear();
        if (!reader.read(&audio, 0, count, first, true, true))
          continue;
        for (int ch = 1; ch < audio.getNumChannels(); ++ch)
          audio.addFrom(0, 0, audio, ch, 0, count);
        for (const auto &hit : polyphonic::findHits(audio.getReadPointer(0), count, rate))
          starts.push_back(from + hit.sample / rate);
      }
      const double speed = length > 0.0 ? region->getDurationInPlaybackTime() / length : 1.0;
      for (double t : starts)
        if (t >= from - 1.0e-6 && t < from + length)
          hits.push_back(region->getStartInPlaybackTime() + (t - from) * speed + offset);
    }
  }
  std::sort(hits.begin(), hits.end());
  return hits;
}

void PitchNetAudioProcessorEditor::publishAraTrackList(
    const std::vector<juce::ARAPlaybackRegion *> &regions,
    const std::vector<MainViewRegionEntry> &entries,
    const juce::String &activeSelector) {
  if (mainView == nullptr)
    return;

  auto *editorView = getARAEditorView();
  auto *docController =
      editorView != nullptr ? editorView->getDocumentController() : nullptr;
  auto *document =
      docController != nullptr
          ? static_cast<juce::ARADocument *>(docController->getDocument())
          : nullptr;
  if (document == nullptr)
    return;

  // The active track is the one holding the region the canvas shows. Before a
  // region is active, fall back to the track this instance renders.
  juce::ARARegionSequence *activeSequence = nullptr;
  for (size_t i = 0; i < regions.size() && i < entries.size(); ++i)
    if (entries[i].key == activeSelector) {
      activeSequence = regions[i]->getRegionSequence();
      break;
    }
  if (activeSequence == nullptr)
    if (auto *renderer = audioProcessor.getPlaybackRenderer())
      for (auto *region :
           renderer->getPlaybackRegions<juce::ARAPlaybackRegion>())
        if (region != nullptr && region->getRegionSequence() != nullptr) {
          activeSequence = region->getRegionSequence();
          break;
        }

  // The ARA document only holds region sequences for tracks PitchNet is on.
  auto sequences = document->getRegionSequences<juce::ARARegionSequence>();
  sequences.erase(std::remove(sequences.begin(), sequences.end(), nullptr),
                  sequences.end());
  // Host track order.
  std::stable_sort(sequences.begin(), sequences.end(),
                   [](juce::ARARegionSequence *a, juce::ARARegionSequence *b) {
                     return a->getOrderIndex() < b->getOrderIndex();
                   });

  const auto keyFor = araTrackKey;

  std::vector<MainViewTrackEntry> tracks;
  tracks.reserve(sequences.size());
  int index = 0;
  juce::String colourDiagnostic;
  for (auto *sequence : sequences) {
    ++index;

    juce::String name;
    if (const char *sequenceName = sequence->getName())
      name = juce::String::fromUTF8(sequenceName).trim();
    if (name.isEmpty())
      name = "Track " + juce::String(index);

    const char *colourSource = "none";
    bool hasHostColour = false;
    const juce::Colour colour =
        araTrackColour(*sequence, hasHostColour, &colourSource);

    const auto key = keyFor(sequence);
    tracks.push_back({key, name, colour, hasHostColour,
                      pinnedTrackKeys.count(key) > 0});
    colourDiagnostic << "\n    '" << name << "' colour=";
    if (hasHostColour)
      colourDiagnostic << "#" << colour.toDisplayString(false) << " ("
                       << colourSource << ")";
    else
      colourDiagnostic << "none (DAW sent no colour)";
  }

  const juce::String activeKey =
      activeSequence != nullptr ? keyFor(activeSequence) : juce::String();

  // The active track's pin is always off; a track that became active loses
  // its pin. Forget pins of tracks that no longer exist.
  for (auto it = pinnedTrackKeys.begin(); it != pinnedTrackKeys.end();) {
    const bool exists =
        std::any_of(tracks.begin(), tracks.end(),
                    [&](const MainViewTrackEntry &t) { return t.key == *it; });
    if (!exists || *it == activeKey)
      it = pinnedTrackKeys.erase(it);
    else
      ++it;
  }
  for (auto &track : tracks)
    track.pinned = pinnedTrackKeys.count(track.key) > 0;
  if (activeKey.isNotEmpty() && activeSelector.isNotEmpty())
    lastActiveRegionByTrack[activeKey] = activeSelector;

  juce::String signature = activeKey;
  for (const auto &track : tracks)
    signature << "\n" << track.key << "\t" << track.name << "\t"
              << (track.hasHostColour ? track.colour.toString() : "-") << "\t"
              << (track.pinned ? "P" : "-");

  if (signature == lastPublishedTrackSignature)
    return;
  lastPublishedTrackSignature = signature;
  mainView->updateTrackList(tracks, activeKey);

  // One line per change: where each track's colour came from, so a host that
  // sends no ARA colour is easy to spot.
  LOG("ARA track list: " + juce::String(static_cast<int>(tracks.size())) +
      " track(s)" + colourDiagnostic);
}

void PitchNetAudioProcessorEditor::publishAraRegionPreviews(
    const std::vector<juce::ARAPlaybackRegion *> &regions,
    const std::vector<MainViewRegionEntry> &entries,
    const juce::String &activeSelector) {
  if (mainView == nullptr)
    return;

  // Clip mode shows one modification in its own time and draws no other
  // regions. Publish nothing, and skip the work of building previews.
  if (!mainView->isTrackViewMode()) {
    regionPreviewCache.clear();
    if (lastPublishedPreviewSignature != "clip") {
      lastPublishedPreviewSignature = "clip";
      mainView->updateRegionPreviews(nullptr);
    }
    return;
  }

  // Only the track of the active region: other tracks have their own plug-in
  // instance and must not be drawn over this one.
  juce::ARARegionSequence *activeSequence = nullptr;
  for (size_t i = 0; i < regions.size() && i < entries.size(); ++i)
    if (entries[i].key == activeSelector) {
      activeSequence = regions[i]->getRegionSequence();
      break;
    }

  auto previews = std::make_shared<std::vector<MainViewRegionPreview>>();
  juce::String signature = "track\n" + activeSelector;
  std::map<juce::String, RegionPreviewCacheEntry> nextCache;

  // Builds (or reuses) one region's preview and appends it.
  const auto addPreview = [&](juce::ARAPlaybackRegion *region,
                              const juce::String &regionKey,
                              const juce::String &regionName, bool isActive,
                              bool pinned, juce::Colour outlineColour) {
    // regionKey is the region selector (which window); edits are owned by
    // the modification, so the Project is looked up by the modification key.
    const double start = std::max(0.0, region->getStartInPlaybackTime());
    const double end = std::max(start, region->getEndInPlaybackTime());
    double startInModification = 0.0;
    if (auto *modification = region->getAudioModification())
      if (auto *source = modification->getAudioSource())
        if (source->getSampleRate() > 0.0)
          startInModification =
              static_cast<double>(
                  region->getStartInAudioModificationSamples()) /
              source->getSampleRate();

    std::uint64_t revision = 0;
    bool fromCanvas = false;
    // The active region is drawn live from the canvas; its preview only
    // carries its range. Siblings of the active modification read the live
    // canvas Project, other modifications their stored Project.
    // Track gestures need the live source binding even when the region is
    // drawn directly from the canvas rather than from a cached window.
    const Project* sourceProject = audioProcessor.getAraProjectForPreview(
        region->getAudioModification<PitchNetAudioModification>(), revision, fromCanvas);
    const Project* project = isActive ? nullptr : sourceProject;

    RegionPreviewCacheEntry cacheEntry;
    const auto cached = regionPreviewCache.find(regionKey);
    const bool reusable =
        cached != regionPreviewCache.end() && !isActive &&
        cached->second.project == project &&
        cached->second.fromCanvas == fromCanvas &&
        cached->second.revision == revision &&
        juce::approximatelyEqual(cached->second.startSeconds, start) &&
        juce::approximatelyEqual(cached->second.endSeconds, end) &&
        juce::approximatelyEqual(cached->second.startInModificationSeconds,
                                 startInModification);

    if (reusable) {
      cacheEntry = cached->second;
    } else {
      cacheEntry.project = project;
      cacheEntry.fromCanvas = fromCanvas;
      cacheEntry.revision = revision;
      cacheEntry.startSeconds = start;
      cacheEntry.endSeconds = end;
      cacheEntry.startInModificationSeconds = startInModification;
      if (project != nullptr)
        cacheEntry.preview =
            buildRegionPreview(*project, start, end, startInModification);
    }

    auto &preview = cacheEntry.preview;
    preview.key = regionKey;
    preview.name = regionName;
    preview.startSeconds = start;
    preview.endSeconds = end;
    preview.active = isActive;
    if (isActive) {
      preview.sourceProject = sourceProject;
      preview.sourceFirstFrame = 0;
      preview.projectHostOffsetSeconds = start - startInModification;
    }
    preview.pinned = pinned;
    if (pinned && preview.project)
      for (auto& note : preview.project->getNotes()) note.setSelected(false);
    preview.outlineColour = outlineColour;
    previews->push_back(preview);

    signature << "\n" << regionKey << "\t" << regionName << "\t"
              << juce::String(start, 6) << "\t" << juce::String(end, 6)
              << "\t" << juce::String(startInModification, 6) << "\t"
              << (isActive ? "A" : "-") << (fromCanvas ? "C" : "S") << "\t"
              << juce::String::toHexString(
                     static_cast<juce::int64>(
                         reinterpret_cast<std::uintptr_t>(sourceProject)))
              << "\t" << juce::String(static_cast<juce::int64>(revision));
    if (pinned)
      signature << "\tP" << outlineColour.toString();
    nextCache[regionKey] = std::move(cacheEntry);
  };

  for (size_t i = 0; i < regions.size() && i < entries.size(); ++i) {
    auto *region = regions[i];
    if (activeSequence != nullptr &&
        region->getRegionSequence() != activeSequence)
      continue;
    addPreview(region, entries[i].key, entries[i].name,
               entries[i].key == activeSelector, false, {});
  }

  // Pinned tracks: every clip, drawn as notes outlined in the track colour.
  // Never the active track - its own clips are already here.
  if (!pinnedTrackKeys.empty()) {
    auto *editorView = getARAEditorView();
    auto *docController =
        editorView != nullptr ? editorView->getDocumentController() : nullptr;
    auto *document =
        docController != nullptr
            ? static_cast<juce::ARADocument *>(docController->getDocument())
            : nullptr;
    const bool useDawColour = mainView->getUseDawTrackColour();
    if (document != nullptr)
      for (auto *sequence :
           document->getRegionSequences<juce::ARARegionSequence>()) {
        if (sequence == nullptr || sequence == activeSequence ||
            pinnedTrackKeys.count(araTrackKey(sequence)) == 0)
          continue;
        MainViewTrackEntry track;
        track.colour = araTrackColour(*sequence, track.hasHostColour);
        const auto outline = resolveTrackColour(track, useDawColour);
        juce::String pinnedName;
        if (const char *seqName = sequence->getName())
          pinnedName = juce::String::fromUTF8(seqName).trim();
        for (auto *region :
             sequence->getPlaybackRegions<juce::ARAPlaybackRegion>())
          if (region != nullptr && region->getAudioModification() != nullptr)
            addPreview(region, pitchnetRegionSelector(*region), pinnedName, false, true,
                       outline);
      }
  }

  regionPreviewCache = std::move(nextCache);

  if (signature == lastPublishedPreviewSignature)
    return;
  lastPublishedPreviewSignature = signature;
  mainView->updateRegionPreviews(std::move(previews));
}

void PitchNetAudioProcessorEditor::activateAraRegionByKey(
    const juce::String &regionKey, bool focusView) {
  if (regionKey.isEmpty())
    return;

  // Match against freshly collected regions rather than a stored pointer: the
  // host may have destroyed a region since the list was last published.
  juce::ARAPlaybackRegion *target = nullptr;
  for (auto *region : collectAraPlaybackRegions()) {
    if (pitchnetRegionSelector(*region) == regionKey) {
      target = region;
      break;
    }
  }

  if (target == nullptr) {
    // Whatever the card is showing no longer exists; republish on the next tick.
    lastPublishedRegionSignature.clear();
    return;
  }

  activateAraRegion(target, focusView);
}

void PitchNetAudioProcessorEditor::activateAraRegion(
    juce::ARAPlaybackRegion *target, bool focusView) {
  if (target == nullptr)
    return;

  if (auto *araEditorView = getARAEditorView()) {
    if (auto *araDocController = araEditorView->getDocumentController()) {
      if (auto *pitchDocController = juce::ARADocumentControllerSpecialisation::
              getSpecialisedDocumentController<PitchNetDocumentController>(
                  araDocController))
        pitchDocController->setCurrentPlaybackRegion(target);
    }
  }

  audioProcessor.setActiveAraRegion(target);
  if (focusView)
    focusActiveRegionForSelection(true);

  // The active key just changed. Publish now rather than on the next poll so
  // the canvas never shows the new region twice (as project and as preview)
  // or the old one not at all.
  lastPublishedRegionSignature.clear();
  refreshAraRegionList();
}

void PitchNetAudioProcessorEditor::focusActiveRegionForSelection(bool force) {
  // The canvas is in modification time; the region's host position is not.
  const auto selector = audioProcessor.getActiveAraRegionSelector();
  const auto span = audioProcessor.activeRegionSpanInModificationTime();
  const bool sameRegion =
      selector.isNotEmpty() && selector == lastFocusedSelectionSelector &&
      std::abs(span.first - lastFocusedSelectionSpan.first) < 1.0e-6 &&
      std::abs(span.second - lastFocusedSelectionSpan.second) < 1.0e-6;

  lastFocusedSelectionSelector = selector;
  lastFocusedSelectionSpan = span;

  if (sameRegion && !force)
    return;

  mainView->focusTimelineRange(span.first, span.second);
}

void PitchNetAudioProcessorEditor::onNewSelection(
    const juce::ARAViewSelection &viewSelection) {
  // Switch the canvas to whichever region the user selected in the host. Each
  // region/track carries its own persistent Project, so this swaps what is
  // shown and edited without disturbing the others. Prefer an explicitly
  // selected playback region; fall back to the effective selection (e.g. a
  // time-range/marquee selection that implies a set of regions).
  auto regions = viewSelection.getPlaybackRegions<juce::ARAPlaybackRegion>();
  const auto effective =
      viewSelection.getEffectivePlaybackRegions<juce::ARAPlaybackRegion>();
  const auto sequences =
      viewSelection.getRegionSequences<juce::ARARegionSequence>();

  std::vector<juce::ARAPlaybackRegion *> rendererRegions;
  if (auto *renderer = audioProcessor.getPlaybackRenderer())
    rendererRegions = renderer->getPlaybackRegions<juce::ARAPlaybackRegion>();

  const auto isAssignedToThisInstance =
      [&rendererRegions](juce::ARAPlaybackRegion *region) {
        return rendererRegions.empty() ||
               std::find(rendererRegions.begin(), rendererRegions.end(),
                         region) != rendererRegions.end();
      };

  const auto pickAssignedRegion =
      [&isAssignedToThisInstance](
          const std::vector<juce::ARAPlaybackRegion *> &candidates)
      -> juce::ARAPlaybackRegion * {
    for (auto *candidate : candidates)
      if (candidate != nullptr && isAssignedToThisInstance(candidate))
        return candidate;

    return nullptr;
  };

  juce::ARAPlaybackRegion *target = nullptr;
  if (!regions.empty())
    target = pickAssignedRegion(regions);
  if (target == nullptr && !effective.empty())
    target = pickAssignedRegion(effective);
  if (target == nullptr && !sequences.empty()) {
    // Only a track/region-sequence was selected: focus its first region that
    // belongs to this plugin instance. AAX can report selections from the
    // shared ARA document, where blindly taking the first region sticks to the
    // first track/audio source.
    for (auto *sequence : sequences) {
      if (sequence == nullptr)
        continue;

      const auto &seqRegions =
          sequence->getPlaybackRegions<juce::ARAPlaybackRegion>();
      target = pickAssignedRegion(seqRegions);
      if (target != nullptr)
        break;
    }
  }

  if (target == nullptr) {
    if (!regions.empty())
      target = regions.front();
    else if (!effective.empty())
      target = effective.front();
    else if (!sequences.empty()) {
      const auto &seqRegions =
          sequences.front()->getPlaybackRegions<juce::ARAPlaybackRegion>();
      if (!seqRegions.empty())
        target = seqRegions.front();
    }
  }

  if (target != nullptr) {
    if (auto *araEditorView = getARAEditorView()) {
      if (auto *araDocController = araEditorView->getDocumentController()) {
        if (auto *pitchDocController =
                juce::ARADocumentControllerSpecialisation::
                    getSpecialisedDocumentController<
                        PitchNetDocumentController>(araDocController))
          pitchDocController->setCurrentPlaybackRegion(target);
      }
    }
    audioProcessor.setActiveAraRegion(target);
    // Only scroll when the selection names a different region (or the same
    // region with a different span). Re-selecting what is already shown must
    // leave the viewport alone.
    focusActiveRegionForSelection(false);
  }

  // The selection is also what tells us which track's regions to list, so
  // update the Regions card now instead of waiting for the next poll.
  refreshAraRegionList();
}
#endif

void PitchNetAudioProcessorEditor::setupNonARAMode() {
  // Without ARA the plugin cannot drive the host transport, so play / stop /
  // cycle and cycle-range editing are disabled - capture is the only transport
  // action available here.
  mainView->setHostTransportControlAvailable(false);
  mainView->setRecordControlVisible(true);
  mainView->updateRecordArmState(audioProcessor.isCaptureArmed());
  mainView->setOnRecordArmChanged([this](bool armed) {
    if (armed)
      audioProcessor.startCapture();
    else
      audioProcessor.stopCapture();
  });
  mainView->setOnRequestBackendRender([this](const Project &project) {
    audioProcessor.requestPluginProjectRender(project);
  });
  mainView->setOnOriginalPlaybackChanged(
      [this](bool enabled) { audioProcessor.setOriginalPlayback(enabled); });
  // Capture: a choice of mode analyses the takes already recorded again.
  mainView->setTrackAnalysisModeHandlers(
      [this](const AnalysisModeState &next) {
        audioProcessor.reanalyzeCapturedTimeline(next);
      },
      [this] { return audioProcessor.capturedTimelineHasEdits(); });
  mainView->setOnRequestBackendPreview(
      [this](const Project &project, int startFrame, int endFrame) {
        const auto &audioData = project.getAudioData();
        const double sampleRate =
            audioData.sampleRate > 0 ? static_cast<double>(audioData.sampleRate)
                                     : static_cast<double>(SAMPLE_RATE);
        audioProcessor.startPluginPreview(
            static_cast<double>(startFrame) * HOP_SIZE / sampleRate,
            static_cast<double>(endFrame) * HOP_SIZE / sampleRate);
      });
  mainView->setOnStopBackendPreview(
      [this]() { audioProcessor.stopPluginPreview(); });
  mainView->setOnRequestDragAudition(
      [this](const juce::AudioBuffer<float> &buffer, double sampleRate,
             bool loop) {
        audioProcessor.startPluginAudition(buffer, sampleRate, loop);
      });
  mainView->setOnStopDragAudition(
      [this]() { audioProcessor.stopPluginAudition(); });

  // Setup host transport control callbacks for non-ARA mode
  mainView->setOnRequestHostPlayState([this](bool shouldPlay) {
    audioProcessor.requestHostPlayState(shouldPlay);
  });

  mainView->setOnRequestHostStop([this]() {
    audioProcessor.requestHostStop();
  });

  mainView->setOnRequestHostSeek([this](double timeInSeconds) {
    audioProcessor.requestHostSeek(timeInSeconds);
  });

  mainView->setOnRequestHostLoopRange(nullptr);

  setupHostTransportUiSync(true);
}

void PitchNetAudioProcessorEditor::setupHostTransportUiSync(
    bool includePlayState) {
  auto safeMain =
      juce::Component::SafePointer<juce::Component>(mainView->getComponent());

  if (includePlayState) {
    audioProcessor.getTransportController().setPlayStateCallback(
        [safeMain](bool isPlaying) {
          auto *view = dynamic_cast<IMainView *>(safeMain.getComponent());
          if (!view)
            return;

          view->updateHostPlaybackState(isPlaying);
        });
  } else {
    audioProcessor.getTransportController().setPlayStateCallback(nullptr);
  }

  audioProcessor.getTransportController().setPositionCallback(
      [safeMain](double timeInSeconds) {
        auto *view = dynamic_cast<IMainView *>(safeMain.getComponent());
        if (!view)
          return;

        view->updatePlaybackPosition(timeInSeconds);
      });

  audioProcessor.getTransportController().setLoopCallback(
      [safeMain](const HostSyncService::LoopInfo &loop) {
        if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
          view->updateHostLoopRange(loop.loopStartSeconds, loop.loopEndSeconds,
                                    loop.isLoopEnabled, loop.hasLoopPoints);
      });

  audioProcessor.getTransportController().setTempoCallback(
      [safeMain](const HostSyncService::TempoInfo &tempo) {
        if (!tempo.hasBpm && !tempo.hasTimeSignature)
          return;

        if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
          view->updateHostTimelineState(tempo.bpm, tempo.timeSigNumerator,
                                        tempo.timeSigDenominator);
      });

  const auto hostState =
      audioProcessor.getTransportController().getCurrentState();
  if (hostState.tempo.hasBpm || hostState.tempo.hasTimeSignature)
    if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
      view->updateHostTimelineState(hostState.tempo.bpm,
                                    hostState.tempo.timeSigNumerator,
                                    hostState.tempo.timeSigDenominator);

  syncHostLoopSnapshotFromPlayHead();
}

void PitchNetAudioProcessorEditor::syncHostLoopSnapshotFromPlayHead() {
  auto *playHead = audioProcessor.getPlayHead();
  if (!playHead)
    return;

  auto posInfo = playHead->getPosition();
  if (!posInfo.hasValue())
    return;

  double startSeconds = 0.0;
  double endSeconds = 0.0;
  bool hasRange = false;

  if (auto loopPoints = posInfo->getLoopPoints()) {
    if (auto bpm = posInfo->getBpm()) {
      if (*bpm > 0.0) {
        startSeconds = loopPoints->ppqStart * 60.0 / *bpm;
        endSeconds = loopPoints->ppqEnd * 60.0 / *bpm;
        hasRange = endSeconds > startSeconds;
      }
    }
  }

  if (auto *view = mainView.get())
    view->updateHostLoopRange(startSeconds, endSeconds,
                              posInfo->getIsLooping(), hasRange);
}

void PitchNetAudioProcessorEditor::setupCallbacks() {
  // When project data changes (analysis complete or synthesis complete)
  mainView->setOnProjectDataChanged([this]() {
    if (auto *project = mainView->getProject())
      audioProcessor.updateProjectStateFromEditor(*project);
    mainView->bindRealtimeProcessor(audioProcessor.getRealtimeProcessor());
    audioProcessor.getRealtimeProcessor().invalidate();
  });

  // onPitchEditFinished is handled by onProjectDataChanged (called after async
  // synthesis completes) No need for separate callback here
}

void PitchNetAudioProcessorEditor::paint(juce::Graphics &) {
  // MainComponent handles all painting
}

void PitchNetAudioProcessorEditor::resized() {
  audioProcessor.setLastEditorSize(getWidth(), getHeight());
  mainView->getComponent()->setBounds(getLocalBounds());
  requestMainViewKeyboardFocusAsync();
}

void PitchNetAudioProcessorEditor::parentHierarchyChanged() {
  AudioProcessorEditor::parentHierarchyChanged();
  applyLunaSoftwareRenderer();
}

void PitchNetAudioProcessorEditor::visibilityChanged() {
  if (isVisible()) {
    applyLunaSoftwareRenderer();
    requestMainViewKeyboardFocusAsync();
  }
}

void PitchNetAudioProcessorEditor::mouseDown(const juce::MouseEvent &e) {
  juce::ignoreUnused(e);
  requestMainViewKeyboardFocusAsync();
}

bool PitchNetAudioProcessorEditor::keyPressed(const juce::KeyPress &key) {
  return HostCompatibility::forwardUnhandledKeyToHost(getPeer(), key);
}

void PitchNetAudioProcessorEditor::requestMainViewKeyboardFocus() {
  auto *component = mainView ? mainView->getComponent() : nullptr;
  if (!component || (!component->isShowing() && !component->isOnDesktop()))
    return;

  if (auto *focused = juce::Component::getCurrentlyFocusedComponent()) {
    if (focused == this || isParentOf(focused) || focused == component ||
        component->isParentOf(focused))
      return;
  }

  if (auto *peer = getPeer())
    peer->grabFocus();

  if (mainView->focusInitialAccessibilityTarget())
    return;

  grabKeyboardFocus();
  component->grabKeyboardFocus();
}

void PitchNetAudioProcessorEditor::requestMainViewKeyboardFocusAsync() {
  juce::Component::SafePointer<PitchNetAudioProcessorEditor> safeThis(this);
  juce::MessageManager::callAsync([safeThis]() {
    if (safeThis != nullptr) {
      safeThis->applyLunaSoftwareRenderer();
      safeThis->requestMainViewKeyboardFocus();
    }
  });
}

void PitchNetAudioProcessorEditor::applyLunaSoftwareRenderer() {
#if JUCE_WINDOWS
  if (lunaSoftwareRendererApplied || !isLunaHostProcess())
    return;

  auto *peer = getPeer();
  if (!peer)
    return;

  const auto engines = peer->getAvailableRenderingEngines();
  const int softwareRenderer = engines.indexOf("Software Renderer");
  if (softwareRenderer < 0) {
    lunaSoftwareRendererApplied = true;
    LOG("LUNA host detected, but JUCE software renderer is unavailable");
    return;
  }

  lunaSoftwareRendererApplied = true;
  if (peer->getCurrentRenderingEngine() != softwareRenderer)
    peer->setCurrentRenderingEngine(softwareRenderer);

  LOG("LUNA host detected: forcing JUCE software renderer");
#endif
}
