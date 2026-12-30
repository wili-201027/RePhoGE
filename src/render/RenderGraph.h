#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rpge::render {
using GraphResourceId = std::uint32_t;
using GraphPassId = std::uint32_t;
inline constexpr std::uint32_t InvalidGraphId = 0xFFFFFFFFu;

enum class GraphResourceKind : std::uint8_t { Buffer, Image };
enum class GraphQueue : std::uint8_t { Graphics, Compute, Transfer, Host };
enum class GraphAccess : std::uint8_t { Read, Write, ReadWrite };
enum class GraphUsage : std::uint8_t {
    Undefined, ColorAttachment, DepthAttachment, Sampled, Storage,
    TransferSource, TransferDestination, VertexBuffer, IndexBuffer,
    IndirectBuffer, UniformBuffer, Present, HostRead, HostWrite
};

struct GraphResourceDesc {
    GraphResourceKind kind = GraphResourceKind::Image;
    std::uint64_t sizeBytes = 0;
    std::uint64_t alignment = 1;
    std::uint32_t memoryTypeBits = 0xFFFFFFFFu;
    std::uint64_t aliasClass = 0;
    std::uint64_t usageMask = 0;
    bool transient = true;
    bool imported = false;
    bool aliasable = true;
    // True only when the Vulkan resource is created with concurrent queue
    // family sharing. Otherwise changing queue family requires ownership sync.
    bool concurrentQueueSharing = false;
};

struct GraphResourceUse {
    GraphResourceId resource = InvalidGraphId;
    GraphAccess access = GraphAccess::Read;
    GraphUsage usage = GraphUsage::Undefined;
};

struct GraphPassDesc {
    std::string name;
    GraphQueue queue = GraphQueue::Graphics;
    std::vector<GraphResourceUse> resources;
    std::vector<GraphPassId> dependsOn;
};

struct GraphQueueFamilies {
    std::uint32_t graphics = 0;
    std::uint32_t compute = 0;
    std::uint32_t transfer = 0;
    std::uint32_t host = 0;
};

struct GraphResourceLifetime {
    GraphResourceId resource = InvalidGraphId;
    std::size_t firstUse = 0;
    std::size_t lastUse = 0;
    std::size_t aliasSlot = static_cast<std::size_t>(-1);
};

struct GraphBarrier {
    GraphResourceId resource = InvalidGraphId;
    GraphPassId sourcePass = InvalidGraphId;
    GraphPassId destinationPass = InvalidGraphId;
    GraphUsage before = GraphUsage::Undefined;
    GraphUsage after = GraphUsage::Undefined;
    GraphQueue sourceQueue = GraphQueue::Graphics;
    GraphQueue destinationQueue = GraphQueue::Graphics;
    bool queueOwnershipTransfer = false;
    bool crossQueueDependency = false;
    bool aliasTransition = false;
};

struct GraphAliasSlot {
    GraphResourceKind kind = GraphResourceKind::Image;
    std::uint64_t sizeBytes = 0;
    std::uint64_t alignment = 1;
    std::uint32_t memoryTypeBits = 0xFFFFFFFFu;
    std::uint64_t aliasClass = 0;
    std::uint64_t usageMask = 0;
    bool aliasable = true;
    std::size_t lastUse = 0;
    std::vector<GraphResourceId> resources;
};

struct GraphCompileOptions {
    GraphQueueFamilies queueFamilies{};
    bool enableTransientAliasing = true;
};

struct CompiledRenderGraph {
    bool valid = false;
    std::string error;
    std::vector<GraphPassId> passOrder;
    // A wave is a synchronized frontier. Passes in one wave are independent;
    // an executor must finish/wait for the wave before beginning the next one.
    std::vector<std::vector<GraphPassId>> parallelWaves;
    std::vector<GraphBarrier> barriers;
    std::vector<GraphResourceLifetime> lifetimes;
    std::vector<GraphAliasSlot> aliasSlots;
    std::vector<std::size_t> resourceAliasSlots;
    std::uint64_t unaliasedBytes = 0;
    std::uint64_t allocatedBytes = 0;

    std::size_t aliasCount() const noexcept {
        std::size_t count = 0;
        for (const GraphAliasSlot& slot : aliasSlots)
            if (slot.resources.size() > 1) count += slot.resources.size() - 1;
        return count;
    }
    std::uint64_t bytesSaved() const noexcept {
        return unaliasedBytes > allocatedBytes ? unaliasedBytes - allocatedBytes : 0;
    }
};

class RenderGraph {
public:
    GraphResourceId createResource(std::string name, const GraphResourceDesc& desc);
    GraphResourceId importResource(std::string name, const GraphResourceDesc& desc);
    GraphPassId addPass(const GraphPassDesc& desc);
    void clear() noexcept;

    const std::string& resourceName(GraphResourceId id) const;
    const GraphPassDesc& pass(GraphPassId id) const;
    std::size_t resourceCount() const noexcept { return resources_.size(); }
    std::size_t passCount() const noexcept { return passes_.size(); }
    CompiledRenderGraph compile(const GraphCompileOptions& options = {}) const;

private:
    struct Resource { std::string name; GraphResourceDesc desc; };
    std::vector<Resource> resources_;
    std::vector<GraphPassDesc> passes_;
};
} // namespace rpge::render
