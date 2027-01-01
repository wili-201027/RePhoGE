#include "render/GpuInstanceTable.h"
#include "render/RenderSnapshot.h"

#include <cassert>

using namespace rpge::render;

int main() {
    GpuInstanceTable table;
    GpuInstanceTable::Record a;
    a.stableId = 101;
    a.transform.position = Vec3(1.0, 2.0, 3.0);
    auto inserted = table.upsert(a);
    assert(inserted.inserted && inserted.changed && inserted.firstInstance == 0);
    auto initialPlan = table.planUpload(0, 0);
    assert(initialPlan.fullUpload && initialPlan.instanceCount == 1);
    assert(initialPlan.ranges.size() == 1 && initialPlan.ranges[0].byteOffset == 0);
    auto ranges = table.consumeDirtyRanges();
    assert(ranges.size() == 1 && ranges[0].firstInstance == 0 && ranges[0].instanceCount == 1);
    assert(ranges[0].byteOffset == 0);
    assert(ranges[0].byteSize == sizeof(VulkanRendererInternal::GpuRenderInstanceData));

    auto unchanged = table.upsert(a);
    assert(!unchanged.inserted && !unchanged.changed);
    assert(table.consumeDirtyRanges().empty());
    const auto stablePlan = table.planUpload(table.revision(), table.size());
    assert(stablePlan.ranges.empty() && stablePlan.instanceCount == 1);

    GpuInstanceTable::Record b;
    b.stableId = 202;
    b.transform.position = Vec3(4.0, 5.0, 6.0);
    auto second = table.upsert(b);
    assert(second.inserted && second.firstInstance == 1);
    ranges = table.consumeDirtyRanges();
    assert(ranges.size() == 1 && ranges[0].firstInstance == 1);
    const auto laggingFramePlan = table.planUpload(1, 1);
    assert(!laggingFramePlan.fullUpload && laggingFramePlan.ranges.size() == 1);
    assert(laggingFramePlan.ranges[0].firstInstance == 1);

    b.transform.position = Vec3(7.0, 5.0, 6.0);
    auto changed = table.upsert(b);
    assert(changed.changed && changed.firstInstance == 1);
    ranges = table.consumeDirtyRanges();
    assert(ranges.size() == 1 && ranges[0].byteOffset ==
           sizeof(VulkanRendererInternal::GpuRenderInstanceData));

    // Removing a non-tail item compacts the dense table; the moved slot is dirty.
    assert(table.erase(101));
    assert(table.size() == 1 && table.contains(202));
    assert(table.firstInstance(202) == 0);
    ranges = table.consumeDirtyRanges();
    assert(ranges.size() == 1 && ranges[0].firstInstance == 0);

    assert(!table.erase(999));

    // Scene snapshot synchronization packs transforms and material properties.
    RenderSnapshot snapshot;
    RenderPropSnapshot prop;
    prop.stableId = 303;
    prop.center = Vec3(10.0, 20.0, 30.0);
    prop.size = Vec3(2.0, 3.0, 4.0);
    prop.color = {0.2f, 0.4f, 0.6f};
    prop.surfaceMaterial.roughness = 0.35f;
    prop.surfaceMaterial.metallic = 0.8f;
    prop.surfaceMaterial.opacity = 0.75f;
    prop.room = 4;
    snapshot.props.push_back(prop);

    GpuInstanceTable sceneTable;
    InstanceTransformHistory history;
    const auto sync1 = sceneTable.syncFromSnapshot(snapshot, history);
    assert(sync1.instanceCount == 1 && sync1.inserted == 1);
    const auto* packed = sceneTable.dataAt(0);
    assert(packed != nullptr);
    assert(packed->worldFromLocal[12] == 10.0f);
    assert(packed->worldFromLocal[13] == 20.0f);
    assert(packed->worldFromLocal[14] == 30.0f);
    assert(packed->colorAlpha[3] == 0.75f);
    assert(packed->pbrProperties[0] == 0.35f);
    assert(packed->pbrProperties[1] == 0.8f);
    assert(packed->indirectRoom[3] == 4.0f);
    // Initial insertion is dirty for every frame slot; consume that baseline
    // before checking that an unchanged snapshot produces no further upload.
    assert(!sceneTable.consumeDirtyRanges().empty());

    GpuInstanceTable::commitSubmittedFrame(history);

    // Stationary props with unchanged Scene revisions skip the 208-byte pack.
    const auto syncStable = sceneTable.syncFromSnapshot(snapshot, history);
    assert(syncStable.instanceCount == 1 && syncStable.unchanged == 1);
    assert(sceneTable.consumeDirtyRanges().empty());
    GpuInstanceTable::commitSubmittedFrame(history);

    snapshot.props[0].center = Vec3(11.0, 20.0, 30.0);
    ++snapshot.props[0].instanceRevision;
    const auto sync2 = sceneTable.syncFromSnapshot(snapshot, history);
    assert(sync2.instanceCount == 1 && sync2.updated == 1);
    packed = sceneTable.dataAt(0);
    assert(packed->worldFromLocal[12] == 11.0f);
    assert(packed->previousWorldFromLocal[12] == 10.0f);

    // Once motion stops, the next submitted frame settles previous=current.
    GpuInstanceTable::commitSubmittedFrame(history);
    const auto settle = sceneTable.syncFromSnapshot(snapshot, history);
    assert(settle.instanceCount == 1 && settle.unchanged == 1);
    packed = sceneTable.dataAt(0);
    assert(packed->previousWorldFromLocal[12] == 11.0f);
    assert(packed->worldFromLocal[12] == 11.0f);
    assert(!sceneTable.consumeDirtyRanges().empty());
    GpuInstanceTable::commitSubmittedFrame(history);
    const auto settled = sceneTable.syncFromSnapshot(snapshot, history);
    assert(settled.unchanged == 1);
    assert(sceneTable.consumeDirtyRanges().empty());

    // Empty snapshots retire removed objects and stop drawing them.
    snapshot.props.clear();
    const auto sync3 = sceneTable.syncFromSnapshot(snapshot, history);
    assert(sync3.instanceCount == 0 && sync3.removed == 1);
    assert(sceneTable.data() == nullptr);
    return 0;
}
