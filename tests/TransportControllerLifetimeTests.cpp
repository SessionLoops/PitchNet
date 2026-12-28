// A host may render through a temporary plug-in instance and delete it at once
// (Cubase: Make Extension Permanent). Transport messages the instance queued
// must not reach into it afterwards.

#include "../Source/Audio/Engine/PluginTransportController.h"
#include "TestAssert.h"
#include <cstring>
#include <iostream>
#include <new>

namespace
{
struct PlayHead : juce::AudioPlayHead
{
    bool playing = false;
    double seconds = 0.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying(playing);
        info.setTimeInSeconds(seconds);
        info.setBpm(120.0);
        return info;
    }
};

void pump() { juce::MessageManager::getInstance()->runDispatchLoopUntil(50); }

// The controller lives in memory we own, so what a late message would read
// after its destruction is the same on every run.
struct Instance
{
    alignas(PluginTransportController) unsigned char memory[sizeof(PluginTransportController)];
    PluginTransportController* controller = new (memory) PluginTransportController;
    void destroy()
    {
        controller->~PluginTransportController();
        std::memset(memory, 0x6e, sizeof(memory));
    }
};
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    PlayHead playHead;
    {
        Instance offline; // no editor, as in an offline render
        playHead.playing = true;
        playHead.seconds = 1.0;
        offline.controller->processBlock(&playHead, 44100.0);
        offline.destroy();
        pump();
        std::cout << "  Deleted with messages queued, no editor\n";
    }
    {
        Instance live; // callbacks installed by an editor
        int calls = 0;
        live.controller->setPlayStateCallback([&](bool) { ++calls; });
        live.controller->setPositionCallback([&](double) { ++calls; });
        playHead.seconds = 2.0;
        live.controller->processBlock(&playHead, 44100.0);
        live.destroy();
        pump();
        CHECK(calls == 0);
        std::cout << "  Deleted with messages queued, editor callbacks\n";
    }
    {
        PluginTransportController controller; // still reports each change once
        int starts = 0, stops = 0;
        double position = 0.0;
        controller.setPlayStateCallback([&](bool playing) { ++(playing ? starts : stops); });
        controller.setPositionCallback([&](double seconds) { position = seconds; });
        playHead.seconds = 3.0;
        controller.processBlock(&playHead, 44100.0);
        pump();
        controller.processBlock(&playHead, 44100.0);
        pump();
        CHECK(starts == 1 && stops == 0 && position == 3.0);
        playHead.playing = false;
        controller.processBlock(&playHead, 44100.0);
        pump();
        CHECK(starts == 1 && stops == 1);
        std::cout << "  Reports play state and position\n";
    }
    std::cout << "TransportControllerLifetimeTests passed\n";
}
