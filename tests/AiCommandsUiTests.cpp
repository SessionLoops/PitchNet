// AI access from end to end: the bridge's tool calls, over the real
// connection, against a take open in the standalone window.
#include "../Source/Audio/BreathNotes.h"
#include "../Source/Mcp/AppConnection.h"
#include "../Source/Mcp/McpBridge.h"
#include "../Source/UI/AiAccess.h"
#include "../Source/UI/Commands.h"
#include "../Source/UI/Dialogs/QuantizePitchDialog.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/UI/PianoRollWorkspaceView.h"
#include "../Source/Undo/DragActions.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "TestAssert.h"
#include "VocalRecording.h"

#include <future>
#include <iostream>

namespace
{
struct Call
{
    std::future<McpServer::ToolResult> future;
    Call(const juce::String& tool, const juce::String& arguments)
        : future(std::async(std::launch::async, [=] {
              return McpBridge::callTool(tool, juce::JSON::parse(arguments));
          })) {}
    bool isDone() { return future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
    McpServer::ToolResult get()
    {
        while (!isDone())
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
        return future.get();
    }
};
juce::var ok(const juce::String& tool, const juce::String& arguments = "{}")
{
    const auto result = Call(tool, arguments).get();
    if (result.isError)
        std::cerr << tool << ": " << result.text << "\n";
    CHECK(!result.isError);
    return juce::JSON::parse(result.text);
}
juce::String refused(const juce::String& tool, const juce::String& arguments = "{}")
{
    const auto result = Call(tool, arguments).get();
    CHECK(result.isError);
    return result.text;
}

template <typename Type>
Type* findChild(juce::Component& parent)
{
    for (auto* child : parent.getChildren())
    {
        if (auto* found = dynamic_cast<Type*>(child))
            return found;
        if (auto* found = findChild<Type>(*child))
            return found;
    }
    return nullptr;
}

void toggleAiAccess(MainComponent& main)
{
    auto* panel = findChild<AiAccessPanel>(main);
    CHECK(panel != nullptr && panel->onAllowChanged != nullptr);
    panel->onAllowChanged(!panel->isAllowed());
}

// The pitch heard in the middle of a note, by autocorrelation.
double heardPitch(const Project& project, const juce::var& note)
{
    const auto& audio = project.getAudioData();
    const double middle = (static_cast<double>(note["start"]) + static_cast<double>(note["end"])) / 2.0;
    const int length = 8192, start = static_cast<int>(middle * audio.sampleRate) - length / 2;
    CHECK(start >= 0 && start + 2 * length < audio.waveform.getNumSamples());
    const auto* x = audio.waveform.getReadPointer(0, start);
    const auto match = [&](int lag) {
        double sum = 0.0, a = 0.0, b = 0.0;
        for (int i = 0; i < length; ++i)
        {
            sum += x[i] * x[i + lag];
            a += x[i] * x[i];
            b += x[i + lag] * x[i + lag];
        }
        return sum / std::sqrt(a * b + 1.0e-12);
    };
    // The first strong peak, so not a multiple of the period.
    double best = 0.0;
    for (int lag = 60; lag < 400; ++lag)
        best = std::max(best, match(lag));
    CHECK(best > 0.7);
    for (int lag = 60; lag < 400; ++lag)
        if (match(lag) > best * 0.95 && match(lag) >= match(lag + 1) && match(lag) >= match(lag - 1))
        {
            const double l = match(lag - 1), c = match(lag), r = match(lag + 1);
            const double period = lag + 0.5 * (l - r) / (l - 2.0 * c + r);
            return 69.0 + 12.0 * std::log2(audio.sampleRate / period / 440.0);
        }
    CHECK(false);
    return 0.0;
}
bool isNear(double a, double b, double tolerance) { return std::abs(a - b) < tolerance; }
double pitch(const juce::var& note) { return static_cast<double>(note["pitch"]); }
juce::String edit(const juce::var& note, const juce::String& change)
{
    return "{\"id\":" + note["id"].toString() + "," + change + "}";
}
double loudness(const Project& project, int firstFrame, int lastFrame)
{
    const auto& audio = project.getAudioData().waveform;
    const int first = firstFrame * HOP_SIZE, last = lastFrame * HOP_SIZE;
    CHECK(first >= 0 && last > first && last <= audio.getNumSamples());
    return audio.getRMSLevel(0, first, last - first);
}

// Gives the take a breath in the gap after its first note and a sibilant in
// the middle of its third, as analysis would label them.
struct Noise { int breathStart, breathEnd, sibilantStart, sibilantEnd; };
Noise addNoise(Project& project)
{
    auto& audio = project.getAudioData();
    const auto& notes = project.getNotes();
    Noise noise{notes[0].getEndFrame() + 1, notes[1].getStartFrame() - 1, 0, 0};
    CHECK(noise.breathEnd - noise.breathStart >= 4);
    const int middle = (notes[2].getStartFrame() + notes[2].getEndFrame()) / 2;
    noise.sibilantStart = middle - 6;
    noise.sibilantEnd = middle + 6;
    audio.breathSibilance.assign(static_cast<size_t>(audio.getNumFrames()), 0);
    for (int f = noise.breathStart; f < noise.breathEnd; ++f)
        audio.breathSibilance[static_cast<size_t>(f)] = breathsibilance::Breath;
    for (int f = noise.sibilantStart; f < noise.sibilantEnd; ++f)
        audio.breathSibilance[static_cast<size_t>(f)] = breathsibilance::Sibilance;
    juce::Random random(1);
    for (int i = noise.breathStart * HOP_SIZE; i < noise.breathEnd * HOP_SIZE; ++i)
    {
        const float value = 0.05f * (random.nextFloat() * 2.0f - 1.0f);
        for (auto* buffer : {&audio.waveform, &audio.originalWaveform})
            if (i < buffer->getNumSamples())
                buffer->setSample(0, i, value);
    }
    return noise;
}

void testLevelsBreathsAndStructure(MainComponent& main)
{
    auto& project = *main.getProject();
    const auto noise = addNoise(project);
    const juce::AudioBuffer<float> recorded(project.getAudioData().waveform);
    const auto soundsAsRecorded = [&](float tolerance) {
        const auto& now = project.getAudioData().waveform;
        CHECK(now.getNumSamples() == recorded.getNumSamples());
        for (int i = 0; i < now.getNumSamples(); ++i)
            CHECK(std::abs(now.getSample(0, i) - recorded.getSample(0, i)) <= tolerance);
    };
    const auto isUndone = [&](const char* name) {
        CHECK(ok("get_state")["undo"].toString() == name);
        CHECK(ok("history", R"({"action":"undo"})")["undone"][0].toString() == name);
        CHECK(!ok("get_state").hasProperty("undo")); // it was one step
    };

    // Breaths.
    auto breaths = ok("get_breaths")["breaths"];
    CHECK(breaths.size() == 1);
    const auto notes = ok("get_notes")["notes"];
    CHECK(breaths[0]["note_id"] == notes[1]["id"]); // the note it leads into
    CHECK(static_cast<double>(breaths[0]["level_db"]) == 0.0);
    const int b0 = noise.breathStart + 1, b1 = noise.breathEnd - 1;
    const double breathBefore = loudness(project, b0, b1);
    CHECK(breathBefore > 0.01);
    auto done = ok("edit_breaths", R"({"all_level_db":-6.0206})");
    CHECK(static_cast<int>(done["changed"]) == 1 && done["render"].toString() == "done");
    CHECK(isNear(loudness(project, b0, b1) / breathBefore, 0.5, 0.01));
    CHECK(isNear(static_cast<double>(ok("get_breaths")["breaths"][0]["level_db"]), -6.021, 0.002));
    isUndone("Change Breath Level");
    soundsAsRecorded(1.0e-5f);
    const auto breathId = breaths[0]["id"].toString();
    ok("edit_breaths", "{\"edits\":[{\"id\":" + breathId + ",\"level_db\":-60}]}");
    CHECK(loudness(project, b0, b1) < breathBefore * 0.002);
    isUndone("Change Breath Level");
    for (const auto& bad : {juce::String("{}"), juce::String(R"({"all_level_db":30})"), juce::String(R"({"edits":[]})"),
                            juce::String(R"({"edits":[{"id":123456,"level_db":0}]})"),
                            "{\"edits\":[{\"id\":" + breathId + "}]}",
                            "{\"all_level_db\":0,\"edits\":[{\"id\":" + breathId + ",\"level_db\":0}]}"})
        refused("edit_breaths", bad);
    CHECK(!ok("get_state").hasProperty("undo"));

    // Sibilants of every note at half; the voice around them stays.
    const double sibilantBefore = loudness(project, noise.sibilantStart + 2, noise.sibilantEnd - 2);
    const int voice = noise.sibilantEnd + 3;
    const double voiceBefore = loudness(project, voice, voice + 6);
    CHECK(static_cast<bool>(notes[2]["has_sibilants"]) && !notes[0].hasProperty("has_sibilants"));
    done = ok("edit_notes", R"({"all":{"sibilant_balance":-50}})");
    CHECK(static_cast<int>(done["changed"]) == notes.size());
    CHECK(isNear(loudness(project, noise.sibilantStart + 2, noise.sibilantEnd - 2) / sibilantBefore, 0.5, 0.01));
    CHECK(isNear(loudness(project, voice, voice + 6) / voiceBefore, 1.0, 0.001));
    CHECK(isNear(static_cast<double>(ok("get_notes")["notes"][2]["sibilant_balance"]), -50.0, 0.01));
    isUndone("Change Sibilant Balance");
    soundsAsRecorded(1.0e-5f);

    // Level alone, then level and pitch together: still one step.
    const int n0 = project.getNotes()[1].getStartFrame() + 10, n1 = project.getNotes()[1].getEndFrame() - 10;
    const double noteBefore = loudness(project, n0, n1);
    ok("edit_notes", "{\"edits\":[" + edit(notes[1], "\"level_db\":-6.0206") + "]}");
    CHECK(isNear(loudness(project, n0, n1) / noteBefore, 0.5, 0.005));
    isUndone("Change Note Level");
    done = ok("edit_notes", "{\"edits\":[" + edit(notes[1], "\"level_db\":-12.0412,\"shift\":2") + "]}");
    CHECK(static_cast<int>(done["changed"]) == 1 && done["render"].toString() == "done");
    CHECK(isNear(heardPitch(project, notes[1]), pitch(notes[1]) + 2.0, 0.4));
    CHECK(isNear(loudness(project, n0, n1) / noteBefore, 0.25, 0.06));
    CHECK(isNear(static_cast<double>(ok("get_notes")["notes"][1]["level_db"]), -12.041, 0.002));
    isUndone("Edit Notes");
    CHECK(isNear(heardPitch(project, notes[1]), pitch(notes[1]), 0.4));
    CHECK(isNear(loudness(project, n0, n1) / noteBefore, 1.0, 0.02));
    for (const auto* bad : {R"({"all":{"pitch":60}})", R"({"all":{}})", R"({"all":5})", R"({"all":{"level_db":-61}})",
                            R"({"all":{"sibilant_balance":-101}})", R"({"all":{"shift":1},"edits":[{"id":1,"shift":1}]})"})
        refused("edit_notes", bad);
    CHECK(!ok("get_state").hasProperty("undo"));
    std::cout << "  Sets levels, breaths and sibilants\n" << std::flush;

    // Splitting one note twice and another once: one step, and no change to
    // the sound. The first part keeps its id.
    const juce::AudioBuffer<float> beforeSplit(project.getAudioData().waveform);
    const auto at = [&](int note, double part) {
        const double start = notes[note]["start"], end = notes[note]["end"];
        return juce::String(start + (end - start) * part, 4);
    };
    const auto original = juce::JSON::toString(ok("get_notes")["notes"]);
    done = ok("restructure_notes", "{\"splits\":[{\"id\":" + notes[1]["id"].toString() + ",\"at_seconds\":["
                                       + at(1, 0.7) + "," + at(1, 0.3) + "]},{\"id\":" + notes[3]["id"].toString()
                                       + ",\"at_seconds\":[" + at(3, 0.5) + "]}]}");
    auto after = ok("get_notes")["notes"];
    CHECK(after.size() == notes.size() + 3);
    const auto parts = done["splits"][0]["parts"];
    CHECK(parts.size() == 3 && parts[0] == notes[1]["id"] && done["splits"][1]["parts"].size() == 2);
    for (int i = 0; i < 3; ++i)
        CHECK(after[1 + i]["id"] == parts[i]); // in order of time
    CHECK(after[1]["end"] == after[2]["start"] && after[2]["end"] == after[3]["start"]);
    CHECK(after[1]["start"] == notes[1]["start"] && after[3]["end"] == notes[1]["end"]);
    for (int i = 0; i < beforeSplit.getNumSamples(); ++i)
        CHECK(project.getAudioData().waveform.getSample(0, i) == beforeSplit.getSample(0, i));

    // A part can now be moved on its own.
    ok("edit_notes", "{\"edits\":[" + edit(after[2], "\"shift\":-2") + "]}");
    CHECK(isNear(pitch(ok("get_notes")["notes"][2]), pitch(after[2]) - 2.0, 0.002));
    ok("history", R"({"action":"undo"})");

    // And the three parts joined again, whatever order they are named in.
    done = ok("restructure_notes", "{\"merges\":[[" + parts[2].toString() + "," + parts[0].toString() + ","
                                       + parts[1].toString() + "]]}");
    CHECK(done["merged_ids"][0] == notes[1]["id"]);
    auto merged = ok("get_notes")["notes"];
    CHECK(merged.size() == notes.size() + 1);
    CHECK(merged[1]["start"] == notes[1]["start"] && merged[1]["end"] == notes[1]["end"]);
    CHECK(isNear(pitch(merged[1]), pitch(notes[1]), 0.1));

    // Refused whole: nothing before the bad entry is done either.
    const auto now = juce::JSON::toString(ok("get_notes"));
    const auto goodSplit = "{\"id\":" + merged[1]["id"].toString() + ",\"at_seconds\":[" + at(1, 0.5) + "]}";
    for (const auto& bad :
         {juce::String("{}"), "{\"splits\":[" + goodSplit + ",{\"id\":" + merged[0]["id"].toString() + ",\"at_seconds\":[99]}]}",
          "{\"splits\":[" + goodSplit + "," + goodSplit + "]}",
          "{\"splits\":[" + goodSplit + "],\"merges\":[[" + merged[1]["id"].toString() + "," + merged[2]["id"].toString() + "]]}",
          "{\"splits\":[" + goodSplit + "],\"merges\":[[" + merged[0]["id"].toString() + "," + merged[2]["id"].toString() + "]]}",
          "{\"merges\":[[" + merged[0]["id"].toString() + "]]}", juce::String(R"({"merges":[[999998,999999]]})")})
        refused("restructure_notes", bad);
    CHECK(juce::JSON::toString(ok("get_notes")) == now);

    CHECK(ok("history", R"({"action":"undo","steps":2})")["undone"][1].toString() == "Split Notes");
    CHECK(juce::JSON::toString(ok("get_notes")["notes"]) == original);
    ok("history", R"({"action":"redo","steps":2})");
    CHECK(ok("get_notes")["notes"].size() == merged.size());
    ok("history", R"({"action":"undo","steps":2})");
    CHECK(juce::JSON::toString(ok("get_notes")["notes"]) == original);
    std::cout << "  Splits and merges notes\n" << std::flush;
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
    const auto recording = folder.getChildFile("take.wav");
    const auto projectFile = folder.getChildFile("take.pitchnet");
    writeRecording(recording);
    writeVocalProject(recording, projectFile);

    auto window = std::make_unique<MainComponent>(true);
    auto& main = *window;
    main.setSize(1300, 760);
    const bool wasOn = AppConnection::findSessions().size() == 1;
    if (wasOn)
        toggleAiAccess(main);
    CHECK(refused("get_state").contains("AI access")); // off means off
    toggleAiAccess(main);

    CHECK(!static_cast<bool>(ok("get_state")["recording_open"]));
    CHECK(refused("get_notes").contains("No recording"));
    main.openFileFromPath(projectFile);
    waitFor([&] { return main.getProject()->getProjectFilePath() == projectFile; }, 60);

    auto notes = ok("get_notes"); // waits for the window to finish opening
    auto state = ok("get_state");
    CHECK(state["status"].toString() == "ready" && state["type"].toString() == "vocal");
    CHECK(state["project_file"].toString() == "take.pitchnet");
    CHECK(static_cast<int>(state["note_count"]) == notes["notes"].size());
    CHECK(state["revision"] == notes["revision"] && !state.hasProperty("undo"));
    const auto first = notes["notes"][0], second = notes["notes"][1], third = notes["notes"][2];
    CHECK(isNear(pitch(first), 57.0, 0.3) && first["name"].toString().startsWith("A3"));
    CHECK(isNear(heardPitch(*main.getProject(), first), 57.0, 0.4));
    std::cout << "  Reads the open take\n" << std::flush;

    // Part of the notes.
    CHECK(ok("get_notes", R"({"limit":1,"offset":1})")["notes"][0]["id"] == second["id"]);
    CHECK(static_cast<int>(ok("get_notes", R"({"limit":1,"offset":1})")["next_offset"]) == 2);
    CHECK(ok("get_notes", "{\"from_seconds\":" + second["start"].toString() + ",\"to_seconds\":"
                              + second["end"].toString() + "}")["notes"].size() == 1);
    CHECK(ok("get_notes", R"({"selected_only":true})")["notes"].size() == 0);
    refused("get_notes", R"({"limit":0})");
    refused("get_notes", R"({"from_seconds":"x"})");

    // Two notes in one call: one step, one render, and the sound follows.
    auto* button = findChild<AiAccessButton>(main);
    CHECK(button != nullptr && button->isVisible());
    const int idleWidth = button->getWidth();
    main.getProject()->getNotes()[2].setSelected(true); // the user's selection
    const auto revision = notes["revision"].toString();
    auto done = ok("edit_notes", "{\"expected_revision\":" + revision + ",\"edits\":["
                                     + edit(first, "\"shift\":2") + "," + edit(second, "\"pitch\":62.25") + "]}");
    CHECK(static_cast<int>(done["changed"]) == 2 && done["render"].toString() == "done");
    CHECK(button->getWidth() > idleWidth + 50); // "Changed 2 notes" in place of "AI"
    notes = ok("get_notes");
    CHECK(done["revision"] == notes["revision"] && notes["revision"].toString() != revision);
    CHECK(isNear(pitch(notes["notes"][0]), pitch(first) + 2.0, 0.002));
    CHECK(isNear(pitch(notes["notes"][1]), 62.25, 0.002));
    CHECK(notes["notes"][1]["name"].toString() == "D4 +25c");
    CHECK(pitch(notes["notes"][2]) == pitch(third));
    CHECK(isNear(static_cast<double>(notes["notes"][0]["original_pitch"]), pitch(first), 0.002));
    CHECK(static_cast<bool>(notes["notes"][2]["selected"]) && !notes["notes"][0].hasProperty("selected"));
    CHECK(isNear(heardPitch(*main.getProject(), first), 59.0, 0.4));
    CHECK(isNear(heardPitch(*main.getProject(), second), 62.25, 0.4));
    CHECK(isNear(heardPitch(*main.getProject(), third), 64.0, 0.4));
    CHECK(ok("get_state")["undo"].toString() == "Set Note Pitch");
    std::cout << "  Edits two notes in one step, and they sound right\n" << std::flush;

    // Refused, and nothing half done.
    const auto unchanged = [&, now = juce::JSON::toString(notes)] {
        CHECK(juce::JSON::toString(ok("get_notes")) == now);
    };
    CHECK(refused("edit_notes", "{\"expected_revision\":" + revision + ",\"edits\":["
                                    + edit(first, "\"shift\":1") + "]}").contains("has changed"));
    for (const auto& bad : {edit(first, "\"shift\":60"), edit(first, "\"pitch\":60,\"shift\":1"),
                            edit(first, "\"pitch\":\"60\""), edit(first, "\"vibrato\":1"),
                            juce::String(R"({"id":999999,"shift":1})"), juce::String(R"({"shift":1})"),
                            juce::String("5"), edit(second, "\"shift\":1")})
        refused("edit_notes", "{\"edits\":[" + edit(second, "\"shift\":1") + "," + bad + "]}");
    refused("edit_notes", R"({"edits":[]})");
    refused("edit_notes");
    unchanged();
    done = ok("edit_notes", "{\"edits\":[" + edit(first, "\"shift\":0") + "]}");
    CHECK(static_cast<int>(done["changed"]) == 0);
    unchanged(); // no empty undo step either
    std::cout << "  Refuses bad and outdated edits whole\n" << std::flush;

    // Undo and redo, and the user's own Undo command on an AI edit.
    done = ok("history", R"({"action":"undo"})");
    CHECK(done["undone"][0].toString() == "Set Note Pitch" && done["render"].toString() == "done");
    CHECK(pitch(ok("get_notes")["notes"][0]) == pitch(first));
    CHECK(isNear(heardPitch(*main.getProject(), first), 57.0, 0.4));
    ok("history", R"({"action":"redo"})");
    CHECK(isNear(pitch(ok("get_notes")["notes"][1]), 62.25, 0.002));
    CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(CommandIDs::undo)));
    CHECK(pitch(ok("get_notes")["notes"][1]) == pitch(second));
    CHECK(refused("history", R"({"action":"undo"})").contains("nothing to undo"));
    refused("history", R"({"action":"wipe"})");
    std::cout << "  Undoes and redoes, from either side\n" << std::flush;

    // Calls that arrive together run one after the other.
    {
        Call a("edit_notes", "{\"edits\":[" + edit(first, "\"shift\":1") + "]}");
        Call b("edit_notes", "{\"edits\":[" + edit(first, "\"shift\":1") + "]}");
        CHECK(!a.get().isError && !b.get().isError);
        CHECK(isNear(pitch(ok("get_notes")["notes"][0]), pitch(first) + 2.0, 0.002));
    }

    // Under an open Correct Pitch popup an edit waits until it is closed.
    {
        auto* view = findChild<PianoRollWorkspaceView>(main);
        view->showPitchCenterPopup();
        CHECK(QuantizePitchDialog::isPopupOpen());
        CHECK(ok("get_state")["status"].toString() == "busy");
        Call waiting("edit_notes", "{\"edits\":[" + edit(first, "\"shift\":-2") + "]}");
        juce::MessageManager::getInstance()->runDispatchLoopUntil(500);
        CHECK(!waiting.isDone());
        view->dismissPitchCenterPopup();
        CHECK(!waiting.get().isError);
        CHECK(isNear(pitch(ok("get_notes")["notes"][0]), pitch(first), 0.002));
    }
    std::cout << "  Waits its turn\n" << std::flush;

    // An instrument take is refused, not mangled.
    main.openFileFromPath(recording);
    waitFor([&] { return main.getProject()->isPolyphonic(); }, 120);
    CHECK(refused("get_notes").contains("polyphonic"));
    CHECK(ok("get_state")["type"].toString() == "polyphonic");

    // Switched off, then closed with a call still waiting.
    toggleAiAccess(main);
    CHECK(refused("get_state").contains("AI access"));
    toggleAiAccess(main);
    main.openFileFromPath(projectFile);
    waitFor([&] { return main.getProject()->getProjectFilePath() == projectFile; }, 60);
    testLevelsBreathsAndStructure(main);
    const auto last = ok("get_notes")["notes"][0];
    findChild<PianoRollWorkspaceView>(main)->showPitchCenterPopup();
    Call cut("edit_notes", "{\"edits\":[" + edit(last, "\"shift\":3") + "]}");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(300);
    CHECK(!cut.isDone());
    if (!wasOn)
        toggleAiAccess(main); // leaves the setting as it was found
    window.reset();
    CHECK(cut.get().isError);
    CHECK(AppConnection::findSessions().empty());

    // Closed while an edit is rendering, at different stages of the render.
    // Messages still run afterwards, as in a DAW that closes the plug-in.
    for (const int delay : {1, 40, 80, 160, 320})
    {
        auto closing = std::make_unique<MainComponent>(true);
        closing->setSize(1300, 760);
        closing->openFileFromPath(projectFile);
        waitFor([&] { return closing->getProject()->getProjectFilePath() == projectFile
                             && !closing->getProject()->getNotes().empty(); }, 60);
        auto* view = findChild<PianoRollWorkspaceView>(*closing);
        CHECK(closing->perform(juce::ApplicationCommandTarget::InvocationInfo(CommandIDs::selectAll)));
        auto& project = *closing->getProject();
        std::vector<Note*> all;
        std::vector<float> from, to;
        for (auto& note : project.getNotes())
        {
            all.push_back(&note);
            from.push_back(note.getMidiNote());
            to.push_back(note.getMidiNote() + 3.0f);
        }
        view->getPianoRoll().applyAction(std::make_unique<MultiNoteMidiNudgeAction>(
            project, all, from, to, [&project](const std::vector<Note*>&) {
                PitchCurveProcessor::rebuildBaseFromNotes(project);
                project.markNoteEditDirtyRange(0, project.getAudioData().getNumFrames());
            }));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(delay);
        closing.reset();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(700);
    }
    std::cout << "  Closes during a render\n" << std::flush;

    // What the panel copies: a request for the apps that can set themselves
    // up, plain settings for the others.
    const auto program = folder.getChildFile("Pitch Net");
    const auto quoted = "\"" + program.getFullPathName() + "\" --mcp";
    CHECK(AiAccessPanel::getSetup(AiAccessPanel::App::claude, program)
              .contains("claude mcp add --scope user pitchnet -- " + quoted));
    CHECK(AiAccessPanel::getSetup(AiAccessPanel::App::codex, program)
              .contains("codex mcp add pitchnet -- " + quoted));
    const auto settings = juce::JSON::parse(AiAccessPanel::getSetup(AiAccessPanel::App::other, program));
    CHECK(settings["mcpServers"]["pitchnet"]["command"].toString() == program.getFullPathName());
    CHECK(settings["mcpServers"]["pitchnet"]["args"][0].toString() == "--mcp");

    CHECK(folder.deleteRecursively());
    TimecodeFont::shutdown();
    AppFont::shutdown();
    std::cout << "AI command UI tests passed\n";
}
