// AI access from end to end: the bridge's tool calls, over the real
// connection, against a take open in the standalone window.
#include "../Source/Mcp/AppConnection.h"
#include "../Source/Mcp/McpBridge.h"
#include "../Source/UI/AiAccess.h"
#include "../Source/UI/Commands.h"
#include "../Source/UI/Dialogs/QuantizePitchDialog.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/UI/PianoRollWorkspaceView.h"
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
                            edit(first, "\"pitch\":\"60\""), edit(first, "\"level_db\":1"),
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
