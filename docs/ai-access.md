# AI access (MCP)

AI apps that speak the Model Context Protocol can work on the take that is open
in the standalone app. The plug-in does not have this yet.

## Using it

1. Click **AI** at the bottom left of the piano roll and turn on **Allow AI apps
   to edit**. It is off until the user turns it on, and is remembered.
2. Choose the app and click **Copy**:
   - **Claude** and **Codex**: a request to send to Claude Code or Codex, which
     then adds PitchNet itself.
   - **Other**: settings to paste into the app's MCP settings file. The chat side
     of the Claude desktop app needs these too.
3. Open a vocal take and ask the AI app to work on it.

The button is orange while apps may connect, and says what an app just did
("Changed 12 notes") for a few seconds after each edit.

## Tools

| Tool | What it does |
| --- | --- |
| `list_sessions` | The open windows, when there are several |
| `get_state` | What is open, whether PitchNet is ready, the revision |
| `get_notes` | Notes with id, time, pitch and original pitch |
| `edit_notes` | Pitch, level and sibilant balance, for a list of notes or for all of them |
| `restructure_notes` | Splits and merges notes |
| `get_breaths` | Breaths with id, time and level |
| `edit_breaths` | The level of a list of breaths, or of all of them |
| `history` | Undo and redo |

Each edit call is one undo step and at most one render. Vocal takes only so far. [mcp-operation-inventory.md](mcp-operation-inventory.md)
lists the operations still to come.

## How it works

The button and panel are `Source/UI/AiAccess`, placed by `PianoRollWorkspaceView`.

    AI app  <- MCP on stdin/stdout ->  PitchNet --mcp  <- local socket ->  PitchNet window

- `Source/Commands/CommandRunner` runs operations by name. It knows nothing
  about MCP; buttons and recipes can use it too. Edits go through
  `PianoRollComponent::applyAction`, the path of the Restore menu, so they undo,
  redraw and render like any other edit.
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
