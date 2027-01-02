#pragma once

#include "Systems/PortalSystem.h"
#include "physics/Vec3.h"
#include "math/Quat.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rpge::physics {

struct GravityTetrahedron {
    std::array<std::uint32_t, 4> nodes{};
    // Uniform mass density inside this finite element (kg / m^3).
    double massDensityKgPerM3 = 0.0;
};

struct GravityPortalLink {
    std::uint32_t firstNode = 0;
    std::uint32_t secondNode = 0;
    // Penalty stiffness enforcing potential continuity across paired mouths.
    // It changes the domain connectivity; it is NOT a mass/source term.
    double conductance = 1.0;
};

struct GravityFieldMesh {
    std::vector<Vec3> nodes;
    std::vector<GravityTetrahedron> tetrahedra;
    // Optional point/lumped masses assigned to FEM nodes (kg).
    std::vector<double> nodalMassKg;
    // Non-zero values indicate a fixed-potential boundary node.
    std::vector<std::uint8_t> fixedPotentialNodes;
    // Optional non-zero Dirichlet values, e.g. Phi=-g dot x for ambient gravity.
    std::vector<double> fixedPotentialValues;
    Vec3 fallbackAcceleration{0.0, -9.81, 0.0};
    // Portal mouth nodes must be supplied in matching local-aperture order.
    std::vector<GravityPortalLink> portalLinks;
};
 
// Geometry supplied by the active world. Geometry is represented by an
// oriented object's conservative world-space AABB; its mass is distributed
// over occupied FEM elements without adding artificial mass at portals.
enum class GravitySourceShape : std::uint8_t { Box, Sphere, Cylinder, Cone };
struct GravitySourceAabb {
    Vec3 center;
    Vec3 halfExtent{0.5, 0.5, 0.5}; // local-space half extents
    double massKg = 0.0;
    Quat orientation;
    GravitySourceShape shape = GravitySourceShape::Box;
};

struct GravityFieldBuildConfig {
    double cellSize = 1.0;
    double paddingCells = 1.5;
    std::uint32_t maximumNodes = 16000;
    std::uint32_t maximumCells = 12000;
    double portalConductance = 100.0;
    Vec3 uniformGravity{0.0, -9.81, 0.0};
};

class GravityFieldMeshBuilder {
public:
    // Builds a deterministic, conforming six-tetrahedra-per-cell structured
    // mesh. The portal system receives the generated mouth-node correspondence.
    static GravityFieldMesh buildFromAabbs(
        const std::vector<GravitySourceAabb>& sources,
        PortalSystem& portals,
        GravityFieldBuildConfig config = {});
};


struct GravityFieldConfig {
    double gravitationalConstant = 6.67430e-11;
    double relativeTolerance = 1e-9;
    std::uint32_t maximumIterations = 2000;
    double defaultPortalConductance = 100.0;
};

struct GravityFieldResult {
    std::vector<double> potential;
    std::vector<Vec3> nodalAcceleration;
    double residualNorm = 0.0;
    double sourceMassKg = 0.0;
    std::uint32_t iterations = 0;
    bool converged = false;
    std::string error;

    explicit operator bool() const noexcept { return converged && error.empty(); }
};

// Solves the Newtonian Poisson equation:
//
//     Laplacian(Phi) = 4*pi*G*rho,        acceleration = -gradient(Phi)
//
// with linear tetrahedral FEM and preconditioned conjugate gradients.
// Portal links add symmetric off-diagonal stiffness terms that identify
// paired boundary nodes. They bend/connect the field through the portal but
// never add density, mass, or a gravity source of their own.
class GravityFieldSolver {
public:
    explicit GravityFieldSolver(GravityFieldConfig config = {});

    const GravityFieldConfig& config() const noexcept { return config_; }
    void setConfig(GravityFieldConfig config);

    GravityFieldResult solve(const GravityFieldMesh& mesh) const;

    static std::vector<GravityPortalLink> portalLinksFrom(
        const PortalSystem& portals, double conductance);

    static Vec3 sampleAcceleration(
        const GravityFieldMesh& mesh,
        const GravityFieldResult& field,
        const Vec3& worldPosition) noexcept;

private:
    GravityFieldConfig config_;
    static GravityFieldConfig sanitize(GravityFieldConfig config) noexcept;
};

} // namespace rpge::physics
