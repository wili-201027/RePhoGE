#pragma once

#include "render/RenderResourceManager.h"
#include "render/MaterialCache.h"
#include "modules/particles/ParticleGpuLayout.h"
#include "math/Quat.h"
#include "physics/Material.h"
#include "lighting/Light.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace rpge::render {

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

struct RenderPropSnapshot {
    std::uint64_t stableId = 0;
    std::uint8_t primitive = 0;
    Quat orientation;
    std::vector<Vec3> meshVertices;
    std::vector<std::uint32_t> meshIndices;
    std::uint64_t geometryRevision = 0;
    Vec3 center;
    Vec3 size;
    std::array<float, 3> color{};
    int room = 0;
    SurfaceMaterial surfaceMaterial;
    Vec3 motionAxis;
    double motionAmplitude = 0.0;
    double motionFrequency = 0.0;
    double motionPhase = 0.0;
    std::string material;
};

struct RenderMovingLightSnapshot {
    std::uint64_t stableId = 0;
    Vec3 position;
    Vec3 basePosition;
    Vec3 color;
    double energy = 1.0;
    int room = 0;
    Vec3 motionAxis;
    double motionAmplitude = 0.0;
    double motionFrequency = 0.0;
    double motionPhase = 0.0;
};

struct RenderMotionPointSnapshot {
    std::uint64_t stableId = 0;
    std::array<double, 3> position{};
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
    std::array<double, 3> cameraPosition{};
    std::array<double, 3> cameraForward{};
    std::array<double, 3> cameraRight{};
    std::array<double, 3> cameraUp{};
    std::vector<RenderPropSnapshot> props;
    std::vector<RenderMovingLightSnapshot> movingLightData;
    std::vector<lighting::LightRenderData> environmentLights;
    std::vector<RenderMotionPointSnapshot> movingObjects;
    std::vector<RenderMotionPointSnapshot> movingLights;
    particles::GpuEmitParams particleEmit{};
    particles::GpuUpdateParams particleUpdate{};
    bool hasParticleInput = false;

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

// Bounded hand-off queue with explicit back-pressure and deterministic shutdown.
// publish() never overwrites queued work. waitAcquire() blocks without polling
// and returns null only after close() and after all queued snapshots are drained.
class RenderSnapshotQueue {
public:
    explicit RenderSnapshotQueue(std::size_t capacity = 2)
        : capacity_(capacity ? capacity : 1) {}

    bool publish(std::shared_ptr<const RenderSnapshot> snapshot) {
        if (!snapshot || !snapshot->valid()) return false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_ || queue_.size() >= capacity_ ||
                snapshot->frameId <= lastPublishedFrame_) return false;
            lastPublishedFrame_ = snapshot->frameId;
            queue_.push_back(std::move(snapshot));
        }
        available_.notify_one();
        return true;
    }

    std::shared_ptr<const RenderSnapshot> acquire() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return {};
        auto snapshot = std::move(queue_.front());
        queue_.pop_front();
        return snapshot;
    }

    std::shared_ptr<const RenderSnapshot> waitAcquire() {
        std::unique_lock<std::mutex> lock(mutex_);
        available_.wait(lock, [this] { return closed_ || !queue_.empty(); });
        if (queue_.empty()) return {};
        auto snapshot = std::move(queue_.front());
        queue_.pop_front();
        return snapshot;
    }

    void close() noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        available_.notify_all();
    }

    bool closed() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_;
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
    std::condition_variable available_;
    std::deque<std::shared_ptr<const RenderSnapshot>> queue_;
    std::uint64_t lastPublishedFrame_ = 0;
    bool closed_ = false;
};

} // namespace rpge::render
