#include "render/RenderSnapshot.h"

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
    assert(!queue.publish(third)); // full: explicit back-pressure
    assert(queue.size() == 2);

    auto acquired = queue.acquire();
    assert(acquired && acquired->frameId == 1);
    assert(queue.publish(third));
    assert(queue.size() == 2);

    // Monotonic frame IDs prevent a delayed producer from publishing stale work.
    assert(!queue.publish(makeFrame(2)));
    assert(queue.acquire()->frameId == 2);
    assert(queue.acquire()->frameId == 3);
    assert(!queue.acquire());

    // Snapshot ownership survives queue removal and is immutable to consumers.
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

    RenderSnapshotQueue concurrentQueue(2);
    std::thread producer([&] {
        assert(concurrentQueue.publish(makeFrame(10)));
    });
    producer.join();
    assert(concurrentQueue.acquire()->frameId == 10);
    return 0;
}
