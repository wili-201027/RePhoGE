#include "core/WorkerPool.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <atomic>
#include <cassert>
#include <stdexcept>
#include <thread>
#include <vector>
int main() {
    auto& pool = engine::WorkerPool::instance();
    assert(pool.configure(4));
    std::atomic<int> nested{0};
    engine::parallelFor(32, 1, [&](std::size_t) {
        engine::parallelFor(4, 1, [&](std::size_t) { nested.fetch_add(1); });
    });
    assert(nested.load() == 128);
    std::atomic<int> serialNested{0};
    engine::parallelFor(2, 1000, [&](std::size_t) {
        engine::parallelFor(3, 1, [&](std::size_t) { serialNested.fetch_add(1); });
    });
    assert(serialNested.load() == 6);

    constexpr std::size_t Batches = 4, Items = 4096;
    std::array<std::vector<std::atomic<unsigned>>, Batches> visits;
    for (auto& batch : visits) {
        batch = std::vector<std::atomic<unsigned>>(Items);
        for (auto& value : batch) value.store(0);
    }
    std::array<std::thread, Batches> callers;
    for (std::size_t b = 0; b < Batches; ++b) {
        callers[b] = std::thread([&, b]() {
            engine::parallelFor(Items, 8, [&](std::size_t i) { visits[b][i].fetch_add(1); });
        });
    }
    for (auto& caller : callers) caller.join();
    for (const auto& batch : visits)
        for (const auto& value : batch) assert(value.load() == 1);

    bool threw = false;
    try {
        engine::parallelFor(64, 1, [](std::size_t i) {
            if (i == 7) throw std::runtime_error("worker test");
        });
    } catch (const std::runtime_error&) { threw = true; }
    assert(threw);
    std::atomic<int> completed{0};
    engine::parallelFor(64, 1, [&](std::size_t) { completed.fetch_add(1); });
    assert(completed.load() == 64);
    assert(!pool.configure(1));
}
