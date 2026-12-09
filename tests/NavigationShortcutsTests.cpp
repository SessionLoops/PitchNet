#include "../Source/Utils/NavigationShortcuts.h"
#include "TestAssert.h"

using namespace NavigationShortcuts;

int main() {
  // The defaults are what the piano roll did before the popup.
  const Shortcuts pitchNet;
  CHECK(resolveWheel(pitchNet, None) == WheelAction::ScrollVertical);
  CHECK(resolveWheel(pitchNet, Shift) == WheelAction::ScrollHorizontal);
  CHECK(resolveWheel(pitchNet, Command) == WheelAction::ZoomHorizontal);
  CHECK(resolveWheel(pitchNet, Command | Shift) == WheelAction::ZoomVertical);
  CHECK(!resolveWheel(pitchNet, Alt));
  CHECK(pitchNet.wheelOverRulersZooms);
  CHECK(pitchNet.middleDrag == MiddleDragAction::Scrub);
  CHECK(!pitchNet.returnToStartOnStop); // Space just pauses, as before

  // Alt can be given to a zoom.
  auto altZoom = pitchNet;
  assign(altZoom, WheelAction::ZoomVertical, Binding::Alt);
  CHECK(resolveWheel(altZoom, Alt) == WheelAction::ZoomVertical);
  CHECK(!resolveWheel(altZoom, Command | Shift));

  // Taking another action's binding swaps the two, so none is shared.
  auto custom = pitchNet;
  assign(custom, WheelAction::ZoomVertical, Binding::Plain);
  CHECK(resolveWheel(custom, None) == WheelAction::ZoomVertical);
  CHECK(custom.getBinding(WheelAction::ScrollVertical) == Binding::CommandShift);
  CHECK(custom != pitchNet);
  assign(custom, WheelAction::ScrollVertical, Binding::Unassigned);
  CHECK(!resolveWheel(custom, Command | Shift));
  CHECK(resolveWheel(custom, None) == WheelAction::ZoomVertical);

  // Round trip through config.json.
  auto stored = altZoom;
  stored.invertZoom = true;
  stored.wheelOverRulersZooms = false;
  stored.middleDrag = MiddleDragAction::Pan;
  stored.returnToStartOnStop = true;
  assign(stored, WheelAction::ScrollHorizontal, Binding::ShiftAlt);
  const auto restored =
      fromVar(juce::JSON::parse(juce::JSON::toString(toVar(stored))));
  CHECK(restored == stored);

  // Missing or damaged values fall back to the defaults; duplicates keep the
  // first action.
  CHECK(fromVar({}) == Shortcuts{});
  auto *object = new juce::DynamicObject();
  object->setProperty("scrollVertical", 99);
  object->setProperty("zoomHorizontal", static_cast<int>(Binding::Shift));
  const auto damaged = fromVar(juce::var(object));
  CHECK(damaged.getBinding(WheelAction::ScrollVertical) == Binding::Plain);
  CHECK(damaged.getBinding(WheelAction::ScrollHorizontal) == Binding::Shift);
  CHECK(damaged.getBinding(WheelAction::ZoomHorizontal) == Binding::Unassigned);

  // The shared set is what get() returns after set().
  set(stored);
  CHECK(get() == stored);

  // Keyboard keys are stored as text, and a change moves the version on.
  const int version = getKeyMappingsVersion();
  setKeyMappings("<KEYMAPPINGS/>");
  CHECK(getKeyMappingsVersion() == version + 1);
  setKeyMappings("<KEYMAPPINGS/>");
  CHECK(getKeyMappingsVersion() == version + 1); // unchanged: no new version

  // Shortcut sets: saving, writing over by name, the active set.
  set(Shortcuts{});
  setKeyMappings({});
  CHECK(getDefaultSet().matches(get(), getKeyMappings()));
  saveSet(ShortcutSet{"Studio", stored, "<KEYMAPPINGS a=\"1\"/>"});
  saveSet(ShortcutSet{"Laptop", Shortcuts{}, {}});
  CHECK(getSavedSets().size() == 2);
  saveSet(ShortcutSet{"studio", altZoom, {}}); // same name, any case
  CHECK(getSavedSets().size() == 2);
  CHECK(findSavedSet("STUDIO")->mouse == altZoom);
  saveSet(ShortcutSet{"  ", Shortcuts{}, {}}); // nameless: not saved
  CHECK(getSavedSets().size() == 2);
  CHECK(makeUniqueName("Studio") == "Studio 2");
  CHECK(makeUniqueName("Home") == "Home");

  setActiveSetName("laptop");
  CHECK(getActiveSetName() == "Laptop");
  setActiveSetName("Missing");
  CHECK(getActiveSetName().isEmpty());

  // Applying a set puts its mouse settings and keys into effect.
  setActiveSetName("Studio");
  applySet(*findSavedSet("Studio"));
  CHECK(get() == altZoom);
  CHECK(captureCurrent("x").matches(altZoom, {}));

  // Through config.json and back.
  const auto savedText = juce::JSON::toString(savedSetsToVar());
  deleteSet("Studio");
  CHECK(getSavedSets().size() == 1);
  CHECK(getActiveSetName().isEmpty()); // deleting the active set
  savedSetsFromVar(juce::JSON::parse(savedText));
  CHECK(getSavedSets().size() == 2);
  CHECK(getSavedSets()[0].name == "studio");
  CHECK(getActiveSetName() == "studio");
  savedSetsFromVar({});
  CHECK(getSavedSets().empty() && getActiveSetName().isEmpty());

  // As a file of its own.
  const ShortcutSet exported{"Live", stored, "<KEYMAPPINGS b=\"2\"/>"};
  const auto imported = setFromFileText(setToFileText(exported), "file");
  CHECK(imported && imported->name == "Live");
  CHECK(imported->matches(exported.mouse, exported.keyMappings));
  CHECK(!setFromFileText("{\"name\": \"x\"}", "file")); // not a set file
  CHECK(!setFromFileText("not json", "file"));
  const auto nameless = setFromFileText("{\"pitchnetShortcutSet\": 1}", "My Keys");
  CHECK(nameless && nameless->name == "My Keys");
  return 0;
}
