// The commands AI apps can call, for the window they work on: when they may
// run, how their edits are made, and switching the connection on and off.

#include "../MainComponent.h"

#include "ExportHelper.h"
#include "../Components/StyledMessageBox.h"
#include "../Dialogs/QuantizePitchDialog.h"
#include "../../Audio/IO/MidiExporter.h"
#include "../../Models/PolyphonicMidi.h"
#include "../../Models/ProjectSerializer.h"

juce::String MainComponent::getCommandBusyReason()
{
  if (isLoadingAudio.load())
    return "it is loading or analyzing a recording";
  if (isFileOperationActive())
    return "it is saving, opening, or exporting a file";
  if (editorController && editorController->isLoading())
    return "it is loading or analyzing a recording";
  if (!toolGroupEnabled || isInferenceBusy() || backendRenderRunning)
    return "it is rendering";
  // An edit in the middle of a drag, or under a dialog that shows a preview,
  // would be overwritten by it.
  if (juce::Component::isMouseButtonDownAnywhere())
    return "the user is dragging something";
  if (juce::Component::getNumCurrentlyModalComponents() > 0 ||
      fileChooser != nullptr || closePromptActive ||
      QuantizePitchDialog::isPopupOpen())
    return "a dialog or menu is open in PitchNet; the user has to close it";
  // Edits would drop a drawing the user has not applied, and are not shown
  // while notes are being assigned.
  if (pianoRoll.hasUnappliedDrawing())
    return "a drawn pitch curve is waiting for the user to apply or cancel it";
  if (polyphonicAssignmentMode)
    return "Note Assignment Mode is on; the user has to leave it";
  if (const auto *project = getProject())
    if (const auto take = project->getPolyphonicTake(); take != nullptr && take->restoring)
      return "it is preparing the notes of the polyphonic take";
  return {};
}

void MainComponent::projectReplaced()
{
  backendRenderRunning = false;
  if (undoManager)
    undoManager->projectChanged();
}

void MainComponent::applyCommandAction(std::unique_ptr<UndoableAction> action)
{
  pianoRoll.flushPendingAccessibilityCommit();
  lastRenderSucceeded = true; // until a render of this edit says otherwise
  pianoRoll.applyAction(std::move(action));
}

std::function<void()> MainComponent::getLevelsChangedCallback()
{
  return [this] { pianoRoll.levelsChanged(); };
}

bool MainComponent::splitNoteFromCommand(Note &note, int frame)
{
  lastRenderSucceeded = true;
  return pianoRoll.splitNote(note, frame);
}

bool MainComponent::mergeNotesFromCommand(Note &first, Note &second)
{
  lastRenderSucceeded = true;
  return pianoRoll.mergeNotes(first, second);
}

std::function<void()> MainComponent::getPolyphonicEditsChangedCallback()
{
  return [this] { pianoRoll.polyphonicEditsChanged(); };
}

std::function<void()> MainComponent::getDetectionChangedCallback()
{
  return [this]
  {
    pianoRoll.polyphonicEditsChanged();
    if (pianoRoll.onPolyphonicAssignmentChanged)
      pianoRoll.onPolyphonicAssignmentChanged(); // rebuilds and renders the take
  };
}

std::function<void()> MainComponent::getSettingsChangedCallback()
{
  return [this]
  {
    auto *project = getProject();
    if (project == nullptr)
      return;
    pianoRoll.refreshScaleFromProject();
    pianoRoll.setPitchReferenceHz(project->getPitchReferenceHz());
    pianoRoll.setTimelineTempoBpm(project->getTimelineTempoBpm());
    pianoRoll.setTimelineBeatSignature(project->getTimelineBeatNumerator(),
                                       project->getTimelineBeatDenominator());
    parameterPanel.setProject(project);
    pianoRoll.repaint();
    notifyProjectDataChanged();
  };
}

bool MainComponent::usesClassicEngine() const
{
  return settingsManager->getSynthesisEngineType() == SynthesisEngineType::Psola;
}

void MainComponent::useClassicEngine(bool classic)
{
  const auto type = classic ? SynthesisEngineType::Psola : SynthesisEngineType::Vocoder;
  parameterPanel.setSynthesisEngine(type);
  if (parameterPanel.onSynthesisEngineChanged)
    parameterPanel.onSynthesisEngineChanged(type);
}

bool MainComponent::hasUnsavedEdits()
{
  const auto *project = getProject();
  if (project == nullptr || project->getAudioData().waveform.getNumSamples() == 0)
    return false;
  // A recording that was only opened has nothing to save yet.
  if (project->getProjectFilePath() == juce::File{})
    return undoManager != nullptr && undoManager->canUndo();
  return savedProjectSnapshot != projectSaveSnapshot();
}

juce::String MainComponent::openFromCommand(const juce::File &file)
{
  // Whatever would end in a message box here is found first.
  if (file.hasFileExtension("pitchnet"))
  {
    Project opened;
    if (!ProjectSerializer::loadFromFile(opened, file))
      return "PitchNet can't read this project.";
    if (opened.getAudioData().waveform.getNumSamples() == 0)
      return "This project holds no audio of its own. Ask the user to open it in PitchNet, which may ask where its recording is.";
  }
  else
  {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    if (std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(file)) == nullptr)
      return "PitchNet can't read this file. It opens recordings and .pitchnet projects.";
  }
  lastRenderSucceeded = true;
  stop();
  openFileFromPath(file);
  return {};
}

juce::String MainComponent::saveAsFromCommand(const juce::File &file)
{
  lastFileOperationError.clear();
  juce::Component::SafePointer<MainComponent> safeThis(this);
  performSaveProject(
      file,
      [safeThis](bool ok)
      {
        if (safeThis != nullptr && !ok)
          safeThis->lastFileOperationError = "PitchNet could not save there.";
      },
      /*interactiveUi=*/false);
  return {};
}

juce::String MainComponent::exportAudioFromCommand(const juce::File &file, const AudioExport &settings)
{
  lastFileOperationError.clear();
  const auto type = file.getFileExtension().toLowerCase();
  ExportHelper::ExportSettings format;
  format.format = type == ".flac"   ? ExportHelper::ExportFormat::flac
                  : type == ".aiff" ? ExportHelper::ExportFormat::aiff
                  : type == ".ogg"  ? ExportHelper::ExportFormat::ogg
                                    : ExportHelper::ExportFormat::wav;
  format.sampleRate = settings.sampleRate;
  format.bitsPerSample = settings.bitsPerSample;
  format.channels = settings.channels;
  // What plays, so a stereo polyphonic take keeps its stereo.
  juce::Component::SafePointer<MainComponent> safeThis(this);
  performExportAudio(
      file, format, /*usePlaybackBuffer=*/true,
      [safeThis](const juce::String &why)
      {
        if (safeThis != nullptr && why.isNotEmpty())
          safeThis->lastFileOperationError =
              "PitchNet could not export there: " + why.replaceCharacter('\n', ' ');
      },
      /*interactiveUi=*/false);
  return {};
}

juce::String MainComponent::exportMidiFromCommand(const juce::File &file)
{
  lastFileOperationError.clear();
  const auto *project = getProject();
  MidiExporter::ExportOptions options; // as the Export MIDI command
  options.tempo = static_cast<float>(project->getTimelineTempoBpm());
  options.ticksPerQuarterNote = 480;
  options.velocity = 100;
  options.quantizePitch = true;
  const auto notes = project->isPolyphonic()
                         ? polyphonicmidi::exportNotes(*project)
                         : MidiExporter::toExportNotes(project->getNotes(), options.velocity);
  if (!MidiExporter::hasExportableNotes(notes))
    return "There are no notes to export.";
  return MidiExporter::exportToFile(notes, file, options) ? juce::String{} : "PitchNet could not export there.";
}

std::vector<CommandHost::Clip> MainComponent::getClips()
{
  std::vector<Clip> clips;
  if (listClips)
    for (const auto &entry : listClips())
      clips.push_back({entry.key, entry.name, entry.track, entry.startSeconds,
                       entry.endSeconds, entry.active});
  return clips;
}

CommandHost::Transport MainComponent::getTransport()
{
  return {isPlaying || previewRegionActive, pianoRoll.getCursorTime()};
}

void MainComponent::loopFromCommand(std::optional<std::pair<double, double>> range, bool enabled)
{
  auto *project = getProject();
  if (range)
    project->setLoopRange(range->first, range->second);
  project->setLoopEnabled(enabled);
  if (pianoRoll.onLoopRangeChanged)
    pianoRoll.onLoopRangeChanged(project->getLoopRange());
}

std::vector<juce::int64> MainComponent::getSelectedNoteIds()
{
  std::vector<juce::int64> ids;
  auto *project = getProject();
  if (project == nullptr)
    return ids;
  if (project->isPolyphonic())
    for (const int key : pianoRoll.getPolyphonicLayer().getSelection())
      ids.push_back(key);
  else
    for (const auto &note : project->getNotes())
      if (!note.isRest() && note.isSelected())
        ids.push_back(note.getId());
  return ids;
}

void MainComponent::undoFromCommand()
{
  lastRenderSucceeded = true;
  undo();
}

void MainComponent::redoFromCommand()
{
  lastRenderSucceeded = true;
  redo();
}

bool MainComponent::openAiConnection()
{
  if (aiConnection == nullptr)
    aiConnection = std::make_unique<AppConnection::Server>(
        [this](const juce::String &command, const juce::var &arguments,
               std::function<void(const AppConnection::Reply &)> done)
        {
          LOG("ai: " + command);
          commandRunner.run(
              command, arguments,
              [this, command, done](const CommandRunner::Result &result)
              {
                if (result.ok)
                  showAiEdit(command, result.value);
                done({result.ok, result.ok
                                     ? juce::JSON::toString(result.value, true)
                                     : result.error});
              });
        });
  if (aiConnection->start())
    return true;
  LOG("ai: could not open the connection");
  return false;
}

void MainComponent::setAiAccessAllowed(bool allowed)
{
  if (!allowed)
    aiConnection.reset();
  else if (!openAiConnection())
  {
    StyledMessageBox::show(this, TR("ai.title"),
                           TR("dialog.ai_access_failed"),
                           StyledMessageBox::WarningIcon);
    allowed = false;
  }
  settingsManager->setAiAccessAllowed(allowed);
  settingsManager->saveConfig();
  pianoRollView.setAiAccessAllowed(allowed);
}

void MainComponent::showAiEdit(const juce::String &command,
                               const juce::var &result)
{
  static const juce::StringArray changesNotes{
      "edit_notes", "edit_breaths", "restructure_notes", "snap_notes",
      "correct_pitch", "restore_notes", "draw_pitch", "copy_notes",
      "edit_detection"};
  if (changesNotes.contains(command) ||
      (command == "edit_chords" && result.hasProperty("chords")))
  {
    const int changed = static_cast<int>(result["changed"]);
    if (changed > 0)
      pianoRollView.showAiMessage(
          changed == 1 ? TR("ai.changed_one")
                       : TR("ai.changed_many").replace("{n}", juce::String(changed)));
  }
  else if (command == "history")
    pianoRollView.showAiMessage(TR(result.hasProperty("undone") ? "ai.undid" : "ai.redid"));
}
