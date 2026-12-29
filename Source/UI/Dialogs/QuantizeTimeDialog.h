#pragma once

#include "../../JuceHeader.h"
#include "../../Utils/TimeGrid.h"
#include <functional>

namespace QuantizeTimeDialog {

// The timing macro: a grid (a note value, or the hits of one of `tracks`) and how far the notes go to it.
// onPreview: drawn while the slider moves; onComplete: OK (true) or anything
// else that closes the popup (false).
void showPopup(juce::Component *parent, juce::Rectangle<int> anchorBounds,
               double initialQuarterNotes, const juce::StringArray &tracks,
               std::function<void(float percent, TimeGrid grid)> onPreview,
               std::function<void(bool accepted, float percent, TimeGrid grid)> onComplete);

// Picks an entry of the open popup's grid menu: the note values, then the tracks.
void chooseGrid(int index);

// Cancels the active preview, if any, and removes its popup.
void dismissPopup();

} // namespace QuantizeTimeDialog
