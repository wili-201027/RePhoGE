#include "render/VulkanRenderGraphSync.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <string>

using namespace rpge::render;

static GraphResourceDesc image(std::uint64_t size, std::uint64_t aliasClass = 1) {
    GraphResourceDesc desc;
    desc.kind = GraphResourceKind::Image;
    desc.sizeBytes = size;
    desc.alignment = 256;
    desc.memoryTypeBits = 1;
    desc.aliasClass = aliasClass;
    desc.usageMask = 3;
    return desc;
}

static void testUsageTranslation() {
    assert(graphUsagePipelineStages(GraphUsage::ColorAttachment) ==
           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    assert(graphUsageAccessMask(GraphUsage::ColorAttachment) ==
           (VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT));
    assert(graphUsagePipelineStages(GraphUsage::Sampled) ==
           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    assert(graphUsageAccessMask(GraphUsage::Sampled) ==
           VK_ACCESS_SHADER_READ_BIT);
    assert(graphUsageAccessMask(GraphUsage::TransferDestination) ==
           VK_ACCESS_TRANSFER_WRITE_BIT);
    assert(graphUsagePipelineStages(GraphUsage::IndirectBuffer) ==
           VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
}

static void testGraphicsPassDependency() {
    RenderGraph graph;
    const auto target = graph.createResource("post", image(4096));
    graph.addPass({"write", GraphQueue::Graphics,
        {{target, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    graph.addPass({"sample", GraphQueue::Graphics,
        {{target, GraphAccess::Read, GraphUsage::Sampled}}, {}});

    const auto compiled = graph.compile();
    assert(compiled.valid);
    VulkanGraphBarrierBatch batch;
    std::string error;
    assert(buildVulkanGraphBarrierBatch(compiled, 1, batch, &error));
    assert(error.empty());
    assert(!batch.empty());
    assert(batch.barrierCount == 1);
    assert(batch.sourceStages == VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    assert(batch.destinationStages == VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    assert(batch.memoryBarrier.srcAccessMask ==
           (VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT));
    assert(batch.memoryBarrier.dstAccessMask == VK_ACCESS_SHADER_READ_BIT);
}

static void testAliasedResourceDependency() {
    RenderGraph graph;
    const auto first = graph.createResource("first", image(512, 77));
    const auto second = graph.createResource("second", image(1024, 77));
    graph.addPass({"writeFirst", GraphQueue::Graphics,
        {{first, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    graph.addPass({"readFirst", GraphQueue::Graphics,
        {{first, GraphAccess::Read, GraphUsage::Sampled}}, {}});
    graph.addPass({"writeSecond", GraphQueue::Graphics,
        {{second, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    graph.addPass({"readSecond", GraphQueue::Graphics,
        {{second, GraphAccess::Read, GraphUsage::Sampled}}, {}});

    const auto compiled = graph.compile();
    assert(compiled.valid);
    assert(compiled.resourceAliasSlots[first] ==
           compiled.resourceAliasSlots[second]);
    VulkanGraphBarrierBatch batch;
    std::string error;
    assert(buildVulkanGraphBarrierBatch(compiled, 2, batch, &error));
    assert(!batch.empty());
    assert(batch.aliasTransitionCount == 1);
    assert(batch.memoryBarrier.srcAccessMask != 0);
    assert(batch.memoryBarrier.dstAccessMask != 0);
    assert(batch.sourceStages == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    assert(batch.destinationStages == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    assert(batch.memoryBarrier.srcAccessMask == VK_ACCESS_MEMORY_WRITE_BIT);
    assert(batch.memoryBarrier.dstAccessMask ==
           (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT));
}

static void testCrossQueueRequiresSubmissionSynchronization() {
    RenderGraph graph;
    auto desc = image(1024);
    desc.concurrentQueueSharing = true;
    const auto resource = graph.importResource("shared", desc);
    graph.addPass({"computeWrite", GraphQueue::Compute,
        {{resource, GraphAccess::Write, GraphUsage::Storage}}, {}});
    graph.addPass({"graphicsRead", GraphQueue::Graphics,
        {{resource, GraphAccess::Read, GraphUsage::Sampled}}, {}});

    GraphCompileOptions options;
    options.queueFamilies.compute = 1;
    options.queueFamilies.graphics = 0;
    const auto compiled = graph.compile(options);
    assert(compiled.valid);

    VulkanGraphBarrierBatch batch;
    std::string error;
    assert(!buildVulkanGraphBarrierBatch(compiled, 1, batch, &error));
    assert(batch.empty());
    assert(error.find("semaphore") != std::string::npos);
}

static void testInvalidGraphRejected() {
    CompiledRenderGraph invalid;
    VulkanGraphBarrierBatch batch;
    std::string error;
    assert(!buildVulkanGraphBarrierBatch(invalid, 0, batch, &error));
    assert(batch.empty());
    assert(!error.empty());
}

int main() {
    testUsageTranslation();
    testGraphicsPassDependency();
    testAliasedResourceDependency();
    testCrossQueueRequiresSubmissionSynchronization();
    testInvalidGraphRejected();
    return 0;
}
