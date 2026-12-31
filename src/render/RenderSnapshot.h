#pragma once

#include "render/RenderResourceManager.h"
#include "render/MaterialCache.h"
#include "modules/particles/ParticleGpuLayout.h"
#include "math/Quat.h"
#include "physics/Material.h"
#include "lighting/Light.h"
#include "lighting/Fog.h"
#include "lighting/SkyLight.h"
#include "Systems/PortalSystem.h"
#include "modules/animation/Skinning.h"
#include "modules/physicsx/RenderBridge.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <string>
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

struct RenderGeometrySnapshot {
    std::uint64_t revision = 0;
    std::vector<Vec3> vertices;
    std::vector<std::uint32_t> indices;
};

struct RenderPropSnapshot {
    std::uint64_t stableId = 0;
    std::uint8_t primitive = 0;
    Quat orientation;
    std::shared_ptr<const RenderGeometrySnapshot> geometry;
    std::uint64_t geometryRevision = 0;
    const std::vector<Vec3>& meshVertices() const noexcept {
        static const std::vector<Vec3> empty;
        return geometry ? geometry->vertices : empty;
    }
    const std::vector<std::uint32_t>& meshIndices() const noexcept {
        static const std::vector<std::uint32_t> empty;
        return geometry ? geometry->indices : empty;
    }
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

struct RenderEnvironmentSnapshot {
    std::vector<lighting::LightRenderData> lights;
    std::vector<lighting::FogVolume> fogVolumes;
    std::shared_ptr<const lighting::SkyLight> sky;
    std::uint32_t skyRoomMask = 0;
    std::uint64_t revision = 0;
    std::uint64_t skyRevision = 0;

    const lighting::FogVolume* fogForRoom(int room) const noexcept {
        for (const auto& fog : fogVolumes) {
            if (fog.room == room && fog.enabled &&
                fog.type != lighting::FogDensityType::None) return &fog;
        }
        return nullptr;
    }

    double fogLightTransmittance(
        const lighting::LightRenderData& light, const Vec3& surface) const {
        const lighting::FogVolume* fog = fogForRoom(light.room);
        if (!fog) return 1.0;
        if (light.type == lighting::LightType::Sun) {
            const Vec3 toSun = qmath::scale(light.direction, -1.0);
            const Vec3 far = qmath::add(surface, qmath::scale(toSun, 40.0));
            return fog->lightTransmittance(surface, far);
        }
        return fog->lightTransmittance(light.position, surface);
    }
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
    std::vector<ResourceLease> resourceLeases;
    std::vector<MaterialLease> materialLeases;

    void reserveRetainedResources(std::size_t count) {
        retainedResources.reserve(count);
        resourceLeases.reserve(count);
    }

    bool retainResource(const RenderResourceManager& manager, ResourceHandle handle) {
        ResourceLease lease = manager.retain(handle);
        if (!lease) return false;
        retainedResources.push_back(handle);
        resourceLeases.push_back(std::move(lease));
        return true;
    }

    bool retainMaterial(const MaterialCache& cache, MaterialHandle handle) {
        MaterialLease lease = cache.retain(handle);
        if (!lease) return false;
        materialLeases.push_back(std::move(lease));
        return true;
    }
    std::array<double, 3> cameraPosition{};
    std::array<double, 3> cameraForward{};
    std::array<double, 3> cameraRight{};
    std::array<double, 3> cameraUp{};
    std::vector<RenderPropSnapshot> props;
    std::vector<RenderMovingLightSnapshot> movingLightData;
    std::vector<lighting::LightRenderData> environmentLights;
    RenderEnvironmentSnapshot activeEnvironment;
    RenderEnvironmentSnapshot openLightingEnvironment;
    PortalSystem portalSystem;
    Portal mirrorSurface;
    std::uint32_t mapId = 0;
    std::uint32_t debugViewId = 0;
    double exposure = 1.0;
    int chamberFogType = 0;
    Quat cameraRotation;
    std::vector<std::string> hudLines;
    std::string zoneName;
    std::string debugViewName;
    bool helpVisible = false;
    std::vector<anim::SkinVertex> skinningVertices;
    std::vector<anim::SkinMatrix> skinningPalette;
    std::vector<anim::SkinMatrix> previousSkinningPalette;
    std::vector<physicsx::RenderVertex> physicsShowcaseMesh;
    int physicsShowcaseRoom = -1;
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
        if (resourceLeases.size() != retainedResources.size()) return false;
        for (std::size_t i = 0; i < retainedResources.size(); ++i) {
            if (!retainedResources[i] || !resourceLeases[i] ||
                resourceLeases[i].handle() != retainedResources[i]) return false;
        }
        for (const auto& lease : materialLeases) if (!lease) return false;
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
