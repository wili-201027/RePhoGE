#include "PortalSystem.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
constexpr double PI = 3.14159265358979323846;
constexpr double EXIT_CLEARANCE = 0.04;
constexpr double CROSSING_EPSILON = 1e-9;

bool finiteVec(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool pointInPolygon(const std::vector<Vec3>& vertices, double x, double y) {
    if (vertices.size() < 3) return false;
    bool inside = false;
    for (std::size_t i = 0, j = vertices.size() - 1;
         i < vertices.size(); j = i++) {
        const Vec3& a = vertices[i];
        const Vec3& b = vertices[j];
        const bool crosses = ((a.y > y) != (b.y > y)) &&
            (x < (b.x - a.x) * (y - a.y) /
                ((b.y - a.y) == 0.0 ? 1e-20 : (b.y - a.y)) + a.x);
        if (crosses) inside = !inside;
    }
    return inside;
}

bool validPortal(const Portal& portal) {
    if (!finiteVec(portal.center) || !std::isfinite(portal.yaw) ||
        !std::isfinite(portal.halfWidth) || !std::isfinite(portal.halfHeight) ||
        !std::isfinite(portal.uniformScale) ||
        portal.halfWidth <= 0.0 || portal.halfHeight <= 0.0 ||
        portal.uniformScale <= 0.0) return false;
    if (portal.useQuaternionOrientation &&
        (!std::isfinite(portal.orientation.lengthSquared()) ||
         portal.orientation.lengthSquared() < 1e-12)) return false;
    if (portal.apertureShape == PortalApertureShape::Polygon)
        return portal.apertureVertices.size() >= 3;
    if (portal.apertureShape == PortalApertureShape::TriangleMesh) {
        if (portal.apertureVertices.size() < 3 ||
            portal.apertureIndices.size() < 3 ||
            portal.apertureIndices.size() % 3 != 0) return false;
        for (const Vec3& vertex : portal.apertureVertices)
            if (!finiteVec(vertex)) return false;
        for (std::uint32_t index : portal.apertureIndices)
            if (index >= portal.apertureVertices.size()) return false;
    }
    return true;
}

struct Crossing {
    std::size_t portalIndex = PortalSystem::InvalidIndex;
    double fraction = 1.0;
    Vec3 localPoint;
    Vec3 localNormal{0.0, 0.0, 1.0};
};

bool intersectTriangle(
    const Vec3& start, const Vec3& end,
    const Vec3& a, const Vec3& b, const Vec3& c,
    double& fraction, Vec3& normal) {
    const Vec3 direction = qmath::sub(end, start);
    const Vec3 edge1 = qmath::sub(b, a);
    const Vec3 edge2 = qmath::sub(c, a);
    const Vec3 p = qmath::cross(direction, edge2);
    const double determinant = qmath::dot(edge1, p);
    // Front-face only: mesh winding is expected to face local +Z.
    if (determinant <= CROSSING_EPSILON) return false;
    const double inverseDeterminant = 1.0 / determinant;
    const Vec3 tVector = qmath::sub(start, a);
    const double u = qmath::dot(tVector, p) * inverseDeterminant;
    if (u < 0.0 || u > 1.0) return false;
    const Vec3 q = qmath::cross(tVector, edge1);
    const double v = qmath::dot(direction, q) * inverseDeterminant;
    if (v < 0.0 || u + v > 1.0) return false;
    const double t = qmath::dot(edge2, q) * inverseDeterminant;
    if (t < 0.0 || t > 1.0) return false;
    fraction = t;
    normal = qmath::normalize(qmath::cross(edge1, edge2), Vec3(0.0, 0.0, 1.0));
    return true;
}

bool findCrossedPortal(
    const PortalSystem& portals,
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    Crossing& best) {
    if (!finiteVec(previousPosition) || !finiteVec(nextPosition)) return false;
    for (std::size_t i = 0; i < portals.count(); ++i) {
        const Portal& entry = portals.portal(i);
        if (!entry.linkedPortalId || !portals.findPortal(entry.linkedPortalId))
            continue;

        const Quat inverseRotation = entry.rotation().conjugate();
        const Vec3 previous = qmath::scale(
            inverseRotation.rotate(qmath::sub(previousPosition, entry.center)),
            1.0 / entry.uniformScale);
        const Vec3 next = qmath::scale(
            inverseRotation.rotate(qmath::sub(nextPosition, entry.center)),
            1.0 / entry.uniformScale);

        double fraction = 1.0;
        Vec3 localPoint;
        Vec3 localNormal(0.0, 0.0, 1.0);
        bool crossed = false;

        if (entry.apertureShape == PortalApertureShape::TriangleMesh) {
            for (std::size_t triangle = 0;
                 triangle + 2 < entry.apertureIndices.size(); triangle += 3) {
                const Vec3& a = entry.apertureVertices[entry.apertureIndices[triangle]];
                const Vec3& b = entry.apertureVertices[entry.apertureIndices[triangle + 1]];
                const Vec3& c = entry.apertureVertices[entry.apertureIndices[triangle + 2]];
                double hitFraction = 1.0;
                Vec3 hitNormal;
                if (intersectTriangle(previous, next, a, b, c,
                                      hitFraction, hitNormal) &&
                    (!crossed || hitFraction < fraction)) {
                    crossed = true;
                    fraction = hitFraction;
                    localNormal = hitNormal;
                }
            }
            if (crossed)
                localPoint = qmath::add(
                    previous, qmath::scale(qmath::sub(next, previous), fraction));
        } else {
            // Planar apertures are crossed from the front (+local Z) side.
            if (previous.z <= 0.0 || next.z > 0.0 ||
                std::abs(previous.z - next.z) < CROSSING_EPSILON)
                continue;
            fraction = previous.z / (previous.z - next.z);
            localPoint = qmath::add(
                previous, qmath::scale(qmath::sub(next, previous), fraction));
            const double x = localPoint.x;
            const double y = localPoint.y;
            switch (entry.apertureShape) {
            case PortalApertureShape::Rectangle:
                crossed = std::abs(x) <= entry.halfWidth &&
                          std::abs(y) <= entry.halfHeight;
                break;
            case PortalApertureShape::Ellipse: {
                const double nx = x / entry.halfWidth;
                const double ny = y / entry.halfHeight;
                crossed = nx * nx + ny * ny <= 1.0;
                break;
            }
            case PortalApertureShape::Polygon:
                crossed = pointInPolygon(entry.apertureVertices, x, y);
                break;
            case PortalApertureShape::TriangleMesh:
                break;
            }
        }

        if (crossed && (best.portalIndex == PortalSystem::InvalidIndex ||
                        fraction < best.fraction)) {
            best.portalIndex = i;
            best.fraction = fraction;
            best.localPoint = localPoint;
            best.localNormal = localNormal;
        }
    }
    return best.portalIndex != PortalSystem::InvalidIndex;
}

Vec3 clearOfExit(
    const PortalSystem& portals,
    const Vec3& nextPosition,
    std::size_t entryIndex,
    const Vec3& localNormal) {
    const Portal& exit = portals.portal(portals.indexOf(
        portals.portal(entryIndex).linkedPortalId));
    const Vec3 mapped = portals.mapPosition(nextPosition, entryIndex);
    // Exit clearance follows the destination aperture's outward normal.
    // mapDirection() includes the 180-degree traversal flip and points the
    // virtual camera direction, not the physical exit-plane normal.
    const Vec3 exitNormal = qmath::normalize(
        exit.rotation().rotate(Vec3(0.0, 0.0, 1.0)),
        Vec3(0.0, 0.0, 1.0));
    const double clearance = EXIT_CLEARANCE * exit.uniformScale;
    return qmath::add(mapped, qmath::scale(exitNormal, clearance));
}
}

Quat Portal::rotation() const {
    return useQuaternionOrientation
        ? orientation.normalized()
        : Quat::fromAxisAngle(Vec3(0.0, 1.0, 0.0), yaw);
}

PortalSystem::PortalSystem() {
    Portal first;
    first.stableId = 1;
    first.linkedPortalId = 2;
    first.center = Vec3(0.0, 1.5, -5.0);
    first.yaw = 0.0;

    Portal second;
    second.stableId = 2;
    second.linkedPortalId = 1;
    second.center = Vec3(5.0, 1.5, 0.0);
    second.yaw = PI * 0.5;

    portals_.push_back(first);
    portals_.push_back(second);
    nextStableId_ = 3;
}

const Portal& PortalSystem::portal(std::size_t index) const {
    return portals_.at(index);
}

const Portal* PortalSystem::findPortal(PortalId id) const noexcept {
    const std::size_t index = indexOf(id);
    return index == InvalidIndex ? nullptr : &portals_[index];
}

std::size_t PortalSystem::indexOf(PortalId id) const noexcept {
    if (!id) return InvalidIndex;
    for (std::size_t i = 0; i < portals_.size(); ++i)
        if (portals_[i].stableId == id) return i;
    return InvalidIndex;
}

PortalId PortalSystem::addPortal(Portal value) {
    if (!validPortal(value))
        throw std::invalid_argument("Invalid portal transform or aperture geometry");
    if (value.stableId == 0) {
        while (nextStableId_ == 0 || indexOf(nextStableId_) != InvalidIndex) {
            if (nextStableId_ == std::numeric_limits<PortalId>::max())
                throw std::overflow_error("Portal stable IDs exhausted");
            ++nextStableId_;
        }
        value.stableId = nextStableId_++;
    } else {
        if (indexOf(value.stableId) != InvalidIndex)
            throw std::invalid_argument("Duplicate portal stable ID");
        if (value.stableId >= nextStableId_) {
            if (value.stableId == std::numeric_limits<PortalId>::max())
                throw std::overflow_error("Portal stable IDs exhausted");
            nextStableId_ = value.stableId + 1;
        }
    }
    const PortalId id = value.stableId;
    portals_.push_back(std::move(value));
    return id;
}

bool PortalSystem::removePortal(PortalId id) {
    const std::size_t index = indexOf(id);
    if (index == InvalidIndex) return false;
    portals_.erase(portals_.begin() + static_cast<std::ptrdiff_t>(index));
    for (Portal& portal : portals_)
        if (portal.linkedPortalId == id) portal.linkedPortalId = 0;
    return true;
}

bool PortalSystem::linkPortals(PortalId first, PortalId second) {
    const std::size_t a = indexOf(first);
    const std::size_t b = indexOf(second);
    if (a == InvalidIndex || b == InvalidIndex || a == b) return false;
    portals_[a].linkedPortalId = second;
    portals_[b].linkedPortalId = first;
    return true;
}

bool PortalSystem::setPortalScale(PortalId id, double uniformScale) {
    const std::size_t index = indexOf(id);
    if (index == InvalidIndex || !std::isfinite(uniformScale) ||
        uniformScale <= 0.0) return false;
    portals_[index].uniformScale = uniformScale;
    return true;
}

bool PortalSystem::setGravityBoundaryNodes(
    PortalId id, std::vector<std::uint32_t> nodeIndices) {
    const std::size_t index=indexOf(id);
    if(index==InvalidIndex) return false;
    auto& nodes=portals_[index].gravityBoundaryNodes;
    if(nodes==nodeIndices) return true;
    nodes=std::move(nodeIndices);
    return true;
}


std::size_t PortalSystem::linkedIndex(std::size_t entryIndex) const noexcept {
    if (entryIndex >= portals_.size()) return InvalidIndex;
    return indexOf(portals_[entryIndex].linkedPortalId);
}

double PortalSystem::scaleRatio(std::size_t entryIndex) const noexcept {
    const std::size_t destination = linkedIndex(entryIndex);
    if (destination == InvalidIndex) return 1.0;
    return portals_[destination].uniformScale / portals_[entryIndex].uniformScale;
}

Quat PortalSystem::portalRotation(std::size_t entryIndex) const {
    const std::size_t destination = linkedIndex(entryIndex);
    if (entryIndex >= portals_.size() || destination == InvalidIndex)
        throw std::out_of_range("Portal has no valid linked destination");
    const Quat flip = Quat::fromAxisAngle(Vec3(0.0, 1.0, 0.0), PI);
    return (portals_[destination].rotation() * flip *
            portals_[entryIndex].rotation().conjugate()).normalized();
}

Quat PortalSystem::mapRotation(const Quat& orientation, std::size_t entryIndex) const {
    return (portalRotation(entryIndex) * orientation).normalized();
}

Vec3 PortalSystem::mapPosition(const Vec3& position, std::size_t entryIndex) const {
    const std::size_t destination = linkedIndex(entryIndex);
    if (entryIndex >= portals_.size() || destination == InvalidIndex)
        throw std::out_of_range("Portal has no valid linked destination");
    const Portal& entry = portals_[entryIndex];
    const Portal& exit = portals_[destination];
    // Position is already in world units. Apply the portal scale ratio once;
    // dividing by entry.uniformScale here would apply that scale twice.
    const Vec3 local = entry.rotation().conjugate().rotate(
        qmath::sub(position, entry.center));
    const Vec3 flipped = qmath::scale(
        Quat::fromAxisAngle(Vec3(0.0, 1.0, 0.0), PI).rotate(local),
        scaleRatio(entryIndex));
    return qmath::add(exit.center, exit.rotation().rotate(flipped));
}

Vec3 PortalSystem::mapPositionById(const Vec3& position, PortalId entryId) const {
    const std::size_t index = indexOf(entryId);
    if (index == InvalidIndex) throw std::out_of_range("Unknown portal stable ID");
    return mapPosition(position, index);
}

double PortalSystem::mapYaw(double yaw, std::size_t entryIndex) const {
    const std::size_t destination = linkedIndex(entryIndex);
    if (entryIndex >= portals_.size() || destination == InvalidIndex)
        throw std::out_of_range("Portal has no valid linked destination");
    const double entryYaw = portals_[entryIndex].rotation().toEulerYXZ().y;
    const double exitYaw = portals_[destination].rotation().toEulerYXZ().y;
    double mappedYaw = std::fmod(yaw + PI - entryYaw + exitYaw + PI, 2.0 * PI);
    if (mappedYaw < 0.0) mappedYaw += 2.0 * PI;
    return mappedYaw - PI;
}

Vec3 PortalSystem::mapDirection(const Vec3& direction, std::size_t entryIndex) const {
    return portalRotation(entryIndex).rotate(direction);
}

Vec3 PortalSystem::mapVelocity(const Vec3& velocity, std::size_t entryIndex) const {
    return qmath::scale(mapDirection(velocity, entryIndex), scaleRatio(entryIndex));
}

bool PortalSystem::tryTeleport(
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    Vec3& position,
    double& yaw) const {
    Crossing crossing;
    if (!findCrossedPortal(*this, previousPosition, nextPosition, crossing)) {
        position = nextPosition;
        return false;
    }
    position = clearOfExit(*this, nextPosition, crossing.portalIndex, crossing.localNormal);
    yaw = mapYaw(yaw, crossing.portalIndex);
    return true;
}

bool PortalSystem::tryTeleport(
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    Vec3& position,
    Vec3& forward,
    Vec3& up,
    std::size_t& entryIndex) const {
    Crossing crossing;
    if (!findCrossedPortal(*this, previousPosition, nextPosition, crossing)) {
        position = nextPosition;
        return false;
    }
    entryIndex = crossing.portalIndex;
    position = clearOfExit(*this, nextPosition, crossing.portalIndex, crossing.localNormal);
    forward = mapDirection(forward, crossing.portalIndex);
    up = mapDirection(up, crossing.portalIndex);
    return true;
}

bool PortalSystem::tryTeleport(
    const Vec3& previousPosition,
    const Vec3& nextPosition,
    Vec3& position,
    Quat& orientation,
    Vec3& up,
    std::size_t& entryIndex) const {
    Crossing crossing;
    if (!findCrossedPortal(*this, previousPosition, nextPosition, crossing)) {
        position = nextPosition;
        return false;
    }
    entryIndex = crossing.portalIndex;
    position = clearOfExit(*this, nextPosition, crossing.portalIndex, crossing.localNormal);
    orientation = mapRotation(orientation, crossing.portalIndex);
    up = mapDirection(up, crossing.portalIndex);
    return true;
}
