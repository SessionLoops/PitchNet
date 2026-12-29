#pragma once

#include "../../JuceHeader.h"
#include "../../Audio/Polyphonic/NoteShape.h"

#include <functional>

namespace NoteShapeDialog {

// Fades and attack speed of the selected notes. Callbacks as LevelingDialog's.
void showPopup(juce::Component *parent, juce::Rectangle<int> anchorBounds,
               const NoteShape &initial,
               std::function<void(const NoteShape &)> onPreview,
               std::function<void(bool accepted, const NoteShape &)> onComplete);

void dismissPopup();

} // namespace NoteShapeDialog
