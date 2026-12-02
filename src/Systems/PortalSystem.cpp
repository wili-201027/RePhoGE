#include "PortalSystem.h"

#include <cmath>
#include <cstddef>

namespace {
constexpr double PI = 3.14159265358979323846;
constexpr double EXIT_CLEARANCE = 0.04;

bool findCrossedPortal(
    const PortalSystem& portals,
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    std::size_t& entryIndex) {
    for (std::size_t i = 0; i < 2; ++i) {
        const Portal& entry = portals.portal(i);
        const double cosYaw = std::cos(entry.yaw);
        const double sinYaw = std::sin(entry.yaw);
        const auto localCoordinates = [&](const Vec3& point) {
            const double dx = point.x - entry.center.x;
            const double dz = point.z - entry.center.z;
            return Vec3(
                cosYaw * dx - sinYaw * dz,
                point.y - entry.center.y,
                sinYaw * dx + cosYaw * dz);
        };

        const Vec3 previous = localCoordinates(previousPosition);
        const Vec3 next = localCoordinates(nextPosition);
        if (previous.z <= 0.0 || next.z > 0.0 ||
            std::abs(previous.z - next.z) < 1e-8) {
            continue;
        }

        const double fraction = previous.z / (previous.z - next.z);
        const double crossingX = previous.x + (next.x - previous.x) * fraction;
        const double crossingY = previous.y + (next.y - previous.y) * fraction;
        if (std::abs(crossingX) > entry.halfWidth ||
            std::abs(crossingY) > entry.halfHeight) {
            continue;
        }

        entryIndex = i;
        return true;
    }
    return false;
}

Vec3 clearOfExitPlane(
    const PortalSystem& portals,
    const Vec3& nextPosition,
    std::size_t entryIndex) {
    const Portal& exit = portals.portal(entryIndex ^ 1u);
    const Vec3 exitNormal(
        std::sin(exit.yaw), 0.0, std::cos(exit.yaw));
    const Vec3 mapped = portals.mapPosition(nextPosition, entryIndex);
    return Vec3(
        mapped.x + exitNormal.x * EXIT_CLEARANCE,
        mapped.y + exitNormal.y * EXIT_CLEARANCE,
        mapped.z + exitNormal.z * EXIT_CLEARANCE);
}
}

PortalSystem::PortalSystem() {
    portals_[0].center = Vec3(0.0, 1.5, -5.0);
    portals_[0].yaw = 0.0;

    portals_[1].center = Vec3(5.0, 1.5, 0.0);
    portals_[1].yaw = PI * 0.5;
}

const Portal& PortalSystem::portal(std::size_t index) const {
    return portals_[index % 2];
}

Quat PortalSystem::portalRotation(size_t entryIndex) const {
    const Portal& entry = portal(entryIndex);
    const Portal& exit = portal(entryIndex ^ 1u);
    const Quat flip = Quat::fromAxisAngle(Vec3(0.0, 1.0, 0.0), PI);
    return (exit.rotation() * flip * entry.rotation().conjugate()).normalized();
}

Quat PortalSystem::mapRotation(const Quat& orientation, size_t entryIndex) const {
    return (portalRotation(entryIndex) * orientation).normalized();
}

Vec3 PortalSystem::mapPosition(const Vec3& position, size_t entryIndex) const {
    const Portal& entry = portal(entryIndex);
    const Portal& exit = portal(entryIndex ^ 1u);
    const Vec3 local(
        position.x - entry.center.x,
        position.y - entry.center.y,
        position.z - entry.center.z);
    const Vec3 mapped = portalRotation(entryIndex).rotate(local);
    return Vec3(
        exit.center.x + mapped.x,
        exit.center.y + mapped.y,
        exit.center.z + mapped.z);
}

double PortalSystem::mapYaw(double yaw, size_t entryIndex) const {
    const Portal& entry = portal(entryIndex);
    const Portal& exit = portal(entryIndex ^ 1u);
    double mappedYaw = std::fmod(yaw + PI - entry.yaw + exit.yaw + PI, 2.0 * PI);
    if (mappedYaw < 0.0) mappedYaw += 2.0 * PI;
    return mappedYaw - PI;
}

Vec3 PortalSystem::mapDirection(const Vec3& direction, size_t entryIndex) const {
    return portalRotation(entryIndex).rotate(direction);
}

bool PortalSystem::tryTeleport(
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    Vec3& position,
    double& yaw) const {
    std::size_t entryIndex = 0;
    if (findCrossedPortal(*this, previousPosition, nextPosition, entryIndex)) {
        position = clearOfExitPlane(*this, nextPosition, entryIndex);
        yaw = mapYaw(yaw, entryIndex);
        return true;
    }

    position = nextPosition;
    return false;
}

bool PortalSystem::tryTeleport(
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    Vec3& position,
    Vec3& forward,
    Vec3& up,
    std::size_t& entryIndex) const {
    if (!findCrossedPortal(*this, previousPosition, nextPosition, entryIndex)) {
        position = nextPosition;
        return false;
    }

    position = clearOfExitPlane(*this, nextPosition, entryIndex);
    forward = mapDirection(forward, entryIndex);
    up = mapDirection(up, entryIndex);
    return true;
}

bool PortalSystem::tryTeleport(
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    Vec3& position,
    Quat& orientation,
    Vec3& up,
    std::size_t& entryIndex) const {
    if (!findCrossedPortal(*this, previousPosition, nextPosition, entryIndex)) {
        position = nextPosition;
        return false;
    }
    position = clearOfExitPlane(*this, nextPosition, entryIndex);
    orientation = mapRotation(orientation, entryIndex);
    up = mapDirection(up, entryIndex);
    return true;
}
