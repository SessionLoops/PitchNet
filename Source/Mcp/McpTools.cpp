#include "McpTools.h"

namespace
{
// list_sessions is answered by the bridge (McpBridge.cpp); the others are
// commands of the same name (Commands/CommandRunner.cpp).
constexpr auto kTools = R"json([
{
  "name": "list_sessions",
  "title": "List open PitchNet windows",
  "description": "Lists the PitchNet windows that allow AI access, each with its session id and state. Only needed when more than one is open: every other tool then takes the session it should work on.",
  "inputSchema": {"type": "object", "properties": {}, "additionalProperties": false},
  "annotations": {"readOnlyHint": true, "openWorldHint": false}
},
{
  "name": "get_state",
  "title": "Get PitchNet's state",
  "description": "What is open in PitchNet and whether it is ready: the recording, its length, key, tuning reference and tempo, the number of notes, what undo and redo would do, and the revision (goes up with every edit).",
  "inputSchema": {
    "type": "object",
    "properties": {"session": {"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."}},
    "additionalProperties": false
  },
  "annotations": {"readOnlyHint": true, "openWorldHint": false}
},
{
  "name": "get_notes",
  "title": "Get the notes",
  "description": "The notes of the open vocal take, in time order. Pitch is a MIDI note number with decimals: 69 is A at 440 Hz and 0.01 is one cent. name is the nearest note in the project's own tuning reference, with the cents it is off. original_pitch is the pitch as recorded. start and end are in seconds. level_db, sibilant_balance and formant_semitones are only given for notes where they were changed; has_sibilants marks notes that sibilant_balance can work on. A long take comes in parts: when next_offset is given, call again with it as offset.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "from_seconds": {"type": "number", "description": "Only notes that end after this time."},
      "to_seconds": {"type": "number", "description": "Only notes that start before this time."},
      "selected_only": {"type": "boolean", "description": "Only the notes the user has selected in PitchNet."},
      "offset": {"type": "integer", "minimum": 0, "description": "Skip this many notes."},
      "limit": {"type": "integer", "minimum": 1, "maximum": 500, "description": "At most this many notes; 200 if left out."},
      "session": {"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."}
    },
    "additionalProperties": false
  },
  "annotations": {"readOnlyHint": true, "openWorldHint": false}
},
{
  "name": "edit_notes",
  "title": "Edit notes",
  "description": "Changes the pitch, level or sibilants of notes: either edits, one entry for each note, or all, the same change to every note of the take. All of a call is one undo step and one render, so put everything that belongs together in one call. Either every edit is made or, if one is not possible, none. A note's natural drift and vibrato stay as they are. Replies when the new audio is ready.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "edits": {
        "type": "array",
        "minItems": 1,
        "maxItems": 5000,
        "items": {
          "type": "object",
          "properties": {
            "id": {"type": "integer", "description": "The note's id, from get_notes."},
            "pitch": {"type": "number", "minimum": 24, "maximum": 96, "description": "The new pitch, as a MIDI note number with decimals."},
            "shift": {"type": "number", "description": "Or move the note from its current pitch by this many semitones; 0.01 is one cent."},
            "level_db": {"type": "number", "minimum": -60, "maximum": 24, "description": "The note's level compared to the recording, not to its current level. 0 is as recorded, -6 half as loud in amplitude."},
            "sibilant_balance": {"type": "number", "minimum": -100, "maximum": 100, "description": "In percent; 0 is as recorded. Below 0 turns down only the note's sibilants: -50 is half, -100 mutes them. Above 0 turns down the rest of the note instead."}
          },
          "required": ["id"],
          "additionalProperties": false
        }
      },
      "all": {
        "type": "object",
        "description": "The same change to every note, in place of edits. For all sibilants at half: {\"sibilant_balance\": -50}.",
        "properties": {
          "shift": {"type": "number"},
          "level_db": {"type": "number", "minimum": -60, "maximum": 24},
          "sibilant_balance": {"type": "number", "minimum": -100, "maximum": 100}
        },
        "additionalProperties": false
      },
      "expected_revision": {"type": "integer", "description": "The revision your last call returned. The edit is refused if something has changed since."},
      "session": {"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."}
    },
    "additionalProperties": false
  },
  "annotations": {"readOnlyHint": false, "destructiveHint": false, "idempotentHint": false, "openWorldHint": false}
},
{
  "name": "restructure_notes",
  "title": "Split and merge notes",
  "description": "Splits notes at given times and merges neighbours into one, all as one undo step. The sound does not change; the point is to edit the parts on their own, or a run of parts as one. Each part gets the average pitch of its own stretch as its pitch, so read the notes again before setting pitches. The first part keeps the note's id. Only notes that touch and run on in the recording can be merged. A note can be in one split or one merge of a call, not both.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "splits": {
        "type": "array",
        "items": {
          "type": "object",
          "properties": {
            "id": {"type": "integer", "description": "The note's id, from get_notes."},
            "at_seconds": {"type": "array", "minItems": 1, "items": {"type": "number"}, "description": "Where to split it: times inside the note."}
          },
          "required": ["id", "at_seconds"],
          "additionalProperties": false
        }
      },
      "merges": {
        "type": "array",
        "items": {"type": "array", "minItems": 2, "items": {"type": "integer"}, "description": "Ids of notes that follow each other."}
      },
      "expected_revision": {"type": "integer", "description": "The revision your last call returned. The edit is refused if something has changed since."},
      "session": {"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."}
    },
    "additionalProperties": false
  },
  "annotations": {"readOnlyHint": false, "destructiveHint": false, "idempotentHint": false, "openWorldHint": false}
},
{
  "name": "get_breaths",
  "title": "Get the breaths",
  "description": "The breaths between the notes, in time order, with their level compared to the recording (0 is as recorded). note_id is the note a breath belongs to, usually the one it leads into.",
  "inputSchema": {
    "type": "object",
    "properties": {"session": {"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."}},
    "additionalProperties": false
  },
  "annotations": {"readOnlyHint": true, "openWorldHint": false}
},
{
  "name": "edit_breaths",
  "title": "Set the level of breaths",
  "description": "Sets how loud breaths are: either edits, one entry for each breath, or all_level_db, one level for every breath of the take. Levels are compared to the recording, not to the current level: 0 is as recorded, -6 half as loud in amplitude, -60 practically silent. One undo step.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "all_level_db": {"type": "number", "minimum": -60, "maximum": 24, "description": "This level for every breath, in place of edits."},
      "edits": {
        "type": "array",
        "minItems": 1,
        "items": {
          "type": "object",
          "properties": {
            "id": {"type": "integer", "description": "The breath's id, from get_breaths."},
            "level_db": {"type": "number", "minimum": -60, "maximum": 24}
          },
          "required": ["id", "level_db"],
          "additionalProperties": false
        }
      },
      "expected_revision": {"type": "integer", "description": "The revision your last call returned. The edit is refused if something has changed since."},
      "session": {"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."}
    },
    "additionalProperties": false
  },
  "annotations": {"readOnlyHint": false, "destructiveHint": false, "idempotentHint": false, "openWorldHint": false}
},
{
  "name": "history",
  "title": "Undo or redo",
  "description": "Undoes or redoes the latest steps in PitchNet. This is the user's own undo history, so it can also take back the user's edits: check get_state for what would be undone, and pass expected_revision to undo only your own last edit.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "action": {"type": "string", "enum": ["undo", "redo"]},
      "steps": {"type": "integer", "minimum": 1, "maximum": 50, "description": "How many steps; 1 if left out."},
      "expected_revision": {"type": "integer", "description": "The revision your last call returned. Refused if something has changed since."},
      "session": {"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."}
    },
    "required": ["action"],
    "additionalProperties": false
  },
  "annotations": {"readOnlyHint": false, "destructiveHint": false, "idempotentHint": false, "openWorldHint": false}
}
])json";
} // namespace

juce::String McpTools::getInstructions()
{
    return "PitchNet is a vocal pitch editor. These tools work live on what the user has open in it: "
           "they see every edit on screen and can undo it. Read the notes with get_notes, plan the whole "
           "change, then make it with one edit_notes call, passing the revision as expected_revision. "
           "Edit only the notes the request is about, and tell the user what you changed.";
}

juce::var McpTools::getDescriptions()
{
    static const auto tools = juce::JSON::parse(juce::String::fromUTF8(kTools));
    jassert(tools.isArray());
    return tools.clone();
}

bool McpTools::exists(const juce::String& name)
{
    const auto tools = getDescriptions();
    for (int i = 0; i < tools.size(); ++i)
        if (tools[i]["name"].toString() == name)
            return true;
    return false;
}
