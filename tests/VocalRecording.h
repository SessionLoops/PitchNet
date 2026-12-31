#pragma once

// A short made-up recording for tests that open a real take in the window.

#include "../Source/Audio/EditorController.h"
#include "../Source/Models/ProjectSerializer.h"
#include "TestAssert.h"

#include <algorithm>
#include <cmath>
#include <functional>

inline void waitFor(const std::function<bool()>& done, int seconds)
{
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(seconds * 1000);
    while (!done())
    {
        CHECK(juce::Time::getMillisecondCounter() < end);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(300);
}

// Four sung-like tones with short gaps, the first long enough for a breath.
inline void writeRecording(const juce::File& file)
{
    constexpr double rate = 44100.0;
    constexpr int length = static_cast<int>(rate * 0.8);
    juce::AudioBuffer<float> audio(1, length * 4);
    audio.clear();
    const double midi[] = {57.0, 60.0, 64.0, 59.0};
    for (int n = 0; n < 4; ++n)
    {
        double phase = 0.0;
        const int sounding = static_cast<int>(rate * (n == 0 ? 0.5 : 0.68));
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

// Analyzes the recording as a vocal and saves it as a project. (The window
// itself would take these tones for an instrument.)
inline void writeVocalProject(const juce::File& recording, const juce::File& projectFile)
{
    EditorController controller{false};
    controller.reloadInferenceModels(false);
    bool done = false;
    controller.loadAudioFileAsync(recording, [](double, const juce::String&) {},
                                  [&](const juce::AudioBuffer<float>&) { done = true; }, [] {});
    waitFor([&] { return done; }, 180);
    auto* project = controller.getProject();
    CHECK(project != nullptr && project->getNotes().size() >= 4);
    CHECK(ProjectSerializer::saveToFile(*project, projectFile));
}
