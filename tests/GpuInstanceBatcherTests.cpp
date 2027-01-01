#include "render/GpuInstanceBatcher.h"

#include <cassert>
#include <cstdint>

using namespace rpge::render;

static RenderPropSnapshot prop(std::uint64_t id, std::uint8_t primitive,
                               int room, float x, float opacity = 1.0f) {
    RenderPropSnapshot p;
    p.stableId = id;
    p.primitive = primitive;
    p.room = room;
    p.center = Vec3(x, 0.0, 0.0);
    p.size = Vec3(1.0, 1.0, 1.0);
    p.color = {0.8f, 0.7f, 0.6f};
    p.surfaceMaterial.opacity = opacity;
    return p;
}

int main() {
    RenderSnapshot snapshot;
    snapshot.frameId = 1;
    snapshot.props.push_back(prop(1, 0, 0, 1.0f));
    snapshot.props.push_back(prop(2, 0, 0, 2.0f));
    snapshot.props.push_back(prop(3, 0, 1, 3.0f));
    snapshot.props.push_back(prop(4, 1, 0, 4.0f));
    snapshot.props.push_back(prop(5, 0, 0, 5.0f, 0.5f));
    snapshot.props.push_back(prop(1, 0, 0, 99.0f)); // duplicate stable ID

    GpuInstanceBatcher batcher;
    InstanceTransformHistory history;
    const auto& frame = batcher.build(snapshot, history);
    assert(frame.stats.sourceProps == 6);
    assert(frame.stats.instances == 5);
    assert(frame.stats.batches == 4);
    assert(frame.stats.duplicateStableIds == 1);
    assert(frame.stats.skippedInvalid == 0);

    std::size_t covered = 0;
    bool sawTwoBoxInstances = false;
    bool sawTranslucent = false;
    for (const auto& batch : frame.batches) {
        assert(batch.instanceCount > 0);
        assert(batch.firstInstance + batch.instanceCount <= frame.instances.size());
        covered += batch.instanceCount;
        if (batch.key.primitive == 0 && batch.key.room == 0 &&
            !batch.key.translucent) {
            assert(batch.instanceCount == 2);
            sawTwoBoxInstances = true;
        }
        if (batch.key.primitive == 0 && batch.key.room == 0 &&
            batch.key.translucent) {
            assert(batch.instanceCount == 1);
            sawTranslucent = true;
        }
    }
    assert(covered == frame.instances.size());
    assert(sawTwoBoxInstances && sawTranslucent);

    // Every built range is contiguous and firstInstance directly indexes the
    // matching SSBO records, including after sorting by geometry key.
    for (const auto& batch : frame.batches) {
        for (std::uint32_t i = 0; i < batch.instanceCount; ++i) {
            const auto& record = frame.instances[batch.firstInstance + i];
            assert(record.worldFromLocal[15] == 1.0f);
            assert(record.previousWorldFromLocal[15] == 1.0f);
            assert(record.indirectRoom[3] ==
                   static_cast<float>(batch.key.room + 1));
        }
    }

    GpuInstanceBatcher::commitSubmittedFrame(history);
    snapshot.props[0].center = Vec3(7.0, 0.0, 0.0);
    ++snapshot.props[0].instanceRevision;
    snapshot.frameId = 2;
    const auto& next = batcher.build(snapshot, history);
    bool foundMoved = false;
    for (const auto& batch : next.batches) {
        if (batch.key.primitive != 0 || batch.key.room != 0 ||
            batch.key.translucent) continue;
        for (std::uint32_t i = 0; i < batch.instanceCount; ++i) {
            const auto& record = next.instances[batch.firstInstance + i];
            if (record.worldFromLocal[12] == 7.0f) {
                assert(record.previousWorldFromLocal[12] == 1.0f);
                foundMoved = true;
            }
        }
    }
    assert(foundMoved);

    GpuInstanceBatcher::commitSubmittedFrame(history);
    snapshot.props[0].center = Vec3(7.0, 0.0, 0.0);
    snapshot.frameId = 3;
    const auto& settled = batcher.build(snapshot, history);
    bool settledMoved = false;
    for (const auto& batch : settled.batches) {
        if (batch.key.primitive != 0 || batch.key.room != 0 ||
            batch.key.translucent) continue;
        for (std::uint32_t i = 0; i < batch.instanceCount; ++i) {
            const auto& record = settled.instances[batch.firstInstance + i];
            if (record.worldFromLocal[12] == 7.0f) {
                assert(record.previousWorldFromLocal[12] == 7.0f);
                settledMoved = true;
            }
        }
    }
    assert(settledMoved);
    return 0;
}
