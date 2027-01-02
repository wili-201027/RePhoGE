#pragma once

#include "math/Quat.h"
#include "physics/Vec3.h"

#include <cstddef>
#include <cstdint>
#include <vector>

using PortalId = std::uint64_t;

enum class PortalApertureShape : std::uint8_t {
    Rectangle,
    Ellipse,
    Polygon,
    TriangleMesh
};

struct Portal {
    PortalId stableId = 0;
    PortalId linkedPortalId = 0;

    Vec3 center;
    double yaw = 0.0;
    double halfWidth = 1.0;
    double halfHeight = 1.1;

    // uniformScale changes the world-space scale seen through the portal.
    // The mapping ratio is exit.uniformScale / entry.uniformScale.
    double uniformScale = 1.0;

    // Quaternion orientation is opt-in to preserve the legacy yaw-based API.
    Quat orientation;
    bool useQuaternionOrientation = false;

    std::uint64_t dimensionId = 0;
    // Node IDs at the mouth, ordered in matching local aperture coordinates.
    std::vector<std::uint32_t> gravityBoundaryNodes;

    PortalApertureShape apertureShape = PortalApertureShape::Rectangle;
    // Polygon vertices use local x/y and should be counter-clockwise.
    // TriangleMesh vertices use full local x/y/z and may describe a curved
    // aperture. Indices are triples with front faces wound toward local +Z.
    std::vector<Vec3> apertureVertices;
    std::vector<std::uint32_t> apertureIndices;

    Quat rotation() const;
};

class PortalSystem {
public:
    static constexpr std::size_t InvalidIndex = static_cast<std::size_t>(-1);

    PortalSystem();

    std::size_t count() const noexcept { return portals_.size(); }
    const std::vector<Portal>& portals() const noexcept { return portals_; }
    const Portal& portal(std::size_t index) const;
    const Portal* findPortal(PortalId id) const noexcept;
    std::size_t indexOf(PortalId id) const noexcept;

    // Adds a portal with a unique stable ID. A zero ID is generated.
    // Linking is explicit via linkPortals(), so isolated apertures are valid
    // data but cannot be traversed until they have a destination.
    PortalId addPortal(Portal portal);
    bool removePortal(PortalId id);
    bool linkPortals(PortalId first, PortalId second);
    bool setPortalScale(PortalId id, double uniformScale);
    // FEM uses these ordered mouth nodes to connect potential across paired
    // apertures. This metadata never contributes source mass.
    bool setGravityBoundaryNodes(
        PortalId id, std::vector<std::uint32_t> nodeIndices);

    Vec3 mapPosition(const Vec3& position, std::size_t entryIndex) const;
    Vec3 mapPositionById(const Vec3& position, PortalId entryId) const;
    double mapYaw(double yaw, std::size_t entryIndex) const;
    Vec3 mapDirection(const Vec3& direction, std::size_t entryIndex) const;
    Vec3 mapVelocity(const Vec3& velocity, std::size_t entryIndex) const;

    // Similarity transform rotation entry -> exit; scale is applied only to
    // mapped positions/vectors, not to the returned unit orientation.
    Quat portalRotation(std::size_t entryIndex) const;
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
    std::vector<Portal> portals_;
    PortalId nextStableId_ = 1;

    std::size_t linkedIndex(std::size_t entryIndex) const noexcept;
    double scaleRatio(std::size_t entryIndex) const noexcept;
};
