// One controller renders the clips edited on the canvas. A clip edited while
// another renders has to wait: rendering it at once stored its audio in the
// other clip (#51).

#include "../Source/Plugin/CanvasRenderQueue.h"
#include "TestAssert.h"
#include <iostream>

int main()
{
    int a = 0, b = 0, c = 0; // stand-ins for the clips' modifications
    {
        CanvasRenderQueue<int*> queue;
        CHECK(queue.isIdle());
        CHECK(queue.begin("a", &a));
        CHECK(queue.begin("a", &a));  // a newer edit restarts the same clip
        CHECK(!queue.begin("b", &b)); // another clip waits
        CHECK(!queue.begin("c", &c));
        CHECK(!queue.begin("b", &b)); // once, keeping its place
        CHECK(!queue.isIdle());

        auto next = queue.finish();
        CHECK(next.key == "b" && next.target == &b);
        CHECK(queue.begin(next.key, next.target));
        next = queue.finish();
        CHECK(next.key == "c" && next.target == &c);
        CHECK(queue.begin(next.key, next.target));
        CHECK(queue.finish().key.isEmpty());
        CHECK(queue.isIdle());
    }
    {
        // A request that lands between a clip's turn and its start goes first;
        // the clip whose turn it was gets back in line.
        CanvasRenderQueue<int*> queue;
        CHECK(queue.begin("a", &a));
        CHECK(!queue.begin("b", &b));
        const auto next = queue.finish();
        CHECK(queue.begin("c", &c));
        CHECK(!queue.begin(next.key, next.target));
        CHECK(queue.finish().key == "b");
    }
    {
        // A clip the host deletes while it waits is never rendered.
        CanvasRenderQueue<int*> queue;
        CHECK(queue.begin("a", &a));
        CHECK(!queue.begin("b", &b));
        queue.forget("b");
        CHECK(queue.finish().key.isEmpty());
        CHECK(queue.isIdle());
    }
    std::cout << "CanvasRenderQueueTests passed\n";
}
