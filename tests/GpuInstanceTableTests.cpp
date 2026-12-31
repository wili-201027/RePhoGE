#include "render/GpuInstanceTable.h"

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
    return 0;
}
