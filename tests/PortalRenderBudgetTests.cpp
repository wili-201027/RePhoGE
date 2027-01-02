#include "render/PortalRenderBudget.h"

#include <cassert>
#include <cstdint>
#include <limits>
#include <utility>
#include <unordered_map>
#include <vector>

using namespace rpge::render;

static PortalViewCandidate candidate(
    std::vector<std::uint64_t> path,
    PortalProjectedRect bounds,
    std::uint32_t depth = 1) {
    PortalViewCandidate value;
    value.rootCameraId = 7;
    value.portalPath = std::move(path);
    value.recursionDepth = depth;
    value.projectedBounds = bounds;
    value.transformRevision = 11;
    value.contentRevision = 13;
    value.lightingRevision = 17;
    return value;
}

int main() {
    PortalRenderBudgetConfig config;
    config.maxRecursionDepth = 2;
    config.minProjectedPixels = 64;
    config.halfResolutionMinPixels = 32 * 32;
    config.nativeTaauMinPixels = 256 * 256;
    config.maxRenderedPixels = 1024 * 1024;
    PortalRenderBudgetPlanner planner(config);

    const auto large = candidate({101}, {0.0, 0.0, 0.8, 0.8});
    const auto medium = candidate({101, 202}, {0.1, 0.1, 0.5, 0.5}, 2);
    const auto tooDeep = candidate({101, 202, 303}, {0.0, 0.0, 1.0, 1.0}, 3);
    const auto tiny = candidate({404}, {0.0, 0.0, 0.001, 0.001});
    const auto outside = candidate({505}, {1.2, 0.1, 1.5, 0.4});

    const auto first = planner.build(
        {large, medium, tooDeep, tiny, outside}, 512, 512);
    assert(first.entries.size() == 5);
    const auto findPath = [&first](std::vector<std::uint64_t> path) -> const PortalRenderPlanEntry& {
        const auto id = PortalRenderBudgetPlanner::makePathId(7, path);
        for (const auto& entry : first.entries)
            if (entry.viewPathId == id) return entry;
        assert(false && "Missing portal path in render plan");
        return first.entries.front();
    };
    const auto& largePlan = findPath({101});
    const auto& mediumPlan = findPath({101,202});
    assert(largePlan.valid);
    assert(largePlan.quality == PortalRenderQuality::Native);
    assert(largePlan.useNativeTaau);
    assert(mediumPlan.valid);
    assert(mediumPlan.quality == PortalRenderQuality::Half);
    assert(!mediumPlan.useNativeTaau);
    assert(first.stats.culledByRecursion == 1);
    assert(first.stats.culledByArea == 2);
    assert(first.entries.size() == 5);
    assert(first.stats.culledByRecursion == 1);
    assert(first.stats.culledByArea == 2);

    const auto reversePathId = PortalRenderBudgetPlanner::makePathId(7, {202, 101});
    const auto forwardPathId = PortalRenderBudgetPlanner::makePathId(7, {101, 202});
    assert(reversePathId != forwardPathId);
    assert(PortalRenderBudgetPlanner::makePathId(7, {101}) !=
           PortalRenderBudgetPlanner::makePathId(8, {101}));

    std::unordered_map<std::uint64_t, PortalTargetSignature> cache;
    cache.emplace(first.entries[0].viewPathId, first.entries[0].signature);
    const auto second = planner.build({large}, 512, 512, cache);
    assert(second.entries[0].valid);
    assert(second.entries[0].reuseTarget);
    assert(second.stats.reusedTargets == 1);

    cache[first.entries[0].viewPathId].contentRevision++;
    const auto invalidated = planner.build({large}, 512, 512, cache);
    assert(!invalidated.entries[0].reuseTarget);

    PortalRenderBudgetConfig limited = config;
    limited.maxRenderedPixels = 100;
    PortalRenderBudgetPlanner limitedPlanner(limited);
    const auto budget = limitedPlanner.build({large}, 512, 512);
    assert(!budget.entries[0].valid);
    assert(budget.stats.culledByBudget == 1);

    // Non-finite projection data must be culled instead of poisoning sizing.
    auto invalid = candidate({909}, {0.0, 0.0, 0.5, 0.5});
    invalid.projectedBounds.maxX = std::numeric_limits<double>::quiet_NaN();
    const auto bad = planner.build({invalid}, 512, 512);
    assert(!bad.entries[0].valid);
}
