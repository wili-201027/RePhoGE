#pragma once

#include "physics/RigidBody.h"
#include <array>
#include <cstdint>
#include <vector>

struct TFFSELAnchor {
    Vec3 position;
    Vec3 normal;
    Vec3 albedo;
    Vec3 directDiffuse;
    Vec3 indirectRadiance;
    std::array<int, 8> neighbors;
    int neighborCount = 0;
    float confidence = 0.0f;
    float oracleShadow = 0.0f;
    float oracleSpecular = 0.0f;
    int room = 0;
};

enum class TFFSELLightRole : int {
    General = 0,
    Key = 1,
    Fill = 2,
    Rim = 3
};

struct TFFSELDirectLight {
    Vec3 position;
    Vec3 color;
    double energy = 1.0;
    int targetRoom = 0;
    int portalIndex = -1;
    double sourceRadius = 0.75;
    double cutoffRadius = 18.0;
    TFFSELLightRole role = TFFSELLightRole::General;
    // 0 = point, 1 = sun (directional), 2 = spot. Added for the lighting module:
    // a sun ignores distance falloff, a spot is shaped by a cone around `direction`
    // (direction = where the light travels).
    int type = 0;
    Vec3 direction;
    double innerCos = 1.0;
    double outerCos = 0.0;  
};

// Open-air shadow rays (e.g. towards the sun) skip door/partition tests.
constexpr int TFFSEL_PORTAL_OPEN_AIR = -100;

struct TFFSELParameters {
    float relaxTime = 0.15f;
    float bounceGain = 0.32f;
    float shadowResidualThreshold = 0.20f;
    float specularRoughnessThreshold = 0.12f;
};

using TFFSELVisibilityQuery =
    bool (*)(const Vec3& surface, const Vec3& light, int portalIndex, void* context);
using TFFSELSmoothVisibilityQuery =
    double (*)(const Vec3& surface, const Vec3& light, int portalIndex, void* context);

// Optional participating-medium hook: fraction of the light that survives the
// fog between `light` and `surface` (1 = clear air).
using TFFSELMediumQuery = double (*)(
    const Vec3& surface, const TFFSELDirectLight& light, void* context);


class TFFSELSystem {
public:
    TFFSELParameters parameters;
    TFFSELMediumQuery mediumTransmittance = nullptr;
    void* mediumContext = nullptr;

    void reset();
    void update(const std::vector<RigidBody*>& bodies, double dt);
    const std::vector<TFFSELAnchor>& anchors() const { return anchors_; }
    void setSurfaceAnchors(std::vector<TFFSELAnchor> anchors);
    void updateSurfaceLighting(
        const std::vector<TFFSELDirectLight>& lights,
        double dt,
        TFFSELSmoothVisibilityQuery smoothVisibilityQuery,
        TFFSELVisibilityQuery exactVisibilityQuery,
        void* visibilityContext,
        const std::vector<int>* activeRooms = nullptr);
    const std::vector<TFFSELAnchor>& surfaceAnchors() const {
        return surfaceAnchors_;
    }

private:
    struct SurfaceAnchorSoA {
        std::vector<double> positionX;
        std::vector<double> positionY;
        std::vector<double> positionZ;
        std::vector<double> normalX;
        std::vector<double> normalY;
        std::vector<double> normalZ;
    };

    std::vector<TFFSELAnchor> anchors_;
    std::vector<TFFSELAnchor> surfaceAnchors_;
    SurfaceAnchorSoA surfaceAnchorSoA_;

    void buildNeighborGraph(const std::vector<RigidBody*>& bodies);
    void buildSurfaceNeighborGraph();
    void rebuildSurfaceAnchorSoA();
    void transport(double dt);
};
