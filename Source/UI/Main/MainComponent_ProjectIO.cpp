// =============================================================================
// MainComponent member functions for project/audio file I/O.
// Split from MainComponent.cpp to reduce file size.
// =============================================================================

#include "../MainComponent.h"
#include "../Accessibility/AccessibleControlHelpers.h"
#include "../../Audio/BreathSibilanceAnalysis.h"
#include "../../Models/ProjectSerializer.h"
#include "../../Utils/AppLogger.h"
#include "../../Utils/Constants.h"
#include "../../Utils/Localization.h"
#include "../../Utils/MelSpectrogram.h"
#include "../../Utils/PitchCurveProcessor.h"
#include "../../Utils/PlatformPaths.h"
#include "../../Utils/SHA256Utils.h"

void MainComponent::openProjectFile(const juce::File &file) {
  if (isHardFileOperationBlocked())
    return;
  if (isRenderBusy()) {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    queueOrRunFileOperation([safeThis, file]() {
      if (safeThis != nullptr)
        safeThis->openProjectFile(file);
    });
    return;
  }
  addRecentFile(file);

  juce::Component::SafePointer<MainComponent> safeThis(this);
  auto *self = this;
  startFileOperation(
      TR("progress.loading"),
      [self, safeThis, file]()
      {
        auto loadedProject = std::make_shared<Project>();
        const bool ok = ProjectSerializer::loadFromFile(
            *loadedProject, file,
            [self](double p)
            {
              self->setFileOperationProgress(p);
            });

        juce::MessageManager::callAsync(
            [safeThis, file, ok, loadedProject = std::move(loadedProject)]() mutable
            {
              if (safeThis == nullptr)
                return;

              safeThis->finishFileOperation();
              if (safeThis->resumePendingClose(true))
                return;
              if (!ok) {
                StyledMessageBox::show(safeThis.getComponent(),
                                       TR("dialog.open_failed"),
                                       TR("dialog.project_load_failed") + "\n" +
                                           file.getFullPathName(),
                                       StyledMessageBox::WarningIcon);
                return;
              }

              safeThis->finishOpenProjectFile(file, std::move(loadedProject));
            });
      });
}

void MainComponent::finishOpenProjectFile(
    const juce::File &file, std::shared_ptr<Project> loadedProject) {
  loadedProject->setProjectFilePath(file);
  // A saved polyphonic take opens at once with its notes, drawn from their
  // saved levels; its masks are rebuilt in the background
  // (restorePolyphonicTake).
  if (const auto pending = loadedProject->getPendingPolyphonicRestore()) {
    const auto &audio = loadedProject->getAudioData();
    loadedProject->setPolyphonicTake(makeRestoringTake(
        *pending, audio.originalWaveform.getNumSamples() > 0
                      ? audio.originalWaveform.getNumSamples()
                      : audio.waveform.getNumSamples()));
  }

  // .pitchnet files embed the rendered waveform and analysis data. Prefer this
  // self-contained state so projects reopen exactly as saved, even if the
  // original audio file has moved or changed.
  if (loadedProject->getAudioData().waveform.getNumSamples() > 0) {
    if (editorController)
      editorController->setProject(std::make_unique<Project>(*loadedProject));

    auto *project = getProject();
    if (!project)
      return;

    pianoRoll.setProject(project);
    pianoRollView.setProject(project);
    restoreProjectPresentation();
    savedProjectSnapshot = projectSaveSnapshot();
    parameterPanel.setProject(project);
    parameterPanel.setSelectedNote(nullptr);
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
    toolbar.setTransportEnabled(true);

    if (!isPluginMode()) {
      if (auto *engine = editorController ? editorController->getAudioEngine()
                                           : nullptr) {
        try {
          engine->loadWaveform(project->getPlaybackBuffer(),
                               project->getAudioData().sampleRate);
          const auto &loopRange = project->getLoopRange();
          if (loopRange.enabled)
            engine->setLoopRange(loopRange.startSeconds, loopRange.endSeconds);
          engine->setLoopEnabled(loopRange.enabled);
          engine->setVolumeDb(project->getVolume());
        } catch (...) {
        }
      }
    }

    if (hasAnalyzedProject())
      fitAnalyzedPitchRangeToView(*project);
    repaint();
    if (isPluginMode())
      notifyProjectDataChanged();
    // A saved polyphonic take: rebuild its analysis in the background.
    restorePolyphonicTake();
    return;
  }

  auto continueOpenWithAudio = [this, loadedProject](const juce::File &audioFile) {
    if (!audioFile.existsAsFile()) {
      StyledMessageBox::show(this, TR("dialog.open_failed"),
                             TR("dialog.project_audio_missing") + "\n" +
                                 audioFile.getFullPathName(),
                             StyledMessageBox::WarningIcon);
      return;
    }

    loadedProject->setFilePath(audioFile);

    const juce::String currentAudioSha = SHA256Utils::fileSHA256(audioFile);
    const juce::String savedAudioSha = loadedProject->getAudioSha256();
    const bool shaMatched = savedAudioSha.isNotEmpty() &&
                            savedAudioSha.equalsIgnoreCase(currentAudioSha);

    auto proceedWithProject =
        [this, loadedProject, audioFile, currentAudioSha](bool reanalyze) {
          if (reanalyze) {
            loadAudioFile(audioFile, loadedProject->getMidiReference());
            return;
          }

          isLoadingAudio = true;
          loadingProgress = 0.0;
          {
            const juce::ScopedLock sl(loadingMessageLock);
            loadingMessage = TR("progress.loading_audio");
          }
          toolbar.hideProgress();
          showAnalysisProgress(0.0);

          juce::Component::SafePointer<MainComponent> safeThis(this);
          fileManager->loadAudioFileAsync(
              audioFile,
              [safeThis](double p, const juce::String &msg) {
                if (safeThis == nullptr)
                  return;
                safeThis->loadingProgress = juce::jlimit(0.0, 1.0, p);
                const juce::ScopedLock sl(safeThis->loadingMessageLock);
                safeThis->loadingMessage = msg;
              },
              [safeThis, loadedProject, currentAudioSha](
                  juce::AudioBuffer<float> &&buffer, int sampleRate,
                  const juce::File &loadedFile) mutable {
                if (safeThis == nullptr)
                  return;

                auto projectToUse = std::make_unique<Project>(*loadedProject);
                projectToUse->setFilePath(loadedFile);
                projectToUse->setAudioSha256(currentAudioSha);

                auto &audioData = projectToUse->getAudioData();
                audioData.waveform = std::move(buffer);
                audioData.sampleRate = sampleRate;
                audioData.originalWaveform.makeCopyOf(audioData.waveform);

                // Recompute mel only; keep pitch/note edits from project file.
                if (audioData.waveform.getNumSamples() > 0) {
                  const float *samples = audioData.waveform.getReadPointer(0);
                  const int numSamples = audioData.waveform.getNumSamples();
                  MelSpectrogram melComputer(audioData.sampleRate, N_FFT,
                                             HOP_SIZE, NUM_MELS, FMIN, FMAX);
                  audioData.melSpectrogram =
                      melComputer.compute(samples, numSamples);
                }

                if (audioData.voicedMask.empty() && !audioData.f0.empty()) {
                  audioData.voicedMask.resize(audioData.f0.size(), false);
                  for (size_t i = 0; i < audioData.f0.size(); ++i)
                    audioData.voicedMask[i] = audioData.f0[i] > 0.0f;
                }
                if (audioData.rawF0.empty()) {
                  audioData.rawF0 = audioData.f0;
                  if (audioData.voicedMask.size() == audioData.rawF0.size()) {
                    for (size_t i = 0; i < audioData.rawF0.size(); ++i)
                      if (!audioData.voicedMask[i])
                        audioData.rawF0[i] = 0.0f;
                  }
                }
                if (audioData.cleanedF0.empty())
                  audioData.cleanedF0 = audioData.rawF0;
                if (audioData.denseF0.empty())
                  audioData.denseF0 = audioData.f0;

                // Not saved with the project: relabel from the reloaded audio.
                breathsibilance::ensure(audioData);

                if (audioData.basePitch.empty() || audioData.deltaPitch.empty()) {
                  if (!audioData.f0.empty()) {
                    PitchCurveProcessor::rebuildCurvesFromSource(*projectToUse,
                                                                 audioData.f0);
                  } else if (!audioData.melSpectrogram.empty()) {
                    // Legacy project fallback: rebuild base from notes and use
                    // zero delta so reopening can still synthesize edited notes.
                    PitchCurveProcessor::rebuildBaseFromNotes(*projectToUse);
                  }
                } else {
                  PitchCurveProcessor::composeF0InPlace(*projectToUse,
                                                        /*applyUvMask=*/false);
                }

                if (safeThis->undoManager)
                  safeThis->undoManager->clear();

                if (safeThis->editorController)
                  safeThis->editorController->setProject(std::move(projectToUse));

                auto *project = safeThis->getProject();
                if (!project) {
                  safeThis->isLoadingAudio = false;
                  return;
                }

                safeThis->pianoRoll.setProject(project);
                safeThis->pianoRollView.setProject(project);
                safeThis->restoreProjectPresentation();
                safeThis->savedProjectSnapshot = safeThis->projectSaveSnapshot();
                safeThis->parameterPanel.setProject(project);
                safeThis->toolbar.setTotalTime(project->getAudioData().getDuration());
                safeThis->toolbar.setLoopEnabled(project->getLoopRange().enabled);
                safeThis->toolbar.setTransportEnabled(true);

                auto &activeAudioData = project->getAudioData();
                if (safeThis->isPluginMode()) {
                  // plugin mode: no audio engine
                } else if (auto *engine = safeThis->editorController
                                               ? safeThis->editorController->getAudioEngine()
                                               : nullptr) {
                  try {
                    engine->loadWaveform(project->getPlaybackBuffer(),
                                         activeAudioData.sampleRate);
                    const auto &loopRange = project->getLoopRange();
                    if (loopRange.enabled)
                      engine->setLoopRange(loopRange.startSeconds,
                                           loopRange.endSeconds);
                    engine->setLoopEnabled(loopRange.enabled);
                    engine->setVolumeDb(project->getVolume());
                  } catch (...) {
                  }
                }

                if (auto *vocoder = safeThis->editorController
                                        ? safeThis->editorController->getVocoder()
                                        : nullptr;
                    vocoder && !vocoder->isLoaded()) {
                  auto modelPath = PlatformPaths::getVocoderModelFile();
                  if (modelPath.exists()) {
                    if (!vocoder->loadModel(modelPath)) {
                      juce::AlertWindow::showMessageBoxAsync(
                          juce::AlertWindow::WarningIcon, TR("error.inference_failed"),
                          TR("error.vocoder_load_failed") + "\n" +
                              modelPath.getFullPathName() + "\n\n" +
                              TR("error.check_model_install"));
                      safeThis->isLoadingAudio = false;
                      return;
                    }
                  } else {
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::AlertWindow::WarningIcon, TR("error.missing_model"),
                        TR("error.vocoder_not_found") + "\n" +
                            modelPath.getFullPathName() + "\n\n" +
                            TR("error.install_models"));
                    safeThis->isLoadingAudio = false;
                    return;
                  }
                }

                // Skip full re-analysis; run vocoder from loaded edits.
                const int totalFrames = std::max(
                    static_cast<int>(activeAudioData.melSpectrogram.size()),
                    std::max(static_cast<int>(activeAudioData.f0.size()),
                             static_cast<int>(activeAudioData.basePitch.size())));
                if (totalFrames > 0) {
                  project->setF0DirtyRange(0, totalFrames);

                  safeThis->toolbar.showProgress(TR("progress.synthesizing"));
                  safeThis->toolbar.setProgress(-1.0f);
                  safeThis->setToolGroupEnabled(false);

                  safeThis->editorController->resynthesizeIncrementalAsync(
                      *project,
                      [safeThis](const juce::String &message) {
                        if (safeThis == nullptr)
                          return;
                        safeThis->toolbar.showProgress(message);
                      },
                      [safeThis](bool success) {
                        if (safeThis == nullptr)
                          return;

                        safeThis->setToolGroupEnabled(true);
                        safeThis->toolbar.hideProgress();
                        safeThis->isLoadingAudio = false;
                        safeThis->repaint();

                        if (!success) {
                          StyledMessageBox::show(
                              safeThis.getComponent(), TR("dialog.open_warning"),
                              TR("dialog.pitch_edits_failed"),
                              StyledMessageBox::WarningIcon);
                          return;
                        }

                        if (safeThis->isPluginMode())
                          safeThis->notifyProjectDataChanged();
                      },
                      safeThis->pendingIncrementalResynth,
                      safeThis->isPluginMode());
                  return;
                }

                safeThis->repaint();
                safeThis->isLoadingAudio = false;
                safeThis->restorePolyphonicTake();
                if (safeThis->isPluginMode())
                  safeThis->notifyProjectDataChanged();
              });
        };

    if (!shaMatched) {
      juce::AlertWindow::showOkCancelBox(
          juce::AlertWindow::WarningIcon, TR("dialog.audio_changed"),
          TR("dialog.audio_hash_mismatch") + "\n" +
              audioFile.getFullPathName() + "\n\n" +
              TR("dialog.reanalyze_question"),
          TR("dialog.reanalyze"), TR("dialog.use_saved_edits"), this,
          juce::ModalCallbackFunction::create([proceedWithProject](int result) {
            proceedWithProject(result != 0);
          }));
      return;
    }

    proceedWithProject(false);
  };

  const juce::File audioFile = loadedProject->getFilePath();
  if (!audioFile.existsAsFile()) {
    juce::AlertWindow::showOkCancelBox(
        juce::AlertWindow::WarningIcon, TR("dialog.audio_missing"),
        TR("dialog.project_audio_missing") + "\n" +
            audioFile.getFullPathName() + "\n\n" +
            TR("dialog.locate_question"),
        TR("dialog.locate_audio"), TR("dialog.cancel"), this,
        juce::ModalCallbackFunction::create(
            [this, continueOpenWithAudio](int result) {
              if (result == 0)
                return;
              if (fileChooser != nullptr)
                return;
              fileChooser = std::make_unique<juce::FileChooser>(
                  TR("dialog.select_audio"), juce::File{},
                  "*.wav;*.mp3;*.flac;*.aiff;*.ogg;*.m4a");
              auto chooserFlags = juce::FileBrowserComponent::openMode |
                                  juce::FileBrowserComponent::canSelectFiles;
              juce::Component::SafePointer<MainComponent> safeThis(this);
              fileChooser->launchAsync(
                  chooserFlags, [safeThis, continueOpenWithAudio](
                                    const juce::FileChooser &fc) {
                    if (safeThis == nullptr)
                      return;
                    auto selected = fc.getResult();
                    safeThis->fileChooser.reset();
                    if (selected == juce::File{})
                      AccessibilityUI::restoreAccessibilityFocusAfterPopup(
                          safeThis->pianoRoll, TR("dialog.cancel"));
                    else if (selected.existsAsFile())
                      continueOpenWithAudio(selected);
                  });
            }));
    return;
  }

  continueOpenWithAudio(audioFile);
}

void MainComponent::loadAudioFile(const juce::File &file,
                                  std::optional<MidiReference::State> reference) {
  if (isHardFileOperationBlocked())
    return;
  if (isRenderBusy()) {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    queueOrRunFileOperation([safeThis, file, ref = std::move(reference)]() mutable {
      if (safeThis != nullptr)
        safeThis->loadAudioFile(file, std::move(ref));
    });
    return;
  }
  if (resumePendingClose(true))
    return;
  addRecentFile(file);

  isLoadingAudio = true;
  loadingProgress = 0.0;
  {
    const juce::ScopedLock sl(loadingMessageLock);
    loadingMessage = TR("progress.loading_audio");
  }
  toolbar.hideProgress();
  clearProjectForNewLoad(std::move(reference));
  showAnalysisProgress(0.0);

  juce::Component::SafePointer<MainComponent> safeThis(this);
  if (!editorController) {
    isLoadingAudio = false;
    resumePendingClose(false);
    return;
  }

  const auto *loadingProject = getProject();
  const auto loadingParameters = loadingProject ? loadingProject->getMacroParameters() : nullptr;
  editorController->loadAudioFileAsync(
      file,
      [safeThis](double p, const juce::String &msg) {
        if (safeThis == nullptr)
          return;
        safeThis->loadingProgress = juce::jlimit(0.0, 1.0, p);
        const juce::ScopedLock sl(safeThis->loadingMessageLock);
        safeThis->loadingMessage = msg;
      },
      [safeThis, loadingParameters](const juce::AudioBuffer<float> &original) {
        if (safeThis == nullptr)
          return;

        // Clear undo history before replacing project to avoid dangling pointers
        if (safeThis->undoManager)
          safeThis->undoManager->clear();

        auto *project = safeThis->getProject();
        if (!project) {
          safeThis->isLoadingAudio = false;
          safeThis->resumePendingClose(false);
          return;
        }
        if (loadingParameters)
          project->setMidiReference(loadingParameters->midiReference);
        if (!safeThis->isPluginMode())
          project->setTimelineDisplayMode(TimelineDisplayMode::Time);
        // A polyphonic take with a steady beat gets its tempo and bar 1,
        // and the timeline switches to Beats.
        safeThis->detectPolyphonicTempo(*project);

        // Update UI
        safeThis->pianoRoll.setProject(project);
        safeThis->pianoRollView.setProject(project);
        safeThis->parameterPanel.setProject(project);
        safeThis->toolbar.setTotalTime(project->getAudioData().getDuration());
        safeThis->toolbar.setLoopEnabled(project->getLoopRange().enabled);
        safeThis->toolbar.setTransportEnabled(true);

        auto &audioData = project->getAudioData();

        if (safeThis->isPluginMode()) {
          // plugin mode: no audio engine
        } else if (auto *engine = safeThis->editorController
                                       ? safeThis->editorController->getAudioEngine()
                                       : nullptr) {
          try {
            engine->loadWaveform(project->getPlaybackBuffer(), audioData.sampleRate);
            const auto &loopRange = project->getLoopRange();
            if (loopRange.enabled)
              engine->setLoopRange(loopRange.startSeconds,
                                   loopRange.endSeconds);
            engine->setLoopEnabled(loopRange.enabled);
            engine->setVolumeDb(project->getVolume());
          } catch (...) {
          }
        }

        safeThis->fitAnalyzedPitchRangeToView(*project);
        // a polyphonic take's masks, in the background
        safeThis->restorePolyphonicTake();

        if (auto *vocoder = safeThis->editorController
                                ? safeThis->editorController->getVocoder()
                                : nullptr;
            vocoder && !vocoder->isLoaded()) {
          auto modelPath = PlatformPaths::getVocoderModelFile();
          if (modelPath.exists()) {
            if (!vocoder->loadModel(modelPath)) {
              juce::AlertWindow::showMessageBoxAsync(
                  juce::AlertWindow::WarningIcon, TR("error.inference_failed"),
                  TR("error.vocoder_load_failed") + "\n" +
                      modelPath.getFullPathName() + "\n\n" +
                      TR("error.check_model_install"));
              safeThis->isLoadingAudio = false;
              safeThis->resumePendingClose(false);
              return;
            }
          } else {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon, TR("error.missing_model"),
                TR("error.vocoder_not_found") + "\n" +
                    modelPath.getFullPathName() + "\n\n" +
                    TR("error.install_models"));
            safeThis->isLoadingAudio = false;
            safeThis->resumePendingClose(false);
            return;
          }
        }

        safeThis->repaint();
        safeThis->isLoadingAudio = false;

        if (safeThis->isPluginMode())
          safeThis->notifyProjectDataChanged();
        safeThis->resumePendingClose(true);
      },
      [safeThis]() {
        if (safeThis == nullptr)
          return;
        safeThis->isLoadingAudio = false;
        safeThis->resumePendingClose(false);
      });
}

void MainComponent::clearProjectForNewLoad(std::optional<MidiReference::State> reference) {
  isPlaying = false;
  pendingCursorTime.store(0.0);
  hasPendingCursorUpdate.store(false);

  if (undoManager)
    undoManager->clear();

  if (auto *audioEngine = editorController ? editorController->getAudioEngine() : nullptr) {
    audioEngine->stop();
    audioEngine->seek(0.0);
    audioEngine->clearLoopRange();
  }

  if (editorController) {
    auto emptyProject = std::make_unique<Project>();
    if (!reference && getProject())
      reference = getProject()->getMidiReference();
    if (reference)
      emptyProject->setMidiReference(std::move(*reference));
    if (!isPluginMode())
      emptyProject->setTimelineDisplayMode(TimelineDisplayMode::Time);
    editorController->setProject(std::move(emptyProject));
  }

  auto *project = getProject();
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  parameterPanel.setSelectedNote(nullptr);
  toolbar.setPlaying(false);
  pianoRoll.setPlaybackActive(false);
  toolbar.setCurrentTime(0.0);
  toolbar.setTotalTime(0.0);
  toolbar.setLoopEnabled(false);
  toolbar.setTransportEnabled(isPluginMode());
  pianoRoll.setCursorTime(0.0);
}

void MainComponent::restorePolyphonicTake() {
  auto *project = getProject();
  // Standalone only until M5 (the plugin restores through ARA).
  const auto pending = project != nullptr ? project->getPendingPolyphonicRestore() : nullptr;
  if (pending == nullptr || editorController == nullptr || isPluginMode())
    return;

  // Normally set when the file was read; this covers any other way in.
  if (const auto take = project->getPolyphonicTake(); take == nullptr || !take->hasAnalysis()) {
    const auto &audio = project->getAudioData();
    project->setPolyphonicTake(makeRestoringTake(
        *pending, audio.originalWaveform.getNumSamples() > 0
                      ? audio.originalWaveform.getNumSamples()
                      : audio.waveform.getNumSamples()));
    pianoRoll.setProject(project);
    pianoRollView.setProject(project);
    parameterPanel.setProject(project);
  }

  // Nothing to show: the take is drawn and editable meanwhile and its saved
  // (edited) audio plays; only rendering waits for the masks.

  juce::Component::SafePointer<MainComponent> safeThis(this);
  editorController->restorePolyphonicAsync(
      [safeThis, pending](std::shared_ptr<const PolyphonicTake> restored) {
        if (safeThis == nullptr)
          return;
        auto *project = safeThis->getProject();
        // Another project (or a re-analysis) took its place meanwhile.
        if (project == nullptr || project->getPendingPolyphonicRestore() != pending)
          return;
        if (restored == nullptr) {
          // The take stays shown with its saved audio; it renders nothing
          // until it is analysed again.
          AppLogger::log("Polyphonic restore did not finish");
          return;
        }

        // Into the live project, so edits made meanwhile (and their undo
        // steps) stay; the note layer keeps its selection (same notes).
        project->setPolyphonicTake(restored);
        project->setPendingPolyphonicRestore(nullptr);
        safeThis->pianoRoll.repaint();
        safeThis->pianoRollView.refreshOverview();
        safeThis->refreshPolyphonicSelectionBar();

        // Edits render now (they waited for the masks), quietly: the saved
        // (edited) audio already plays, this only brings it back to stereo.
        // Without any, the take plays as itself, in stereo.
        if (!project->getPolyphonicEdits().empty()) {
          safeThis->renderPolyphonicEdits(false);
        } else if (auto *engine = safeThis->editorController->getAudioEngine()) {
          engine->loadWaveform(project->getPlaybackBuffer(),
                               project->getAudioData().sampleRate, true);
        }
      });
}
