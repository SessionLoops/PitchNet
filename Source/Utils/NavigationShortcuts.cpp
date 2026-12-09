#include "NavigationShortcuts.h"
#include <algorithm>
#include <atomic>

namespace NavigationShortcuts
{
namespace
{
constexpr std::array<Binding, 8> kValidBindings{
    Binding::Unassigned, Binding::Plain,      Binding::Shift,
    Binding::Command,    Binding::Alt,        Binding::CommandShift,
    Binding::CommandAlt, Binding::ShiftAlt};

constexpr const char *kWheelKeys[] = {"scrollVertical", "scrollHorizontal",
                                      "zoomHorizontal", "zoomVertical"};

bool isValidBinding(int value)
{
  for (auto binding : kValidBindings)
    if (static_cast<int>(binding) == value)
      return true;
  return false;
}

Shortcuts &current()
{
  static Shortcuts shortcuts;
  return shortcuts;
}
} // namespace

std::optional<WheelAction> resolveWheel(const Shortcuts &shortcuts,
                                        int modifierFlags)
{
  const int flags = modifierFlags & (Command | Shift | Alt);
  for (size_t i = 0; i < shortcuts.wheel.size(); ++i)
    if (shortcuts.wheel[i] != Binding::Unassigned &&
        static_cast<int>(shortcuts.wheel[i]) == flags)
      return static_cast<WheelAction>(i);
  return std::nullopt;
}

void assign(Shortcuts &shortcuts, WheelAction action, Binding binding)
{
  const auto index = static_cast<size_t>(action);
  const auto previous = shortcuts.wheel[index];
  if (binding != Binding::Unassigned)
    for (size_t i = 0; i < shortcuts.wheel.size(); ++i)
      if (i != index && shortcuts.wheel[i] == binding)
        shortcuts.wheel[i] = previous;
  shortcuts.wheel[index] = binding;
}

juce::var toVar(const Shortcuts &shortcuts)
{
  juce::DynamicObject::Ptr object = new juce::DynamicObject();
  for (size_t i = 0; i < shortcuts.wheel.size(); ++i)
    object->setProperty(kWheelKeys[i], static_cast<int>(shortcuts.wheel[i]));
  object->setProperty("wheelOverRulersZooms", shortcuts.wheelOverRulersZooms);
  object->setProperty("invertZoom", shortcuts.invertZoom);
  object->setProperty("middleDrag", shortcuts.middleDrag == MiddleDragAction::Pan
                                        ? "pan" : "scrub");
  object->setProperty("returnToStartOnStop", shortcuts.returnToStartOnStop);
  return juce::var(object.get());
}

Shortcuts fromVar(const juce::var &value)
{
  Shortcuts shortcuts;
  auto *object = value.getDynamicObject();
  if (object == nullptr)
    return shortcuts;

  for (size_t i = 0; i < shortcuts.wheel.size(); ++i)
    if (object->hasProperty(kWheelKeys[i]))
    {
      const int stored = static_cast<int>(object->getProperty(kWheelKeys[i]));
      if (isValidBinding(stored))
        shortcuts.wheel[i] = static_cast<Binding>(stored);
    }

  // A hand-edited file could bind two actions alike; the first one keeps it.
  for (size_t i = 0; i < shortcuts.wheel.size(); ++i)
    for (size_t j = 0; j < i; ++j)
      if (shortcuts.wheel[i] != Binding::Unassigned &&
          shortcuts.wheel[i] == shortcuts.wheel[j])
        shortcuts.wheel[i] = Binding::Unassigned;

  if (object->hasProperty("wheelOverRulersZooms"))
    shortcuts.wheelOverRulersZooms =
        static_cast<bool>(object->getProperty("wheelOverRulersZooms"));
  if (object->hasProperty("invertZoom"))
    shortcuts.invertZoom = static_cast<bool>(object->getProperty("invertZoom"));
  if (object->hasProperty("returnToStartOnStop"))
    shortcuts.returnToStartOnStop =
        static_cast<bool>(object->getProperty("returnToStartOnStop"));
  if (object->getProperty("middleDrag").toString() == "pan")
    shortcuts.middleDrag = MiddleDragAction::Pan;
  return shortcuts;
}

const Shortcuts &get() { return current(); }

void set(const Shortcuts &shortcuts) { current() = shortcuts; }

namespace
{
juce::String &keyMappings()
{
  static juce::String xml;
  return xml;
}

std::atomic<int> &keyMappingsVersion()
{
  static std::atomic<int> version{0};
  return version;
}
} // namespace

const juce::String &getKeyMappings() { return keyMappings(); }

void setKeyMappings(const juce::String &xml)
{
  if (keyMappings() == xml)
    return;
  keyMappings() = xml;
  ++keyMappingsVersion();
}

int getKeyMappingsVersion() { return keyMappingsVersion().load(); }

namespace
{
std::vector<ShortcutSet> &savedSets()
{
  static std::vector<ShortcutSet> sets;
  return sets;
}

juce::String &activeSetName()
{
  static juce::String name;
  return name;
}

juce::var setToVar(const ShortcutSet &set)
{
  juce::DynamicObject::Ptr object = new juce::DynamicObject();
  object->setProperty("name", set.name);
  object->setProperty("mouse", toVar(set.mouse));
  object->setProperty("keyMappings", set.keyMappings);
  return juce::var(object.get());
}

std::optional<ShortcutSet> setFromVar(const juce::var &value)
{
  auto *object = value.getDynamicObject();
  if (object == nullptr)
    return std::nullopt;
  ShortcutSet set;
  set.name = object->getProperty("name").toString().trim();
  set.mouse = fromVar(object->getProperty("mouse"));
  set.keyMappings = object->getProperty("keyMappings").toString();
  return set;
}

constexpr const char *kFileMarker = "pitchnetShortcutSet";
} // namespace

ShortcutSet getDefaultSet() { return {}; }

ShortcutSet captureCurrent(const juce::String &name)
{
  return {name, get(), getKeyMappings()};
}

void applySet(const ShortcutSet &set)
{
  NavigationShortcuts::set(set.mouse);
  setKeyMappings(set.keyMappings);
}

const std::vector<ShortcutSet> &getSavedSets() { return savedSets(); }

const ShortcutSet *findSavedSet(const juce::String &name)
{
  for (const auto &set : savedSets())
    if (set.name.equalsIgnoreCase(name))
      return &set;
  return nullptr;
}

void saveSet(const ShortcutSet &set)
{
  if (set.name.trim().isEmpty())
    return;
  for (auto &existing : savedSets())
    if (existing.name.equalsIgnoreCase(set.name))
    {
      existing = set;
      return;
    }
  savedSets().push_back(set);
}

void deleteSet(const juce::String &name)
{
  auto &sets = savedSets();
  sets.erase(std::remove_if(sets.begin(), sets.end(),
                            [&](const ShortcutSet &set)
                            { return set.name.equalsIgnoreCase(name); }),
             sets.end());
  if (activeSetName().equalsIgnoreCase(name))
    activeSetName() = {};
}

const juce::String &getActiveSetName() { return activeSetName(); }

void setActiveSetName(const juce::String &name)
{
  activeSetName() = findSavedSet(name) != nullptr ? findSavedSet(name)->name
                                                  : juce::String();
}

juce::String makeUniqueName(const juce::String &name)
{
  const auto base = name.trim();
  if (findSavedSet(base) == nullptr)
    return base;
  for (int n = 2;; ++n)
  {
    const auto candidate = base + " " + juce::String(n);
    if (findSavedSet(candidate) == nullptr)
      return candidate;
  }
}

juce::var savedSetsToVar()
{
  juce::Array<juce::var> sets;
  for (const auto &set : savedSets())
    sets.add(setToVar(set));
  juce::DynamicObject::Ptr object = new juce::DynamicObject();
  object->setProperty("sets", sets);
  object->setProperty("active", activeSetName());
  return juce::var(object.get());
}

void savedSetsFromVar(const juce::var &value)
{
  savedSets().clear();
  activeSetName() = {};
  if (auto *list = value.getProperty("sets", {}).getArray())
    for (const auto &entry : *list)
      if (auto set = setFromVar(entry); set && set->name.isNotEmpty() &&
                                        findSavedSet(set->name) == nullptr)
        savedSets().push_back(*set);
  setActiveSetName(value.getProperty("active", {}).toString());
}

juce::String setToFileText(const ShortcutSet &set)
{
  auto value = setToVar(set);
  value.getDynamicObject()->setProperty(kFileMarker, 1);
  return juce::JSON::toString(value);
}

std::optional<ShortcutSet> setFromFileText(const juce::String &text,
                                           const juce::String &fallbackName)
{
  const auto value = juce::JSON::parse(text);
  if (!value.isObject() || !value.hasProperty(kFileMarker))
    return std::nullopt;
  auto set = setFromVar(value);
  if (set && set->name.isEmpty())
    set->name = fallbackName.trim().isNotEmpty() ? fallbackName.trim()
                                                 : juce::String("Shortcuts");
  return set;
}
} // namespace NavigationShortcuts
