#include "core/WorkerPool.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <atomic>
#include <cassert>
#include <stdexcept>

int main() {
    std::atomic<int> nestedCount{0};
    engine::parallelFor(32, 1, [&](std::size_t) {
        engine::parallelFor(4, 1, [&](std::size_t) {
            nestedCount.fetch_add(1, std::memory_order_relaxed);
        });
    });
    assert(nestedCount.load(std::memory_order_relaxed) == 128);

    // Nested call below the parallel threshold must not self-deadlock.
    std::atomic<int> smallNested{0};
    engine::parallelFor(2, 1000, [&](std::size_t) {
        engine::parallelFor(3, 1, [&](std::size_t) {
            smallNested.fetch_add(1, std::memory_order_relaxed);
        });
    });
    assert(smallNested.load(std::memory_order_relaxed) == 6);

    bool exceptionPropagated = false;
    try {
        engine::parallelFor(64, 1, [](std::size_t index) {
            if (index == 7) throw std::runtime_error("worker test");
        });
    } catch (const std::runtime_error&) {
        exceptionPropagated = true;
    }
    assert(exceptionPropagated);

    std::atomic<int> completedCount{0};
    engine::parallelFor(64, 1, [&](std::size_t) {
        completedCount.fetch_add(1, std::memory_order_relaxed);
    });
    assert(completedCount.load(std::memory_order_relaxed) == 64);
}
