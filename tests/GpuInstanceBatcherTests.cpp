#include "render/GpuInstanceBatcher.h"

#include <cassert>
#include <cstdint>
#include <memory>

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
    snapshot.props.push_back(prop(6, 0, 0, 6.0f, 0.3f));

    auto oldGeometry = std::make_shared<RenderGeometrySnapshot>();
    oldGeometry->revision = 1;
    oldGeometry->vertices = {Vec3(0,0,0), Vec3(1,0,0), Vec3(0,1,0)};
    oldGeometry->indices = {0,1,2};
    snapshot.props[3].geometry = oldGeometry;

    GpuInstanceBatcher batcher;
    InstanceTransformHistory history;
    GpuInstanceBatcher::Frame frame0;
    batcher.build(snapshot, history, frame0);

    assert(frame0.frameId == 1);
    assert(frame0.stats.sourceProps == 7);
    assert(frame0.stats.instances == 6);
    assert(frame0.stats.batches == 5);
    assert(frame0.stats.duplicateStableIds == 1);
    assert(frame0.stats.skippedInvalid == 0);
    assert(frame0.stats.transformCacheHits == 0);
    assert(frame0.stats.transformRebuilds == 6);
    assert(frame0.stats.sortCacheHits == 0);
    assert(frame0.stats.sortRebuilds == 1);
    assert(frame0.geometryLeases.size() == 1);
    assert(frame0.geometryLeases[0] == oldGeometry);

    std::size_t covered = 0;
    bool sawTwoBoxInstances = false;
    std::vector<std::uint32_t> translucentFirstInstances;
    for (const auto& batch : frame0.batches) {
        assert(batch.instanceCount > 0);
        assert(batch.firstInstance + batch.instanceCount <= frame0.instances.size());
        covered += batch.instanceCount;
        if (batch.key.primitive == 0 && batch.key.room == 0 &&
            !batch.key.translucent) {
            assert(batch.instanceCount == 2);
            sawTwoBoxInstances = true;
        }
        if (batch.key.primitive == 0 && batch.key.room == 0 &&
            batch.key.translucent) {
            // Transparent draws remain separate and retain source submission order.
            assert(batch.instanceCount == 1);
            translucentFirstInstances.push_back(batch.firstInstance);
        }
    }
    assert(covered == frame0.instances.size());
    assert(sawTwoBoxInstances);
    assert(translucentFirstInstances.size() == 2);
    assert(translucentFirstInstances[0] < translucentFirstInstances[1]);

    for (const auto& batch : frame0.batches) {
        for (std::uint32_t i = 0; i < batch.instanceCount; ++i) {
            const auto& record = frame0.instances[batch.firstInstance + i];
            assert(record.worldFromLocal[15] == 1.0f);
            assert(record.previousWorldFromLocal[15] == 1.0f);
            assert(record.indirectRoom[3] ==
                   static_cast<float>(batch.key.room + 1));
        }
    }

    // Frame 0 is retained as in-flight storage. The next build must not alter
    // its data or release its geometry leases.
    GpuInstanceBatcher::commitSubmittedFrame(history);
    snapshot.props[0].center = Vec3(7.0, 0.0, 0.0);
    ++snapshot.props[0].instanceRevision;
    snapshot.frameId = 2;

    auto newGeometry = std::make_shared<RenderGeometrySnapshot>();
    newGeometry->revision = 2;
    newGeometry->vertices = {Vec3(0,0,0), Vec3(2,0,0), Vec3(0,2,0)};
    newGeometry->indices = {0,1,2};
    snapshot.props[3].geometry = newGeometry;
    oldGeometry.reset();

    GpuInstanceBatcher::Frame frame1;
    batcher.build(snapshot, history, frame1);
    assert(frame1.frameId == 2);
    assert(frame1.stats.transformCacheHits == 5);
    assert(frame1.stats.transformRebuilds == 1);
    // Transform/geometry payload updates do not require re-sorting when the
    // accepted stable-ID/key sequence is unchanged.
    assert(frame1.stats.sortCacheHits == 1);
    assert(frame1.stats.sortRebuilds == 0);
    assert(frame1.geometryLeases.size() == 1);
    assert(frame1.geometryLeases[0] == newGeometry);
    assert(frame0.geometryLeases.size() == 1);
    assert(frame0.geometryLeases[0]->revision == 1);
    assert(frame0.instances.size() == 6); // untouched by construction of frame 1

    bool foundMoved = false;
    for (const auto& batch : frame1.batches) {
        if (batch.key.primitive != 0 || batch.key.room != 0 ||
            batch.key.translucent) continue;
        for (std::uint32_t i = 0; i < batch.instanceCount; ++i) {
            const auto& record = frame1.instances[batch.firstInstance + i];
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
    GpuInstanceBatcher::Frame frame0Reused;
    batcher.build(snapshot, history, frame0Reused);
    assert(frame0Reused.stats.transformCacheHits == 6);
    assert(frame0Reused.stats.transformRebuilds == 0);
    assert(frame0Reused.stats.sortCacheHits == 1);
    assert(frame0Reused.stats.sortRebuilds == 0);

    bool settledMoved = false;
    for (const auto& batch : frame0Reused.batches) {
        if (batch.key.primitive != 0 || batch.key.room != 0 ||
            batch.key.translucent) continue;
        for (std::uint32_t i = 0; i < batch.instanceCount; ++i) {
            const auto& record = frame0Reused.instances[batch.firstInstance + i];
            if (record.worldFromLocal[12] == 7.0f) {
                assert(record.previousWorldFromLocal[12] == 7.0f);
                settledMoved = true;
            }
        }
    }
    assert(settledMoved);

    // The first Vulkan instancing path accepts only opaque built-in primitives.
    // Custom meshes and translucency remain on the existing renderer path.
    GpuInstanceBatcher::Frame builtinsOnly;
    InstanceTransformHistory builtinHistory;
    batcher.build(snapshot, builtinHistory, builtinsOnly, nullptr, false, 0x0Fu);
    assert(builtinsOnly.stats.transformCacheHits == 4);
    assert(builtinsOnly.stats.transformRebuilds == 0);
    assert(builtinsOnly.stats.instances == 4);
    assert(builtinsOnly.stats.skippedUnsupported == 2);
    assert(builtinsOnly.stats.sortCacheHits == 0);
    assert(builtinsOnly.stats.sortRebuilds == 1);
    for (const auto& batch : builtinsOnly.batches) {
        assert(batch.key.primitive < 4);
        assert(!batch.key.translucent);
    }

    // Shared immutable mesh data can batch only when its selected virtual LOD
    // revision also matches. Different LODs must never share one indexed draw.
    RenderSnapshot meshSnapshot;
    meshSnapshot.frameId = 4;
    auto sharedGeometry = std::make_shared<RenderGeometrySnapshot>();
    sharedGeometry->revision = 9;
    sharedGeometry->vertices = {
        Vec3(0,0,0), Vec3(1,0,0), Vec3(0,1,0),
        Vec3(1,1,0), Vec3(2,0,0), Vec3(2,1,0)};
    sharedGeometry->indices = {0,1,2, 2,1,3, 1,4,3, 3,4,5};
    RenderPropSnapshot meshA = prop(101, 6, 2, 1.0f);
    meshA.geometry = sharedGeometry;
    meshA.geometryRevision = 9;
    RenderPropSnapshot meshB = prop(102, 6, 2, 2.0f);
    meshB.geometry = sharedGeometry;
    meshB.geometryRevision = 9;
    meshSnapshot.props = {meshA, meshB};

    InstanceTransformHistory meshHistory;
    GpuInstanceBatcher::Frame sameLod;
    std::unordered_map<std::uint64_t, std::uint64_t> lodRevisions{
        {101, 3}, {102, 3}};
    batcher.build(
        meshSnapshot, meshHistory, sameLod, nullptr, true,
        0xFFFFFFFFu, &lodRevisions);
    assert(sameLod.stats.instances == 2);
    assert(sameLod.batches.size() == 1);
    assert(sameLod.batches[0].key.detailRevision == 3);
    assert(sameLod.batches[0].instanceCount == 2);
    assert(sameLod.stats.sortRebuilds == 1);

    meshSnapshot.frameId = 5;
    lodRevisions[102] = 4;
    GpuInstanceBatcher::Frame differentLods;
    batcher.build(
        meshSnapshot, meshHistory, differentLods, nullptr, true,
        0xFFFFFFFFu, &lodRevisions);
    assert(differentLods.stats.instances == 2);
    assert(differentLods.batches.size() == 2);
    assert(differentLods.batches[0].key.detailRevision !=
           differentLods.batches[1].key.detailRevision);
    assert(differentLods.stats.sortCacheHits == 0);
    assert(differentLods.stats.sortRebuilds == 1);
    return 0;
}
