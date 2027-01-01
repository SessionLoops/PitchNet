// ProjectSerializer::saveToFile and loadFromFile report monotonic progress in
// [0, 1] while keeping the on-disk JSON format and round-tripped audio intact.
#include "../Source/Models/ProjectSerializer.h"
#include "TestAssert.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace
{
Project makeSampleProject()
{
    Project project;
    project.setName("Progress Test");
    project.setVolume(-1.5f);

    auto& audio = project.getAudioData();
    audio.sampleRate = 44100;

    // Large enough to cross multiple float-serialization progress chunks.
    constexpr int numChannels = 2;
    constexpr int numSamples = 80000;
    audio.waveform.setSize(numChannels, numSamples);
    audio.originalWaveform.setSize(numChannels, numSamples);
    for (int ch = 0; ch < numChannels; ++ch)
    {
        auto* dst = audio.waveform.getWritePointer(ch);
        auto* orig = audio.originalWaveform.getWritePointer(ch);
        for (int i = 0; i < numSamples; ++i)
        {
            const float v = std::sin(0.01f * static_cast<float>(i + ch * 17)) * 0.5f;
            dst[i] = v;
            orig[i] = v * 0.8f;
        }
    }

    audio.melSpectrogram.assign(120, std::vector<float>(80, -2.5f));
    for (size_t f = 0; f < audio.melSpectrogram.size(); ++f)
        audio.melSpectrogram[f][f % 80] = 0.25f;

    audio.f0.assign(120, 440.0f);
    audio.voicedMask.assign(120, true);
    return project;
}

void verifyProgressSequence(const std::vector<double>& values)
{
    CHECK(values.size() >= 4);
    CHECK(values.front() >= 0.0 && values.front() <= 0.05);
    CHECK(std::fabs(values.back() - 1.0) < 1e-9);

    bool hasIntermediate = false;
    for (size_t i = 0; i < values.size(); ++i)
    {
        CHECK(values[i] >= 0.0 && values[i] <= 1.0);
        if (values[i] > 0.05 && values[i] < 0.95)
            hasIntermediate = true;
        if (i > 0)
            CHECK(values[i] >= values[i - 1] - 1e-12);
    }
    CHECK(hasIntermediate);
}
} // namespace

int main()
{
    const auto project = makeSampleProject();
    const auto tempFile = juce::File::createTempFile(".pitchnet");

    std::vector<double> saveProgress;
    const bool saved = ProjectSerializer::saveToFile(
        project, tempFile,
        [&saveProgress](double p) { saveProgress.push_back(p); });
    CHECK(saved);
    CHECK(tempFile.existsAsFile());
    CHECK(tempFile.getSize() > 0);
    verifyProgressSequence(saveProgress);

    // Streaming writeToStream must match single-line JSON::toString byte-for-byte.
    {
        const auto expected = juce::JSON::toString(
            ProjectSerializer::toJson(project, true, true), /*allOnOneLine=*/true);
        const auto actual = tempFile.loadFileAsString();
        CHECK(actual == expected);
    }

    Project restored;
    std::vector<double> loadProgress;
    const bool loaded = ProjectSerializer::loadFromFile(
        restored, tempFile,
        [&loadProgress](double p) { loadProgress.push_back(p); });
    CHECK(loaded);
    verifyProgressSequence(loadProgress);

    CHECK(restored.getName() == project.getName());
    CHECK(std::fabs(restored.getVolume() - project.getVolume()) < 1e-5f);
    CHECK(restored.getAudioData().waveform.getNumChannels() == 2);
    CHECK(restored.getAudioData().waveform.getNumSamples() == 80000);
    CHECK(std::fabs(restored.getAudioData().waveform.getSample(0, 1234) -
                    project.getAudioData().waveform.getSample(0, 1234)) < 1e-5f);
    CHECK(std::fabs(restored.getAudioData().originalWaveform.getSample(1, 56789) -
                    project.getAudioData().originalWaveform.getSample(1, 56789)) < 1e-5f);
    CHECK(restored.getAudioData().melSpectrogram.size() == 120);
    CHECK(restored.getAudioData().melSpectrogram[5].size() == 80);
    CHECK(std::fabs(restored.getAudioData().melSpectrogram[5][5] - 0.25f) < 1e-5f);

    tempFile.deleteFile();

#if !JUCE_WINDOWS
    // Saving through a symlink preserves the symlink and existing file permissions.
    {
        namespace fs = std::filesystem;
        const auto targetFile = juce::File::createTempFile(".pitchnet");
        const auto linkFile = targetFile.getSiblingFile(
            targetFile.getFileNameWithoutExtension() + "_link.pitchnet");
        linkFile.deleteFile();

        Project initial;
        initial.setName("Initial");
        CHECK(ProjectSerializer::saveToFile(initial, targetFile));

        std::error_code ec;
        const auto targetPath = fs::path(targetFile.getFullPathName().toStdString());
        const auto linkPath = fs::path(linkFile.getFullPathName().toStdString());
        const auto expectedPerms =
            fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read;
        fs::permissions(targetPath, expectedPerms, fs::perm_options::replace, ec);
        CHECK(!ec);

        fs::create_symlink(targetPath, linkPath, ec);
        CHECK(!ec);

        Project updated;
        updated.setName("Updated Through Symlink");
        CHECK(ProjectSerializer::saveToFile(updated, linkFile));
        CHECK(linkFile.isSymbolicLink());
        CHECK(fs::status(targetPath, ec).permissions() == expectedPerms);
        CHECK(!ec);

        Project reloaded;
        CHECK(ProjectSerializer::loadFromFile(reloaded, targetFile));
        CHECK(reloaded.getName() == "Updated Through Symlink");

        linkFile.deleteFile();
        targetFile.deleteFile();
    }
#endif

    // Missing file fails cleanly even with a callback attached.
    {
        Project missing;
        bool callbackInvoked = false;
        CHECK(!ProjectSerializer::loadFromFile(
            missing, tempFile,
            [&callbackInvoked](double) { callbackInvoked = true; }));
        CHECK(callbackInvoked);
    }

    std::puts("ProjectSerializer progress tests passed");
    return 0;
}
