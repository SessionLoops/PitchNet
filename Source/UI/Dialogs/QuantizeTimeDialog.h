#pragma once

#include "../../JuceHeader.h"
#include <functional>

namespace QuantizeTimeDialog {

// The timing macro: a grid (in quarter notes) and how far the notes go to it.
// onPreview: drawn while the slider moves; onComplete: OK (true) or anything
// else that closes the popup (false).
void showPopup(juce::Component *parent, juce::Rectangle<int> anchorBounds,
               double initialQuarterNotes,
               std::function<void(float percent, double quarterNotes)> onPreview,
               std::function<void(bool accepted, float percent, double quarterNotes)> onComplete);

// Cancels the active preview, if any, and removes its popup.
void dismissPopup();

} // namespace QuantizeTimeDialog
