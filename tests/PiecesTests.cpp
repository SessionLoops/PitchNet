// runPieces: every piece once, no more at a time than asked, and an exception comes back to the caller.
#include "../Source/Utils/Pieces.h"
#include "TestAssert.h"

#include <chrono>
#include <stdexcept>

int main()
{
    std::vector<int> done(500, 0);
    std::atomic<int> now{0}, most{0};
    runPieces(done.size(), 4, [&](size_t i)
    {
        const int here = ++now;
        for (int m = most.load(); here > m && !most.compare_exchange_weak(m, here);)
        {
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
        ++done[i];
        --now;
    });
    for (const int d : done)
        CHECK(d == 1);
    CHECK(most.load() <= 4);

    runPieces(0, 4, [](size_t) { CHECK(false); });

    bool caught = false;
    std::atomic<int> ran{0};
    try
    {
        runPieces(1000, 3, [&](size_t i)
        {
            ++ran;
            if (i == 5)
                throw std::runtime_error("no");
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        });
    }
    catch (const std::runtime_error&)
    {
        caught = true;
    }
    CHECK(caught && ran.load() < 1000);
    return 0;
}
