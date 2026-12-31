#pragma once

#include "render/GpuInstanceTransforms.h"
#include "render/RenderSnapshot.h"
#include "render/VulkanRendererTypes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rpge::render {

// CPU-side dense instance table. Slot indices are the firstInstance values
// consumed by the instanced shader. It deliberately does not own Vulkan objects.
class GpuInstanceTable {
public:
    struct Record {
        std::uint64_t stableId = 0;
        InstanceTransform transform;
        InstanceMatrix previous = makeInstanceMatrix(transform);
        float colorAlpha[4]{1.f, 1.f, 1.f, 1.f};
        float indirectRoom[4]{};
        float pbrProperties[4]{};
        float surfaceEffects[4]{};
        float emissiveData[4]{};
    };

    struct DirtyRange {
        std::uint32_t firstInstance = 0;
        std::uint32_t instanceCount = 0;
        std::size_t byteOffset = 0;
        std::size_t byteSize = 0;
    };

    struct UpsertResult {
        std::uint32_t firstInstance = 0;
        bool inserted = false;
        bool changed = false;
    };

    UpsertResult upsert(const Record& record) {
        VulkanRendererInternal::GpuRenderInstanceData packed{};
        const auto current = makeInstanceMatrix(record.transform);
        std::copy(current.begin(), current.end(), packed.worldFromLocal);
        std::copy(record.previous.begin(), record.previous.end(),
                  packed.previousWorldFromLocal);
        std::copy(record.colorAlpha, record.colorAlpha + 4, packed.colorAlpha);
        std::copy(record.indirectRoom, record.indirectRoom + 4, packed.indirectRoom);
        std::copy(record.pbrProperties, record.pbrProperties + 4, packed.pbrProperties);
        std::copy(record.surfaceEffects, record.surfaceEffects + 4, packed.surfaceEffects);
        std::copy(record.emissiveData, record.emissiveData + 4, packed.emissiveData);
        return upsertPacked(record.stableId, packed);
    }

    UpsertResult upsertPacked(
        std::uint64_t stableId,
        const VulkanRendererInternal::GpuRenderInstanceData& packed) {
        if (stableId == 0) return {};
        auto found = slots_.find(stableId);
        std::uint32_t slot = 0;
        bool inserted = false;
        if (found == slots_.end()) {
            if (gpu_.size() >= std::numeric_limits<std::uint32_t>::max())
                return {};
            slot = static_cast<std::uint32_t>(gpu_.size());
            slots_.emplace(stableId, slot);
            stableIds_.push_back(stableId);
            gpu_.emplace_back();
            dirty_.push_back(false);
            slotRevisions_.push_back(0);
            seenEpochs_.push_back(0);
            inserted = true;
        } else {
            slot = found->second;
        }

        const bool changed = inserted ||
            std::memcmp(&gpu_[slot], &packed, sizeof(packed)) != 0;
        if (changed) {
            gpu_[slot] = packed;
            markSlotChanged(slot);
        }
        return {slot, inserted, changed};
    }

    struct SyncStats {
        std::size_t instanceCount = 0;
        std::size_t inserted = 0;
        std::size_t updated = 0;
        std::size_t removed = 0;
        std::size_t duplicates = 0;
        std::size_t unchanged = 0;
    };

    // Convert renderable Scene props to the packed GPU table. The transform
    // history is staged here but must be committed only after frame submission
    // succeeds, so dropped snapshots never advance motion-vector history.
    SyncStats syncFromSnapshot(
        const RenderSnapshot& snapshot,
        InstanceTransformHistory& history) {
        history.beginFrame();
        if (++syncEpoch_ == 0) {
            std::fill(seenEpochs_.begin(), seenEpochs_.end(), 0);
            syncEpoch_ = 1;
        }

        SyncStats stats;
        for (const RenderPropSnapshot& prop : snapshot.props) {
            if (prop.stableId == 0) continue;
            const auto prior = slots_.find(prop.stableId);
            if (prior != slots_.end() &&
                seenEpochs_[prior->second] == syncEpoch_) {
                ++stats.duplicates;
                continue;
            }

            Record record;
            record.stableId = prop.stableId;
            record.transform.position = prop.center;
            record.transform.orientation = prop.orientation;
            record.transform.scale = prop.size;
            record.colorAlpha[0] = prop.color[0];
            record.colorAlpha[1] = prop.color[1];
            record.colorAlpha[2] = prop.color[2];
            record.colorAlpha[3] = prop.surfaceMaterial.opacity;
            record.indirectRoom[3] = static_cast<float>(prop.room);
            record.pbrProperties[0] = prop.surfaceMaterial.roughness;
            record.pbrProperties[1] = prop.surfaceMaterial.metallic;
            record.pbrProperties[2] = prop.surfaceMaterial.ambientOcclusion;
            record.surfaceEffects[0] = prop.surfaceMaterial.heightScale;
            record.surfaceEffects[1] = prop.surfaceMaterial.opacity;
            record.surfaceEffects[2] = prop.surfaceMaterial.transmission;
            record.surfaceEffects[3] = prop.surfaceMaterial.alphaMasked ? 1.0f : 0.0f;

            const InstanceMatrix current = makeInstanceMatrix(record.transform);
            const auto temporal = history.resolveMatrix(prop.stableId, current);
            record.previous = temporal.previous;
            history.stageMatrix(prop.stableId, current);

            const UpsertResult result = upsert(record);
            if (result.firstInstance == InvalidSlot) continue;
            if (result.firstInstance >= seenEpochs_.size())
                seenEpochs_.resize(seenEpochs_.size() + 1, 0);
            seenEpochs_[result.firstInstance] = syncEpoch_;
            if (result.inserted) ++stats.inserted;
            else if (result.changed) ++stats.updated;
            else ++stats.unchanged;
        }

        // Swap-remove unseen entries without allocating a temporary set/vector.
        // Do not advance i after erasure: the former tail now occupies this slot.
        std::size_t i = 0;
        while (i < gpu_.size()) {
            if (i < seenEpochs_.size() && seenEpochs_[i] == syncEpoch_) {
                ++i;
                continue;
            }
            const std::uint64_t staleId = stableIds_[i];
            erase(staleId);
            ++stats.removed;
        }
        stats.instanceCount = gpu_.size();
        return stats;
    }

    static void commitSubmittedFrame(InstanceTransformHistory& history) {
        history.commitFrame();
    }

    bool erase(std::uint64_t stableId) {
        const auto found = slots_.find(stableId);
        if (found == slots_.end()) return false;
        const std::uint32_t slot = found->second;
        const std::uint32_t last = static_cast<std::uint32_t>(gpu_.size() - 1);
        slots_.erase(found);
        if (slot != last) {
            gpu_[slot] = gpu_[last];
            stableIds_[slot] = stableIds_[last];
            slots_[stableIds_[slot]] = slot;
            seenEpochs_[slot] = seenEpochs_[last];
            markSlotChanged(slot);
        }
        gpu_.pop_back();
        stableIds_.pop_back();
        dirty_.pop_back();
        slotRevisions_.pop_back();
        seenEpochs_.pop_back();
        advanceRevision();
        return true;
    }

    // Removes objects no longer present in the new snapshot. The set of IDs is
    // prepared once by the caller so this remains linear in the table size.
    void retainOnly(const std::vector<std::uint64_t>& liveIds) {
        std::unordered_set<std::uint64_t> live;
        live.reserve(liveIds.size());
        for (const auto id : liveIds) if (id != 0) live.insert(id);

        std::vector<std::uint64_t> removed;
        removed.reserve(slots_.size());
        for (const auto& entry : slots_) {
            if (live.find(entry.first) == live.end()) removed.push_back(entry.first);
        }
        for (const auto id : removed) erase(id);
    }

    std::vector<DirtyRange> consumeDirtyRanges() {
        std::vector<DirtyRange> ranges;
        std::size_t i = 0;
        while (i < dirty_.size()) {
            while (i < dirty_.size() && !dirty_[i]) ++i;
            if (i == dirty_.size()) break;
            const std::size_t begin = i;
            while (i < dirty_.size() && dirty_[i]) ++i;
            const auto count = i - begin;
            ranges.push_back({
                static_cast<std::uint32_t>(begin),
                static_cast<std::uint32_t>(count),
                begin * sizeof(VulkanRendererInternal::GpuRenderInstanceData),
                count * sizeof(VulkanRendererInternal::GpuRenderInstanceData)
            });
            std::fill(dirty_.begin() + begin, dirty_.begin() + i, false);
        }
        return ranges;
    }

    struct UploadPlan {
        std::vector<DirtyRange> ranges;
        std::uint32_t instanceCount = 0;
        std::uint64_t revision = 0;
        bool fullUpload = false;
    };

    // The caller stores revision and count independently for each in-flight
    // frame slot, and commits them only after the mapped/staging upload succeeds.
    UploadPlan planUpload(std::uint64_t uploadedRevision,
                          std::size_t uploadedCount) const {
        UploadPlan plan;
        plan.instanceCount = static_cast<std::uint32_t>(gpu_.size());
        plan.revision = revision_;
        // Count changes do not imply that every record changed. Appends are
        // represented by the new slots' revisions; removals only change the
        // logical draw count unless compaction moved a surviving record.
        (void)uploadedCount;
        plan.ranges = dirtyRangesSince(uploadedRevision);
        return plan;
    }

    // Each frame slot has its own GPU buffer. Querying changes against that
    // slot's uploaded revision avoids losing updates when the other slot renders.
    std::vector<DirtyRange> dirtyRangesSince(std::uint64_t uploadedRevision) const {
        std::vector<DirtyRange> ranges;
        std::size_t i = 0;
        while (i < slotRevisions_.size()) {
            while (i < slotRevisions_.size() &&
                   slotRevisions_[i] <= uploadedRevision) ++i;
            if (i == slotRevisions_.size()) break;
            const std::size_t begin = i;
            while (i < slotRevisions_.size() &&
                   slotRevisions_[i] > uploadedRevision) ++i;
            const std::size_t count = i - begin;
            ranges.push_back({
                static_cast<std::uint32_t>(begin),
                static_cast<std::uint32_t>(count),
                begin * sizeof(VulkanRendererInternal::GpuRenderInstanceData),
                count * sizeof(VulkanRendererInternal::GpuRenderInstanceData)
            });
        }
        return ranges;
    }

    const VulkanRendererInternal::GpuRenderInstanceData* data() const noexcept {
        return gpu_.empty() ? nullptr : gpu_.data();
    }
    const VulkanRendererInternal::GpuRenderInstanceData* dataAt(
        std::size_t slot) const noexcept {
        return slot < gpu_.size() ? &gpu_[slot] : nullptr;
    }
    std::size_t size() const noexcept { return gpu_.size(); }
    bool contains(std::uint64_t id) const noexcept {
        return slots_.find(id) != slots_.end();
    }
    std::uint32_t firstInstance(std::uint64_t id) const noexcept {
        const auto it = slots_.find(id);
        return it == slots_.end() ? InvalidSlot : it->second;
    }
    std::uint64_t revision() const noexcept { return revision_; }
    static constexpr std::uint32_t InvalidSlot = UINT32_MAX;

private:
    void advanceRevision() noexcept {
        ++revision_;
        if (revision_ == 0) ++revision_;
    }

    void markSlotChanged(std::uint32_t slot) noexcept {
        advanceRevision();
        if (slot < dirty_.size()) dirty_[slot] = true;
        if (slot < slotRevisions_.size()) slotRevisions_[slot] = revision_;
    }

    std::vector<VulkanRendererInternal::GpuRenderInstanceData> gpu_;
    std::vector<std::uint64_t> stableIds_;
    std::vector<bool> dirty_;
    std::vector<std::uint64_t> slotRevisions_;
    std::vector<std::uint64_t> seenEpochs_;
    std::unordered_map<std::uint64_t, std::uint32_t> slots_;
    std::uint64_t revision_ = 0;
    std::uint64_t syncEpoch_ = 0;
};

} // namespace rpge::render
