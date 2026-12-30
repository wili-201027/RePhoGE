#include "render/RenderGraph.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
using namespace rpge::render;

static GraphResourceDesc resource(std::uint64_t size, std::uint64_t aliasClass = 7) {
    GraphResourceDesc d;
    d.kind = GraphResourceKind::Image;
    d.sizeBytes = size; d.alignment = 256; d.memoryTypeBits = 3;
    d.aliasClass = aliasClass; d.usageMask = 3;
    return d;
}

static void testHazardsAndQueueTransfer() {
    RenderGraph graph;
    auto scene = graph.importResource("scene", resource(4096));
    auto depth = graph.createResource("depth", resource(4096));
    auto post = graph.createResource("post", resource(4096));
    auto output = graph.importResource("swapchain", resource(4096));
    graph.addPass({"opaque", GraphQueue::Graphics, {
        {scene, GraphAccess::Write, GraphUsage::ColorAttachment},
        {depth, GraphAccess::Write, GraphUsage::DepthAttachment}}, {}});
    graph.addPass({"post", GraphQueue::Compute, {
        {scene, GraphAccess::Read, GraphUsage::Sampled},
        {depth, GraphAccess::Read, GraphUsage::Sampled},
        {post, GraphAccess::Write, GraphUsage::Storage}}, {}});
    graph.addPass({"present", GraphQueue::Graphics, {
        {post, GraphAccess::Read, GraphUsage::Sampled},
        {output, GraphAccess::Write, GraphUsage::Present}}, {}});
    GraphCompileOptions options;
    options.queueFamilies.graphics = 0; options.queueFamilies.compute = 1;
    const auto result = graph.compile(options);
    assert(result.valid && result.passOrder.size() == 3);
    assert(result.parallelWaves.size() == 3);
    bool transfer = false;
    for (const auto& barrier : result.barriers) transfer |= barrier.queueOwnershipTransfer;
    assert(transfer);
}

static void testAliasing() {
    RenderGraph graph;
    auto a = graph.createResource("a", resource(1024));
    auto b = graph.createResource("b", resource(2048));
    auto c = graph.createResource("c", resource(512));
    auto external = graph.importResource("external", resource(4096));
    graph.addPass({"writeA", GraphQueue::Graphics, {{a, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    graph.addPass({"readA", GraphQueue::Graphics, {{a, GraphAccess::Read, GraphUsage::Sampled}}, {}});
    graph.addPass({"writeB", GraphQueue::Graphics, {{b, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    graph.addPass({"readB", GraphQueue::Graphics, {{b, GraphAccess::Read, GraphUsage::Sampled}}, {}});
    graph.addPass({"writeC", GraphQueue::Graphics, {{c, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    graph.addPass({"readC", GraphQueue::Graphics, {{c, GraphAccess::Read, GraphUsage::Sampled}}, {}});
    graph.addPass({"writeExternal", GraphQueue::Graphics, {{external, GraphAccess::Write, GraphUsage::Present}}, {}});
    const auto result = graph.compile();
    assert(result.valid && result.aliasSlots.size() == 1);
    assert(result.aliasCount() == 2);
    assert(result.allocatedBytes == 2048);
    assert(result.unaliasedBytes == 3584);
    assert(result.bytesSaved() == 1536);
    assert(result.resourceAliasSlots[a] == result.resourceAliasSlots[b]);
    assert(result.resourceAliasSlots[b] == result.resourceAliasSlots[c]);
    assert(result.resourceAliasSlots[external] == static_cast<std::size_t>(-1));
    bool aliasBarrier = false;
    for (const auto& barrier : result.barriers) aliasBarrier |= barrier.aliasTransition;
    assert(aliasBarrier);
}

static void testNonAliasableResourcesStillConsumeBudget() {
    RenderGraph graph;
    auto d = resource(640);
    d.aliasable = false;
    auto a = graph.createResource("pinned", d);
    graph.addPass({"write", GraphQueue::Graphics,
        {{a, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    const auto result = graph.compile();
    assert(result.valid && result.aliasSlots.size() == 1);
    assert(result.allocatedBytes == 640 && result.unaliasedBytes == 640);
}

static void testSameWaveResourcesNeverAlias() {
    RenderGraph graph;
    auto aDesc = resource(256);
    aDesc.concurrentQueueSharing = true;
    auto a = graph.createResource("a", aDesc);
    auto b = graph.createResource("b", resource(256));
    graph.addPass({"writeBoth", GraphQueue::Graphics, {
        {a, GraphAccess::Write, GraphUsage::ColorAttachment},
        {b, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    graph.addPass({"readA", GraphQueue::Graphics, {{a, GraphAccess::Read, GraphUsage::Sampled}}, {}});
    graph.addPass({"readB", GraphQueue::Graphics, {{b, GraphAccess::Read, GraphUsage::Sampled}}, {}});
    const auto result = graph.compile();
    assert(result.valid && result.aliasSlots.size() == 2);
}

static void testConcurrentReadersOnConcurrentResource() {
    RenderGraph graph;
    auto desc = resource(256);
    desc.concurrentQueueSharing = true;
    auto input = graph.importResource("input", desc);
    auto aDesc = resource(256);
    aDesc.concurrentQueueSharing = true;
    auto bDesc = resource(256);
    bDesc.concurrentQueueSharing = true;
    auto a = graph.createResource("a", aDesc);
    auto b = graph.createResource("b", bDesc);
    auto output = graph.createResource("output", resource(256));
    graph.addPass({"branchA", GraphQueue::Compute,
        {{input, GraphAccess::Read, GraphUsage::Sampled},
         {a, GraphAccess::Write, GraphUsage::Storage}}, {}});
    graph.addPass({"branchB", GraphQueue::Graphics,
        {{input, GraphAccess::Read, GraphUsage::Sampled},
         {b, GraphAccess::Write, GraphUsage::Storage}}, {}});
    graph.addPass({"join", GraphQueue::Graphics,
        {{a, GraphAccess::Read, GraphUsage::Sampled},
         {b, GraphAccess::Read, GraphUsage::Sampled},
         {output, GraphAccess::Write, GraphUsage::ColorAttachment}}, {}});
    GraphCompileOptions options;
    options.queueFamilies.compute = 1; options.queueFamilies.graphics = 0;
    const auto result = graph.compile(options);
    assert(result.valid && result.parallelWaves.size() == 2);
    assert(result.parallelWaves.front().size() == 2);
    bool crossQueueDependency = false;
    bool ownershipTransfer = false;
    for (const auto& barrier : result.barriers) {
        crossQueueDependency |= barrier.crossQueueDependency;
        ownershipTransfer |= barrier.queueOwnershipTransfer;
    }
    assert(crossQueueDependency && !ownershipTransfer);
}

static void testInvalidReadAndCycles() {
    RenderGraph graph;
    auto temp = graph.createResource("temp", resource(256));
    graph.addPass({"illegalRead", GraphQueue::Graphics,
        {{temp, GraphAccess::Read, GraphUsage::Sampled}}, {}});
    const auto invalid = graph.compile();
    assert(!invalid.valid && invalid.error.find("before first write") != std::string::npos);

    RenderGraph cyclic;
    auto imported = cyclic.importResource("imported", resource(256));
    cyclic.addPass({"first", GraphQueue::Graphics,
        {{imported, GraphAccess::Read, GraphUsage::Sampled}}, {1}});
    cyclic.addPass({"second", GraphQueue::Compute,
        {{imported, GraphAccess::Read, GraphUsage::Sampled}}, {0}});
    const auto cycle = cyclic.compile();
    assert(!cycle.valid && cycle.error.find("cycle") != std::string::npos);
}

int main() {
    testHazardsAndQueueTransfer();
    testAliasing();
    testSameWaveResourcesNeverAlias();
    testNonAliasableResourcesStillConsumeBudget();
    testConcurrentReadersOnConcurrentResource();
    testInvalidReadAndCycles();
    std::cout << "RenderGraphTests OK\n";
}
