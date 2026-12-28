// A host can delete a plug-in instance while its analysis or render has a
// result queued for the message thread. The result must be dropped, not
// delivered to the deleted controller (#51).

#include "../Source/Audio/EditorController.h"
#include "../Source/Models/PolyphonicTake.h"
#include "TestAssert.h"
#include <algorithm>
#include <cstring>
#include <functional>
#include <iostream>
#include <new>

namespace
{
// Runs `start` on a controller, deletes the controller once the result is
// queued, and then lets the message thread run.
void deleteWithResultQueued(const char* name,
                            const std::function<void(EditorController&, int& delivered)>& start)
{
    // Memory we own: a late message that uses the controller finds the same
    // rubbish on every run, and one that writes to it is seen.
    alignas(EditorController) static unsigned char memory[sizeof(EditorController)];
    int delivered = 0;
    auto* controller = new (memory) EditorController(false);
    start(*controller, delivered);
    juce::Thread::sleep(300); // the worker is done; nothing has been dispatched
    controller->~EditorController();
    std::memset(memory, 0x6e, sizeof(memory));

    juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
    CHECK(delivered == 0);
    CHECK(std::all_of(std::begin(memory), std::end(memory),
                      [](unsigned char byte) { return byte == 0x6e; }));
    std::cout << "  " << name << "\n";
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;

    deleteWithResultQueued("Polyphonic restore", [](EditorController& controller, int& delivered) {
        controller.getProject()->setPendingPolyphonicRestore(std::make_shared<PolyphonicRestore>());
        controller.restorePolyphonicAsync(
            [&](std::shared_ptr<const PolyphonicTake>) { ++delivered; });
    });
    deleteWithResultQueued("Note segmentation", [](EditorController& controller, int& delivered) {
        controller.segmentIntoNotesAsync([&](Project&) { ++delivered; }, [&] { ++delivered; });
    });
    deleteWithResultQueued("Analysis", [](EditorController& controller, int& delivered) {
        controller.analyzeAudioAsync([&](Project&) { ++delivered; }, [&] { ++delivered; });
    });
    deleteWithResultQueued("Analysis in another mode", [](EditorController& controller, int& delivered) {
        controller.reanalyzeAsync({}, {}, [&](std::unique_ptr<Project>) { ++delivered; });
    });

    {
        // A live controller still delivers.
        EditorController controller(false);
        int delivered = 0;
        controller.segmentIntoNotesAsync([&](Project&) { ++delivered; }, [&] { ++delivered; });
        for (int i = 0; i < 100 && delivered < 2; ++i)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        CHECK(delivered == 2);
        std::cout << "  Delivered to a live controller\n";
    }
    std::cout << "EditorControllerLifetimeTests passed\n";
}
