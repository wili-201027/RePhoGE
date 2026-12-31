#pragma once

#include <algorithm>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rpge::render {

enum class ResourceKind : std::uint8_t {
    Mesh, Texture, Material, Shader, Buffer, Audio, Other
};

enum class ResourceState : std::uint8_t {
    Unloaded, Queued, Resident, Evicted
};

struct ResourceHandle {
    static constexpr std::uint32_t Invalid = 0xFFFFFFFFu;
    std::uint32_t index = Invalid;
    std::uint32_t generation = 0;
    explicit operator bool() const noexcept { return index != Invalid; }
    friend bool operator==(ResourceHandle a, ResourceHandle b) noexcept {
        return a.index == b.index && a.generation == b.generation;
    }
    friend bool operator!=(ResourceHandle a, ResourceHandle b) noexcept {
        return !(a == b);
    }
};

struct ResourceRetentionToken {};

class ResourceLease {
public:
    ResourceLease() = default;
    explicit operator bool() const noexcept { return static_cast<bool>(handle_) && static_cast<bool>(token_); }
    ResourceHandle handle() const noexcept { return handle_; }
private:
    friend class RenderResourceManager;
    ResourceLease(ResourceHandle handle, std::shared_ptr<const ResourceRetentionToken> token)
        : handle_(handle), token_(std::move(token)) {}
    ResourceHandle handle_{};
    std::shared_ptr<const ResourceRetentionToken> token_;
};

struct ResourceDesc {
    std::string key;
    ResourceKind kind = ResourceKind::Other;
    std::uint64_t expectedBytes = 0;
    std::uint32_t priority = 0;
    bool pinned = false;
};

struct ResourceInfo {
    ResourceHandle handle;
    ResourceDesc desc;
    ResourceState state = ResourceState::Unloaded;
    std::uint64_t residentBytes = 0;
    std::uint64_t lastVisibleFrame = 0;
    std::uint64_t lastUsedFrame = 0;
    bool everVisible = false;
};

struct ResourceBudgetResult {
    bool accepted = false;
    std::uint64_t residentBytes = 0;
    std::uint64_t budgetBytes = 0;
    std::vector<ResourceHandle> evicted;
};

class RenderResourceManager {
    struct Slot {
        ResourceInfo info;
        std::uint32_t generation = 1;
        std::uint32_t nextFree = ResourceHandle::Invalid;
        bool alive = false;
        std::shared_ptr<ResourceRetentionToken> retention;
    };

public:
    explicit RenderResourceManager(
        std::uint64_t budgetBytes = 512ull << 20,
        std::uint64_t visibilityGraceFrames = 2)
        : budgetBytes_(budgetBytes),
          visibilityGraceFrames_(visibilityGraceFrames) {}

    ResourceHandle registerResource(const ResourceDesc& desc) {
        if (desc.key.empty() || desc.expectedBytes == 0) return {};
        std::lock_guard<std::mutex> lock(mutex_);
        const auto existing = byKey_.find(desc.key);
        if (existing != byKey_.end()) {
            const Slot& slot = slots_[existing->second];
            if (slot.alive) {
                if (slot.info.desc.kind != desc.kind ||
                    slot.info.desc.expectedBytes != desc.expectedBytes) return {};
                return slot.info.handle;
            }
        }

        std::uint32_t index = ResourceHandle::Invalid;
        if (freeHead_ != ResourceHandle::Invalid) {
            index = freeHead_;
            freeHead_ = slots_[index].nextFree;
        } else {
            if (slots_.size() >= ResourceHandle::Invalid) return {};
            index = static_cast<std::uint32_t>(slots_.size());
            slots_.emplace_back();
        }

        Slot& slot = slots_[index];
        slot.alive = true;
        slot.retention = std::make_shared<ResourceRetentionToken>();
        slot.nextFree = ResourceHandle::Invalid;
        slot.info = {};
        slot.info.handle = {index, slot.generation};
        slot.info.desc = desc;
        slot.info.state = ResourceState::Unloaded;
        byKey_[desc.key] = index;
        return slot.info.handle;
    }

    bool unregisterResource(ResourceHandle handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = findLocked(handle);
        if (!slot || (slot->retention && slot->retention.use_count() > 1)) return false;
        if (slot->info.state == ResourceState::Resident)
            residentBytes_ -= slot->info.residentBytes;
        byKey_.erase(slot->info.desc.key);
        slot->alive = false;
        slot->retention.reset();
        slot->info = {};
        ++slot->generation;
        if (slot->generation == 0) ++slot->generation;
        slot->nextFree = freeHead_;
        freeHead_ = handle.index;
        return true;
    }

    ResourceLease retain(ResourceHandle handle) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const Slot* slot = findLocked(handle);
        if (!slot || !slot->retention) return {};
        return ResourceLease(handle, slot->retention);
    }

    bool valid(ResourceHandle handle) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return findLocked(handle) != nullptr;
    }

    bool queue(ResourceHandle handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = findLocked(handle);
        if (!slot || slot->info.state == ResourceState::Resident) return false;
        slot->info.state = ResourceState::Queued;
        return true;
    }

    bool markVisible(ResourceHandle handle, std::uint64_t frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = findLocked(handle);
        if (!slot) return false;
        slot->info.lastVisibleFrame =
            std::max(slot->info.lastVisibleFrame, frame);
        slot->info.lastUsedFrame = std::max(slot->info.lastUsedFrame, frame);
        slot->info.everVisible = true;
        return true;
    }

    bool markUsed(ResourceHandle handle, std::uint64_t frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = findLocked(handle);
        if (!slot) return false;
        slot->info.lastUsedFrame =
            std::max(slot->info.lastUsedFrame, frame);
        return true;
    }

    ResourceBudgetResult commitResident(
        ResourceHandle handle, std::uint64_t actualBytes,
        std::uint64_t frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        ResourceBudgetResult result;
        result.budgetBytes = budgetBytes_;
        Slot* target = findLocked(handle);
        if (!target || actualBytes == 0 ||
            actualBytes > target->info.desc.expectedBytes) {
            result.residentBytes = residentBytes_;
            return result;
        }

        const std::uint64_t alreadyResident =
            target->info.state == ResourceState::Resident
                ? target->info.residentBytes : 0;
        const std::uint64_t base = residentBytes_ - alreadyResident;
        if (actualBytes > budgetBytes_) {
            result.residentBytes = residentBytes_;
            return result;
        }
        if (actualBytes >
            std::numeric_limits<std::uint64_t>::max() - base) {
            result.residentBytes = residentBytes_;
            return result;
        }
        const std::uint64_t usageAfterCommit = base + actualBytes;
        const std::uint64_t needed = usageAfterCommit > budgetBytes_
            ? usageAfterCommit - budgetBytes_ : 0;
        if (needed != 0 && !evictForLocked(needed, handle, frame, result.evicted)) {
            result.residentBytes = residentBytes_;
            return result;
        }

        target = findLocked(handle);
        if (!target) {
            result.residentBytes = residentBytes_;
            return result;
        }
        if (target->info.state == ResourceState::Resident)
            residentBytes_ -= target->info.residentBytes;
        target->info.state = ResourceState::Resident;
        target->info.residentBytes = actualBytes;
        target->info.lastUsedFrame = frame;
        residentBytes_ += actualBytes;
        result.accepted = true;
        result.residentBytes = residentBytes_;
        return result;
    }

    bool markEvicted(ResourceHandle handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = findLocked(handle);
        if (!slot || slot->info.state != ResourceState::Resident ||
            slot->info.desc.pinned ||
            (slot->retention && slot->retention.use_count() > 1)) return false;
        residentBytes_ -= slot->info.residentBytes;
        slot->info.residentBytes = 0;
        slot->info.state = ResourceState::Evicted;
        return true;
    }

    std::vector<ResourceHandle> trim(
        std::uint64_t newBudgetBytes, std::uint64_t frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        budgetBytes_ = newBudgetBytes;
        std::vector<ResourceHandle> evicted;
        if (residentBytes_ > budgetBytes_) {
            evictForLocked(residentBytes_ - budgetBytes_, {}, frame, evicted);
        }
        return evicted;
    }

    bool get(ResourceHandle handle, ResourceInfo& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const Slot* slot = findLocked(handle);
        if (!slot) return false;
        out = slot->info;
        return true;
    }

    std::uint64_t residentBytes() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return residentBytes_;
    }
    std::uint64_t budgetBytes() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return budgetBytes_;
    }
    std::size_t resourceCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t count = 0;
        for (const Slot& slot : slots_) count += slot.alive ? 1u : 0u;
        return count;
    }

private:
    Slot* findLocked(ResourceHandle handle) noexcept {
        if (!handle || handle.index >= slots_.size()) return nullptr;
        Slot& slot = slots_[handle.index];
        return slot.alive && slot.generation == handle.generation
            ? &slot : nullptr;
    }
    const Slot* findLocked(ResourceHandle handle) const noexcept {
        if (!handle || handle.index >= slots_.size()) return nullptr;
        const Slot& slot = slots_[handle.index];
        return slot.alive && slot.generation == handle.generation
            ? &slot : nullptr;
    }

    bool evictForLocked(
        std::uint64_t bytesNeeded, ResourceHandle protectedHandle,
        std::uint64_t frame, std::vector<ResourceHandle>& evicted) {
        struct Candidate {
            std::uint32_t index;
            std::uint64_t lastUsed;
            std::uint32_t priority;
            std::uint64_t bytes;
        };
        std::vector<Candidate> candidates;
        std::uint64_t available = 0;
        for (std::uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& slot = slots_[i];
            if (!slot.alive || slot.info.state != ResourceState::Resident ||
                slot.info.desc.pinned || slot.info.handle == protectedHandle ||
                (slot.retention && slot.retention.use_count() > 1))
                continue;
            const std::uint64_t visible = slot.info.lastVisibleFrame;
            if (slot.info.everVisible &&
                (frame < visible || frame - visible <= visibilityGraceFrames_))
                continue;
            if (frame < slot.info.lastUsedFrame ||
                frame - slot.info.lastUsedFrame <= visibilityGraceFrames_)
                continue;
            candidates.push_back({
                i, slot.info.lastUsedFrame, slot.info.desc.priority,
                slot.info.residentBytes});
            if (slot.info.residentBytes >
                std::numeric_limits<std::uint64_t>::max() - available) {
                available = std::numeric_limits<std::uint64_t>::max();
            } else {
                available += slot.info.residentBytes;
            }
        }
        if (available < bytesNeeded) return false;

        std::stable_sort(candidates.begin(), candidates.end(),
            [](const Candidate& a, const Candidate& b) {
                if (a.priority != b.priority) return a.priority < b.priority;
                if (a.lastUsed != b.lastUsed) return a.lastUsed < b.lastUsed;
                return a.index < b.index;
            });
        std::uint64_t freed = 0;
        for (const Candidate& candidate : candidates) {
            Slot& slot = slots_[candidate.index];
            if (!slot.alive || slot.info.state != ResourceState::Resident) continue;
            slot.info.state = ResourceState::Evicted;
            slot.info.residentBytes = 0;
            residentBytes_ -= candidate.bytes;
            freed += candidate.bytes;
            evicted.push_back(slot.info.handle);
            if (freed >= bytesNeeded) break;
        }
        return freed >= bytesNeeded;
    }

    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::unordered_map<std::string, std::uint32_t> byKey_;
    std::uint32_t freeHead_ = ResourceHandle::Invalid;
    std::uint64_t budgetBytes_ = 0;
    std::uint64_t visibilityGraceFrames_ = 2;
    std::uint64_t residentBytes_ = 0;
};

} // namespace rpge::render
