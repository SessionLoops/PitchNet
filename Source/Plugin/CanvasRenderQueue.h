#pragma once

#include "../JuceHeader.h"

#include <algorithm>
#include <utility>
#include <vector>

// Which clip the canvas render controller is working for (message thread).
//
// The controller renders one project at a time, and a request made while it is
// busy restarts the render with the FIRST request's completion callback. That
// is right for a newer edit of the same clip, but for another clip it filed
// that clip's audio under the first one (#51). So a second clip waits here
// until the first has been rendered and stored.
template <typename Target> class CanvasRenderQueue {
public:
  struct Entry {
    juce::String key;
    Target target{};
  };

  // True: render `key` now (idle, or already rendering this clip, which the
  // controller restarts with the newest edit). False: it was put in line.
  bool begin(const juce::String &key, Target target) {
    if (current.isNotEmpty() && current != key) {
      enqueue(key, target);
      return false;
    }
    forget(key);
    current = key;
    return true;
  }

  // A clip waits once: its newest state is read when its turn comes.
  void enqueue(const juce::String &key, Target target) {
    for (auto &entry : waiting)
      if (entry.key == key) {
        entry.target = target;
        return;
      }
    waiting.push_back({key, target});
  }

  // The render in flight has ended. Returns the next clip, or an empty key.
  Entry finish() {
    current.clear();
    if (waiting.empty())
      return {};
    auto next = std::move(waiting.front());
    waiting.erase(waiting.begin());
    return next;
  }

  // The clip is gone: its target must not be used any more.
  void forget(const juce::String &key) {
    waiting.erase(std::remove_if(waiting.begin(), waiting.end(),
                                 [&](const Entry &entry) { return entry.key == key; }),
                  waiting.end());
  }

  bool isIdle() const { return current.isEmpty() && waiting.empty(); }

private:
  juce::String current;
  std::vector<Entry> waiting;
};
