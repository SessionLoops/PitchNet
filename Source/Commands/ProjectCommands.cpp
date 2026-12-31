// The project as a whole: its state, settings, MIDI reference, files, playback
// and history.

#include "CommandTools.h"
#include "Commands.h"

#include "../Models/PolyphonicAssignment.h"
#include "../Undo/ProjectSettingsAction.h"

#include <functional>
#include <map>
#include <set>

using namespace commandtools;

namespace
{
constexpr int kMaxHistorySteps = 50;
constexpr int kMaxReferenceNotesPerReply = 2000;

std::optional<int> readKeyRoot(const juce::String& name)
{
    static const std::map<juce::String, int> roots{
        {"c", 0}, {"b#", 0}, {"c#", 1}, {"db", 1}, {"d", 2}, {"d#", 3}, {"eb", 3}, {"e", 4}, {"fb", 4}, {"f", 5},
        {"e#", 5}, {"f#", 6}, {"gb", 6}, {"g", 7}, {"g#", 8}, {"ab", 8}, {"a", 9}, {"a#", 10}, {"bb", 10}, {"b", 11},
        {"cb", 11}};
    const auto found = roots.find(name.trim().toLowerCase());
    return found != roots.end() ? std::optional<int>(found->second) : std::nullopt;
}

std::optional<ScaleMode> readScale(const juce::String& name)
{
    for (int i = static_cast<int>(ScaleMode::Major); i <= static_cast<int>(ScaleMode::WholeTone); ++i)
        if (scaleName(static_cast<ScaleMode>(i)) == name.trim().toLowerCase())
            return static_cast<ScaleMode>(i);
    return std::nullopt;
}

Result applySettings(CommandHost& host, const std::function<void(Project&)>& change, const juce::String& name)
{
    auto& project = *host.getCommandProject();
    host.applyCommandAction(
        std::make_unique<ProjectSettingsAction>(project, change, name, host.getSettingsChangedCallback()));
    return changedReply(host, 1);
}

// A full path to a file that is there, or one that is not yet; else `problem`.
juce::File readPath(const juce::var& value, bool mustExist, juce::String& problem)
{
    const auto text = value.toString();
    if (!value.isString() || !(juce::File::isAbsolutePath(text) || text.startsWith("~")))
        problem = "path must be the full path of a file.";
    else if (const juce::File file(text); mustExist)
    {
        if (file.existsAsFile())
            return file;
        problem = "There is no file at " + text + ".";
    }
    else if (file.exists())
        problem = "There already is a file at " + text + ". PitchNet does not let AI apps replace files: choose another "
                  "name, or ask the user to do this in PitchNet.";
    else if (!file.getParentDirectory().isDirectory())
        problem = "There is no folder " + file.getParentDirectory().getFullPathName() + ".";
    else
        return file;
    return {};
}

std::optional<Result> checkStandalone(CommandHost& host)
{
    if (host.isInHost())
        return Result::failure("This is the plug-in: the DAW opens, saves and exports. Nothing was done.");
    return std::nullopt;
}
} // namespace

//==============================================================================
Result commands::getState(CommandHost& host, const juce::var&)
{
    Object state;
    state.set("where", host.isInHost() ? "plug-in in a DAW" : "standalone app");
    const auto busy = host.getCommandBusyReason();
    state.set("status", busy.isEmpty() ? "ready" : "busy");
    if (busy.isNotEmpty())
        state.set("busy_reason", busy);

    if (host.isInHost())
        for (const auto& clip : host.getClips())
            if (clip.open)
                state.set("clip", clip.name).set("track", clip.track);

    auto* project = host.getCommandProject();
    const bool open = project != nullptr && project->getAudioData().waveform.getNumSamples() > 0;
    state.set("recording_open", open);
    if (open)
    {
        if (project->getFilePath() != juce::File{})
            state.set("audio_file", project->getFilePath().getFileName());
        if (project->getProjectFilePath() != juce::File{})
            state.set("project_file", project->getProjectFilePath().getFileName());
        state.set("type", project->isPolyphonic() ? "polyphonic" : "vocal");
        state.set("duration_seconds", rounded(project->getAudioData().getDuration()));
        if (project->isPolyphonic())
        {
            int count = 0;
            if (const auto take = project->getPolyphonicTake())
                for (const auto& note : take->analysis->notes)
                    count += note.active ? 1 : 0;
            state.set("note_count", count)
                .set("selected_note_count", static_cast<int>(host.getSelectedNoteIds().size()))
                .set("note_threshold", rounded(polyphonicassignment::thresholdOf(*project)));
        }
        else
        {
            int count = 0, selected = 0;
            for (const auto& note : project->getNotes())
                if (!note.isRest())
                {
                    ++count;
                    selected += note.isSelected() ? 1 : 0;
                }
            state.set("note_count", count).set("selected_note_count", selected);
        }
        const int root = project->getScaleRootNote();
        if (root >= 0)
            state.set("key", juce::MidiMessage::getMidiNoteName(root, true, false, 4)
                                 + " " + scaleName(project->getPreferredScaleMode()));
        state.set("reference_hz", project->getPitchReferenceHz());
        state.set("tempo_bpm", rounded(project->getTimelineTempoBpm()));
        state.set("time_signature", juce::String(project->getTimelineBeatNumerator()) + "/"
                                        + juce::String(project->getTimelineBeatDenominator()));
        if (project->getTimelineBeatOriginSeconds() != 0.0)
            state.set("bar_one_seconds", rounded(project->getTimelineBeatOriginSeconds()));
        state.set("engine", host.usesClassicEngine() ? "classic" : "ai");
        if (const auto& reference = project->getMidiReference(); reference.guide != nullptr)
            state.set("midi_reference", reference.guide->filename);
        if (const double offset = host.getTimelineOffsetSeconds(); host.isInHost())
            state.set("daw_offset_seconds", rounded(offset));
        const auto transport = host.getTransport();
        state.set("playing", transport.playing).set("playhead_seconds", rounded(transport.playheadSeconds));
        if (const auto& loop = project->getLoopRange(); loop.endSeconds > loop.startSeconds)
            state.set("loop", Object().set("start", rounded(loop.startSeconds)).set("end", rounded(loop.endSeconds))
                                  .set("on", loop.enabled));
    }

    state.set("revision", revision(host));
    if (const auto* history = host.getCommandHistory())
    {
        if (history->canUndo())
            state.set("undo", history->getUndoName());
        if (history->canRedo())
            state.set("redo", history->getRedoName());
    }
    return Result::success(state);
}

Result commands::setProject(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"key", "scale", "use_project_key", "grid", "reference_hz",
                                                     "tempo_bpm", "time_signature", "engine"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;

    std::vector<std::function<void(Project&)>> changes;
    juce::String problem;
    if (const auto value = arguments["use_project_key"]; !value.isVoid())
    {
        if (!value.isBool())
            return Result::failure("use_project_key must be true or false.");
        changes.push_back([on = static_cast<bool>(value)](Project& p) { p.setUseProjectKey(on); });
    }
    if (const auto value = arguments["key"]; !value.isVoid())
    {
        const auto root = readKeyRoot(value.toString());
        if (!root)
            return Result::failure("key must be the root alone, such as \"C\", \"F#\" or \"Bb\".");
        changes.push_back([root = *root](Project& p) {
            if (p.getUseProjectKey())
                p.setProjectKey(root, p.getProjectKeyMode());
            else
                p.setScaleRootNote(root);
        });
    }
    if (const auto value = arguments["scale"]; !value.isVoid())
    {
        const auto mode = readScale(value.toString());
        if (!mode)
            return Result::failure("scale is not one PitchNet has.");
        changes.push_back([mode = *mode](Project& p) {
            if (p.getUseProjectKey())
                p.setProjectKey(p.getProjectKeyRoot(), mode);
            else
                p.setPreferredScaleMode(mode);
        });
    }
    if (const auto value = arguments["grid"]; !value.isVoid())
    {
        const auto grid = value.toString();
        if (grid != "chromatic" && grid != "scale")
            return Result::failure("grid must be \"chromatic\" or \"scale\".");
        changes.push_back([scale = grid == "scale"](Project& p) {
            p.setScaleMode(scale ? p.getPreferredScaleMode() : ScaleMode::Chromatic);
        });
    }
    if (const auto hz = numberIn(arguments, "reference_hz", 420.0, 450.0, problem))
        changes.push_back([hz = juce::roundToInt(*hz)](Project& p) { p.setPitchReferenceHz(hz); });
    if (const auto bpm = numberIn(arguments, "tempo_bpm", 20.0, 300.0, problem))
        changes.push_back([bpm = *bpm](Project& p) { p.setTimelineTempoBpm(bpm); });
    if (const auto value = arguments["time_signature"]; !value.isVoid())
    {
        const auto parts = juce::StringArray::fromTokens(value.toString(), "/", "");
        const int beats = parts[0].getIntValue(), unit = parts[1].getIntValue();
        if (parts.size() != 2 || beats < 1 || beats > 32 || !(unit == 2 || unit == 4 || unit == 8 || unit == 16))
            return Result::failure("time_signature must be like \"4/4\" or \"6/8\".");
        changes.push_back([beats, unit](Project& p) { p.setTimelineBeatSignature(beats, unit); });
    }
    if (problem.isNotEmpty())
        return Result::failure(problem);
    if (host.isInHost() && (!arguments["tempo_bpm"].isVoid() || !arguments["time_signature"].isVoid()))
        return Result::failure("In the plug-in the DAW decides tempo and time signature. Nothing was changed.");
    const auto engine = arguments["engine"].toString();
    if (engine.isNotEmpty() && engine != "ai" && engine != "classic")
        return Result::failure("engine must be \"ai\" or \"classic\".");
    if (changes.empty() && engine.isEmpty())
        return Result::failure("Say what to change.");

    // The engine is the user's setting for every project, not an undo step.
    if (engine.isNotEmpty() && (engine == "classic") != host.usesClassicEngine())
        host.useClassicEngine(engine == "classic");
    if (changes.empty())
        return changedReply(host, 0);
    return applySettings(host, [&changes](Project& p) {
        for (const auto& change : changes)
            change(p);
    }, "Change Project Settings");
}

Result commands::analyzeAs(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"type", "detector"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    const auto type = arguments["type"].toString(), detector = arguments["detector"].toString();
    if (type != "vocal" && type != "polyphonic")
        return Result::failure("type must be \"vocal\" or \"polyphonic\".");
    if (detector.isNotEmpty() && ((detector != "harmonic" && detector != "guided") || type == "vocal"))
        return Result::failure("detector must be \"harmonic\" or \"guided\", and is for polyphonic only.");
    auto next = host.getCommandProject()->getAnalysisMode();
    const auto now = next;
    next.mode = type == "vocal" ? AnalysisMode::Vocal : AnalysisMode::Polyphonic;
    next.userChosen = true;
    if (detector.isNotEmpty())
        next.detector = detector == "guided" ? PolyphonicDetector::Guided : PolyphonicDetector::Harmonic;
    if (next.mode == now.mode && (next.mode == AnalysisMode::Vocal || next.detector == now.detector))
        return Result::failure("The take is analyzed that way already. Nothing was done.");
    if (host.isInHost())
        return Result::failure("In the plug-in this analyzes every clip of the track again. Ask the user to do it in PitchNet.");
    if (host.getCommandHistory() != nullptr && host.getCommandHistory()->canUndo())
        return Result::failure("The take has edits, and analyzing it again would drop them. Undo them first, or ask the user to do it in PitchNet.");
    host.reanalyzeFromCommand(next);
    return Result::success(Object());
}

//==============================================================================
Result commands::getMidiReference(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    const auto& project = *host.getCommandProject();
    const auto& reference = project.getMidiReference();
    if (reference.guide == nullptr)
        return Result::failure("The project has no MIDI reference.");
    juce::String problem;
    const auto from = numberIn(arguments, "from_seconds", -1.0e6, 1.0e6, problem);
    const auto to = numberIn(arguments, "to_seconds", -1.0e6, 1.0e6, problem);
    if (problem.isNotEmpty())
        return Result::failure(problem);
    juce::Array<juce::var> tracks, notes;
    for (size_t i = 0; i < reference.guide->tracks.size(); ++i)
    {
        const auto& track = reference.guide->tracks[i];
        tracks.add(Object().set("track", static_cast<int>(i)).set("name", track.name)
                       .set("note_count", static_cast<int>(track.notes.size()))
                       .set("chosen", i == reference.selectedTrack));
    }
    const auto placement = host.getCommandMidiPlacement();
    bool cut = false;
    for (const auto& note : reference.guide->tracks[reference.selectedTrack].notes)
    {
        const double start = note.startSeconds + placement.origin, end = note.endSeconds + placement.origin;
        if (end <= std::max(placement.start, from.value_or(-1.0e9)) || start >= std::min(placement.end, to.value_or(1.0e9)))
            continue;
        if (notes.size() >= kMaxReferenceNotesPerReply)
        {
            cut = true;
            break;
        }
        notes.add(Object().set("start", rounded(start)).set("end", rounded(end)).set("pitch", note.midiPitch));
    }
    Object reply;
    reply.set("revision", revision(host)).set("file", reference.guide->filename).set("tracks", tracks)
        .set("visible", reference.visible).set("align_to", reference.alignToSongStart ? "song_start" : "clip_start")
        .set("notes", notes);
    if (cut)
        reply.set("more", "Only the first notes are listed. Ask again from the last one's end with from_seconds.");
    return Result::success(reply);
}

Result commands::setMidiReference(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"path", "track", "visible", "align_to", "remove"}))
        return *problem;
    if (const auto problem = checkRevision(host, arguments))
        return *problem;
    auto state = host.getCommandProject()->getMidiReference();
    if (static_cast<bool>(arguments["remove"]))
        state = {};
    else
    {
        if (const auto value = arguments["path"]; !value.isVoid())
        {
            juce::String problem;
            const auto file = readPath(value, true, problem);
            if (problem.isNotEmpty())
                return Result::failure(problem);
            juce::FileInputStream input(file);
            auto tracks = input.openedOk() ? MidiReference::readTracks(input) : std::vector<MidiReference::Track>{};
            if (tracks.empty())
                return Result::failure("PitchNet can't read notes from that file. It must be a MIDI file.");
            state.guide = std::make_shared<MidiReference::Guide>(
                MidiReference::Guide{file.getFileName(), std::move(tracks)});
            state.selectedTrack = 0;
            state.visible = true;
        }
        if (state.guide == nullptr)
            return Result::failure("The project has no MIDI reference yet: give path, a MIDI file.");
        if (const auto value = arguments["track"]; !value.isVoid())
        {
            const auto track = wholeNumber(value);
            if (!track || *track < 0 || *track >= static_cast<juce::int64>(state.guide->tracks.size()))
                return Result::failure("track must be from 0 to " + juce::String(static_cast<int>(state.guide->tracks.size()) - 1) + ".");
            state.selectedTrack = static_cast<size_t>(*track);
        }
        if (const auto value = arguments["visible"]; !value.isVoid())
            state.visible = static_cast<bool>(value);
        if (const auto value = arguments["align_to"]; !value.isVoid())
        {
            if (value.toString() != "song_start" && value.toString() != "clip_start")
                return Result::failure("align_to must be \"song_start\" or \"clip_start\".");
            state.alignToSongStart = value.toString() == "song_start";
        }
    }
    const auto& now = host.getCommandProject()->getMidiReference();
    if (now.guide == state.guide && now.selectedTrack == state.selectedTrack && now.visible == state.visible
        && now.alignToSongStart == state.alignToSongStart)
        return changedReply(host, 0);
    return applySettings(host, [&state](Project& p) { p.setMidiReference(state); }, "Change MIDI Reference");
}

//==============================================================================
Result commands::listClips(CommandHost& host, const juce::var&)
{
    const auto clips = host.getClips();
    if (clips.empty())
        return Result::failure(host.isInHost() ? "The DAW gives PitchNet no clips here. It works on what it captured itself."
                                               : "The PitchNet app works on one file at a time: use open_file.");
    juce::Array<juce::var> list;
    for (const auto& clip : clips)
        list.add(Object().set("id", clip.id).set("name", clip.name).set("track", clip.track)
                     .set("daw_start", rounded(clip.startSeconds)).set("daw_end", rounded(clip.endSeconds))
                     .set("open", clip.open));
    return Result::success(Object().set("clips", list));
}

Result commands::openClip(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkFields(arguments, {"id"}))
        return *problem;
    if (host.getClips().empty())
        return listClips(host, arguments);
    if (!host.openClipFromCommand(arguments["id"].toString()))
        return Result::failure("There is no clip with that id. Call list_clips again.");
    return Result::success(Object());
}

//==============================================================================
Result commands::openFile(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkStandalone(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"path"}))
        return *problem;
    juce::String problem;
    const auto file = readPath(arguments["path"], true, problem);
    if (problem.isEmpty() && host.hasUnsavedEdits())
        problem = "What is open in PitchNet has edits that are not saved. Save it with save_project, or ask the user, before opening something else. Nothing was opened.";
    if (problem.isEmpty())
        problem = host.openFromCommand(file);
    return problem.isEmpty() ? Result::success(Object()) : Result::failure(problem);
}

Result commands::saveProject(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkStandalone(host))
        return *problem;
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"path"}))
        return *problem;
    juce::String problem;
    auto path = arguments["path"].toString();
    if (path.isNotEmpty() && !path.endsWithIgnoreCase(".pitchnet"))
        path << ".pitchnet";
    const auto file = readPath(path, false, problem);
    if (problem.isEmpty())
        problem = host.saveAsFromCommand(file);
    return problem.isEmpty() ? Result::success(Object().set("saved", file.getFullPathName()))
                             : Result::failure(problem);
}

Result commands::exportFile(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkStandalone(host))
        return *problem;
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"path", "sample_rate", "bits", "channels"}))
        return *problem;
    juce::String problem;
    const auto file = readPath(arguments["path"], false, problem);
    if (problem.isNotEmpty())
        return Result::failure(problem);
    const auto type = file.getFileExtension().toLowerCase();
    if (type == ".mid" || type == ".midi")
        problem = host.exportMidiFromCommand(file);
    else if (type != ".wav" && type != ".flac" && type != ".aiff" && type != ".ogg")
        problem = "The file name must end in .wav, .flac, .aiff, .ogg or .mid.";
    else
    {
        const auto& project = *host.getCommandProject();
        CommandHost::AudioExport settings;
        settings.channels = project.getPlaybackBuffer().getNumChannels();
        const std::set<int> rates{22050, 32000, 44100, 48000}, depths{16, 24, 32};
        const auto rate = numberIn(arguments, "sample_rate", 22050.0, 48000.0, problem);
        const auto bits = numberIn(arguments, "bits", 16.0, 32.0, problem);
        const auto channels = numberIn(arguments, "channels", 1.0, 2.0, problem);
        settings.sampleRate = static_cast<int>(rate.value_or(project.getAudioData().sampleRate));
        settings.bitsPerSample = static_cast<int>(bits.value_or(type == ".ogg" ? 16.0 : 24.0));
        settings.channels = static_cast<int>(channels.value_or(std::min(2, settings.channels)));
        if (problem.isEmpty() && rate && rates.count(settings.sampleRate) == 0)
            problem = "sample_rate must be 22050, 32000, 44100 or 48000.";
        if (problem.isEmpty() && (depths.count(settings.bitsPerSample) == 0 || (settings.bitsPerSample == 32 && type != ".wav")))
            problem = "bits must be 16 or 24, or 32 for .wav.";
        if (problem.isEmpty())
            problem = host.exportAudioFromCommand(file, settings);
    }
    return problem.isEmpty() ? Result::success(Object().set("exported", file.getFullPathName()))
                             : Result::failure(problem);
}

//==============================================================================
Result commands::playback(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"action", "at_seconds", "loop"}))
        return *problem;
    const double duration = host.getCommandProject()->getAudioData().getDuration();
    juce::String problem;
    const auto at = numberIn(arguments, "at_seconds", 0.0, duration, problem);
    const auto action = arguments["action"].toString();
    if (problem.isEmpty() && action.isNotEmpty() && action != "play" && action != "pause" && action != "stop")
        problem = "action must be \"play\", \"pause\" or \"stop\".";
    const auto loop = arguments["loop"];
    std::optional<std::pair<double, double>> range;
    bool loopOn = true;
    if (problem.isEmpty() && !loop.isVoid())
    {
        if (loop.isBool())
            loopOn = static_cast<bool>(loop);
        const auto start = numberIn(loop, "start", 0.0, duration, problem);
        const auto end = numberIn(loop, "end", 0.0, duration + kTimeTolerance, problem);
        if (start && end && *end > *start)
            range = std::make_pair(*start, *end);
        else if (!loop.isBool() && problem.isEmpty())
            problem = "loop must be true, false, or an object with start and end.";
        const auto& now = host.getCommandProject()->getLoopRange();
        if (problem.isEmpty() && loop.isBool() && loopOn && now.endSeconds <= now.startSeconds)
            problem = "There is no loop range yet: give start and end.";
    }
    if (problem.isEmpty() && action.isEmpty() && !at && loop.isVoid())
        problem = "Give action, at_seconds or loop.";
    if (problem.isNotEmpty())
        return Result::failure(problem);

    if (!loop.isVoid())
        host.loopFromCommand(range, loopOn);
    if (action == "stop")
        host.stopFromCommand();
    else if (action == "pause" && host.getTransport().playing)
        host.pauseFromCommand();
    if (at)
        host.seekFromCommand(*at);
    if (action == "play" && !host.getTransport().playing)
        host.playFromCommand();
    const auto now = host.getTransport();
    return Result::success(Object().set("playing", now.playing).set("playhead_seconds", rounded(now.playheadSeconds)));
}

Result commands::selectNotes(CommandHost& host, const juce::var& arguments)
{
    if (const auto problem = checkOpen(host))
        return *problem;
    if (const auto problem = checkFields(arguments, {"ids", "show"}))
        return *problem;
    const auto& project = *host.getCommandProject();
    const auto* ids = arguments["ids"].getArray();
    const auto show = arguments["show"];
    if (ids == nullptr && show.isVoid())
        return Result::failure("Give ids, the notes to select (an empty list for none), or show, a time range.");
    std::vector<juce::int64> selection;
    if (ids != nullptr)
        for (const auto& value : *ids)
        {
            const auto id = wholeNumber(value);
            bool found = false;
            if (id && project.isPolyphonic())
            {
                const auto& notes = project.getPolyphonicTake()->analysis->notes;
                const auto& edits = project.getPolyphonicEdits();
                found = *id >= 0 ? *id < static_cast<juce::int64>(notes.size()) && notes[static_cast<size_t>(*id)].active
                                 : *id < -1 && *id > -1000000 && edits.count(static_cast<int>(*id)) != 0;
            }
            else if (id)
                for (const auto& note : project.getNotes())
                    found = found || (!note.isRest() && note.getId() == *id);
            if (!found)
                return Result::failure("There is no note with id " + value.toString() + ". Call get_notes again.");
            selection.push_back(*id);
        }
    if (!show.isVoid())
    {
        juce::String problem;
        const auto from = numberIn(show, "from", 0.0, 1.0e6, problem), to = numberIn(show, "to", 0.0, 1.0e6, problem);
        if (!from || !to || *to <= *from)
            return Result::failure("show needs from and to, in seconds.");
        host.showRangeFromCommand(*from, *to);
    }
    if (ids != nullptr)
        host.selectNotesFromCommand(selection);
    return Result::success(Object().set("selected", static_cast<int>(host.getSelectedNoteIds().size())));
}

//==============================================================================
Result commands::changeHistory(CommandHost& host, const juce::var& arguments)
{
    const auto action = arguments["action"].toString();
    if (action != "undo" && action != "redo")
        return Result::failure("action must be \"undo\" or \"redo\".");
    juce::int64 steps = 1;
    if (const auto value = arguments["steps"]; !value.isVoid())
    {
        const auto whole = wholeNumber(value);
        if (!whole || *whole < 1 || *whole > kMaxHistorySteps)
            return Result::failure("steps must be a whole number from 1 to "
                                   + juce::String(kMaxHistorySteps) + ".");
        steps = *whole;
    }
    if (const auto problem = checkRevision(host, arguments))
        return *problem;

    auto* history = host.getCommandHistory();
    const bool undo = action == "undo";
    juce::Array<juce::var> done;
    while (history != nullptr && done.size() < steps
           && (undo ? history->canUndo() : history->canRedo()))
    {
        done.add(undo ? history->getUndoName() : history->getRedoName());
        if (undo)
            host.undoFromCommand();
        else
            host.redoFromCommand();
    }
    if (done.isEmpty())
        return Result::failure("There is nothing to " + action + ".");
    return Result::success(Object().set(undo ? "undone" : "redone", done)
                                   .set("revision", revision(host)));
}
