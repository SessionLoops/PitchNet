#pragma once

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

/** Runs work(0) ... work(count - 1), up to `atOnce` at a time, and returns when
    all are done. The first exception stops the rest and is thrown here. */
template <typename Work>
void runPieces(size_t count, int atOnce, const Work& work)
{
    std::atomic<size_t> next{0};
    std::atomic<bool> stop{false};
    std::exception_ptr error;
    std::mutex errorMutex;
    const auto loop = [&]
    {
        try
        {
            for (size_t i; !stop.load() && (i = next.fetch_add(1)) < count;)
                work(i);
        }
        catch (...)
        {
            const std::lock_guard<std::mutex> lock(errorMutex);
            if (!stop.exchange(true))
                error = std::current_exception();
        }
    };

    std::vector<std::thread> others;
    const auto threads = std::min(count, static_cast<size_t>(std::max(1, atOnce)));
    try
    {
        for (size_t i = 1; i < threads; ++i)
            others.emplace_back(loop);
    }
    catch (const std::system_error&) // no more threads: the ones there are do it
    {
    }
    loop();
    for (auto& t : others)
        t.join();
    if (error)
        std::rethrow_exception(error);
}
