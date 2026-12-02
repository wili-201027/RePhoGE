#pragma once

#include "math/Quat.h"
#include "physics/Vec3.h"
#include <cstddef>

struct Portal {
    Vec3 center;
    double yaw = 0.0;
    double halfWidth = 1.0;
    double halfHeight = 1.1;

    // Orientation of the portal plane (rotation about +Y by `yaw`).
    Quat rotation() const {
        return Quat::fromAxisAngle(Vec3(0.0, 1.0, 0.0), yaw);
    }
};

class PortalSystem {
public:
    PortalSystem();

    const Portal& portal(std::size_t index) const;
    Vec3 mapPosition(const Vec3& position, std::size_t entryIndex) const;
    double mapYaw(double yaw, std::size_t entryIndex) const;
    Vec3 mapDirection(const Vec3& direction, std::size_t entryIndex) const;

    // Rigid transform entry -> exit expressed as a quaternion
    // (exit * 180deg flip * entry^-1).
    Quat portalRotation(std::size_t entryIndex) const;
    // Maps a full orientation through the portal (no yaw/pitch round trip).
    Quat mapRotation(const Quat& orientation, std::size_t entryIndex) const;
    bool tryTeleport(
        const Vec3& previousPosition,
        const Vec3& nextPosition,
        Vec3& position,
        Quat& orientation,
        Vec3& up,
        std::size_t& entryIndex) const;

    bool tryTeleport(
        const Vec3& previousPosition,
        const Vec3& nextPosition,
        Vec3& position,
        double& yaw) const;
    bool tryTeleport(
        const Vec3& previousPosition,
        const Vec3& nextPosition,
        Vec3& position,
        Vec3& forward,
        Vec3& up,
        std::size_t& entryIndex) const;

private:
    Portal portals_[2];
};
