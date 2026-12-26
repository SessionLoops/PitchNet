#include "McpTools.h"

namespace
{
enum class Kind
{
    list, // answered by the bridge (McpBridge.cpp)
    read,
    edit,
    act   // does something, but not to the notes: takes no expected_revision
};

// Everything but list_sessions is a command of the same name (Commands/).
// "session" and, for edits, "expected_revision" are added to every tool.
struct Tool
{
    const char* name;
    const char* title;
    const char* description;
    const char* properties; // JSON: the fields it takes
    const char* required;   // names, separated by spaces
    Kind kind;
};

const Tool kTools[] = {
    {"list_sessions", "List open PitchNet windows",
     "Lists the PitchNet windows that allow AI access, in the app and in a DAW's plug-ins, each with "
     "its session id and state. Only needed when more than one is open: every other tool then takes "
     "the session it should work on. To match one take to another, read the notes of one session and "
     "edit the other.",
     R"json({})json",
     "", Kind::list},
    {"get_state", "Get PitchNet's state",
     "What is open in PitchNet and whether it is ready: the recording, whether it is a vocal or a "
     "polyphonic (instrument) take, its length, key, tuning reference, tempo, loop and playhead, the "
     "number of notes, what undo and redo would do, and the revision (goes up with every edit).",
     R"json({})json",
     "", Kind::read},
    {"get_notes", "Get the notes",
     "The notes of the open take, in time order. Pitch is a MIDI note number with decimals: 69 is A at"
     " 440 Hz and 0.01 is one cent. name is the nearest note in the project's own tuning reference, "
     "with the cents it is off. original_pitch, original_start and original_end are as recorded. Times"
     " are in seconds. Other fields are the values edit_notes sets, and are only given for notes where"
     " they were changed; has_sibilants marks notes that sibilant_balance can work on; "
     "correction_strength is what correct_pitch last did. A long take comes in parts: when next_offset"
     " is given, call again with it as offset.",
     R"json({"from_seconds": {"type": "number", "description": "Only notes that end after this time."},
        "to_seconds": {"type": "number", "description": "Only notes that start before this time."},
        "selected_only": {"type": "boolean", "description": "Only the notes the user has selected in PitchNet."},
        "include_candidates": {"type": "boolean", "description": "Polyphonic: also the possible notes PitchNet left out, for edit_detection."},
        "offset": {"type": "integer", "minimum": 0, "description": "Skip this many notes."},
        "limit": {"type": "integer", "minimum": 1, "maximum": 500, "description": "At most this many notes; 200 if left out."}})json",
     "", Kind::read},
    {"edit_notes", "Edit notes",
     "Changes the pitch, time, level and shape of notes: either edits, one entry for each note, or "
     "all, the same change to every note of the take. All of a call is one undo step and one render, "
     "so put everything that belongs together in one call. Either every edit is made or, if one is "
     "not possible, none. Timing of vocal takes: notes that touch (one's end is the next one's start) "
     "share that time, so moving it changes both. There, give the later note's start and leave out "
     "the earlier one's end, for example when matching the notes of another take. Notes can't pass "
     "each other. Replies when the new audio is ready.",
     R"json({"edits": {"type": "array", "minItems": 1, "maxItems": 5000, "items": {"type": "object", "properties": {"id": {"type": "integer", "description": "The note's id, from get_notes."}, "pitch": {"type": "number", "minimum": 24, "maximum": 96, "description": "The new pitch, as a MIDI note number with decimals. Or give shift."}, "shift": {"type": "number", "description": "Move the note from its current pitch by this many semitones; 0.01 is one cent."}, "level_db": {"type": "number", "minimum": -60, "maximum": 24, "description": "The note's level compared to the recording, not to its current level. 0 is as recorded, -6 half as loud in amplitude."}, "sibilant_balance": {"type": "number", "minimum": -100, "maximum": 100, "description": "Vocal. In percent; 0 is as recorded. Below 0 turns down only the note's sibilants: -50 is half, -100 mutes them. Above 0 turns down the rest of the note instead."}, "vibrato": {"type": "number", "minimum": -1000, "maximum": 1000, "description": "Vocal. Pitch modulation in percent: 100 as recorded, 0 none, 200 twice as deep."}, "drift": {"type": "number", "minimum": -1000, "maximum": 1000, "description": "Vocal. The note's slow pitch trend in percent: 100 as recorded, 0 removed."}, "formant_semitones": {"type": "number", "minimum": -12, "maximum": 12, "description": "Vocal. Moves the voice's color without its pitch. 0 is as recorded."}, "slope_left": {"type": "number", "minimum": -24, "maximum": 24, "description": "Vocal. Raises (or lowers) the note's start by this many semitones, sloping to nothing at its end. The note's pitch moves by half of it."}, "slope_right": {"type": "number", "minimum": -24, "maximum": 24, "description": "Vocal. The same for its end."}, "smooth_left_ms": {"type": "number", "minimum": 0, "maximum": 580, "description": "Vocal. Smooths the pitch over this long at the note's start."}, "smooth_right_ms": {"type": "number", "minimum": 0, "maximum": 580, "description": "Vocal. The same at its end."}, "muted": {"type": "boolean", "description": "Polyphonic. Mutes the note, or brings it back."}, "start": {"type": "number", "description": "The new start in seconds. The sound between start and end is stretched to fit."}, "end": {"type": "number", "description": "The new end in seconds."}, "move": {"type": "number", "description": "Or move the whole note by this many seconds, keeping its length."}}, "required": ["id"], "additionalProperties": false}},
        "all": {"type": "object", "description": "The same change to every note, in place of edits. For all sibilants at half: {\"sibilant_balance\": -50}.", "properties": {"shift": {"type": "number"}, "level_db": {"type": "number", "minimum": -60, "maximum": 24}, "sibilant_balance": {"type": "number", "minimum": -100, "maximum": 100}, "vibrato": {"type": "number", "minimum": -1000, "maximum": 1000}, "drift": {"type": "number", "minimum": -1000, "maximum": 1000}, "formant_semitones": {"type": "number", "minimum": -12, "maximum": 12}, "slope_left": {"type": "number", "minimum": -24, "maximum": 24}, "slope_right": {"type": "number", "minimum": -24, "maximum": 24}, "smooth_left_ms": {"type": "number", "minimum": 0, "maximum": 580}, "smooth_right_ms": {"type": "number", "minimum": 0, "maximum": 580}, "muted": {"type": "boolean"}}, "additionalProperties": false}})json",
     "", Kind::edit},
    {"restructure_notes", "Split and merge notes",
     "Splits notes at given times and merges neighbours into one, all as one undo step. The sound does"
     " not change; the point is to edit the parts on their own, or a run of parts as one. Read the "
     "notes again before editing them: on a vocal take each part gets the average pitch of its own "
     "stretch as its pitch, and the first part keeps the note's id; on a polyphonic take notes are "
     "renumbered and the split or merged ones lose their edits. Only notes that touch and run on in "
     "the recording can be merged. A note can be in one split or one merge of a call, not both.",
     R"json({"splits": {"type": "array", "items": {"type": "object", "properties": {"id": {"type": "integer", "description": "The note's id, from get_notes."}, "at_seconds": {"type": "array", "minItems": 1, "items": {"type": "number"}, "description": "Where to split it: times inside the note."}}, "required": ["id", "at_seconds"], "additionalProperties": false}},
        "merges": {"type": "array", "items": {"type": "array", "minItems": 2, "items": {"type": "integer"}, "description": "Ids of notes that follow each other."}}})json",
     "", Kind::edit},
    {"snap_notes", "Snap notes to a grid or melody",
     "Moves the center of each note onto the nearest semitone, the nearest note of the project's "
     "scale, or the note of the MIDI reference that overlaps it most. Vibrato and drift stay. Notes "
     "without a clear reference note are left alone and listed in no_reference_note.",
     R"json({"ids": {"type": "array", "minItems": 1, "items": {"type": "integer"}, "description": "The notes, by id."},
        "all": {"type": "boolean", "description": "Every note, in place of ids."},
        "to": {"type": "string", "enum": ["semitone", "scale", "midi_reference"]}})json",
     "to", Kind::edit},
    {"correct_pitch", "Correct pitch by an amount",
     "PitchNet's Correct Pitch on a vocal take: brings notes part of the way to where they should be. "
     "It always starts from each note's pitch before earlier corrections, so a lower strength later "
     "undoes part of it. For natural results stay below 100.",
     R"json({"ids": {"type": "array", "minItems": 1, "items": {"type": "integer"}, "description": "The notes, by id."},
        "all": {"type": "boolean", "description": "Every note, in place of ids."},
        "strength": {"type": "number", "minimum": 0, "maximum": 100, "description": "0 leaves pitches alone, 100 puts every note exactly on its target. Leave out to change only drift."},
        "to": {"type": "string", "enum": ["semitone", "scale"], "description": "What to correct to; semitone if left out. scale is the project's key and scale."},
        "drift_correction": {"type": "number", "minimum": 0, "maximum": 100, "description": "How much of the slow pitch drift inside each note to take out, in percent."}})json",
     "", Kind::edit},
    {"restore_notes", "Restore the original",
     "Puts notes back as they were recorded: their pitch (with vibrato, drift, slopes and drawn "
     "curves), formant, level, timing, or everything. Splits and merges stay. On a polyphonic take, "
     "everything also removes copies.",
     R"json({"ids": {"type": "array", "minItems": 1, "items": {"type": "integer"}, "description": "The notes, by id."},
        "all": {"type": "boolean", "description": "Every note, in place of ids."},
        "what": {"type": "string", "enum": ["pitch", "formant", "level", "timing", "everything"]}})json",
     "what", Kind::edit},
    {"get_pitch_curve", "Get the pitch curve",
     "The sung pitch over time on a vocal take, with its vibrato, drift and slides, as it sounds after"
     " all edits: one MIDI note number with decimals per step from start on, null where there is no "
     "note.",
     R"json({"from_seconds": {"type": "number", "description": "Only from this time."},
        "to_seconds": {"type": "number", "description": "Only up to this time."},
        "step_ms": {"type": "number", "minimum": 1, "maximum": 1000, "description": "Time between points; as fine as possible (about 12 ms) if left out."}})json",
     "", Kind::read},
    {"draw_pitch", "Draw a pitch curve",
     "Replaces the pitch curve of a vocal take between the first and the last point with one that runs"
     " smoothly through the points. It levels off at every point, so two points make one slide. To "
     "copy an exact curve, give a point for every step of get_pitch_curve. Every point must lie on a "
     "note. Notes under the curve lose their vibrato, drift and slope settings; the drawn curve holds "
     "the shape instead.",
     R"json({"points": {"type": "array", "minItems": 2, "maxItems": 5000, "items": {"type": "object", "properties": {"at_seconds": {"type": "number"}, "pitch": {"type": "number", "minimum": 24, "maximum": 96}}, "required": ["at_seconds", "pitch"], "additionalProperties": false}}})json",
     "points", Kind::edit},
    {"get_breaths", "Get the breaths",
     "The breaths between the notes of a vocal take, in time order, with their level compared to the "
     "recording (0 is as recorded). note_id is the note a breath belongs to, usually the one it leads "
     "into.",
     R"json({})json",
     "", Kind::read},
    {"edit_breaths", "Set the level of breaths",
     "Sets how loud breaths are: either edits, one entry for each breath, or all_level_db, one level "
     "for every breath of the take. Levels are compared to the recording, not to the current level: 0 "
     "is as recorded, -6 half as loud in amplitude, -60 practically silent. One undo step.",
     R"json({"all_level_db": {"type": "number", "minimum": -60, "maximum": 24, "description": "This level for every breath, in place of edits."},
        "edits": {"type": "array", "minItems": 1, "items": {"type": "object", "properties": {"id": {"type": "integer", "description": "The breath's id, from get_breaths."}, "level_db": {"type": "number", "minimum": -60, "maximum": 24}}, "required": ["id", "level_db"], "additionalProperties": false}}})json",
     "", Kind::edit},
    {"copy_notes", "Copy notes",
     "Polyphonic takes: plays notes once more at another time or pitch, on top of the take; the "
     "originals stay. This is how to add a harmony or repeat a phrase. The copies' ids are returned, "
     "and they are edited like any note. One undo step.",
     R"json({"copies": {"type": "array", "minItems": 1, "maxItems": 5000, "items": {"type": "object", "properties": {"id": {"type": "integer", "description": "The note's id, from get_notes."}, "start": {"type": "number", "description": "When the copy starts, in seconds."}, "move": {"type": "number", "description": "Or this many seconds after the note itself."}, "pitch": {"type": "number", "minimum": 24, "maximum": 96, "description": "The copy's pitch, as a MIDI note number."}, "shift": {"type": "number", "description": "Or this many semitones from the note."}, "level_db": {"type": "number", "minimum": -60, "maximum": 24}}, "required": ["id"], "additionalProperties": false}}})json",
     "copies", Kind::edit},
    {"edit_detection", "Correct which notes were detected",
     "Polyphonic takes: changes what PitchNet takes for a note, for when a note is missing, is only an"
     " overtone, or is in the wrong octave. The sound stays until notes are edited. Candidates come "
     "from get_notes with include_candidates. Notes that change lose their edits.",
     R"json({"activate": {"type": "array", "items": {"type": "integer"}, "description": "Candidates to turn into notes."},
        "deactivate": {"type": "array", "items": {"type": "integer"}, "description": "Notes to turn into candidates."},
        "replace": {"type": "array", "items": {"type": "object", "properties": {"id": {"type": "integer", "description": "The note's id, from get_notes."}, "with": {"type": "integer", "description": "The candidate that takes its place."}}, "required": ["id", "with"], "additionalProperties": false}},
        "harmonics": {"type": "array", "items": {"type": "object", "properties": {"id": {"type": "integer", "description": "The note's id, from get_notes."}, "multiply_by": {"type": "integer", "enum": [2, 3, 4]}, "divide_by": {"type": "integer", "enum": [2, 3, 4]}}, "required": ["id"], "additionalProperties": false}, "description": "Notes heard at the wrong harmonic: multiply_by 2 is an octave up, divide_by 2 an octave down."},
        "threshold": {"type": "number", "minimum": 0, "maximum": 1, "description": "In place of the others: decides every note again, active when its probability is at least this. get_state gives the current one."}})json",
     "", Kind::edit},
    {"get_chords", "Get the chords",
     "The chords of the open take in time order: read from the notes of a polyphonic take with their "
     "edits, or from the DAW's chord track. chord is null where none is played.",
     R"json({})json",
     "", Kind::read},
    {"edit_chords", "Change chords",
     "Polyphonic takes. changes retunes the notes that make up a chord so that it becomes another; "
     "other notes stay. missing_tones names tones of the new chord that no note could move to. The "
     "other fields only change where the chord track is divided, not the sound.",
     R"json({"changes": {"type": "array", "minItems": 1, "items": {"type": "object", "properties": {"at_seconds": {"type": "number", "description": "A time inside the chord."}, "chord": {"type": "string", "description": "A chord name such as Am7, F#maj7 or C/E."}}, "required": ["at_seconds", "chord"], "additionalProperties": false}},
        "split_at": {"type": "array", "items": {"type": "number"}, "description": "Times inside chords."},
        "merge_at": {"type": "array", "items": {"type": "number"}, "description": "Times where two chords meet."},
        "move_edges": {"type": "array", "items": {"type": "object", "properties": {"from": {"type": "number"}, "to": {"type": "number"}}, "required": ["from", "to"], "additionalProperties": false}},
        "detect_again": {"type": "boolean", "description": "Back to the chords PitchNet finds by itself."}})json",
     "", Kind::edit},
    {"set_project", "Change project settings",
     "Sets the key and scale that snapping and correcting use, the tuning reference, tempo and time "
     "signature. No sound changes. One undo step, except engine, which is the user's setting for all "
     "projects.",
     R"json({"key": {"type": "string", "description": "The root alone, such as C, F# or Bb."},
        "scale": {"type": "string", "enum": ["major", "minor", "dorian", "phrygian", "lydian", "mixolydian", "locrian", "blues", "harmonic minor", "melodic minor", "major pentatonic", "minor pentatonic", "phrygian dominant", "whole tone"]},
        "use_project_key": {"type": "boolean", "description": "Whether this take follows the key of the whole project (plug-in)."},
        "grid": {"type": "string", "enum": ["chromatic", "scale"], "description": "Which notes the piano roll highlights."},
        "reference_hz": {"type": "integer", "minimum": 420, "maximum": 450},
        "tempo_bpm": {"type": "number", "minimum": 20, "maximum": 300, "description": "In the plug-in the DAW decides this."},
        "time_signature": {"type": "string", "description": "Such as 4/4 or 6/8. In the plug-in the DAW decides this."},
        "engine": {"type": "string", "enum": ["ai", "classic"], "description": "How vocal edits are rendered from now on: AI Resynthesis or Classic. Ask the user first."}})json",
     "", Kind::edit},
    {"get_midi_reference", "Get the MIDI reference",
     "The guide melody loaded in the project: its tracks, and the notes of the chosen one in the "
     "take's own time.",
     R"json({"from_seconds": {"type": "number", "description": "Only from this time."},
        "to_seconds": {"type": "number", "description": "Only up to this time."}})json",
     "", Kind::read},
    {"set_midi_reference", "Load or set the MIDI reference",
     "Loads a MIDI file as the guide melody shown behind the notes, chooses its track, shows or hides "
     "it, sets where it starts, or removes it. Use snap_notes with midi_reference to tune notes to it."
     " One undo step.",
     R"json({"path": {"type": "string", "description": "Full path of a .mid file on this computer."},
        "track": {"type": "integer", "minimum": 0, "description": "From get_midi_reference."},
        "visible": {"type": "boolean"},
        "align_to": {"type": "string", "enum": ["song_start", "clip_start"]},
        "remove": {"type": "boolean"}})json",
     "", Kind::edit},
    {"analyze_as", "Analyze as vocal or polyphonic",
     "Analyzes the recording again as a single voice or as an instrument with chords, when PitchNet "
     "took it for the wrong one. Refused while the take has edits, which it would drop.",
     R"json({"type": {"type": "string", "enum": ["vocal", "polyphonic"]},
        "detector": {"type": "string", "enum": ["harmonic", "guided"], "description": "Polyphonic only."}})json",
     "type", Kind::edit},
    {"list_clips", "List the DAW's clips",
     "In a DAW with ARA: the clips on every track that has PitchNet, and which one is open. The other "
     "tools work on the open clip. daw_start and daw_end are times in the DAW; a note's DAW time is its "
     "own time plus daw_offset_seconds from get_state.",
     R"json({})json",
     "", Kind::read},
    {"open_clip", "Open another clip",
     "In a DAW with ARA: shows another clip in PitchNet, to read and edit it. The edits of the clip "
     "before stay. To match one track to another, open the one and read its notes, then open and edit "
     "the other.",
     R"json({"id": {"type": "string", "description": "From list_clips."}})json",
     "id", Kind::act},
    {"open_file", "Open a recording or project",
     "Opens a recording or a .pitchnet project in the PitchNet app, in place of what is open. Refused "
     "when that has unsaved edits. A recording is analyzed first; if analysis is still running in the "
     "reply, wait with get_state until status is ready.",
     R"json({"path": {"type": "string", "description": "Full path on this computer."}})json",
     "path", Kind::act},
    {"save_project", "Save the project as a new file",
     "Saves what is open in the PitchNet app as a new .pitchnet file, which then is the open project, "
     "like Save Project As. It never replaces a file.",
     R"json({"path": {"type": "string", "description": "Full path of the new file."}})json",
     "path", Kind::act},
    {"export_file", "Export audio or MIDI",
     "Exports the edited take from the PitchNet app as a new audio file, or its notes as MIDI. The "
     "format follows the file name: .wav, .flac, .aiff, .ogg or .mid. It never replaces a file.",
     R"json({"path": {"type": "string", "description": "Full path of the new file."},
        "sample_rate": {"type": "integer", "enum": [22050, 32000, 44100, 48000]},
        "bits": {"type": "integer", "enum": [16, 24, 32], "description": "24 if left out; 32 for .wav only."},
        "channels": {"type": "integer", "enum": [1, 2]}})json",
     "path", Kind::act},
    {"playback", "Play, pause and loop",
     "Plays, pauses or stops, moves the playhead, or sets the loop. The user hears it. Several can be "
     "given at once: loop a phrase and play it.",
     R"json({"action": {"type": "string", "enum": ["play", "pause", "stop"]},
        "at_seconds": {"type": "number", "description": "Put the playhead here (first, when playing)."},
        "loop": {"description": "true or false switches the loop; an object sets and switches on its range.", "anyOf": [{"type": "boolean"}, {"type": "object", "properties": {"start": {"type": "number"}, "end": {"type": "number"}}, "required": ["start", "end"], "additionalProperties": false}]}})json",
     "", Kind::act},
    {"select_notes", "Select notes or show a part",
     "Selects notes in PitchNet, or scrolls to a part of the take, to show the user what you mean. "
     "Editing does not need it. It replaces the user's own selection, so only use it when it helps "
     "them.",
     R"json({"ids": {"type": "array", "items": {"type": "integer"}, "description": "The notes to select; an empty list for none."},
        "show": {"type": "object", "properties": {"from": {"type": "number"}, "to": {"type": "number"}}, "required": ["from", "to"], "additionalProperties": false}})json",
     "", Kind::act},
    {"history", "Undo or redo",
     "Undoes or redoes the latest steps in PitchNet. This is the user's own undo history, so it can "
     "also take back the user's edits: check get_state for what would be undone, and pass "
     "expected_revision to undo only your own last edit.",
     R"json({"action": {"type": "string", "enum": ["undo", "redo"]},
        "steps": {"type": "integer", "minimum": 1, "maximum": 50, "description": "How many steps; 1 if left out."}})json",
     "action", Kind::edit},
};

juce::var makeDescriptions()
{
    juce::Array<juce::var> tools;
    for (const auto& tool : kTools)
    {
        auto properties = juce::JSON::parse(juce::String::fromUTF8(tool.properties));
        jassert(properties.isObject());
        if (tool.kind == Kind::edit)
            properties.getDynamicObject()->setProperty("expected_revision", juce::JSON::parse(
                R"json({"type": "integer", "description": "The revision your last call returned. Refused if something has changed since."})json"));
        if (tool.kind != Kind::list)
            properties.getDynamicObject()->setProperty("session", juce::JSON::parse(
                R"json({"type": "string", "description": "From list_sessions. Only needed when several PitchNet windows are open."})json"));

        auto* schema = new juce::DynamicObject();
        schema->setProperty("type", "object");
        schema->setProperty("properties", properties);
        juce::Array<juce::var> required;
        for (const auto& name : juce::StringArray::fromTokens(tool.required, " ", ""))
            required.add(name);
        if (!required.isEmpty())
            schema->setProperty("required", required);
        schema->setProperty("additionalProperties", false);

        auto* hints = new juce::DynamicObject();
        const bool reads = tool.kind == Kind::list || tool.kind == Kind::read;
        hints->setProperty("readOnlyHint", reads);
        if (!reads)
        {
            hints->setProperty("destructiveHint", false);
            hints->setProperty("idempotentHint", false);
        }
        hints->setProperty("openWorldHint", false);

        auto* description = new juce::DynamicObject();
        description->setProperty("name", tool.name);
        description->setProperty("title", tool.title);
        description->setProperty("description", tool.description);
        description->setProperty("inputSchema", juce::var(schema));
        description->setProperty("annotations", juce::var(hints));
        tools.add(juce::var(description));
    }
    return tools;
}
} // namespace

juce::String McpTools::getInstructions()
{
    return "PitchNet is an editor for the pitch, timing and sound of recorded notes: a vocal take, or a "
           "polyphonic one such as piano or guitar. These tools work live on what the user has open in it: "
           "they see every edit on screen and can undo it. Read the notes with get_notes, plan the whole "
           "change, then make it with one call, passing the revision as expected_revision. "
           "Edit only the notes the request is about, and tell the user what you changed.";
}

juce::var McpTools::getDescriptions()
{
    static const auto tools = makeDescriptions();
    return tools.clone();
}

bool McpTools::exists(const juce::String& name)
{
    for (const auto& tool : kTools)
        if (name == tool.name)
            return true;
    return false;
}
