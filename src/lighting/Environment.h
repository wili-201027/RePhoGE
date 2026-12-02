#pragma once

#include "lighting/Fog.h"
#include "lighting/Light.h"
#include "lighting/SkyLight.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lighting {

// A lighting environment: the lights, the (optional) sky light and the fog
// volumes of a level. This is the object an editor manipulates.
//
// Golden rule: a room only receives ambient/environment light if the
// environment has an enabled SkyLight AND the room is in `skyRoomMask`.
// Without a sky light the ONLY illumination is the lights explicitly added
// here (plus the bounce of those same lights).
class Environment {
public:
    static constexpr int kMaxRooms = 32;

    Environment() = default;
    Environment(const Environment&) = delete;
    Environment& operator=(const Environment&) = delete;
    Environment(Environment&&) = default;
    Environment& operator=(Environment&&) = default;

    // ---- lights ----------------------------------------------------------
    Light* addLight(std::unique_ptr<Light> light) {
        lights_.push_back(std::move(light));
        ++revision_;
        return lights_.back().get();
    }
    template <typename T>
    T* create(const std::string& name) {
        auto light = std::make_unique<T>();
        light->name = name;
        T* raw = light.get();
        addLight(std::move(light));
        return raw;
    }
    bool removeLight(const std::string& name) {
        for (auto it = lights_.begin(); it != lights_.end(); ++it) {
            if ((*it)->name == name) { lights_.erase(it); ++revision_; return true; }
        }
        return false;
    }
    Light* findLight(const std::string& name) const {
        for (const auto& l : lights_) if (l->name == name) return l.get();
        return nullptr;
    }
    const std::vector<std::unique_ptr<Light>>& lights() const { return lights_; }
    const SunLight* sun() const {
        for (const auto& l : lights_) {
            if (l->type() == LightType::Sun && l->enabled) return static_cast<const SunLight*>(l.get());
        }
        return nullptr;
    }

    // ---- sky -------------------------------------------------------------
    SkyLight* setSkyLight(std::unique_ptr<SkyLight> sky, std::uint32_t roomMask = 0xFFFFFFFFu) {
        sky_ = std::move(sky);
        skyRoomMask_ = roomMask;
        markSkyDirty();
        return sky_.get();
    }
    void clearSkyLight() { sky_.reset(); markSkyDirty(); }
    SkyLight* skyLight() const { return sky_.get(); }
    bool hasSky() const { return sky_ && sky_->enabled; }
    std::uint32_t skyRoomMask() const { return hasSky() ? skyRoomMask_ : 0u; }
    void setSkyRoomMask(std::uint32_t mask) { skyRoomMask_ = mask; markSkyDirty(); }
    bool roomReceivesSky(int room) const {
        return hasSky() && room >= 0 && room < kMaxRooms && ((skyRoomMask_ >> room) & 1u);
    }
    // Keep a SkyDomeLight's sun disc/colour aligned with the active SunLight.
    void syncSkyWithSun() {
        const SunLight* s = sun();
        if (!s || !sky_) return;
        if (auto* dome = dynamic_cast<SkyDomeLight*>(sky_.get())) {
            dome->syncWithSun(*s);
            markSkyDirty();
        }
    }
    // Ambient radiance for diffuse surfaces in `room` (zero without a sky).
    Vec3 ambientRadiance(int room) const {
        if (!roomReceivesSky(room)) return Vec3();
        if (ambientRevision_ != skyRevision_) {
            ambientCache_ = sky_->averageRadiance();
            ambientRevision_ = skyRevision_;
        }
        return ambientCache_;
    }

    // ---- fog -------------------------------------------------------------
    FogVolume* addFog(const FogVolume& fog) {
        fog_.push_back(std::make_unique<FogVolume>(fog));
        ++revision_;
        return fog_.back().get();
    }
    FogVolume* fogForRoom(int room) const {
        for (const auto& f : fog_) if (f->room == room && f->enabled && f->type != FogDensityType::None) return f.get();
        return nullptr;
    }
    const std::vector<std::unique_ptr<FogVolume>>& fogVolumes() const { return fog_; }
    bool removeFog(const std::string& name) {
        for (auto it = fog_.begin(); it != fog_.end(); ++it) {
            if ((*it)->name == name) { fog_.erase(it); ++revision_; return true; }
        }
        return false;
    }

    // ---- renderer / GI interface -----------------------------------------
    std::vector<LightRenderData> gatherLights() const {
        std::vector<LightRenderData> out;
        for (const auto& l : lights_) if (l->enabled) out.push_back(l->renderData());
        return out;
    }
    // Fraction of a light's energy that survives the fog between the light and
    // `surface` (1 without fog). Depends on the fog's density type.
    double fogLightTransmittance(const LightRenderData& light, const Vec3& surface) const {
        const FogVolume* fog = fogForRoom(light.room);
        if (!fog) return 1.0;
        if (light.type == LightType::Sun) {
            const Vec3 toSun = qmath::scale(light.direction, -1.0);
            const Vec3 far = qmath::add(surface, qmath::scale(toSun, 40.0));
            return fog->lightTransmittance(surface, far);
        }
        return fog->lightTransmittance(light.position, surface);
    }

    // Any change (lights, fog, sky). Cheap; consumers poll revision().
    void markDirty() { ++revision_; }
    // The sky changed: baked environment maps must be regenerated.
    void markSkyDirty() { ++revision_; ++skyRevision_; }
    std::uint64_t revision() const { return revision_; }
    std::uint64_t skyRevision() const { return skyRevision_; }

private:
    std::vector<std::unique_ptr<Light>> lights_;
    std::unique_ptr<SkyLight> sky_;
    std::uint32_t skyRoomMask_ = 0xFFFFFFFFu;
    std::vector<std::unique_ptr<FogVolume>> fog_;
    std::uint64_t revision_ = 1;
    std::uint64_t skyRevision_ = 1;
    mutable std::uint64_t ambientRevision_ = 0;
    mutable Vec3 ambientCache_;
};

}  // namespace lighting
