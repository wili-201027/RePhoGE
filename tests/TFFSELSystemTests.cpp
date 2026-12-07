#include "Systems/TFFSELSystem.h"

#include <cassert>
#include <cmath>
#include <utility>
#include <vector>

namespace {
struct VisibilityResult {
    bool visible;
    int observedPortal;
    int exactCalls;
    double baseVisibility;
    int visibleSamples = -1;
};

bool queryVisibility(
    const Vec3&,
    const Vec3&,
    int portalIndex,
    void* context) {
    VisibilityResult& result = *static_cast<VisibilityResult*>(context);
    result.observedPortal = portalIndex;
    ++result.exactCalls;
    if (result.visibleSamples >= 0) {
        return result.exactCalls <= result.visibleSamples;
    }
    return result.visible;
}

double querySmoothVisibility(
    const Vec3&,
    const Vec3&,
    int,
    void* context) {
    return static_cast<VisibilityResult*>(context)->baseVisibility;
}

TFFSELAnchor makeAnchor(int room) {
    TFFSELAnchor anchor;
    anchor.position = Vec3(0.0, 0.0, 0.0);
    anchor.normal = Vec3(0.0, 1.0, 0.0);
    anchor.albedo = Vec3(1.0, 1.0, 1.0);
    anchor.confidence = 1.0f;
    anchor.room = room;
    return anchor;
}

TFFSELDirectLight makeLight(int room, int portalIndex) {
    TFFSELDirectLight light;
    light.position = Vec3(0.0, 2.0, 0.0);
    light.color = Vec3(1.0, 1.0, 1.0);
    light.energy = 1.0;
    light.targetRoom = room;
    light.portalIndex = portalIndex;
    return light;
}
}

int main() {
    TFFSELSystem system;
    system.setSurfaceAnchors({makeAnchor(1)});
    VisibilityResult visibility = {true, -1, 0, 0.5};

    system.updateSurfaceLighting(
        {makeLight(1, 1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(system.surfaceAnchors()[0].directDiffuse.y > 0.0);
    assert(visibility.observedPortal == 1);
    assert(visibility.exactCalls == 8);
    assert(system.surfaceAnchors()[0].oracleShadow > 0.0f);

    visibility.visibleSamples = 1;
    visibility.exactCalls = 0;
    system.updateSurfaceLighting(
        {makeLight(1, 1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(visibility.exactCalls == 8);
    assert(system.surfaceAnchors()[0].directDiffuse.y > 0.0);
    assert(system.surfaceAnchors()[0].directDiffuse.y < 0.5);
    visibility.visibleSamples = -1;

    visibility.visible = false;
    visibility.exactCalls = 0;
    system.updateSurfaceLighting(
        {makeLight(1, 1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(system.surfaceAnchors()[0].directDiffuse.y == 0.0);

    visibility.visible = true;
    visibility.baseVisibility = 0.0;
    visibility.exactCalls = 0;
    system.updateSurfaceLighting(
        {makeLight(1, -1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(system.surfaceAnchors()[0].directDiffuse.y > 0.0);
    assert(visibility.exactCalls == 8);

    visibility.visible = false;
    visibility.baseVisibility = 1.0;
    visibility.exactCalls = 0;
    system.updateSurfaceLighting(
        {makeLight(1, -1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(system.surfaceAnchors()[0].directDiffuse.y > 0.0);
    assert(visibility.exactCalls == 0);

    visibility.baseVisibility = 0.0;
    visibility.exactCalls = 0;
    system.updateSurfaceLighting(
        {makeLight(1, 1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(system.surfaceAnchors()[0].directDiffuse.y == 0.0);
    assert(visibility.exactCalls == 1);

    visibility.visible = true;
    visibility.baseVisibility = 1.0;
    TFFSELDirectLight red = makeLight(1, -1);
    red.position = Vec3(-2.0, 2.0, 0.0);
    red.color = Vec3(1.0, 0.0, 0.0);
    red.energy = 2.0;
    TFFSELDirectLight blue = makeLight(1, -1);
    blue.position = Vec3(2.0, 2.0, 0.0);
    blue.color = Vec3(0.0, 0.0, 1.0);
    blue.energy = 2.0;
    system.updateSurfaceLighting(
        {red, blue}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    const Vec3& mixed = system.surfaceAnchors()[0].directDiffuse;
    assert(mixed.x > 0.0);
    assert(mixed.z > 0.0);

    TFFSELSystem activeSystem;
    TFFSELAnchor activeAnchor = makeAnchor(1);
    TFFSELAnchor inactiveAnchor = makeAnchor(2);
    inactiveAnchor.directDiffuse = Vec3(0.0, 0.25, 0.0);
    activeSystem.setSurfaceAnchors({activeAnchor, inactiveAnchor});
    const std::vector<int> activeRooms = {1};
    visibility.baseVisibility = 1.0;
    visibility.visible = true;
    visibility.exactCalls = 0;
    activeSystem.updateSurfaceLighting(
        {makeLight(1, -1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility, &activeRooms);
    assert(activeSystem.surfaceAnchors()[0].directDiffuse.y > 0.0);
    assert(activeSystem.surfaceAnchors()[1].directDiffuse.y == 0.25);
    assert(visibility.exactCalls == 0);

    TFFSELSystem cutoffSystem;
    cutoffSystem.setSurfaceAnchors({makeAnchor(1)});
    TFFSELDirectLight cutoffLight = makeLight(1, -1);
    cutoffLight.position = Vec3(0.0, 8.2, 0.0);
    cutoffLight.sourceRadius = 0.9;
    cutoffLight.cutoffRadius = 10.0;
    visibility.baseVisibility = 1.0;
    visibility.exactCalls = 0;
    cutoffSystem.updateSurfaceLighting(
        {cutoffLight}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(cutoffSystem.surfaceAnchors()[0].directDiffuse.y > 0.0);

    cutoffLight.position.y = cutoffLight.cutoffRadius;
    cutoffSystem.updateSurfaceLighting(
        {cutoffLight}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(cutoffSystem.surfaceAnchors()[0].directDiffuse.y > 0.0);
    cutoffLight.position.y = cutoffLight.cutoffRadius * 1.25;
    cutoffSystem.updateSurfaceLighting(
        {cutoffLight}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    assert(cutoffSystem.surfaceAnchors()[0].directDiffuse.y == 0.0);

    TFFSELSystem batchSystem;
    std::vector<TFFSELAnchor> batchAnchors;
    for (int i = 0; i < 32; ++i) {
        TFFSELAnchor anchor = makeAnchor(1);
        anchor.position = Vec3(i * 0.25, 0.0, 0.0);
        batchAnchors.push_back(anchor);
    }
    batchSystem.setSurfaceAnchors(std::move(batchAnchors));
    visibility.baseVisibility = 1.0;
    batchSystem.updateSurfaceLighting(
        {makeLight(1, -1)}, 0.0,
        querySmoothVisibility, queryVisibility, &visibility);
    for (std::size_t i = 0; i < batchSystem.surfaceAnchors().size(); ++i) {
        const double x = static_cast<double>(i) * 0.25;
        const double distanceSquared = x * x + 4.0;
        const double diffuse = 2.0 / std::sqrt(distanceSquared);
        const double expected =
            diffuse * 2.2 / (distanceSquared + 0.75 * 0.75);
        assert(std::abs(
            batchSystem.surfaceAnchors()[i].directDiffuse.y - expected) <
            1e-9);
    }

    TFFSELSystem transportSystem;
    TFFSELAnchor floor = makeAnchor(1);
    TFFSELAnchor ceiling = makeAnchor(1);
    floor.normal = Vec3(0.0, 1.0, 0.0);
    ceiling.position = Vec3(0.0, 3.0, 0.0);
    ceiling.normal = Vec3(0.0, -1.0, 0.0);
    transportSystem.setSurfaceAnchors({floor, ceiling});
    TFFSELDirectLight transportLight = makeLight(1, -1);
    transportLight.energy = 2.0;
    transportSystem.updateSurfaceLighting(
        {transportLight}, 0.1, nullptr, nullptr, nullptr);
    const double initialIndirect =
        transportSystem.surfaceAnchors()[0].indirectRadiance.y;
    assert(initialIndirect > 0.0);

    transportLight.energy = 6.0;
    transportSystem.updateSurfaceLighting(
        {transportLight}, 0.1, nullptr, nullptr, nullptr);
    assert(
        transportSystem.surfaceAnchors()[0].indirectRadiance.y >
        initialIndirect);
}
