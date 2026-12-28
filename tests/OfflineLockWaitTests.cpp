// A bounce must not write silence or unedited audio because a lock was taken
// for a moment; live playback must never wait (#51).

#include "../Source/Plugin/OfflineLockWait.h"
#include "TestAssert.h"
#include <atomic>
#include <iostream>
#include <thread>

namespace
{
double elapsedMs(double since) { return juce::Time::getMillisecondCounterHiRes() - since; }

// Holds `lock` on another thread for `ms`, from before the constructor returns.
template <typename Lock>
struct Holder
{
    std::atomic<bool> held{false};
    std::thread thread;
    Holder(Lock& lock, int ms)
        : thread([this, &lock, ms] {
              if constexpr (std::is_same_v<Lock, juce::ReadWriteLock>) lock.enterWrite(); else lock.enter();
              held = true;
              juce::Thread::sleep(ms);
              if constexpr (std::is_same_v<Lock, juce::ReadWriteLock>) lock.exitWrite(); else lock.exit();
          })
    {
        while (!held) std::this_thread::yield();
    }
    ~Holder() { thread.join(); }
};

// The two locks the ARA playback renderer takes.
template <typename Lock, typename TryLock>
void check()
{
    Lock lock;
    {
        OfflineLockWait wait;
        Holder<Lock> holder(lock, 80);
        const double start = juce::Time::getMillisecondCounterHiRes();
        TryLock live(lock);
        CHECK(!wait.acquire(live, false)); // playback: refused at once
        CHECK(elapsedMs(start) < 40);
        TryLock bounce(lock);
        CHECK(wait.acquire(bounce, true)); // bounce: waits and gets it
        CHECK(bounce.isLocked());
    }
    {
        OfflineLockWait wait(60);
        Holder<Lock> holder(lock, 400);
        double start = juce::Time::getMillisecondCounterHiRes();
        { TryLock first(lock); CHECK(!wait.acquire(first, true)); } // bounded
        CHECK(elapsedMs(start) >= 55);
        start = juce::Time::getMillisecondCounterHiRes();
        { TryLock second(lock); CHECK(!wait.acquire(second, true)); } // once
        CHECK(elapsedMs(start) < 40);
    }
    {
        // A free lock ends the giving-up: the next clash is waited out again.
        OfflineLockWait wait(60);
        { Holder<Lock> holder(lock, 150); TryLock t(lock); CHECK(!wait.acquire(t, true)); }
        { TryLock t(lock); CHECK(wait.acquire(t, true)); }
        { Holder<Lock> holder(lock, 20); TryLock t(lock); CHECK(wait.acquire(t, true)); }
    }
}
} // namespace

int main()
{
    check<juce::SpinLock, juce::SpinLock::ScopedTryLockType>();
    check<juce::ReadWriteLock, juce::ScopedTryReadLock>();
    std::cout << "OfflineLockWaitTests passed\n";
}
