#include "modules/particles/ParticleGpuLayout.h"
#include "modules/particles/ParticleSystem.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace particles;

int main() {
    // Tasa de emisión y vida: en estado estacionario hay rate * vida_media partículas.
    ParticleSystem ps(5000, 7);
    ps.emitter.spawnRate = 200.0f; ps.emitter.lifeMin = ps.emitter.lifeMax = 1.0f;
    for (int i = 0; i < 300; ++i) ps.update(1.0f / 60.0f);
    assert(ps.count() > 170 && ps.count() < 230);
    for (std::size_t i = 0; i < ps.count(); ++i) assert(ps.age(i) < 1.0f);   // las viejas murieron

    // Burst exacto y tope de capacidad
    ParticleSystem b(100, 3); b.emitting = false;
    b.burst(60); assert(b.count() == 60);
    b.burst(500); assert(b.count() == 100);     // nunca excede la capacidad

    // Colisión con plano: ninguna atraviesa el suelo y rebotan
    ParticleSystem g(2000, 5);
    g.emitter.shape = Shape::Sphere; g.emitter.position = {0, 3, 0}; g.emitter.shapeSize = 0.5f;
    g.emitter.lifeMin = g.emitter.lifeMax = 10.0f; g.emitter.spawnRate = 0;
    g.forces.planeEnabled = true; g.forces.planeNormal = {0, 1, 0}; g.forces.planeOffset = 0.0f; g.forces.bounce = 0.6f;
    g.burst(500);
    float maxBounceVy = 0;
    for (int i = 0; i < 400; ++i) {
        g.update(1.0f / 120.0f);
        for (std::size_t k = 0; k < g.count(); ++k) { assert(g.position(k).y >= -1e-4f); maxBounceVy = std::max(maxBounceVy, g.velocity(k).y); }
    }
    assert(maxBounceVy > 0.5f);

    // Esfera colisionadora
    ParticleSystem s(500, 9); s.emitter.position = {0, 5, 0}; s.emitter.spawnRate = 0;
    s.forces.sphereEnabled = true; s.forces.sphereCenter = {0, 0, 0}; s.forces.sphereRadius = 1.0f;
    s.emitter.lifeMin = s.emitter.lifeMax = 20.0f; s.emitter.speedMin = s.emitter.speedMax = 0.1f;
    s.burst(200);
    for (int i = 0; i < 600; ++i) s.update(1.0f / 120.0f);
    for (std::size_t k = 0; k < s.count(); ++k) {
        const Float3 p = s.position(k);
        assert(std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z) >= 1.0f - 1e-3f);
    }

    // Determinismo por semilla
    ParticleSystem d1(300, 42), d2(300, 42);
    d1.forces.curlStrength = d2.forces.curlStrength = 2.0f;
    for (int i = 0; i < 90; ++i) { d1.update(0.016f); d2.update(0.016f); }
    assert(d1.count() == d2.count());
    for (std::size_t k = 0; k < d1.count(); ++k) assert(d1.position(k).x == d2.position(k).x && d1.position(k).z == d2.position(k).z);

    // Curl noise: divergencia ~ 0 (diferencias finitas)
    float worstDiv = 0.0f, mag = 0.0f;
    for (int i = 0; i < 50; ++i) {
        const float x = 0.37f * i + 0.11f, y = 0.23f * i + 0.5f, z = 0.19f * i + 0.7f, h = 0.01f;
        const float div = (curlNoise(x + h, y, z).x - curlNoise(x - h, y, z).x +
                           curlNoise(x, y + h, z).y - curlNoise(x, y - h, z).y +
                           curlNoise(x, y, z + h).z - curlNoise(x, y, z - h).z) / (2 * h);
        worstDiv = std::max(worstDiv, std::abs(div));
        const Float3 c = curlNoise(x, y, z); mag = std::max(mag, std::sqrt(c.x * c.x + c.y * c.y + c.z * c.z));
    }
    assert(mag > 0.1f);
    assert(worstDiv < 0.35f * mag * 100.0f * 0.01f + 1.0f);   // pequeña frente a la magnitud del campo

    // Sprites ordenados de lejos a cerca y sin realocar
    ParticleSystem sp(400, 11); sp.emitter.shape = Shape::Box; sp.emitter.shapeSize = 5.0f; sp.burst(300);
    std::vector<Sprite> sprites; sprites.reserve(400);
    const Sprite* before = sprites.data();
    const Float3 cam{0, 0, -20};
    sp.buildSprites(sprites, &cam);
    assert(sprites.size() == 300 && sprites.data() == before);
    for (std::size_t i = 1; i < sprites.size(); ++i) {
        auto d2f = [&](const Sprite& q) { const float dx = q.position.x - cam.x, dy = q.position.y - cam.y, dz = q.position.z - cam.z; return dx * dx + dy * dy + dz * dz; };
        assert(d2f(sprites[i - 1]) >= d2f(sprites[i]));
    }
    std::cout << "ParticlesTests OK (GpuParticle=" << sizeof(GpuParticle) << "B)\n";
}
