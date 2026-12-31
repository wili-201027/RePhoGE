#include "render/RenderSnapshot.h"

#include <atomic>
#include <cassert>
#include <memory>
#include <thread>

using namespace rpge::render;

static std::shared_ptr<const RenderSnapshot> makeFrame(std::uint64_t id) {
    auto frame = std::make_shared<RenderSnapshot>();
    frame->frameId = id;
    return frame;
}

int main() {
    RenderSnapshotQueue queue(2);
    assert(queue.capacity() == 2);
    assert(!queue.publish({}));

    auto invalid = std::make_shared<RenderSnapshot>();
    assert(!queue.publish(invalid));

    auto first = makeFrame(1);
    auto second = makeFrame(2);
    auto third = makeFrame(3);
    assert(queue.publish(first));
    assert(queue.publish(second));
    assert(!queue.publish(third));
    assert(queue.size() == 2);

    auto acquired = queue.acquire();
    assert(acquired && acquired->frameId == 1);
    assert(queue.publish(third));
    assert(queue.size() == 2);

    assert(!queue.publish(makeFrame(2)));
    assert(queue.acquire()->frameId == 2);
    assert(queue.acquire()->frameId == 3);
    assert(!queue.acquire());
    assert(first->frameId == 1);

    RenderSnapshot withInstance;
    withInstance.frameId = 4;
    RenderInstanceSnapshot instance;
    instance.object = {7, 2};
    instance.mesh = {3, 5};
    withInstance.instances.push_back(instance);
    assert(withInstance.valid());
    withInstance.instances[0].mesh = {};
    assert(!withInstance.valid());

    // Snapshot values own their arrays and vectors; copying never aliases Scene data.\n    RenderSnapshot source = *makeFrame(30);\n    source.cameraPosition = {1.0, 2.0, 3.0};\n    source.movingObjects.push_back({42, {4.0, 5.0, 6.0}});\n    RenderSnapshot copied = source;\n    source.cameraPosition[0] = 99.0;\n    source.movingObjects[0].position[0] = 99.0;\n    assert(copied.cameraPosition[0] == 1.0);\n    assert(copied.movingObjects[0].position[0] == 4.0);\n\n    // A waiting consumer wakes when a producer publishes a snapshot.
    RenderSnapshotQueue blockingQueue(2);
    std::atomic<std::uint64_t> consumed{0};
    std::thread consumer([&] {
        auto frame = blockingQueue.waitAcquire();
        if (frame) consumed.store(frame->frameId, std::memory_order_release);
    });
    assert(blockingQueue.publish(makeFrame(10)));
    consumer.join();
    assert(consumed.load(std::memory_order_acquire) == 10);

    // close() wakes idle consumers and prevents new publication.
    RenderSnapshotQueue shutdownQueue(1);
    std::atomic<bool> woke{false};
    std::thread idleConsumer([&] {
        woke.store(!shutdownQueue.waitAcquire(), std::memory_order_release);
    });
    shutdownQueue.close();
    idleConsumer.join();
    assert(woke.load(std::memory_order_acquire));
    assert(shutdownQueue.closed());
    assert(!shutdownQueue.publish(makeFrame(11)));
    assert(!shutdownQueue.waitAcquire());

    // Closing drains already-published work before the consumer exits.
    RenderSnapshotQueue drainQueue(1);
    assert(drainQueue.publish(makeFrame(20)));
    drainQueue.close();
    assert(drainQueue.waitAcquire()->frameId == 20);
    assert(!drainQueue.waitAcquire());
    return 0;
}
