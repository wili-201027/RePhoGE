#pragma once

#include "render/RenderExecutionPolicy.h"
#include "render/RenderResourceManager.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rpge::render {

struct MaterialHandle {
    static constexpr std::uint32_t Invalid = 0xFFFFFFFFu;
    std::uint32_t index = Invalid;
    std::uint32_t generation = 0;
    explicit operator bool() const noexcept { return index != Invalid; }
    friend bool operator==(MaterialHandle a, MaterialHandle b) noexcept {
        return a.index == b.index && a.generation == b.generation;
    }
};

struct MaterialKey {
    std::uint64_t shaderVariant = 0;
    std::uint64_t pipelineState = 0;
    std::uint64_t layoutSignature = 0;
    std::uint64_t featureFlags = 0;
    // Backend object identities participate in cache equality when descriptors
    // are tied to concrete Vulkan layouts/samplers.
    std::uint64_t descriptorLayoutIdentity = 0;
    std::uint64_t samplerIdentity = 0;
    std::vector<ResourceHandle> textures;

    bool operator==(const MaterialKey& other) const noexcept {
        return shaderVariant == other.shaderVariant &&
            pipelineState == other.pipelineState &&
            layoutSignature == other.layoutSignature &&
            featureFlags == other.featureFlags &&
            descriptorLayoutIdentity == other.descriptorLayoutIdentity &&
            samplerIdentity == other.samplerIdentity &&
            textures == other.textures;
    }
};

struct MaterialRetentionToken {};

class MaterialLease {
public:
    MaterialLease() = default;
    explicit operator bool() const noexcept { return static_cast<bool>(handle_) && static_cast<bool>(token_); }
    MaterialHandle handle() const noexcept { return handle_; }
private:
    friend class MaterialCache;
    MaterialLease(MaterialHandle handle, std::shared_ptr<const MaterialRetentionToken> token)
        : handle_(handle), token_(std::move(token)) {}
    MaterialHandle handle_{};
    std::shared_ptr<const MaterialRetentionToken> token_;
};

struct MaterialInfo {
    MaterialHandle handle;
    MaterialKey key;
    std::uint64_t lastUsedFrame = 0;
    std::uint32_t descriptorIndex = 0;
};

class MaterialCache {
    struct KeyHash {
        std::size_t operator()(const MaterialKey& key) const noexcept {
            std::uint64_t h = key.shaderVariant ^ 0x9E3779B97F4A7C15ull;
            const auto mix = [&h](std::uint64_t value) {
                h ^= value + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
            };
            mix(key.pipelineState);
            mix(key.layoutSignature);
            mix(key.featureFlags);
            mix(key.descriptorLayoutIdentity);
            mix(key.samplerIdentity);
            for (const ResourceHandle texture : key.textures) {
                mix((static_cast<std::uint64_t>(texture.generation) << 32) |
                    texture.index);
            }
            return static_cast<std::size_t>(h);
        }
    };
    struct Slot {
        MaterialInfo info;
        std::uint32_t generation = 1;
        std::uint32_t nextFree = MaterialHandle::Invalid;
        bool alive = false;
        std::shared_ptr<MaterialRetentionToken> retention;
    };

public:
    MaterialHandle intern(MaterialKey key, std::uint64_t frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = byKey_.find(key);
        if (found != byKey_.end()) {
            Slot& slot = slots_[found->second];
            if (slot.alive) {
                slot.info.lastUsedFrame = frame;
                return slot.info.handle;
            }
            byKey_.erase(found);
        }
        std::uint32_t index = MaterialHandle::Invalid;
        if (freeHead_ != MaterialHandle::Invalid) {
            index = freeHead_;
            freeHead_ = slots_[index].nextFree;
        } else {
            if (slots_.size() >= MaterialHandle::Invalid) return {};
            index = static_cast<std::uint32_t>(slots_.size());
            slots_.emplace_back();
        }
        Slot& slot = slots_[index];
        slot.alive = true;
        slot.retention = std::make_shared<MaterialRetentionToken>();
        slot.nextFree = MaterialHandle::Invalid;
        slot.info = {};
        slot.info.handle = {index, slot.generation};
        slot.info.key = std::move(key);
        slot.info.lastUsedFrame = frame;
        slot.info.descriptorIndex = index;
        byKey_.emplace(slot.info.key, index);
        return slot.info.handle;
    }

    MaterialLease retain(MaterialHandle handle) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const Slot* slot = findLocked(handle);
        if (!slot || !slot->retention) return {};
        return MaterialLease(handle, slot->retention);
    }

    bool get(MaterialHandle handle, MaterialInfo& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const Slot* slot = findLocked(handle);
        if (!slot) return false;
        out = slot->info;
        return true;
    }

    bool touch(MaterialHandle handle, std::uint64_t frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = findLocked(handle);
        if (!slot) return false;
        slot->info.lastUsedFrame = std::max(slot->info.lastUsedFrame, frame);
        return true;
    }

    bool erase(MaterialHandle handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = findLocked(handle);
        if (!slot || (slot->retention && slot->retention.use_count() > 1)) return false;
        byKey_.erase(slot->info.key);
        slot->alive = false;
        slot->retention.reset();
        slot->info = {};
        ++slot->generation;
        if (slot->generation == 0) ++slot->generation;
        slot->nextFree = freeHead_;
        freeHead_ = handle.index;
        return true;
    }

    std::size_t evictUnused(std::uint64_t currentFrame, std::uint64_t retainFrames) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<MaterialHandle> stale;
        for (const Slot& slot : slots_) {
            if (slot.alive && (!slot.retention || slot.retention.use_count() == 1) &&
                currentFrame >= slot.info.lastUsedFrame &&
                currentFrame - slot.info.lastUsedFrame > retainFrames)
                stale.push_back(slot.info.handle);
        }
        for (MaterialHandle handle : stale) {
            Slot* slot = findLocked(handle);
            if (!slot) continue;
            byKey_.erase(slot->info.key);
            slot->alive = false;
            slot->retention.reset();
            slot->info = {};
            ++slot->generation;
            if (slot->generation == 0) ++slot->generation;
            slot->nextFree = freeHead_;
            freeHead_ = handle.index;
        }
        return stale.size();
    }

    std::size_t size() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t count = 0;
        for (const Slot& slot : slots_) count += slot.alive ? 1u : 0u;
        return count;
    }

    static rephoge::render::MaterialBindingPath selectBindingPath(
        const rephoge::render::ExecutionPlan& plan) noexcept {
        return plan.materialBinding;
    }

private:
    Slot* findLocked(MaterialHandle handle) noexcept {
        if (!handle || handle.index >= slots_.size()) return nullptr;
        Slot& slot = slots_[handle.index];
        return slot.alive && slot.generation == handle.generation ? &slot : nullptr;
    }
    const Slot* findLocked(MaterialHandle handle) const noexcept {
        if (!handle || handle.index >= slots_.size()) return nullptr;
        const Slot& slot = slots_[handle.index];
        return slot.alive && slot.generation == handle.generation ? &slot : nullptr;
    }

    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::unordered_map<MaterialKey, std::uint32_t, KeyHash> byKey_;
    std::uint32_t freeHead_ = MaterialHandle::Invalid;
};

} // namespace rpge::render
