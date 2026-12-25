// Opens, saves and reopens an analyzed recording in the standalone window, and
// the same project without note ids, as older versions wrote it.
#include "../Source/Audio/EditorController.h"
#include "../Source/Models/ProjectSerializer.h"
#include "../Source/UI/Commands.h"
#include "../Source/UI/MainComponent.h"
#include "../Source/Utils/Localization.h"
#include "../Source/Utils/UI/TimecodeFont.h"
#include "TestAssert.h"

#include <cmath>
#include <functional>
#include <iostream>
#include <set>

namespace
{
void waitFor(const std::function<bool()>& done, int seconds)
{
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(seconds * 1000);
    while (!done())
    {
        CHECK(juce::Time::getMillisecondCounter() < end);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(300);
}

// Four sung-like tones with short gaps.
void writeRecording(const juce::File& file)
{
    constexpr double rate = 44100.0;
    constexpr int length = static_cast<int>(rate * 0.8);
    juce::AudioBuffer<float> audio(1, length * 4);
    audio.clear();
    const double midi[] = {57.0, 60.0, 64.0, 59.0};
    for (int n = 0; n < 4; ++n)
    {
        double phase = 0.0;
        const int sounding = static_cast<int>(rate * 0.68);
        for (int i = 0; i < sounding; ++i)
        {
            const double t = i / rate;
            const double hz = 440.0 * std::pow(2.0, (midi[n] - 69.0 + 0.2 * std::sin(34.0 * t)) / 12.0);
            phase += juce::MathConstants<double>::twoPi * hz / rate;
            double value = 0.0;
            for (int h = 1; h <= 12; ++h)
                value += std::sin(phase * h) / h;
            const double fade = std::min({1.0, i / 1500.0, (sounding - i) / 3000.0});
            audio.setSample(0, n * length + i, static_cast<float>(0.2 * fade * value));
        }
    }
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto writer = format.createWriterFor(stream, juce::AudioFormatWriterOptions{}
        .withSampleRate(rate).withNumChannels(1).withBitsPerSample(16));
    CHECK(writer != nullptr);
    CHECK(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
}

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
    {
        // Vocal analysis: the window would take these tones for an instrument.
        EditorController controller{false};
        controller.reloadInferenceModels(false);
        bool done = false;
        controller.loadAudioFileAsync(recording, [](double, const juce::String&) {},
                                      [&](const juce::AudioBuffer<float>&) { done = true; }, [] {});
        waitFor([&] { return done; }, 180);
        auto* project = controller.getProject();
        CHECK(project != nullptr && project->getNotes().size() >= 4);
        CHECK(ProjectSerializer::saveToFile(*project, current));
    }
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
