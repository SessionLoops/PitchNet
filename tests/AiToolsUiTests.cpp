// The rest of the tools AI apps have, end to end: timing, shape, correction,
// drawing, settings, files and playback on a vocal take, then the notes,
// chords and detection of a polyphonic one.
#include "../Source/Mcp/AppConnection.h"
#include "../Source/Models/PolyphonicMidi.h"
#include "../Source/UI/PianoRollWorkspaceView.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "AiCalls.h"
#include "VocalRecording.h"

namespace
{
juce::var notesOf() { return ok("get_notes")["notes"]; }
double at(const juce::var& note, const char* field) { return static_cast<double>(note[field]); }
juce::String text(const juce::var& value) { return juce::JSON::toString(value, true); }
juce::String quoted(const juce::File& file) { return text(juce::var(file.getFullPathName())); }

void undoOnce(const char* name)
{
    CHECK(ok("get_state")["undo"].toString() == name);
    CHECK(ok("history", R"({"action":"undo"})")["render"].toString() == "done");
}

// Where the sound of a note starts and ends: louder than a tenth of its middle.
std::pair<double, double> heardSpan(const Project& project, const juce::var& note)
{
    const auto& audio = project.getAudioData();
    const auto* x = audio.waveform.getReadPointer(0);
    const int size = 256, middle = static_cast<int>((at(note, "start") + at(note, "end")) / 2.0 * audio.sampleRate);
    const auto level = [&](int centre) {
        double sum = 0.0;
        for (int i = std::max(0, centre - size); i < std::min(audio.waveform.getNumSamples(), centre + size); ++i)
            sum += x[i] * x[i];
        return std::sqrt(sum / (2.0 * size));
    };
    const double limit = level(middle) * 0.1;
    int a = middle, b = middle;
    while (a > 0 && level(a) > limit)
        a -= 64;
    while (b < audio.waveform.getNumSamples() && level(b) > limit)
        b += 64;
    return {a / static_cast<double>(audio.sampleRate), b / static_cast<double>(audio.sampleRate)};
}

double difference(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    CHECK(a.getNumSamples() == b.getNumSamples());
    double sum = 0.0;
    for (int i = 0; i < a.getNumSamples(); ++i)
        sum += std::pow(a.getSample(0, i) - b.getSample(0, i), 2.0);
    return std::sqrt(sum / std::max(1, a.getNumSamples()));
}

void testTiming(MainComponent& main)
{
    auto& project = *main.getProject();
    const juce::AudioBuffer<float> recorded(project.getAudioData().waveform);
    const auto notes = notesOf();
    const auto original = text(notes);
    const auto before = heardSpan(project, notes[1]);

    // The second note a little later and longer.
    const double start = at(notes[1], "start") + 0.04, end = at(notes[1], "end") + 0.06;
    auto done = ok("edit_notes", "{\"edits\":[" + edit(notes[1], "\"start\":" + juce::String(start) + ",\"end\":" + juce::String(end)) + "]}");
    CHECK(static_cast<int>(done["changed"]) == 1 && done["render"].toString() == "done");
    auto now = notesOf();
    CHECK(isNear(at(now[1], "start"), start, 0.007) && isNear(at(now[1], "end"), end, 0.007));
    CHECK(isNear(at(now[1], "original_start"), at(notes[1], "start"), 0.001));
    CHECK(text(now[0]) == text(notes[0]) && text(now[2]) == text(notes[2]));
    auto span = heardSpan(project, now[1]);
    CHECK(isNear(span.first - before.first, 0.04, 0.02) && isNear(span.second - before.second, 0.06, 0.025));
    CHECK(isNear(heardPitch(project, now[1]), pitch(notes[1]), 0.4));
    undoOnce("Edit Timing");
    CHECK(text(notesOf()) == original);
    CHECK(difference(project.getAudioData().waveform, recorded) < 0.002);

    // The whole take 30 ms later, with a new pitch for one note: one step.
    juce::StringArray edits;
    for (int i = 0; i < 3; ++i)
        edits.add(edit(notes[i], i == 2 ? "\"move\":0.03,\"shift\":-2" : "\"move\":0.03"));
    ok("edit_notes", "{\"edits\":[" + edits.joinIntoString(",") + "]}");
    now = notesOf();
    for (int i = 0; i < 3; ++i)
        CHECK(isNear(at(now[i], "start") - at(notes[i], "start"), 0.03, 0.007)
              && isNear(at(now[i], "end") - at(notes[i], "end"), 0.03, 0.007));
    CHECK(isNear(heardPitch(project, now[2]), pitch(notes[2]) - 2.0, 0.4));
    CHECK(isNear(heardSpan(project, now[1]).first - before.first, 0.03, 0.02));
    undoOnce("Edit Notes");
    CHECK(text(notesOf()) == original);

    // Notes that touch: the neighbour follows, or has to agree.
    const double middle = (at(notes[1], "start") + at(notes[1], "end")) / 2.0;
    const auto parts = ok("restructure_notes", "{\"splits\":[{\"id\":" + notes[1]["id"].toString() + ",\"at_seconds\":["
                                                   + juce::String(middle) + "]}]}")["splits"][0]["parts"];
    ok("edit_notes", "{\"edits\":[{\"id\":" + parts[1].toString() + ",\"start\":" + juce::String(middle + 0.05) + "}]}");
    now = notesOf();
    CHECK(now[1]["end"] == now[2]["start"] && isNear(at(now[1], "end"), middle + 0.05, 0.007));
    const auto kept = text(notesOf());
    CHECK(refused("edit_notes", "{\"edits\":[{\"id\":" + parts[0].toString() + ",\"end\":" + juce::String(middle)
                                    + "},{\"id\":" + parts[1].toString() + ",\"start\":" + juce::String(middle + 0.1) + "}]}")
              .contains("touch"));
    // Over the next note, before the start, past the end, no length.
    refused("edit_notes", "{\"edits\":[" + edit(notes[0], "\"end\":" + juce::String(at(notes[1], "end"))) + "]}");
    refused("edit_notes", "{\"edits\":[" + edit(notes[0], "\"move\":-1") + "]}");
    refused("edit_notes", "{\"edits\":[" + edit(notes[3], "\"move\":3") + "]}");
    refused("edit_notes", "{\"edits\":[" + edit(notes[3], "\"start\":2.6,\"end\":2.5") + "]}");
    refused("edit_notes", "{\"edits\":[" + edit(notes[3], "\"start\":2.6,\"move\":0.1") + "]}");
    CHECK(text(notesOf()) == kept);
    // Back to where it was sung; the split stays.
    ok("restore_notes", R"({"all":true,"what":"timing"})");
    CHECK(isNear(at(notesOf()[1], "end"), middle, 0.007));
    ok("history", R"({"action":"undo","steps":3})");
    CHECK(text(notesOf()) == original && !ok("get_state").hasProperty("undo"));
    std::cout << "  Moves and stretches notes\n" << std::flush;
}

// How far the pitch swings within the middle of a note.
double swing(const juce::var& note)
{
    const double length = at(note, "end") - at(note, "start");
    const auto curve = ok("get_pitch_curve", "{\"from_seconds\":" + juce::String(at(note, "start") + length * 0.25)
                                                 + ",\"to_seconds\":" + juce::String(at(note, "end") - length * 0.25) + "}")["pitches"];
    double low = 1000.0, high = 0.0;
    for (int i = 0; i < curve.size(); ++i)
    {
        CHECK(!curve[i].isVoid());
        low = std::min(low, static_cast<double>(curve[i]));
        high = std::max(high, static_cast<double>(curve[i]));
    }
    return high - low;
}

void testShape(MainComponent& main)
{
    auto& project = *main.getProject();
    const auto notes = notesOf();
    const auto original = text(notes);
    const auto change = [&](int note, const juce::String& what) {
        ok("edit_notes", "{\"edits\":[" + edit(notes[note], what) + "]}");
        return notesOf()[note];
    };
    const double recordedSwing = swing(notes[1]);
    CHECK(recordedSwing > 0.25 && recordedSwing < 0.6); // sung with 0.2 either way
    auto now = change(1, "\"vibrato\":0");
    CHECK(at(now, "vibrato") == 0.0 && swing(now) < recordedSwing * 0.4 && now["pitch"] == notes[1]["pitch"]);
    now = change(1, "\"vibrato\":300,\"drift\":50");
    CHECK(swing(now) > recordedSwing * 2.0 && at(now, "drift") == 50.0);
    ok("history", R"({"action":"undo","steps":2})");
    CHECK(text(notesOf()) == original);

    // A slope lifts its end and moves the note by half of it, both ways.
    now = change(1, "\"slope_right\":2");
    CHECK(isNear(pitch(now), pitch(notes[1]) + 1.0, 0.002));
    now = change(1, "\"slope_right\":0,\"slope_left\":-1");
    CHECK(isNear(pitch(now), pitch(notes[1]) - 0.5, 0.002) && !now.hasProperty("slope_right"));
    now = change(1, "\"slope_left\":0,\"smooth_left_ms\":100,\"formant_semitones\":3");
    CHECK(now["pitch"] == notes[1]["pitch"] && isNear(at(now, "smooth_left_ms"), 100.0, 6.0));
    CHECK(isNear(heardPitch(project, now), pitch(notes[1]), 0.4)); // formant moves the color only
    ok("restore_notes", "{\"ids\":[" + notes[1]["id"].toString() + "],\"what\":\"formant\"}");
    CHECK(!notesOf()[1].hasProperty("formant_semitones") && notesOf()[1].hasProperty("smooth_left_ms"));
    ok("restore_notes", R"({"all":true,"what":"everything"})");
    CHECK(text(notesOf()) == original);
    ok("history", R"({"action":"undo","steps":5})");
    CHECK(text(notesOf()) == original && !ok("get_state").hasProperty("undo"));
    refused("edit_notes", "{\"edits\":[" + edit(notes[1], "\"formant_semitones\":13") + "]}");
    refused("restore_notes", R"({"all":true,"what":"dinner"})");
    refused("restore_notes", R"({"what":"pitch"})");
    std::cout << "  Shapes notes and restores them\n" << std::flush;
}

void testCorrection(const juce::File& folder)
{
    const auto notes = notesOf();
    const auto original = text(notes);
    ok("edit_notes", "{\"edits\":[" + edit(notes[0], "\"pitch\":57.4") + "," + edit(notes[1], "\"pitch\":60.1") + ","
                         + edit(notes[2], "\"pitch\":62.7") + "," + edit(notes[3], "\"pitch\":61.2") + "]}");
    const auto pitches = [] {
        std::vector<double> all;
        const auto now = notesOf();
        for (int i = 0; i < 4; ++i)
            all.push_back(pitch(now[i]));
        return all;
    };
    const auto are = [&](std::vector<double> wanted) {
        const auto now = pitches();
        for (size_t i = 0; i < 4; ++i)
            CHECK(isNear(now[i], wanted[i], 0.002));
    };
    // Half: at most a quarter of a semitone off. Then stronger, weaker and off,
    // each from the pitches above.
    ok("correct_pitch", R"({"all":true,"strength":50})");
    are({57.25, 60.1, 62.75, 61.2});
    ok("correct_pitch", R"({"all":true,"strength":100})");
    are({57.0, 60.0, 63.0, 61.0});
    CHECK(at(notesOf()[0], "correction_strength") == 100.0);
    ok("correct_pitch", R"({"all":true,"strength":0})");
    are({57.4, 60.1, 62.7, 61.2});
    // To C major.
    ok("set_project", R"({"key":"C","scale":"major"})");
    ok("correct_pitch", R"({"all":true,"strength":50,"to":"scale"})");
    are({57.2, 60.05, 62.35, 61.6});
    ok("correct_pitch", "{\"ids\":[" + notes[0]["id"].toString() + "],\"drift_correction\":100}");
    are({57.2, 60.05, 62.35, 61.6});
    CHECK(at(notesOf()[0], "drift") == 0.0 && !notesOf()[1].hasProperty("drift"));
    CHECK(ok("get_state")["undo"].toString() == "Pitch Macro");
    ok("history", R"({"action":"undo","steps":2})");
    are({57.4, 60.1, 62.7, 61.2});

    CHECK(static_cast<int>(ok("snap_notes", R"({"all":true,"to":"scale"})")["changed"]) == 4);
    are({57.0, 60.0, 62.0, 62.0});
    ok("history", R"({"action":"undo"})");
    ok("snap_notes", R"({"all":true,"to":"semitone"})");
    are({57.0, 60.0, 63.0, 61.0});
    ok("history", R"({"action":"undo"})");

    // To a melody in a MIDI file: an octave-free tune, with nothing under the
    // third note.
    CHECK(refused("snap_notes", R"({"all":true,"to":"midi_reference"})").contains("MIDI reference"));
    juce::MidiMessageSequence track;
    const int tune[] = {58, 62, 0, 56};
    for (int i = 0; i < 4; ++i)
        if (tune[i] != 0)
        {
            track.addEvent(juce::MidiMessage::noteOn(1, tune[i], 0.8f), i * 0.8 * 960.0);
            track.addEvent(juce::MidiMessage::noteOff(1, tune[i]), (i * 0.8 + 0.6) * 960.0);
        }
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(480); // 120 BPM: 960 ticks a second
    midi.addTrack(track);
    const auto file = folder.getChildFile("tune.mid");
    {
        juce::FileOutputStream stream(file);
        CHECK(midi.writeTo(stream));
    }
    refused("set_midi_reference", R"({"path":"/no/such/file.mid"})");
    refused("set_midi_reference", R"({"track":0})");
    ok("set_midi_reference", "{\"path\":" + quoted(file) + "}");
    CHECK(ok("get_state")["midi_reference"].toString() == "tune.mid");
    const auto reference = ok("get_midi_reference");
    CHECK(reference["notes"].size() == 3 && static_cast<int>(reference["notes"][1]["pitch"]) == 62);
    CHECK(isNear(at(reference["notes"][1], "start"), 0.8, 0.002));
    const auto snapped = ok("snap_notes", R"({"all":true,"to":"midi_reference"})");
    CHECK(snapped["no_reference_note"].size() == 1 && snapped["no_reference_note"][0] == notes[2]["id"]);
    are({58.0, 62.0, 62.7, 56.0});
    ok("history", R"({"action":"undo"})");
    ok("set_midi_reference", R"({"remove":true})");
    refused("get_midi_reference");
    ok("history", R"({"action":"undo"})");
    CHECK(ok("get_midi_reference")["notes"].size() == 3);
    ok("history", R"({"action":"undo","steps":6})"); // the file, the key, three corrections, the pitches
    refused("get_midi_reference");
    CHECK(text(notesOf()) == original && !ok("get_state").hasProperty("undo"));
    std::cout << "  Corrects, snaps, and follows a MIDI file\n" << std::flush;
}

void testDrawing(MainComponent& main)
{
    auto& project = *main.getProject();
    const auto notes = notesOf();
    const auto original = text(notes);
    const double start = at(notes[1], "start"), end = at(notes[1], "end");
    const auto point = [](double seconds, double midi) {
        return "{\"at_seconds\":" + juce::String(seconds, 4) + ",\"pitch\":" + juce::String(midi, 3) + "}";
    };
    const auto curveAt = [](double seconds) {
        return static_cast<double>(ok("get_pitch_curve", "{\"from_seconds\":" + juce::String(seconds) + ",\"to_seconds\":"
                                                             + juce::String(seconds + 0.02) + "}")["pitches"][0]);
    };
    // Level at 61, a slide, then level at 63.
    ok("draw_pitch", "{\"points\":[" + point(start + 0.02, 61) + "," + point(start + 0.25, 61) + ","
                         + point(start + 0.35, 63) + "," + point(end - 0.03, 63) + "]}");
    CHECK(isNear(curveAt(start + 0.1), 61.0, 0.03) && isNear(curveAt(start + 0.2), 61.0, 0.03));
    CHECK(isNear(curveAt(start + 0.3), 62.0, 0.25) && isNear(curveAt(start + 0.45), 63.0, 0.03));
    CHECK(static_cast<bool>(notesOf()[1]["curve_drawn"]));
    juce::var early(new juce::DynamicObject());
    early.getDynamicObject()->setProperty("start", start);
    early.getDynamicObject()->setProperty("end", start + 0.27);
    CHECK(isNear(heardPitch(project, early), 61.0, 0.6));
    undoOnce("Apply Pitch Drawing");
    CHECK(text(notesOf()) == original);

    // An exact curve, point by point: the first note's own, a tone higher.
    const auto from = at(notes[0], "start") + 0.05, to = at(notes[0], "end") - 0.05;
    const auto range = "{\"from_seconds\":" + juce::String(from) + ",\"to_seconds\":" + juce::String(to) + "}";
    const auto before = ok("get_pitch_curve", range);
    juce::StringArray points;
    for (int i = 0; i < before["pitches"].size(); ++i)
        points.add(point(at(before, "start") + i * at(before, "step_seconds"), static_cast<double>(before["pitches"][i]) + 2.0));
    ok("draw_pitch", "{\"points\":[" + points.joinIntoString(",") + "]}");
    const auto after = ok("get_pitch_curve", range);
    for (int i = 0; i < before["pitches"].size(); ++i)
        CHECK(isNear(static_cast<double>(after["pitches"][i]), static_cast<double>(before["pitches"][i]) + 2.0, 0.02));
    CHECK(isNear(pitch(notesOf()[0]), pitch(notes[0]) + 2.0, 0.7)); // the ends keep their old curve
    ok("history", R"({"action":"undo"})");
    CHECK(text(notesOf()) == original);

    CHECK(ok("get_pitch_curve", R"({"step_ms":50})")["pitches"].size() > 40);
    refused("draw_pitch", "{\"points\":[" + point(start + 0.1, 61) + "]}");
    refused("draw_pitch", "{\"points\":[" + point(start + 0.1, 61) + "," + point(99, 61) + "]}");
    refused("draw_pitch", "{\"points\":[" + point(start + 0.1, 61) + "," + point(start + 0.2, 200) + "]}");
    CHECK(!ok("get_state").hasProperty("undo"));
    std::cout << "  Reads and draws pitch curves\n" << std::flush;
}

void testProjectAndFiles(MainComponent& main, const juce::File& folder)
{
    const auto state = ok("get_state");
    CHECK(state["where"].toString() == "standalone app");
    ok("set_project", R"({"key":"Bb","scale":"harmonic minor","reference_hz":442,"tempo_bpm":97.5,"time_signature":"6/8","grid":"scale"})");
    auto now = ok("get_state");
    CHECK(now["key"].toString() == "A# harmonic minor" && static_cast<int>(now["reference_hz"]) == 442);
    CHECK(static_cast<double>(now["tempo_bpm"]) == 97.5 && now["time_signature"].toString() == "6/8");
    CHECK(main.getProject()->getScaleMode() == ScaleMode::HarmonicMinor);
    CHECK(ok("history", R"({"action":"undo"})")["undone"][0].toString() == "Change Project Settings");
    now = ok("get_state");
    for (const auto* field : {"key", "reference_hz", "tempo_bpm", "time_signature"})
        CHECK(now[field] == state[field]);
    for (const auto* bad : {R"({"key":"H"})", R"({"scale":"happy"})", R"({"tempo_bpm":5})", R"({"time_signature":"4"})", "{}",
                            R"({"engine":"magic"})", R"({"volume":3})"})
        refused("set_project", bad);
    const bool classic = state["engine"].toString() == "classic";
    ok("set_project", classic ? R"({"engine":"ai"})" : R"({"engine":"classic"})");
    CHECK(ok("get_state")["engine"].toString() == (classic ? "ai" : "classic"));
    ok("set_project", classic ? R"({"engine":"classic"})" : R"({"engine":"ai"})");
    CHECK(ok("get_state")["engine"] == state["engine"]);

    // Playback.
    const double duration = state["duration_seconds"];
    ok("playback", R"({"loop":{"start":0.5,"end":1.5},"at_seconds":1})");
    now = ok("get_state");
    CHECK(isNear(static_cast<double>(now["playhead_seconds"]), 1.0, 0.001) && static_cast<bool>(now["loop"]["on"]));
    CHECK(isNear(static_cast<double>(now["loop"]["end"]), 1.5, 0.001));
    ok("playback", R"({"loop":false})");
    CHECK(!static_cast<bool>(ok("get_state")["loop"]["on"]));
    CHECK(static_cast<bool>(ok("playback", R"({"action":"play"})")["playing"]));
    CHECK(!static_cast<bool>(ok("playback", R"({"action":"pause"})")["playing"]));
    CHECK(static_cast<double>(ok("playback", R"({"action":"stop"})")["playhead_seconds"]) == 0.0);
    refused("playback", "{\"at_seconds\":" + juce::String(duration + 1.0) + "}");
    refused("playback", R"({"action":"dance"})");
    refused("playback");

    // Selecting and showing.
    const auto notes = notesOf();
    ok("select_notes", "{\"ids\":[" + notes[1]["id"].toString() + "," + notes[2]["id"].toString()
                           + "],\"show\":{\"from\":0.8,\"to\":2.4}}");
    CHECK(ok("get_notes", R"({"selected_only":true})")["notes"].size() == 2);
    auto& roll = findChild<PianoRollWorkspaceView>(main)->getPianoRoll();
    const double left = roll.getScrollX() / roll.getPixelsPerSecond();
    const double shown = roll.getVisibleContentWidth() / roll.getPixelsPerSecond();
    CHECK(left <= 0.801 && left + shown >= 2.399 && shown < 2.6);
    ok("select_notes", R"({"ids":[]})");
    CHECK(static_cast<int>(ok("get_state")["selected_note_count"]) == 0);
    refused("select_notes", R"({"ids":[99999]})");

    // Files: new ones only.
    const auto wav = folder.getChildFile("out.wav"), mid = folder.getChildFile("out.mid"),
               copy = folder.getChildFile("copy.pitchnet");
    ok("edit_notes", "{\"edits\":[" + edit(notes[0], "\"shift\":3") + "]}");
    ok("export_file", "{\"path\":" + quoted(wav) + ",\"sample_rate\":48000}");
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(wav.createInputStream().release(), true));
        CHECK(reader != nullptr && reader->sampleRate == 48000.0 && reader->bitsPerSample == 24 && reader->numChannels == 1);
        CHECK(isNear(reader->lengthInSamples / 48000.0, duration, 0.01));
        Project heard;
        auto& audio = heard.getAudioData();
        audio.sampleRate = 48000;
        audio.waveform.setSize(1, static_cast<int>(reader->lengthInSamples));
        CHECK(reader->read(&audio.waveform, 0, audio.waveform.getNumSamples(), 0, true, false));
        CHECK(isNear(heardPitch(heard, notes[0]), pitch(notes[0]) + 3.0, 0.4)); // the edit is in it
    }
    ok("export_file", "{\"path\":" + quoted(mid) + "}");
    {
        juce::FileInputStream stream(mid);
        const auto tracks = MidiReference::readTracks(stream);
        CHECK(tracks.size() == 1 && static_cast<int>(tracks[0].notes.size()) == notes.size());
        CHECK(tracks[0].notes[0].midiPitch == juce::roundToInt(pitch(notes[0]) + 3.0));
    }
    const auto size = wav.getSize();
    CHECK(refused("export_file", "{\"path\":" + quoted(wav) + "}").contains("already is a file") && wav.getSize() == size);
    refused("export_file", "{\"path\":" + quoted(folder.getChildFile("out.mp3")) + "}");
    refused("export_file", "{\"path\":" + quoted(folder.getChildFile("no/out.wav")) + "}");
    refused("export_file", R"({"path":"out.wav"})");
    refused("save_project", "{\"path\":" + quoted(main.getProject()->getProjectFilePath()) + "}");
    refused("save_project");

    // Opening waits for edits to be saved.
    const auto original = main.getProject()->getProjectFilePath();
    CHECK(refused("open_file", "{\"path\":" + quoted(original) + "}").contains("not saved"));
    CHECK(isNear(pitch(notesOf()[0]), pitch(notes[0]) + 3.0, 0.002));
    ok("save_project", "{\"path\":" + quoted(copy.withFileExtension("")) + "}"); // .pitchnet is added
    CHECK(ok("get_state")["project_file"].toString() == "copy.pitchnet");
    CHECK(ok("open_file", "{\"path\":" + quoted(original) + "}")["analysis"].toString() == "done");
    CHECK(ok("get_state")["project_file"] == original.getFileName() && pitch(notesOf()[0]) == pitch(notes[0]));
    ok("open_file", "{\"path\":" + quoted(copy) + "}");
    CHECK(isNear(pitch(notesOf()[0]), pitch(notes[0]) + 3.0, 0.002));
    const auto junk = folder.getChildFile("junk.wav"), junkProject = folder.getChildFile("junk.pitchnet");
    CHECK(junk.replaceWithText("not audio") && junkProject.replaceWithText("not a project"));
    refused("open_file", "{\"path\":" + quoted(junk) + "}");
    refused("open_file", "{\"path\":" + quoted(junkProject) + "}");
    CHECK(ok("get_state")["project_file"].toString() == "copy.pitchnet");
    std::cout << "  Settings, playback, and files\n" << std::flush;
}

//==============================================================================
// Two struck chords, C major then A minor, decaying like a plucked string.
void writeChords(const juce::File& file)
{
    constexpr double rate = 44100.0;
    juce::AudioBuffer<float> audio(1, static_cast<int>(rate * 4.4));
    audio.clear();
    const int chords[2][4] = {{48, 60, 64, 67}, {45, 60, 64, 69}};
    for (int c = 0; c < 2; ++c)
        for (int v = 0; v < 4; ++v)
        {
            const double hz = 440.0 * std::pow(2.0, (chords[c][v] - 69) / 12.0);
            const int first = static_cast<int>(rate * (0.1 + 2.0 * c)), length = static_cast<int>(rate * 1.9);
            for (int i = 0; i < length; ++i)
            {
                const double t = i / rate;
                const double fade = std::min({1.0, i / 200.0, (length - i) / 2000.0});
                double value = 0.0;
                for (int h = 1; h <= 8; ++h)
                    value += std::sin(juce::MathConstants<double>::twoPi * hz * h * t) * std::exp(-t * (0.8 + 0.4 * h)) / (h * h);
                audio.addSample(0, first + i, static_cast<float>(0.1 * fade * value));
            }
        }
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto writer = format.createWriterFor(stream, juce::AudioFormatWriterOptions{}
        .withSampleRate(rate).withNumChannels(1).withBitsPerSample(24));
    CHECK(writer != nullptr && writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
}

// How strong a pitch's fundamental is between two times.
double strength(const Project& project, double midi, double from, double to)
{
    const auto& audio = project.getAudioData();
    const double step = juce::MathConstants<double>::twoPi * 440.0 * std::pow(2.0, (midi - 69.0) / 12.0) / audio.sampleRate;
    const int first = static_cast<int>(from * audio.sampleRate), last = static_cast<int>(to * audio.sampleRate);
    CHECK(first >= 0 && last <= audio.waveform.getNumSamples());
    double re = 0.0, im = 0.0;
    for (int i = first; i < last; ++i)
    {
        const double window = 0.5 - 0.5 * std::cos(juce::MathConstants<double>::twoPi * (i - first) / (last - first));
        re += audio.waveform.getSample(0, i) * window * std::cos(step * i);
        im += audio.waveform.getSample(0, i) * window * std::sin(step * i);
    }
    return std::sqrt(re * re + im * im) / (last - first);
}

juce::var findNote(double midi, double time)
{
    const auto notes = notesOf();
    for (int i = 0; i < notes.size(); ++i)
        if (isNear(pitch(notes[i]), midi, 0.4) && at(notes[i], "start") <= time && at(notes[i], "end") > time)
            return notes[i];
    std::cerr << "no note at " << midi << ", " << time << ": " << text(notes) << "\n";
    CHECK(false);
    return {};
}

void testPolyphonic(MainComponent& main, const juce::File& folder)
{
    const auto recording = folder.getChildFile("chords.wav");
    writeChords(recording);
    ok("open_file", "{\"path\":" + quoted(recording) + "}");
    while (ok("get_state")["status"].toString() != "ready")
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
    CHECK(ok("get_state")["type"].toString() == "polyphonic");
    auto& project = *main.getProject();
    const auto original = text(notesOf());
    const auto e1 = findNote(64, 1.0), g = findNote(67, 1.0), e2 = findNote(64, 3.0);
    const auto unchanged = [&] { CHECK(text(notesOf()) == original); };

    // Pitch, level and mute, each heard. (The third partial of the low C is a
    // G too, so some of that stays.)
    const double before = strength(project, 64, 0.4, 1.2);
    CHECK(before > 0.0);
    const double beforeG = strength(project, 67, 0.4, 1.2);
    auto done = ok("edit_notes", "{\"edits\":[" + edit(e1, "\"shift\":-1") + "]}");
    CHECK(static_cast<int>(done["changed"]) == 1 && done["render"].toString() == "done");
    CHECK(isNear(pitch(findNote(63, 1.0)), pitch(e1) - 1.0, 0.002));
    CHECK(strength(project, 64, 0.4, 1.2) < before * 0.2 && strength(project, 63, 0.4, 1.2) > before * 0.6);
    CHECK(strength(project, 64, 2.5, 3.2) > before * 0.4); // the other E stays
    undoOnce("Edit Notes");
    unchanged();
    CHECK(isNear(strength(project, 64, 0.4, 1.2) / before, 1.0, 0.02));
    ok("edit_notes", "{\"edits\":[" + edit(e1, "\"level_db\":-12") + "," + edit(g, "\"muted\":true") + "]}");
    CHECK(isNear(strength(project, 64, 0.4, 1.2) / before, 0.25, 0.08));
    CHECK(strength(project, 67, 0.4, 1.2) < beforeG * 0.35);
    refused("edit_notes", "{\"edits\":[" + edit(g, "\"shift\":1") + "]}"); // muted
    refused("edit_notes", "{\"edits\":[" + edit(e1, "\"vibrato\":0") + "]}");
    refused("edit_notes", "{\"edits\":[" + edit(e1, "\"shift\":1") + ",{\"id\":99999,\"shift\":1}]}");
    ok("restore_notes", R"({"all":true,"what":"level"})");
    CHECK(isNear(strength(project, 64, 0.4, 1.2) / before, 1.0, 0.03));
    CHECK(strength(project, 67, 0.4, 1.2) < beforeG * 0.35); // still muted
    ok("restore_notes", R"({"all":true,"what":"everything"})");
    unchanged();

    // Time.
    ok("edit_notes", "{\"edits\":[" + edit(e2, "\"move\":0.3") + "]}");
    auto moved = findNote(64, 3.0);
    CHECK(isNear(at(moved, "start") - at(e2, "start"), 0.3, 0.002) && isNear(at(moved, "end") - at(e2, "end"), 0.3, 0.002));
    ok("edit_notes", "{\"edits\":[" + edit(e2, "\"start\":" + e2["start"].toString() + ",\"end\":2.6") + "]}");
    moved = findNote(64, 2.4);
    CHECK(isNear(at(moved, "end"), 2.6, 0.01) && isNear(at(moved, "start"), at(e2, "start"), 0.002));
    CHECK(strength(project, 64, 2.8, 3.4) < strength(project, 60, 2.8, 3.4) * 0.3);
    ok("edit_notes", "{\"edits\":[" + edit(e2, "\"end\":" + juce::String(at(e2, "end") + 0.2)) + "]}");
    CHECK(isNear(at(findNote(64, 3.0), "end"), at(e2, "end") + 0.2, 0.01));
    refused("edit_notes", "{\"edits\":[" + edit(e2, "\"move\":-5") + "]}");
    refused("edit_notes", "{\"edits\":[" + edit(e2, "\"end\":60") + "]}");
    ok("restore_notes", R"({"all":true,"what":"timing"})");
    unchanged();

    // A harmony: the E again, an octave up, and the G in the second chord.
    done = ok("copy_notes", "{\"copies\":[" + edit(e1, "\"shift\":12,\"level_db\":-3") + "," + edit(g, "\"move\":2") + "]}");
    CHECK(done["ids"].size() == 2 && static_cast<int>(done["changed"]) == 2);
    CHECK(findNote(76, 1.0)["copy_of"] == e1["id"] && findNote(67, 3.0)["copy_of"] == g["id"]);
    CHECK(strength(project, 67, 2.4, 3.2) > before * 0.4 && strength(project, 67, 0.4, 1.2) > before * 0.4);
    ok("edit_notes", "{\"edits\":[{\"id\":" + done["ids"][1].toString() + ",\"shift\":2}]}");
    findNote(69, 3.0);
    refused("copy_notes", "{\"copies\":[" + edit(e1, "\"level_db\":0") + "]}");
    refused("copy_notes", "{\"copies\":[" + edit(e1, "\"start\":100") + "]}");
    ok("history", R"({"action":"undo","steps":2})");
    unchanged();

    // Snapping, and one change for all.
    ok("edit_notes", R"({"all":{"shift":0.3}})");
    CHECK(static_cast<int>(ok("snap_notes", R"({"all":true,"to":"semitone"})")["changed"]) == notesOf().size());
    const auto snapped = notesOf();
    for (int i = 0; i < snapped.size(); ++i)
        CHECK(isNear(pitch(snapped[i]), std::round(pitch(snapped[i])), 0.002));
    ok("restore_notes", R"({"all":true,"what":"pitch"})");
    unchanged();

    // Chords: read, changed, and the track divided.
    auto chords = ok("get_chords")["chords"];
    const auto chordAt = [](double time) {
        const auto list = ok("get_chords")["chords"];
        for (int i = 0; i < list.size(); ++i)
            if ((list[i]["start"].isVoid() || at(list[i], "start") <= time) && (list[i]["end"].isVoid() || at(list[i], "end") > time))
                return list[i]["chord"].toString();
        return juce::String();
    };
    CHECK(chordAt(1.0) == "C" && chordAt(3.0).startsWith("Am"));
    done = ok("edit_chords", R"({"changes":[{"at_seconds":1,"chord":"Cm"}]})");
    CHECK(done["chords"][0]["chord"].toString() == "Cm" && static_cast<int>(done["chords"][0]["moved_notes"]) >= 1);
    CHECK(chordAt(1.0) == "Cm" && strength(project, 63, 0.4, 1.2) > before * 0.6);
    ok("history", R"({"action":"undo"})");
    unchanged();
    refused("edit_chords", R"({"changes":[{"at_seconds":1,"chord":"Hx9"}]})");
    refused("edit_chords", R"({"changes":[{"at_seconds":100,"chord":"C"}]})");
    refused("edit_chords");
    const int count = ok("get_chords")["chords"].size();
    ok("edit_chords", R"({"split_at":[1.1]})");
    CHECK(ok("get_chords")["chords"].size() == count + 1);
    ok("edit_chords", R"({"move_edges":[{"from":1.1,"to":1.3}]})");
    ok("edit_chords", R"({"merge_at":[1.3]})");
    CHECK(ok("get_chords")["chords"].size() == count);
    refused("edit_chords", R"({"merge_at":[1.3]})");
    ok("edit_chords", R"({"detect_again":true})");
    CHECK(text(ok("get_chords")["chords"]) == text(chords));
    std::cout << "  Edits polyphonic notes and chords\n" << std::flush;

    // Detection: a note out and in again, split and merged, an octave off.
    done = ok("edit_detection", "{\"deactivate\":[" + g["id"].toString() + "]}");
    CHECK(static_cast<int>(done["changed"]) == 1 && done["render"].toString() == "done");
    CHECK(ok("get_notes")["notes"].size() == juce::JSON::parse(original).size() - 1);
    const auto everything = ok("get_notes", R"({"include_candidates":true})")["notes"];
    bool listed = false;
    for (int i = 0; i < everything.size(); ++i)
        listed = listed || (everything[i]["id"] == g["id"] && static_cast<bool>(everything[i]["candidate"]));
    CHECK(listed);
    ok("edit_detection", "{\"activate\":[" + g["id"].toString() + "]}");
    unchanged();
    ok("edit_detection", "{\"harmonics\":[{\"id\":" + g["id"].toString() + ",\"divide_by\":2}]}");
    CHECK(findNote(55, 1.0)["id"] == g["id"]);
    ok("history", R"({"action":"undo"})");
    unchanged();
    refused("edit_detection", R"({"threshold":0.5,"activate":[0]})");
    refused("edit_detection", R"({"activate":[99999]})");
    refused("edit_detection");
    const auto split = "{\"splits\":[{\"id\":" + e1["id"].toString() + ",\"at_seconds\":[0.7,1.2]}]}";
    ok("restructure_notes", split);
    CHECK(notesOf().size() == juce::JSON::parse(original).size() + 2);
    const auto a = findNote(64, 0.5), b = findNote(64, 0.9), c = findNote(64, 1.4);
    ok("edit_notes", "{\"edits\":[" + edit(b, "\"shift\":2") + "]}");
    CHECK(strength(project, 66, 0.75, 1.15) > strength(project, 64, 0.75, 1.15));
    ok("restructure_notes", "{\"merges\":[[" + a["id"].toString() + "," + b["id"].toString() + "," + c["id"].toString() + "]]}");
    CHECK(notesOf().size() == juce::JSON::parse(original).size());
    CHECK(isNear(at(findNote(64, 0.5), "end"), at(e1, "end"), 0.02));
    refused("restructure_notes", "{\"merges\":[[" + findNote(64, 0.5)["id"].toString() + "," + findNote(64, 3.0)["id"].toString() + "]]}");
    refused("restructure_notes", "{\"splits\":[{\"id\":" + g["id"].toString() + ",\"at_seconds\":[0.12]}]}");
    ok("history", R"({"action":"undo","steps":3})");
    unchanged();
    std::cout << "  Changes which notes were detected\n" << std::flush;

    // Select, export, and refuse what is for vocals.
    ok("select_notes", "{\"ids\":[" + e1["id"].toString() + "]}");
    CHECK(static_cast<bool>(findNote(64, 1.0)["selected"]) && ok("get_notes", R"({"selected_only":true})")["notes"].size() == 1);
    const auto mid = folder.getChildFile("chords.mid");
    ok("export_file", "{\"path\":" + quoted(mid) + "}");
    {
        juce::FileInputStream stream(mid);
        CHECK(MidiReference::readTracks(stream)[0].notes.size() == static_cast<size_t>(notesOf().size()));
    }
    refused("correct_pitch", R"({"all":true,"strength":50})");
    refused("draw_pitch", R"({"points":[]})");
    refused("get_pitch_curve");
    CHECK(refused("analyze_as", R"({"type":"polyphonic"})").contains("already"));
    ok("history", R"({"action":"undo","steps":50})");
    done = ok("analyze_as", R"({"type":"vocal"})");
    while (ok("get_state")["status"].toString() != "ready")
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
    CHECK(ok("get_state")["type"].toString() == "vocal");
    refused("copy_notes", R"({"copies":[{"id":0,"shift":1}]})");
    refused("get_chords");
}

//==============================================================================
// The plug-in's window, with a stand-in for the processor behind it: renders
// go to a controller of its own, and there are two clips to choose from.
void testPluginWindow(const juce::File& projectFile)
{
    EditorController backend{false};
    PitchUndoManager lead, other; // each track has its own
    Project take;
    CHECK(ProjectSerializer::loadFromFile(take, projectFile));
    backend.reloadInferenceModels(false);
    EditorController canvas{false};
    canvas.reloadInferenceModels(false);

    auto window = std::make_unique<MainComponent>(false);
    auto& main = *window;
    main.bindUndoManager(&lead);
    main.bindBackendController(&canvas);
    main.setSize(1300, 760);
    CHECK(AppConnection::findSessions().size() == 1);
    CHECK(findChild<AiAccessButton>(main) == nullptr || !findChild<AiAccessButton>(main)->isVisible());
    int renders = 0;
    std::atomic<bool> pending{false};
    main.setOnRequestBackendRender([&](const Project& project) {
        ++renders;
        backend.setProject(std::make_unique<Project>(project));
        backend.resynthesizeIncrementalAsync(*backend.getProject(), [](const juce::String&) {}, [&](bool success) {
            main.getProject()->getAudioData().waveform = backend.getProject()->getAudioData().waveform;
            main.finishBackendRender(success);
        }, pending, true);
    });
    int open = 0;
    const auto show = [&](int clip) {
        open = clip;
        main.bindUndoManager(clip == 0 ? &lead : &other);
        main.exchangeProject(std::make_unique<Project>(take));
    };
    main.setClipAccess([&] {
        return std::vector<MainViewClipEntry>{{"a", "Verse", "Lead", 4.0, 7.2, open == 0},
                                              {"b", "Verse", "Double", 4.1, 7.3, open == 1}};
    }, [&](const juce::String& key) {
        if (key != "a" && key != "b")
            return false;
        show(key == "a" ? 0 : 1);
        return true;
    });
    show(0);

    auto state = ok("get_state");
    CHECK(state["where"].toString() == "plug-in in a DAW" && state["track"].toString() == "Lead");
    CHECK(state.hasProperty("daw_offset_seconds"));
    const auto notes = ok("get_notes");
    const auto done = ok("edit_notes", "{\"edits\":[" + edit(notes["notes"][0], "\"shift\":2") + "]}");
    CHECK(renders == 1 && done["render"].toString() == "done");
    CHECK(isNear(heardPitch(*main.getProject(), notes["notes"][0]), pitch(notes["notes"][0]) + 2.0, 0.4));
    ok("history", R"({"action":"undo"})");
    CHECK(renders == 2 && pitch(notesOf()[0]) == pitch(notes["notes"][0]));

    // Another clip: an edit planned on the first one is refused there.
    CHECK(ok("list_clips")["clips"].size() == 2);
    const auto before = ok("get_notes")["revision"].toString();
    ok("open_clip", R"({"id":"b"})");
    CHECK(ok("get_state")["track"].toString() == "Double");
    CHECK(refused("edit_notes", "{\"expected_revision\":" + before + ",\"edits\":[" + edit(notesOf()[0], "\"shift\":1") + "]}")
              .contains("has changed"));
    refused("open_clip", R"({"id":"c"})");
    // The DAW's own business.
    for (const auto* tool : {"open_file", "save_project", "export_file"})
        CHECK(refused(tool, R"({"path":"/tmp/x.wav"})").contains("DAW"));
    refused("set_project", R"({"tempo_bpm":100})");
    ok("set_project", R"({"key":"E","scale":"minor"})");
    refused("analyze_as", R"({"type":"polyphonic"})");
    window.reset();
    CHECK(AppConnection::findSessions().empty());
    std::cout << "  Works in the plug-in's window\n" << std::flush;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    AppFont::initialize();
    TimecodeFont::initialize();
    Localization::getInstance().setLanguage("en");
    const auto folder = juce::File::createTempFile("pitchnet-test");
    CHECK(folder.createDirectory());
    AppConnection::setFolder(folder.getChildFile("ai"));
    const auto recording = folder.getChildFile("take.wav"), projectFile = folder.getChildFile("take.pitchnet");
    writeRecording(recording);
    writeVocalProject(recording, projectFile);

    auto window = std::make_unique<MainComponent>(true);
    auto& main = *window;
    main.setSize(1300, 760);
    const bool wasOn = AppConnection::findSessions().size() == 1;
    if (!wasOn)
        toggleAiAccess(main);
    ok("open_file", "{\"path\":" + quoted(projectFile) + "}");
    waitFor([&] { return main.getProject()->getProjectFilePath() == projectFile; }, 60);

    testTiming(main);
    testShape(main);
    testCorrection(folder);
    testDrawing(main);
    testProjectAndFiles(main, folder);
    testPolyphonic(main, folder);

    CHECK(refused("list_clips").contains("open_file"));
    window.reset();
    testPluginWindow(projectFile);
    if (!wasOn)
    {
        MainComponent last(true);
        toggleAiAccess(last); // leaves the setting as it was found
    }
    CHECK(folder.deleteRecursively());
    TimecodeFont::shutdown();
    AppFont::shutdown();
    std::cout << "AI tool UI tests passed\n";
}
