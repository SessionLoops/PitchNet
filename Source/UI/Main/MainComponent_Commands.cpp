// The commands AI apps can call, for the window they work on: when they may
// run, how their edits are made, and switching the connection on and off.

#include "../MainComponent.h"

#include "../Components/StyledMessageBox.h"
#include "../Dialogs/QuantizePitchDialog.h"

juce::String MainComponent::getCommandBusyReason()
{
  if (isLoadingAudio.load() || (editorController && editorController->isLoading()))
    return "it is loading or analyzing a recording";
  if (!toolGroupEnabled || isInferenceBusy())
    return "it is rendering";
  // An edit in the middle of a drag, or under a dialog that shows a preview,
  // would be overwritten by it.
  if (juce::Component::isMouseButtonDownAnywhere())
    return "the user is dragging something";
  if (juce::Component::getNumCurrentlyModalComponents() > 0 ||
      fileChooser != nullptr || closePromptActive ||
      QuantizePitchDialog::isPopupOpen())
    return "a dialog or menu is open in PitchNet; the user has to close it";
  return {};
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
  if (command == "edit_notes" || command == "edit_breaths" ||
      command == "restructure_notes")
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
