# AI access (MCP)

AI apps that speak the Model Context Protocol can work on the take that is open
in the standalone app, or on the clip that is open in the plug-in.

## Using it

1. Click **AI** at the bottom left of the piano roll and turn on **Allow AI apps
   to edit**. It is off until the user turns it on, and is remembered.
2. Choose the app and click **Copy**:
   - **Claude** and **Codex**: a request to send to Claude Code or Codex, which
     then adds PitchNet itself.
   - **Other**: settings to paste into the app's MCP settings file. The chat side
     of the Claude desktop app needs these too.
3. Open a vocal take and ask the AI app to work on it.

The plug-in follows the same switch, read when its window opens. It has no
button of its own, and AI apps can only reach it while its window is open.

The button is orange while apps may connect, and says what an app just did
("Changed 12 notes") for a few seconds after each edit.

## Tools

"Vocal" and "Polyphonic" mark tools that work on one kind of take only.

| Tool | What it does |
| --- | --- |
| `list_sessions` | The open windows, when there are several |
| `get_state` | What is open, whether PitchNet is ready, the settings, the revision |
| `get_notes` | Notes with id, time, pitch, what was recorded and what was edited |
| `edit_notes` | Pitch, time and level; vocal: sibilants, vibrato, drift, formant, slopes, smoothing; polyphonic: mute |
| `restructure_notes` | Splits and merges notes |
| `snap_notes` | To the nearest semitone, scale note or MIDI reference note |
| `correct_pitch` | Vocal: the Correct Pitch popup |
| `restore_notes` | Pitch, formant, level, timing or everything as recorded |
| `get_pitch_curve`, `draw_pitch` | Vocal: reads the pitch curve, and the Pitch Drawing Tool |
| `get_breaths`, `edit_breaths` | Vocal: breaths and their level |
| `copy_notes` | Polyphonic: notes once more at another time or pitch |
| `edit_detection` | Polyphonic: Note Assignment Mode |
| `get_chords`, `edit_chords` | Polyphonic: the chord track |
| `set_project` | Key, scale, tuning reference, tempo, time signature, engine |
| `get_midi_reference`, `set_midi_reference` | The guide melody |
| `analyze_as` | Vocal or polyphonic |
| `list_clips`, `open_clip` | Plug-in with ARA: the DAW's clips |
| `open_file`, `save_project`, `export_file` | Standalone app |
| `playback` | Play, pause, stop, playhead, loop |
| `select_notes` | Selects notes, or shows a part of the take |
| `history` | Undo and redo |

Each edit call is one undo step and at most one render.

What they refuse, and leave to the user:

- Replacing a file, or opening one over unsaved edits.
- Analyzing again when that would drop edits; in the plug-in, always.
- Tempo, time signature and files in the plug-in: those are the DAW's.
- Editing while a drawn curve waits to be applied, or in Note Assignment Mode.

There are no tools for capture in the plug-in without ARA, for a whole track at
once (Track mode), and for the "No" rows of
[mcp-operation-inventory.md](mcp-operation-inventory.md): audio devices, language,
shortcuts, and what is only for the mouse or the screen.

## How it works

The button and panel are `Source/UI/AiAccess`, placed by `PianoRollWorkspaceView`.

    AI app  <- MCP on stdin/stdout ->  PitchNet --mcp  <- local socket ->  PitchNet window

- `Source/Commands/CommandRunner` runs operations by name. It knows nothing
  about MCP; buttons and recipes can use it too. Edits go through
  `PianoRollComponent::applyAction`, the path of the Restore menu, so they undo,
  redraw and render like any other edit. The commands themselves are in
  `NoteCommands`, `PolyphonicCommands` and `ProjectCommands`.
- `Source/Mcp/McpServer` is the protocol, both the 2026-07-28 revision and the
  earlier ones that open with `initialize`. `McpTools` holds the descriptions AI
  apps read. `McpBridge` is what `PitchNet --mcp` runs.
- `Source/Mcp/AppConnection` joins the two. The window listens on 127.0.0.1
  only, on a random port, and leaves the port and a new random token in a file
  only this user account can read (`ai-access` in PitchNet's settings folder).
  Requests without the token are dropped.

Rules every command keeps:

- It waits while PitchNet is loading, rendering, being dragged in, or showing a
  dialog, and says so if that takes too long.
- It replies when the new audio is ready.
- A list of edits is checked first and then made whole, or not at all.
- `expected_revision` refuses an edit planned from notes that have changed since.
