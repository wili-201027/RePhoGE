#pragma once

#include "render/RenderResourceManager.h"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace rpge::render {

// Stable identity is independent from the Scene container's address/order.
// Generation changes whenever an entity's render identity is recycled.
struct RenderObjectId {
    std::uint32_t index = 0xFFFFFFFFu;
    std::uint32_t generation = 0;
    explicit operator bool() const noexcept { return index != 0xFFFFFFFFu; }
    friend bool operator==(RenderObjectId a, RenderObjectId b) noexcept {
        return a.index == b.index && a.generation == b.generation;
    }
};

struct RenderInstanceSnapshot {
    RenderObjectId object;
    ResourceHandle mesh;
    MaterialHandle material;
    std::array<float, 16> worldFromLocal{};
    std::uint32_t flags = 0;
};

struct RenderLightSnapshot {
    std::array<float, 4> positionAndRadius{};
    std::array<float, 4> colorAndIntensity{};
    std::uint32_t type = 0;
    std::uint32_t stableId = 0;
};

// Construct on the GameThread and publish as shared_ptr<const RenderSnapshot>.
// The RenderThread must never retain pointers into Scene or mutable components.
struct RenderSnapshot {
    std::uint64_t frameId = 0;
    std::uint64_t sceneRevision = 0;
    std::uint64_t cameraRevision = 0;
    std::array<float, 16> view{};
    std::array<float, 16> projection{};
    std::vector<RenderInstanceSnapshot> instances;
    std::vector<RenderLightSnapshot> lights;
    std::vector<ResourceHandle> retainedResources;

    bool valid() const noexcept {
        if (frameId == 0) return false;
        for (const auto& instance : instances) {
            if (!instance.object || !instance.mesh) return false;
        }
        for (const auto handle : retainedResources) {
            if (!handle) return false;
        }
        return true;
    }
};

// Bounded hand-off queue. It never silently discards a snapshot: publish()
// returns false when full or when a stale/out-of-order frame is submitted.
// This provides explicit back-pressure while preserving resource lifetimes.
class RenderSnapshotQueue {
public:
    explicit RenderSnapshotQueue(std::size_t capacity = 2)
        : capacity_(capacity ? capacity : 1) {}

    bool publish(std::shared_ptr<const RenderSnapshot> snapshot) {
        if (!snapshot || !snapshot->valid()) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= capacity_) return false;
        if (snapshot->frameId <= lastPublishedFrame_) return false;
        lastPublishedFrame_ = snapshot->frameId;
        queue_.push_back(std::move(snapshot));
        return true;
    }

    std::shared_ptr<const RenderSnapshot> acquire() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return {};
        auto snapshot = std::move(queue_.front());
        queue_.pop_front();
        return snapshot;
    }

    std::size_t size() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

    std::size_t capacity() const noexcept { return capacity_; }

    void clear() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }

private:
    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::deque<std::shared_ptr<const RenderSnapshot>> queue_;
    std::uint64_t lastPublishedFrame_ = 0;
};

} // namespace rpge::render
