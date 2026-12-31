# PitchNet operation inventory (step 1 of MCP access)

> **Status:** the operations marked "Yes" are built, except editing a whole track
> at once (8.4), the plug-in's global pitch and formant (11.1), the Fourier Pitch
> Filter (1.18) and capture (7.7). [ai-access.md](ai-access.md) lists the tools as
> they are. The names and code locations below are from before that work.

Every operation a user can do in PitchNet 1.0.5, where its code lives, and
whether MCP should have it. Made by reading the source at commit `158b05c`;
nothing was built or run, and no code was changed.

The goal: anything that changes the user's music in the UI can also be done
through MCP, with the same result, through the same code.

## How to read the tables

**Code today** says how hard it is to turn the operation into a command:

| Mark | Meaning |
| --- | --- |
| Ready | Can be called with notes and values now. Needs a wrapper. |
| Close | The logic takes values, but sits in a UI class or works only on the current selection. |
| Locked | The logic is inside mouse handling, a popup or a dialog. It must be moved out first. |
| Missing | There is no working UI for it today. |

**MCP** says what an AI app should be allowed to do:

| Mark | Meaning |
| --- | --- |
| Yes | Allowed. |
| Ask | Allowed only after the user confirms in PitchNet. |
| No | Left out on purpose; the last column says why. |

**Undo** says whether the operation is an undo step today.

Command names are proposals. `Source/` is left out of file paths.

## 1. Vocal notes

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1.1 | Move notes in pitch | Drag; Up/Down keys; drag across clips in Track mode | `SelectHandler::mouseUp`, `PitchEditor::endMultiNoteDrag`, `PianoRollComponent::finishTrackGesture`, `nudgeSelectedNotesBySemitones` | Close | Yes | `notes.set_pitch` | Yes |
| 1.2 | Fine pitch in cents | Fine Pitch handle | Same as 1.1 (`fine` flag) | Close | Yes | `notes.set_pitch` | Yes |
| 1.3 | Put notes on the nearest semitone | Double-click Fine Pitch | `SelectHandler::mouseDoubleClick` | Locked | Yes | `notes.snap_pitch` | Yes |
| 1.4 | Snap to semitone, scale or MIDI reference | Double-click a note | `SelectHandler::mouseDoubleClick`, `PianoRollComponent::getDoubleClickSnapTarget`, accessibility `quickSnapSelectedNotes` | Close | Yes | `notes.snap_pitch` | Yes |
| 1.5 | Pitch Drift | Handle | `PitchToolController::applyOperation` | Locked | Yes | `notes.set_shape` | Yes |
| 1.6 | Pitch Modulation (vibrato) | Handle | `PitchToolController::applyOperation` | Locked | Yes | `notes.set_shape` | Yes |
| 1.7 | Left and Right Slope | Option + handles | `PitchToolController::applyOperation` | Locked | Yes | `notes.set_shape` | Yes |
| 1.8 | Smooth left and right edge | Screen reader only; the mouse handles are never created | accessibility `adjustVocalTransform` | Locked | Yes | `notes.set_shape` | Yes |
| 1.9 | Formant Shift per note | Handle | `PitchToolController::applyOperation` | Locked | Yes | `notes.set_formant` | Yes |
| 1.10 | Note level (dB) | Amplitude handle | `gainedit::noteGains` (`Undo/GainEditAction.h`) | Ready | Yes | `notes.set_level` | Yes |
| 1.11 | Sibilant Balance | Handle | `gainedit::noteGains` | Ready | Yes | `notes.set_sibilance` | Yes |
| 1.12 | Breath level | Drag or double-click a breath | `breathnotes::place`, `gainedit::breathGains` | Ready | Yes | `breaths.set_level` | Yes |
| 1.13 | Move a note's start, end or boundary | Timing Tool | `TimingHandler::mouseUp`, `TimingHandler::nudgeNotesTiming`, `applyNoteTimingStates` | Close | Yes | `notes.set_timing` | Yes |
| 1.14 | Split a note | Note Separation Tool | `NoteSplitter::splitNoteAtFrame` | Ready | Yes | `notes.split` | Yes |
| 1.15 | Merge two notes | Note Separation Tool | `NoteSplitter::mergeNotes` | Ready | Yes | `notes.merge` | Yes |
| 1.16 | Draw a pitch curve | Pitch Drawing Tool | `PitchDrawingHandler::rebuildPreview`, `applyPreviewToProject`, `apply` | Locked | Yes | `pitch.draw` | Yes |
| 1.17 | Correct Pitch Macro (Pitch Center, Pitch Drift, Snap to Scale) | Toolbar popup; clip or whole track | `PianoRollWorkspaceView::showPitchCenterPopup` | Locked | Yes | `macro.correct_pitch` | Yes |
| 1.18 | Fourier Pitch Filter | In the manual, but cannot be opened (see Findings) | `FourierPitchFilter::filterPitchCurve`, `FourierFilterDialog` | Missing | - | `pitch.filter` | Yes, once it works in the UI |
| 1.19 | Restore pitch, formant, timing, level or all edits | Restore Original menu | `PianoRollComponent::resetNoteEdits`, `createResetTimingAction` | Close | Yes | `notes.restore` | Yes |

Rules hidden in this code that a command must keep:

- Changing a slope also moves the note's pitch by the mean of both slopes.
- `setMidiNote` clears the note's Pitch Center strength; the macro uses
  `setMidiNoteFromPitchCorrection` so repeated passes do not add up.
- Moving a boundary moves both notes that share it, and keeps the limits from
  `TimingHandler::getGroupDeltaRange`.
- Every pitch edit must call `PitchCurveProcessor::rebuildBaseFromNotes` and
  `Project::markNoteEditDirtyRange` with the notes' own span, or its undo
  renders a different range and can click.

## 2. Polyphonic notes

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 2.1 | Move notes in pitch or cents | Drag; Note and Cent fields | `PolyphonicNoteLayer::shiftSelectionSemitones` | Close | Yes | `notes.set_pitch` | Yes |
| 2.2 | Snap to semitone, scale or MIDI reference | Double-click | `PolyphonicNoteLayer::snapSelectionPitch` | Close | Yes | `notes.snap_pitch` | Yes |
| 2.3 | Note level | Level field | `PolyphonicNoteLayer::setSelectionGainDb` | Close | Yes | `notes.set_level` | Yes |
| 2.4 | Move notes in time | Drag sideways | `PolyphonicNoteLayer::shiftSelectionTimeSeconds` | Close | Yes | `notes.set_timing` | Yes |
| 2.5 | Lengthen or shorten notes | Drag a note's end | `PolyphonicNoteLayer::stretchSelectionEdgeSeconds` | Close | Yes | `notes.set_timing` | Yes |
| 2.6 | Mute or unmute notes (Delete / Resume) | Delete key, right-click | `PolyphonicNoteLayer::toggleMuteSelection`, `deleteSelection` | Close | Yes | `notes.set_mute` | Yes |
| 2.7 | Copy, cut and paste notes | Edit menu, right-click | `copySelection`, `cutSelection`, `pasteAt` | Close | Yes | `notes.duplicate` | Yes; as "copy these notes to this time", without the clipboard |
| 2.8 | Restore pitch, level, timing or all | Right-click | `PolyphonicNoteLayer::restoreSelection` | Close | Yes | `notes.restore` | Yes |
| 2.9 | Set the note threshold | Note Assignment slider, left handle | `PolyphonicNoteLayer::commitThreshold`, `polyphonicassignment::notesAtThreshold` | Close | Yes | `detection.set_threshold` | Yes |
| 2.10 | Activate a candidate or deactivate a note | Note Assignment Mode | `assignmentDoubleClick`, `deactivateSelection` | Close | Yes | `detection.set_active` | Yes |
| 2.11 | Move a note to a candidate or harmonic | Drag in Note Assignment Mode | `assignTargetFor`, `assignmentMouseUp` | Locked | Yes | `detection.reassign` | Yes |
| 2.12 | Split or merge detected notes | Separation Tool in Note Assignment Mode | `polyphonicassignment::split`, `merge` | Ready | Yes | `notes.split`, `notes.merge` | Yes |

The edits themselves are plain data (`Project::PolyphonicEdits`, one
`NoteEdit` per note), so this section is easier to open up than section 1.
Changes in 2.9 to 2.12 rebuild the take in the background and drop the edits
of the notes they change.

## 3. Chords

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 3.1 | Change a chord; its notes follow | Type a name in the Chord Track | `PianoRollComponent::retuneChordSpan`, `polyphonic::retuneToChord` | Close | Yes | `chords.set` | Yes |
| 3.2 | Split a chord | Click it | `PianoRollComponent::splitChordAt` | Close | Yes | `chords.split` | Yes |
| 3.3 | Merge chords | Click their boundary | `PianoRollComponent::mergeChordsAt` | Close | Yes | `chords.merge` | Yes |
| 3.4 | Resize a chord | Drag its end | `PianoRollComponent::dragChordEdge` | Locked | Yes | `chords.resize` | Yes |
| 3.5 | Detect Chords Again | Right-click | `PianoRollComponent::setChordSegmentation` | Close | Yes | `chords.redetect` | Yes |

Chords from the DAW are read-only in the UI and should be in MCP too.

## 4. Project settings

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 4.1 | Key root and scale mode | Scale selector | `ScaleSelectionControl::setScaleRoot`, `setScaleMode` | Close | No | `project.set_key` | Yes |
| 4.2 | Use Project Key | Scale selector (plug-in, Clip mode) | `Project::setUseProjectKey` | Ready | No | `project.set_key` | Yes |
| 4.3 | Chromatic or Scale grid | Parameters, Pitch | `Project::setScaleMode` | Ready | No | `project.set_key` | Yes |
| 4.4 | Reference (A4), 420 to 450 Hz | Parameters, Pitch | `Project::setPitchReferenceHz` | Ready | No | `project.set_reference` | Yes |
| 4.5 | Tempo | Parameters, Time (standalone) | `Project::setTimelineTempoBpm` | Ready | No | `project.set_tempo` | Yes; in the plug-in the DAW decides |
| 4.6 | Time signature | Parameters, Time (standalone) | `Project::setTimelineBeatSignature` | Ready | No | `project.set_tempo` | Yes; in the plug-in the DAW decides |
| 4.7 | Beats or Time ruler | Parameters, Time | `Project::setTimelineDisplayMode` | Ready | No | - | No: display only |
| 4.8 | Grid resolution | Parameters, Time | `Project::setTimelineGridDivision` | Ready | No | - | No: for mouse edits. MCP passes a grid with the edit |
| 4.9 | Drag Snap for time | Parameters, Time | `Project::setTimelineDragSnap` | Ready | No | - | No: for mouse edits |
| 4.10 | Drag Snap for pitch, and its mode | Parameters, Pitch | `Project::setSnapToSemitones`, `setDragSnapMode` | Ready | No | - | No: for mouse edits |
| 4.11 | Double Click Snap target | Parameters, Pitch | `Project::setDoubleClickSnapMode` | Ready | No | - | No: MCP names the target in `notes.snap_pitch` |
| 4.12 | Import a MIDI reference | Parameters, MIDI | `MainComponent::openMidiReference`, `MidiReference::readTracks` | Close | No | `reference.import` | Yes |
| 4.13 | Choose the reference track, show it, align it | Parameters, MIDI | `Project::setMidiReference` | Ready | No | `reference.set` | Yes |

## 5. Analysis and rendering

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 5.1 | Input: Automatic, Vocal or Polyphonic | Parameters, Rendering | `MainComponent::requestAnalysisModeChange`, `EditorController::reanalyzeAsync` | Close | No; clears history | `analysis.set_mode` | Ask: drops the edits |
| 5.2 | Detector: Harmonic or Guided | Parameters, Rendering | Same as 5.1 | Close | No; clears history | `analysis.set_mode` | Ask: drops the edits |
| 5.3 | Engine: AI Resynthesis or Classic | Parameters, Rendering | `EditorController::setSynthesisEngineType` | Ready | No | `render.set_engine` | Yes |
| 5.4 | Render device | Parameters, Rendering | `parameterPanel.onRenderDeviceChanged` | Close | No | - | No: a machine setting; a wrong choice can crash |

In the plug-in, 5.1 and 5.2 analyse every clip on the track again.

## 6. Files

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 6.1 | Open audio or a project | File menu, Recent Files, drop, command line | `MainComponent::openFileFromPath` | Close | No | `files.open` | Yes; Ask when there are unsaved changes |
| 6.2 | Locate missing audio; use saved edits or re-analyze | Dialogs while opening | `MainComponent::openProjectFile` | Locked | No | `files.open` options | Ask |
| 6.3 | Save Project | File menu | `MainComponent::saveProject`, `ProjectSerializer::saveToFile` | Close | No | `files.save` | Ask: replaces the saved file |
| 6.4 | Save Project As | File menu | Same as 6.3 | Close | No | `files.save_as` | Yes for a new file; Ask to overwrite |
| 6.5 | Export audio | File menu | `MainComponent::exportFile` (the writing is inside the dialog's callback) | Locked | No | `files.export_audio` | Yes for a new file; Ask to overwrite |
| 6.6 | Export MIDI; Drag to DAW | File menu; Parameters, MIDI | `MainComponent::exportMidiFile`, `createMidiDragFile`, `MidiExporter::exportToFile` | Close | No | `files.export_midi` | Yes for a new file; Ask to overwrite |
| 6.7 | Quit | Menu, window | `MainComponent::requestClose` | Close | No | - | No: the user closes the app |

Files apply to the standalone app. In the plug-in the DAW stores the edits.

## 7. Playback

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 7.1 | Play, pause, stop | Toolbar, Space, Esc | `MainComponent::play`, `pause`, `stop` | Close | - | `transport.play`, `transport.stop` | Yes |
| 7.2 | Move the playhead; go to start or end | Timeline, scrub, Home, End | `MainComponent::seek` | Close | - | `transport.seek` | Yes |
| 7.3 | Set the loop range; loop on or off | Loop bar, toolbar | `LoopDragHandler`, `Project::setLoopRange`, `toolbar.onToggleLoop` | Close | No | `transport.set_loop` | Yes |
| 7.4 | Hear a note in context | Context Audition button | `PianoRollComponent::triggerPreviewForNote`, `MainComponent::previewNoteRegion` | Close | - | `transport.preview` | Yes |
| 7.5 | Hear a piano key | Click a key | `MainComponent::auditionPianoKey` | Close | - | - | No: little use to an AI |
| 7.6 | Live Audition; Follow (Auto Scroll) | Toolbar | `toolbar.onToggleAudition`, `toolbar.onFollowPlaybackChanged` | Close | - | - | No: mouse and display settings |
| 7.7 | Capture | Toolbar (plug-in without ARA) | `PitchNetAudioProcessor::startCapture`, `stopCapture` | Close | - | `capture.start`, `capture.stop` | Ask: starts recording the track |

Playback and capture depend on the DAW in the plug-in. Without ARA, PitchNet
cannot start or stop the DAW.

## 8. Tracks and clips (ARA plug-in)

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 8.1 | List tracks and clips | Tracks panel | `PluginEditor::refreshAraRegionList`, `collectAraPlaybackRegions` | Close | - | `session.list` | Yes |
| 8.2 | Switch to another track | Tracks panel | `PluginEditor::activateAraTrackByKey` | Close | - | `session.activate` | Yes |
| 8.3 | Switch to another clip | Click the clip | `PluginEditor::activateAraRegionByKey` | Close | - | `session.activate` | Yes |
| 8.4 | Edit a whole track at once | Track mode; Correct Pitch Macro | `setTrackPitchMacroTargets` callback in `PluginEditor.cpp` | Close | Yes | A `track` target on every command | Yes |
| 8.5 | Pin a reference track | Tracks panel | `setOnTrackPinChanged` callback in `PluginEditor.cpp` | Close | - | - | No: display only. MCP reads any track's notes directly |
| 8.6 | Clip or Track mode; Use DAW Track Color | Toolbar, Tracks panel | `PianoRollWorkspaceView::setTrackViewMode`, `TrackListPanel` | Close | - | - | No: display only |

This code runs only while the plug-in window is open. Track-wide editing, and
later "sync track A to track B", need it to work from the processor or the
document controller instead.

## 9. Selection and history

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 9.1 | Select notes; Select All; clear | Click, box, Cmd+A | `Note::setSelected`, `Project::selectAllNotes`, `PolyphonicNoteLayer::select` | Ready | - | `selection.get`, `selection.set` | Yes: "fix the notes I selected" needs it |
| 9.2 | Undo | Cmd+Z | `MainComponent::undo`, `PitchUndoManager` | Close | - | `history.undo` | Yes |
| 9.3 | Redo | Shift+Cmd+Z | `MainComponent::redo` | Close | - | `history.redo` | Yes |

MCP edits should name their notes. They must not change the user's selection.

## 10. View and app settings

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 10.1 | Scroll, zoom, auto-zoom, Blob Height, overview | Piano roll | `PianoRollComponent::setPixelsPerSecond`, `fitPitchRangeToView`, `PianoRollWorkspaceView` | Close | - | `view.show_range` | One command only: "show the user this passage" |
| 10.2 | Choose an edit tool; Note Assignment Mode | Toolbar, 1 to 4 | `MainComponent::setEditMode`, `setPolyphonicAssignmentMode` | Close | - | - | No: MCP calls the edit itself |
| 10.3 | Show candidates | Note Assignment slider, right handle | `PolyphonicNoteLayer::setCandidateThreshold` | Close | - | - | No: `get_notes` can return candidates |
| 10.4 | Show breaths, chord track, delta pitch, base pitch; brightness; panels | Parameters, UI; shortcuts | `SettingsManager`, `PianoRollComponent` | Close | - | - | No: display only |
| 10.5 | Language | Parameters | `ParameterPanel::applyLanguageSelection` | Close | - | - | No: the user's own setting |
| 10.6 | Audio driver, output, sample rate, buffer, channels | Settings | `SettingsComponent` | Locked | - | - | No: can silence the app or break the setup |
| 10.7 | Preferences and shortcut sets | Preferences | `NavigationShortcutsOverlay`, `NavigationShortcuts` | Close | - | - | No: the user's own setting |
| 10.8 | About, online manual, update notice | Menus, toolbar | `MainComponent::showAboutPopup`, `checkForUpdatesOnLaunch` | Close | - | - | No: nothing to automate |

## 11. Plug-in parameters in the DAW

| # | Operation | In the UI | Code | Code today | Undo | Command | MCP |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 11.1 | Pitch Offset and Formant Shift for the whole take | DAW automation only | `PitchNetAudioProcessor::createParameterLayout`, `Project::setGlobalPitchOffset`, `setFormantShift` | Ready | By the DAW | `project.set_global` | Yes |
| 11.2 | Output Gain, Dry/Wet, Bypass | DAW automation only | `createParameterLayout` | Ready | By the DAW | - | No: the DAW controls these |

## What MCP must be able to read

The UI shows this on screen. An AI app needs it as data:

- **Sessions:** open windows and plug-in instances, tracks, clips, and whether
  each is analysed, analysing or rendering.
- **Notes:** ID, start, end, pitch, cents, level, and every edit value in
  section 1 or 2, with **both the original and the current value**. The tuning
  profile idea depends on this. Pitch curves only on request, because they are
  large.
- **Breaths and sibilants:** position, level, and the note each belongs to.
- **Chords, key, tempo, time signature, loop range, playhead, MIDI reference.**
- **Selection and undo names.**

## What has to be built first

1. **Permanent note IDs.** `Note` has none. Vocal notes are found by memory
   address, by `getStartFrame()` or by position in the list; polyphonic notes
   by index, which shifts after a merge.
2. **One command runner.** `PianoRollComponent::applyRestoreAction` already
   does the right thing for one case: apply an undoable action, record it,
   refresh the screen, start the render. That is the pattern to move into
   core and share.
3. **Batches.** The undo manager has no way to group steps. 200 note changes
   from MCP must be one step and one render.
4. **A clear "finished" signal.** Edits return before their render is done.
   Export and "is it ready?" need to wait for it.
5. **A change number per project.** So an edit based on outdated notes can be
   refused.
6. **Undo for project settings.** Key, tempo, reference pitch and MIDI
   reference are not undo steps today. For MCP they should be, or an AI's
   change cannot be taken back.
7. **All commands on the message thread.** The project, undo manager and UI
   assume it.

## Findings along the way

Found by reading the code. None has been reproduced in the running app.

1. **Undo may use freed memory after a split.** Many undo steps keep `Note*`
   pointers (`NotePitchDragAction`, `PitchToolAction`, `TimingAction`,
   `gainedit::noteGains`). Splitting a note inserts into the same
   `std::vector<Note>` (`Project::addNote`), which can move every note in
   memory. Possible case: change note A's pitch, split note B, then undo twice.
   Permanent note IDs would fix this too, so it is worth doing even without
   MCP.
2. **Stereo polyphonic takes seem to export as mono.** `exportFile` copies
   `audioData.waveform`, which `finishPolyphonicRender` fills with a mono mix
   for display. The stereo render is in `Project::getPlaybackBuffer()`.
   Choosing Stereo then writes the same signal to both channels.
3. **Export does not wait for a running render.** The manual says pending
   edits are rendered first; `exportFile` copies the current audio straight
   away.
4. **Fourier Pitch Filter cannot be opened.** `CommandIDs::fourierFilter` is in
   the menu code but not in `MainComponent::getAllCommands`, and nothing calls
   `FourierFilterDialog::showDialog`. The manual describes it.
5. **Global Pitch, Formant Shift and Volume are in the manual (Rendering), but
   not in the app's own UI.** Pitch and formant exist only as DAW parameters,
   and nothing in the UI sets the project's volume.
6. **The Open dialog hides OGG and M4A.** Its filter leaves them out, although
   dropping such a file on the window works.

## Suggested order

**Step 2, one complete path in the standalone app:** note IDs, the command
runner, `get_notes`, `notes.set_pitch`, `history.undo`, and the live
connection. It tests the riskiest parts with the fewest operations.

**Then, in groups:**

1. The "Ready" note edits: level, sibilance, breaths, split and merge.
2. The Correct Pitch Macro and `notes.set_shape`, moved out of the popup and
   the handles.
3. Timing, snap and restore.
4. Polyphonic notes and chords.
5. Project settings, files and playback.
6. Pitch drawing, note assignment, and the ARA plug-in with its tracks.
