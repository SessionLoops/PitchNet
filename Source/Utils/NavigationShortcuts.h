#pragma once

#include "../JuceHeader.h"
#include <array>
#include <optional>
#include <vector>

/**
 * The mouse gestures that move around the piano roll, which the user can
 * reassign in the Navigation Shortcuts popup, as Melodyne lets its shortcuts
 * be customised. Each wheel action is bound to one modifier combination.
 *
 * One set is shared by every editor in the process and stored in config.json,
 * so the standalone app and every plug-in instance navigate the same way.
 */
namespace NavigationShortcuts
{
// Held modifiers, as flags. "Command" is Cmd on macOS and Ctrl elsewhere.
enum Modifier : int
{
  None = 0,
  Command = 1,
  Shift = 2,
  Alt = 4
};

// A combination a wheel action can be bound to, or Unassigned.
enum class Binding : int
{
  Unassigned = -1,
  Plain = None,
  Shift = Modifier::Shift,
  Command = Modifier::Command,
  Alt = Modifier::Alt,
  CommandShift = Modifier::Command | Modifier::Shift,
  CommandAlt = Modifier::Command | Modifier::Alt,
  ShiftAlt = Modifier::Shift | Modifier::Alt,
};

enum class WheelAction : int
{
  ScrollVertical = 0,
  ScrollHorizontal,
  ZoomHorizontal,
  ZoomVertical,
  Count
};

enum class MiddleDragAction : int
{
  Scrub = 0, // move the playback cursor (Reaper)
  Pan,       // the hand tool: drag the view around
};

struct Shortcuts
{
  std::array<Binding, static_cast<size_t>(WheelAction::Count)> wheel{
      Binding::Plain, Binding::Shift, Binding::Command, Binding::CommandShift};
  // The wheel over the time ruler zooms time and over the piano keys zooms
  // pitch, with no modifier held.
  bool wheelOverRulersZooms = true;
  // Wheel up zooms out instead of in.
  bool invertZoom = false;
  MiddleDragAction middleDrag = MiddleDragAction::Scrub;
  // Stopping playback with Space or the play button puts the cursor back
  // where playback started, or where it was last set while playing, so the
  // same passage can be played again.
  bool returnToStartOnStop = false;

  Binding getBinding(WheelAction action) const
  {
    return wheel[static_cast<size_t>(action)];
  }

  bool operator==(const Shortcuts &other) const
  {
    return wheel == other.wheel &&
           wheelOverRulersZooms == other.wheelOverRulersZooms &&
           invertZoom == other.invertZoom && middleDrag == other.middleDrag &&
           returnToStartOnStop == other.returnToStartOnStop;
  }
  bool operator!=(const Shortcuts &other) const { return !(*this == other); }
};

// The action the wheel performs with these modifiers held, if any. Over a
// ruler the wheel may zoom instead; that is the caller's to decide first.
std::optional<WheelAction> resolveWheel(const Shortcuts &shortcuts,
                                        int modifierFlags);

// Binds an action, giving its old binding to whichever action held the new
// one, so two actions never share a combination.
void assign(Shortcuts &shortcuts, WheelAction action, Binding binding);

juce::var toVar(const Shortcuts &shortcuts);
Shortcuts fromVar(const juce::var &value);

// The process-wide set every editor reads.
const Shortcuts &get();
void set(const Shortcuts &shortcuts);

// The keyboard shortcuts the user changed, as the XML that
// KeyPressMappingSet::createXml (true) writes: only the differences from
// PitchNet's default keys, empty when there are none. Each editor's command
// manager applies them whenever the version moves on, so a change made in
// one plug-in window reaches the others.
const juce::String &getKeyMappings();
void setKeyMappings(const juce::String &xml);
int getKeyMappingsVersion();

// A named shortcut set, as Melodyne saves and loads them: the mouse settings
// with the keyboard keys. The default set is built in and never stored.
struct ShortcutSet
{
  juce::String name;
  Shortcuts mouse;
  juce::String keyMappings;

  bool matches(const Shortcuts &otherMouse, const juce::String &otherKeys) const
  {
    return mouse == otherMouse && keyMappings == otherKeys;
  }
};

ShortcutSet getDefaultSet();
// What is in effect now, under the given name.
ShortcutSet captureCurrent(const juce::String &name);
// Puts a set's mouse settings and keys into effect.
void applySet(const ShortcutSet &set);

// The user's saved sets, in the order they were first saved.
const std::vector<ShortcutSet> &getSavedSets();
const ShortcutSet *findSavedSet(const juce::String &name);
// Replaces the set of that name (names compare ignoring case) or adds it.
void saveSet(const ShortcutSet &set);
void deleteSet(const juce::String &name);
// The set last chosen or saved; empty for the default set.
const juce::String &getActiveSetName();
void setActiveSetName(const juce::String &name);
// The name, or the name with " 2", " 3"... when a saved set already has it.
juce::String makeUniqueName(const juce::String &name);

// config.json holds the saved sets and the active one's name.
juce::var savedSetsToVar();
void savedSetsFromVar(const juce::var &value);

// A set as a file of its own, to export and import. Import refuses a file
// that is not one, and names a nameless one after the fallback.
juce::String setToFileText(const ShortcutSet &set);
std::optional<ShortcutSet> setFromFileText(const juce::String &text,
                                           const juce::String &fallbackName);
} // namespace NavigationShortcuts
