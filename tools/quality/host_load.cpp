// Stands in for a busy audio host: real-time threads that each do a fixed amount of work per buffer. Run it beside an analysis or
// a render to see whether that makes the host's audio late (macOS; no libraries: clang++ -O2 -std=c++17 host_load.cpp).
//
//   host_load [threads 4] [load % 60] [seconds 20] [buffer 128] [rate 48000]
//
// Prints the buffers that finished after their deadline, the time a buffer took (median, 99.9 %, worst; % of the buffer) and the same work's
// time with nothing else running is what the load was set from.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <thread>
#include <vector>

static double tickNs() { mach_timebase_info_data_t t; mach_timebase_info(&t); return (double)t.numer / t.denom; }
static volatile float sink;
static void work(long n) { float a = 0.3f, b = 0.7f; for (long i = 0; i < n; ++i) { a = a * 0.9999f + b * 0.1f; b = b * 0.9998f - a * 0.05f; } sink = a + b; }

int main(int argc, char** argv)
{
    const auto arg = [&](int i, double d) { return argc > i ? std::atof(argv[i]) : d; };
    const int threads = (int)arg(1, 4); const double load = arg(2, 60) / 100, seconds = arg(3, 20), period = arg(4, 128) / arg(5, 48000) * 1e9, tick = tickNs();
    const auto now = [&] { return mach_absolute_time() * tick; };
    const auto realtime = [&]
    {
        thread_time_constraint_policy_data_t p{ (uint32_t)(period / tick), (uint32_t)(period * 0.75 / tick), (uint32_t)(period * 0.95 / tick), true };
        if (thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT) != KERN_SUCCESS) std::printf("not real-time\n");
    };
    long n = 100000;
    std::thread([&] { realtime(); double best = 1e18; for (int i = 0; i < 400; ++i) { const double t = now(); work(n); best = std::min(best, now() - t); } n = (long)(n * period * load / best); }).join();
    std::vector<std::vector<float>> took((size_t)threads); std::vector<long> late((size_t)threads, 0); std::vector<std::thread> pool; const double start = now() + 5e7;
    for (int k = 0; k < threads; ++k) pool.emplace_back([&, k]
    {
        realtime(); const long count = (long)(seconds * 1e9 / period); took[(size_t)k].reserve((size_t)count);
        for (long i = 0; i < count; ++i)
        {
            const double due = start + i * period; if (now() < due) mach_wait_until((uint64_t)(due / tick));
            if (now() > due + period) { ++late[(size_t)k]; took[(size_t)k].push_back(200.0f); continue; }   // missed altogether
            work(n); const double used = (now() - due) / period; took[(size_t)k].push_back((float)(100 * used)); late[(size_t)k] += used > 1;
        }
    });
    for (auto& t : pool) t.join();
    std::vector<float> all; long lates = 0; for (auto& t : took) all.insert(all.end(), t.begin(), t.end()); for (long l : late) lates += l; std::sort(all.begin(), all.end());
    std::printf("late %ld of %zu | used %% of the buffer: median %.0f, 99.9%% %.0f, worst %.0f\n", lates, all.size(), all[all.size() / 2], all[(size_t)(all.size() * 0.999)], all.back());
}
