#pragma once

#include "../JuceHeader.h"

// Lets an offline render wait for a lock that real-time playback only tries.
//
// The ARA renderer never blocks: when a lock is taken, playback puts out
// silence or the clip's source for that block. A bounce has time to wait, and
// a block done that way stays in the file (#51).
//
// The wait is bounded, since the host may hold the model while it waits for
// this very render. After one timeout, later blocks do not wait again until a
// lock has been free, so a stuck host costs one wait and not one per block.
class OfflineLockWait {
public:
  explicit OfflineLockWait(int timeoutMs = 2000) : timeoutMilliseconds(timeoutMs) {}

  // `lock` is a JUCE scoped try-lock. Returns whether it is held.
  template <typename ScopedTryLock>
  bool acquire(ScopedTryLock &lock, bool offline) {
    if (lock.isLocked()) {
      timedOut = false;
      return true;
    }
    if (!offline || timedOut)
      return false;
    const auto start = juce::Time::getMillisecondCounter();
    while (!lock.retryLock()) {
      if (juce::Time::getMillisecondCounter() - start >=
          static_cast<juce::uint32>(timeoutMilliseconds)) {
        timedOut = true;
        return false;
      }
      juce::Thread::sleep(1);
    }
    return true;
  }

private:
  const int timeoutMilliseconds;
  bool timedOut = false;
};
