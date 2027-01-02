#include "modules/fluids/Fluids.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace fluids;

int main() {
    // SPH: bloque que cae en un tanque, se asienta sin perder partículas ni salirse
    SphParams sp;
    sp.boundsMin = {0, 0, 0}; sp.boundsMax = {0.6f, 1.0f, 0.6f};
    SphFluid sph(sp);
    sph.addBlock({0.05f, 0.05f, 0.05f}, {0.35f, 0.4f, 0.35f}, 0.05f);
    const std::size_t n = sph.count();
    assert(n > 300);
    float e0 = 0;
    for (int i = 0; i < 4000; ++i) {
        sph.step(0.0005f);
        if (i == 400) e0 = sph.kineticEnergy();
    }
    assert(sph.count() == n);
    float maxY = 0, meanY = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const V3 p = sph.position(i);
        assert(p.x >= 0 && p.x <= 0.6f && p.y >= 0 && p.y <= 1.0f && p.z >= 0 && p.z <= 0.6f);
        assert(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
        maxY = std::max(maxY, p.y); meanY += p.y / n;
    }
    assert(sph.kineticEnergy() < e0 * 0.5f + 1e-3f);        // se amortigua: se asienta
    assert(meanY < 0.3f);                                    // cayó al fondo (no es una nube dispersa)
    assert(sph.averageDensity() > 500.0f && sph.averageDensity() < 1600.0f);   // densidad cerca de la de reposo

    SphParams cohesiveParams;
    cohesiveParams.h=0.2f; cohesiveParams.cohesionRadius=0.15f;
    cohesiveParams.cohesionStrength=4.0f; cohesiveParams.gravity={0,0,0};
    cohesiveParams.boundsMin={-1,-1,-1}; cohesiveParams.boundsMax={1,1,1};
    SphFluid cohesive(cohesiveParams);
    cohesive.addBlock({-0.05f,0,0},{0.05f,0,0},0.05f);
    cohesive.step(0.0005f);
    assert(cohesive.count()>1 && std::isfinite(cohesive.position(0).x));

    // Liquid adhesion is contact-gated. Separated spheres do not bond or
    // attract at a distance; touching spheres collide and form a persistent cluster.
    SphParams bondParams;
    bondParams.h = 0.3f;
    bondParams.particleRadius = 0.05f;
    bondParams.gravity = {0,0,0};
    bondParams.stiffness = 0.0f;
    bondParams.viscosity = 6.0f;
    bondParams.boundsMin = {-1,-1,-1};
    bondParams.boundsMax = {1,1,1};
    SphFluid bonded(bondParams);
    bonded.addBlock({-0.2f,0,0},{0.2f,0,0},0.2f);
    bonded.step(0.0001f);
    assert(bonded.bondCount() == 0); // 0.2 m gaps: no remote "glue"
    // A high-speed contact is resolved as two colliding physical spheres.
    SphFluid contact(bondParams);
    contact.addBlock({-0.05f,0,0},{0.05f,0,0},0.1f);
    // Force the pair into contact in one stable test step.
    contact.step(0.0001f);
    assert(contact.bondCount() >= 1);
    assert(contact.clusterCount() < contact.count());
    const V3 contactA = contact.position(0), contactB = contact.position(1);
    const float contactDistance = std::sqrt(
        (contactA.x-contactB.x)*(contactA.x-contactB.x) +
        (contactA.y-contactB.y)*(contactA.y-contactB.y) +
        (contactA.z-contactB.z)*(contactA.z-contactB.z));
    assert(contactDistance >= 2.0f*bondParams.particleRadius - 1e-4f);
    // A viscosity curve controls how far a formed bond may stretch.
    FluidScalarCurve breakGraph({{0.0f,1.02f},{10.0f,2.0f}});
    bonded.setBondSeparationCurve(breakGraph);
    FluidScalarCurve transferGraph({{0.0f,0.0f},{10.0f,2.0f}});
    bonded.setMotionTransferCurve(transferGraph);
    assert(std::abs(breakGraph.evaluate(5.0f)-1.51f)<1e-4f);
    // The SPH density is also reconstructed as a continuous indexed surface.
    contact.rebuildSurface(0.05f, 1.0f);
    assert(contact.surfaceMesh().indices.size() >= 3);
    assert(contact.surfaceMesh().vertices.size() == contact.surfaceMesh().normals.size());
    assert(contact.surfaceMesh().indices.size() % 3 == 0);

    // Rejilla: la proyección elimina la divergencia
    SmokeGrid g(24, 24, 24, 0.1f);
    for (int z = 4; z < 20; ++z) for (int y = 4; y < 20; ++y) for (int x = 4; x < 20; ++x)
        g.setVelocity(x, y, z, {std::sin(0.7f * x) * std::cos(0.5f * y), std::cos(0.9f * y) * std::sin(0.3f * z), std::sin(0.4f * z + x * 0.2f)});
    const float before = g.maxDivergence();
    g.pressureIterations = 120;
    g.project();
    const float after = g.maxDivergence();
    assert(before > 0.1f && after < before * 0.4f);

    // Penacho: con fuente caliente el humo asciende y se conserva (con disipación)
    SmokeGrid plume(20, 40, 20, 0.1f);
    float y0 = -1;
    for (int i = 0; i < 120; ++i) {
        for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) plume.addSource(10 + dx, 3, 10 + dz, 1.0f, 3.0f);
        plume.step(0.05f);
        if (i == 20) y0 = plume.densityCentroid().y;
    }
    assert(plume.densityCentroid().y > y0 + 1.0f);           // sube con el tiempo
    assert(plume.totalDensity() > 1.0f);
    assert(std::isfinite(plume.totalDensity()));
    std::cout << "FluidsTests OK (n=" << n << ", div " << before << " -> " << after << ")\n";
}
