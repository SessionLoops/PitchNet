// Opens, saves and reopens an analyzed recording in the standalone window, and
// the same project without note ids, as older versions wrote it.
#include "../Source/UI/Commands.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "TestAssert.h"
#include "VocalRecording.h"

#include <cmath>
#include <functional>
#include <iostream>
#include <set>

namespace
{
struct Saved
{
    int start, end;
    float midi;
    bool operator==(const Saved& o) const
    {
        return start == o.start && end == o.end && std::abs(midi - o.midi) < 0.001f;
    }
};
std::vector<Saved> notes(MainComponent& main)
{
    std::vector<Saved> all;
    for (const auto& n : main.getProject()->getNotes())
        all.push_back({n.getStartFrame(), n.getEndFrame(), n.getMidiNote()});
    return all;
}
std::vector<juce::int64> ids(MainComponent& main)
{
    std::vector<juce::int64> all;
    for (const auto& n : main.getProject()->getNotes())
        all.push_back(n.getId());
    CHECK(std::set<juce::int64>(all.begin(), all.end()).size() == all.size());
    return all;
}
void command(MainComponent& main, juce::CommandID id)
{
    CHECK(main.perform(juce::ApplicationCommandTarget::InvocationInfo(id)));
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
}
void save(MainComponent& main, const juce::File& file)
{
    main.getProject()->setProjectFilePath(file);
    file.deleteFile();
    command(main, CommandIDs::saveProject);
    waitFor([&] { return file.getSize() > 0; }, 30);
}
void open(MainComponent& main, const juce::File& file)
{
    const auto* previous = main.getProject();
    waitFor([&] {
        auto* project = main.getProject();
        if (project == previous)
            main.openFileFromPath(file); // ignored while the last one still loads
        project = main.getProject();
        return project && project != previous && project->getProjectFilePath() == file && !project->getNotes().empty();
    }, 120);
}
void removeIds(const juce::var& value)
{
    if (auto* object = value.getDynamicObject())
    {
        object->removeProperty("id");
        for (const auto& property : object->getProperties())
            removeIds(property.value);
    }
    else if (auto* array = value.getArray())
        for (const auto& item : *array)
            removeIds(item);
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
    const auto recording = folder.getChildFile("take.wav");
    const auto current = folder.getChildFile("current.pitchnet");
    const auto older = folder.getChildFile("older.pitchnet");
    writeRecording(recording);
    std::vector<Saved> before;
    std::vector<juce::int64> savedIds;
    writeVocalProject(recording, current);
    {
        MainComponent main{true};
        main.setSize(1300, 760);
        open(main, current);
        std::cout << "  Opened " << notes(main).size() << " analyzed notes\n" << std::flush;
        save(main, current);
        before = notes(main);
        savedIds = ids(main);
    }
    {
        auto json = juce::JSON::parse(current);
        CHECK(json.isObject());
        CHECK(current.loadFileAsString().contains("\"id\""));
        removeIds(json);
        CHECK(older.replaceWithText(juce::JSON::toString(json)));
        CHECK(!older.loadFileAsString().contains("\"id\""));
    }
    {
        MainComponent main{true};
        main.setSize(1300, 760);
        open(main, current);
        CHECK(notes(main) == before);
        CHECK(ids(main) == savedIds);
        open(main, older); // over the project that is already open
        CHECK(notes(main) == before);
        const auto newIds = ids(main);
        CHECK(!main.getProject()->getNotes().empty());
        save(main, older);
        CHECK(older.loadFileAsString().contains("\"id\""));
        open(main, current);
        CHECK(ids(main) == savedIds);
        open(main, older);
        CHECK(notes(main) == before);
        CHECK(ids(main) == newIds);
    }
    CHECK(folder.deleteRecursively());
    TimecodeFont::shutdown();
    AppFont::shutdown();
    std::cout << "Project file UI tests passed\n";
}
