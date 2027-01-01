#pragma once

#include "render/GpuInstanceTransforms.h"
#include "render/RenderSnapshot.h"
#include "render/VulkanRendererTypes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <array>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace rpge::render {

// A draw batch is one contiguous range in Frame::instances. The key captures
// immutable geometry identity plus render-pass compatibility (room/opacity).
// Color and PBR values stay per-instance and therefore do not split batches.
struct GpuInstanceBatchKey {
    std::uint8_t primitive = 0;
    int room = 0;
    bool translucent = false;
    std::uint64_t geometryRevision = 0;
    std::uintptr_t geometryIdentity = 0;
    std::uint64_t detailRevision = 0;
    std::uint64_t uniqueIdentity = 0;
    std::uint64_t translucentOrder = 0;

    friend bool operator==(const GpuInstanceBatchKey& a,
                           const GpuInstanceBatchKey& b) noexcept {
        return a.primitive == b.primitive &&
               a.room == b.room &&
               a.translucent == b.translucent &&
               a.geometryRevision == b.geometryRevision &&
               a.geometryIdentity == b.geometryIdentity &&
               a.detailRevision == b.detailRevision &&
               a.uniqueIdentity == b.uniqueIdentity &&
               a.translucentOrder == b.translucentOrder;
    }
};

struct GpuInstanceBatch {
    GpuInstanceBatchKey key;
    std::uint32_t firstInstance = 0;
    std::uint32_t instanceCount = 0;
};

struct GpuInstanceBatchStats {
    std::size_t sourceProps = 0;
    std::size_t instances = 0;
    std::size_t batches = 0;
    std::size_t skippedInvalid = 0;
    std::size_t duplicateStableIds = 0;
    std::size_t skippedUnsupported = 0;
    std::size_t transformCacheHits = 0;
    std::size_t transformRebuilds = 0;
    std::size_t sortCacheHits = 0;
    std::size_t sortRebuilds = 0;
};

class GpuInstanceBatcher {
public:
    using GpuRecord = VulkanRendererInternal::GpuRenderInstanceData;

    struct Frame {
        std::vector<GpuRecord> instances;
        std::vector<std::uint64_t> instanceStableIds;
        std::vector<std::uint64_t> instanceRevisions;
        std::vector<GpuInstanceBatch> batches;
        std::vector<std::shared_ptr<const RenderGeometrySnapshot>> geometryLeases;
        GpuInstanceBatchStats stats;
        std::uint64_t frameId = 0;
    };

    // Build on the render-preparation thread. Call commitSubmittedFrame only
    // after the corresponding Vulkan submission succeeds.
    // output is caller-owned per-frame-slot storage. Reuse it only after the
    // fence for the prior submission using that slot has completed; its
    // geometryLeases then retain immutable mesh data until the slot is reused.
    void build(
        const RenderSnapshot& snapshot,
        InstanceTransformHistory& history,
        Frame& output,
        const std::array<Vec3, 10>* roomIndirectRadiance = nullptr,
        bool includeTranslucent = true,
        std::uint32_t primitiveMask = 0xFFFFFFFFu,
        const std::unordered_map<std::uint64_t, std::uint64_t>*
            meshSelectionRevisions = nullptr);

    static void commitSubmittedFrame(InstanceTransformHistory& history) {
        history.commitFrame();
    }

private:
    struct Pending {
        GpuInstanceBatchKey key;
        std::uint64_t stableId = 0;
        std::uint64_t instanceRevision = 0;
        GpuRecord record{};
    };

    static GpuInstanceBatchKey makeKey(
        const RenderPropSnapshot& prop,
        std::uint64_t sourceOrder,
        std::uint64_t detailRevision);
    static bool keyLess(const GpuInstanceBatchKey& a,
                        const GpuInstanceBatchKey& b) noexcept;

    std::vector<Pending> pending_;
    struct CachedTransform {
        std::uint64_t revision = 0;
        std::uint64_t lastSeenFrame = 0;
        InstanceMatrix worldFromLocal{};
    };

    // Cached sorted index order. It is valid only while the accepted source
    // sequence (stable IDs + complete batch keys) remains exactly equal.
    std::vector<std::size_t> order_;
    std::vector<std::uint64_t> cachedLayoutStableIds_;
    std::vector<GpuInstanceBatchKey> cachedLayoutKeys_;
    bool sortCacheValid_ = false;
    std::unordered_set<std::uint64_t> seenStableIds_;
    std::unordered_map<std::uint64_t, CachedTransform> transformCache_;
    std::unordered_set<const RenderGeometrySnapshot*> retainedGeometry_;
};

} // namespace rpge::render
