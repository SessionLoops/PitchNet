#pragma once

#include "../../JuceHeader.h"
#include <functional>

namespace LevelingDialog {

// The leveling macro: how far quiet notes come up to the notes' average level
// and loud ones down to it (0..100 %). Callbacks as QuantizeTimeDialog's.
void showPopup(juce::Component *parent, juce::Rectangle<int> anchorBounds,
               std::function<void(float quietUp, float loudDown)> onPreview,
               std::function<void(bool accepted, float quietUp, float loudDown)> onComplete);

void dismissPopup();

} // namespace LevelingDialog
