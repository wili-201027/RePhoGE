#pragma once

#include "render/GpuInstanceTransforms.h"
#include "render/VulkanRendererTypes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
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
        if (record.stableId == 0) return {};
        auto found = slots_.find(record.stableId);
        std::uint32_t slot = 0;
        bool inserted = false;
        if (found == slots_.end()) {
            slot = static_cast<std::uint32_t>(gpu_.size());
            slots_.emplace(record.stableId, slot);
            gpu_.emplace_back();
            dirty_.push_back(false);
            inserted = true;
        } else {
            slot = found->second;
        }

        VulkanRendererInternal::GpuRenderInstanceData packed{};
        const auto current = makeInstanceMatrix(record.transform);
        std::copy(current.begin(), current.end(), packed.worldFromLocal);
        std::copy(record.previous.begin(), record.previous.end(), packed.previousWorldFromLocal);
        std::copy(record.colorAlpha, record.colorAlpha + 4, packed.colorAlpha);
        std::copy(record.indirectRoom, record.indirectRoom + 4, packed.indirectRoom);
        std::copy(record.pbrProperties, record.pbrProperties + 4, packed.pbrProperties);
        std::copy(record.surfaceEffects, record.surfaceEffects + 4, packed.surfaceEffects);
        std::copy(record.emissiveData, record.emissiveData + 4, packed.emissiveData);

        const bool changed = inserted ||
            std::memcmp(&gpu_[slot], &packed, sizeof(packed)) != 0;
        if (changed) {
            gpu_[slot] = packed;
            dirty_[slot] = true;
        }
        return {slot, inserted, changed};
    }

    bool erase(std::uint64_t stableId) {
        const auto found = slots_.find(stableId);
        if (found == slots_.end()) return false;
        const std::uint32_t slot = found->second;
        const std::uint32_t last = static_cast<std::uint32_t>(gpu_.size() - 1);
        slots_.erase(found);
        if (slot != last) {
            gpu_[slot] = gpu_[last];
            std::uint64_t movedId = 0;
            for (const auto& entry : slots_) {
                if (entry.second == last) { movedId = entry.first; break; }
            }
            if (movedId != 0) slots_[movedId] = slot;
            dirty_[slot] = true;
        }
        gpu_.pop_back();
        dirty_.pop_back();
        return true;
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

    const VulkanRendererInternal::GpuRenderInstanceData* data() const noexcept {
        return gpu_.empty() ? nullptr : gpu_.data();
    }
    std::size_t size() const noexcept { return gpu_.size(); }
    bool contains(std::uint64_t id) const noexcept { return slots_.find(id) != slots_.end(); }
    std::uint32_t firstInstance(std::uint64_t id) const noexcept {
        const auto it = slots_.find(id);
        return it == slots_.end() ? InvalidSlot : it->second;
    }
    static constexpr std::uint32_t InvalidSlot = UINT32_MAX;

private:
    std::vector<VulkanRendererInternal::GpuRenderInstanceData> gpu_;
    std::vector<bool> dirty_;
    std::unordered_map<std::uint64_t, std::uint32_t> slots_;
};

} // namespace rpge::render
