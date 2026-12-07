#include "modules/particles/ParticleSystem.h"

#include <cmath>

namespace particles {
namespace {
float hash3(int x, int y, int z, int k) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u +
                      static_cast<std::uint32_t>(z) * 2147483647u + static_cast<std::uint32_t>(k) * 1274126177u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFFF) / 16777215.0f * 2.0f - 1.0f;
}
float valueNoise(float x, float y, float z, int k) {
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y)), iz = static_cast<int>(std::floor(z));
    const float fx = x - ix, fy = y - iy, fz = z - iz;
    const float ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy), uz = fz * fz * (3 - 2 * fz);
    auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
    float c[2][2][2];
    for (int a = 0; a < 2; ++a) for (int b = 0; b < 2; ++b) for (int d = 0; d < 2; ++d) c[a][b][d] = hash3(ix + a, iy + b, iz + d, k);
    return lerp(lerp(lerp(c[0][0][0], c[1][0][0], ux), lerp(c[0][1][0], c[1][1][0], ux), uy),
                lerp(lerp(c[0][0][1], c[1][0][1], ux), lerp(c[0][1][1], c[1][1][1], ux), uy), uz);
}
}  // namespace

Float3 curlNoise(float x, float y, float z) {
    constexpr float e = 0.05f;
    auto dN = [&](int k, int axis) {
        const float dx = axis == 0 ? e : 0, dy = axis == 1 ? e : 0, dz = axis == 2 ? e : 0;
        return (valueNoise(x + dx, y + dy, z + dz, k) - valueNoise(x - dx, y - dy, z - dz, k)) / (2 * e);
    };
    // potencial vectorial P = (n0, n1, n2): curl = (dP2/dy - dP1/dz, dP0/dz - dP2/dx, dP1/dx - dP0/dy)
    return {dN(2, 1) - dN(1, 2), dN(0, 2) - dN(2, 0), dN(1, 0) - dN(0, 1)};
}

ParticleSystem::ParticleSystem(std::size_t maxParticles, std::uint32_t seed)
    : cap_(maxParticles), px_(cap_), py_(cap_), pz_(cap_), vx_(cap_), vy_(cap_), vz_(cap_), age_(cap_), life_(cap_),
      state_(seed ? seed : 1u) {
    order_.reserve(cap_); keys_.reserve(cap_);
}

float ParticleSystem::rand01() {   // xorshift32
    state_ ^= state_ << 13; state_ ^= state_ >> 17; state_ ^= state_ << 5;
    return static_cast<float>(state_ & 0xFFFFFF) / 16777216.0f;
}

void ParticleSystem::spawn() {
    if (n_ >= cap_) return;
    const EmitterConfig& e = emitter;
    Float3 p = e.position;
    Float3 d = e.direction;
    const float dl = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (dl > 1e-6f) { d.x /= dl; d.y /= dl; d.z /= dl; } else d = {0, 1, 0};
    auto randDir = [&]() {
        const float z = rand01() * 2 - 1, a = rand01() * 6.2831853f, r = std::sqrt(std::max(0.0f, 1 - z * z));
        return Float3{r * std::cos(a), z, r * std::sin(a)};
    };
    switch (e.shape) {
    case Shape::Sphere: { Float3 s = randDir(); const float r = e.shapeSize * std::cbrt(rand01());
        p.x += s.x * r; p.y += s.y * r; p.z += s.z * r; break; }
    case Shape::Box:
        p.x += (rand01() * 2 - 1) * e.shapeSize; p.y += (rand01() * 2 - 1) * e.shapeSize; p.z += (rand01() * 2 - 1) * e.shapeSize; break;
    case Shape::Cone: {   // dirección dentro del cono alrededor de d
        const float cosA = std::cos(e.coneAngle), cz = cosA + (1 - cosA) * rand01(), sz = std::sqrt(std::max(0.0f, 1 - cz * cz));
        const float a = rand01() * 6.2831853f;
        // base ortonormal (d, t, b)
        Float3 t = std::abs(d.y) < 0.99f ? Float3{d.z, 0, -d.x} : Float3{1, 0, 0};
        const float tl = std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z); t = {t.x / tl, t.y / tl, t.z / tl};
        Float3 b{d.y * t.z - d.z * t.y, d.z * t.x - d.x * t.z, d.x * t.y - d.y * t.x};
        d = {d.x * cz + (t.x * std::cos(a) + b.x * std::sin(a)) * sz, d.y * cz + (t.y * std::cos(a) + b.y * std::sin(a)) * sz,
             d.z * cz + (t.z * std::cos(a) + b.z * std::sin(a)) * sz};
        break; }
    case Shape::Point: break;
    }
    if (e.shape == Shape::Sphere) d = randDir();   // esfera: expulsión radial aleatoria
    const float speed = e.speedMin + (e.speedMax - e.speedMin) * rand01();
    px_[n_] = p.x; py_[n_] = p.y; pz_[n_] = p.z;
    vx_[n_] = d.x * speed; vy_[n_] = d.y * speed; vz_[n_] = d.z * speed;
    age_[n_] = 0.0f;
    life_[n_] = e.lifeMin + (e.lifeMax - e.lifeMin) * rand01();
    ++n_;
}

void ParticleSystem::kill(std::size_t i) {   // swap-remove: O(1), mantiene todo contiguo
    const std::size_t l = --n_;
    px_[i] = px_[l]; py_[i] = py_[l]; pz_[i] = pz_[l];
    vx_[i] = vx_[l]; vy_[i] = vy_[l]; vz_[i] = vz_[l];
    age_[i] = age_[l]; life_[i] = life_[l];
}

void ParticleSystem::burst(std::size_t count) { for (std::size_t i = 0; i < count; ++i) spawn(); }

void ParticleSystem::update(float dt) {
    time_ += dt;
    if (emitting) {
        spawnAccumulator_ += emitter.spawnRate * dt;
        const std::size_t whole = static_cast<std::size_t>(spawnAccumulator_);
        spawnAccumulator_ -= static_cast<float>(whole);
        burst(whole);
    }
    const ForceConfig& f = forces;
    const float dragFactor = std::max(0.0f, 1.0f - f.drag * dt);
    for (std::size_t i = 0; i < n_;) {
        age_[i] += dt;
        if (age_[i] >= life_[i]) { kill(i); continue; }   // el intercambiado se procesa en esta misma iteración
        float ax = f.gravity.x, ay = f.gravity.y, az = f.gravity.z;
        if (f.curlStrength != 0.0f) {
            const Float3 c = curlNoise(px_[i] * f.curlFrequency + time_ * 0.3f, py_[i] * f.curlFrequency, pz_[i] * f.curlFrequency);
            ax += c.x * f.curlStrength; ay += c.y * f.curlStrength; az += c.z * f.curlStrength;
        }
        if (f.attractorStrength != 0.0f) {
            const float dx = f.attractor.x - px_[i], dy = f.attractor.y - py_[i], dz = f.attractor.z - pz_[i];
            const float d2 = dx * dx + dy * dy + dz * dz + 0.05f, inv = f.attractorStrength / (d2 * std::sqrt(d2));
            ax += dx * inv; ay += dy * inv; az += dz * inv;
        }
        if (f.vortexStrength != 0.0f) {   // fuerza tangencial alrededor del eje: axis x r
            const float rx = px_[i] - f.attractor.x, ry = py_[i] - f.attractor.y, rz = pz_[i] - f.attractor.z;
            ax += (f.vortexAxis.y * rz - f.vortexAxis.z * ry) * f.vortexStrength;
            ay += (f.vortexAxis.z * rx - f.vortexAxis.x * rz) * f.vortexStrength;
            az += (f.vortexAxis.x * ry - f.vortexAxis.y * rx) * f.vortexStrength;
        }
        vx_[i] = (vx_[i] + ax * dt) * dragFactor; vy_[i] = (vy_[i] + ay * dt) * dragFactor; vz_[i] = (vz_[i] + az * dt) * dragFactor;
        px_[i] += vx_[i] * dt; py_[i] += vy_[i] * dt; pz_[i] += vz_[i] * dt;
        if (f.planeEnabled) {
            const float d = px_[i] * f.planeNormal.x + py_[i] * f.planeNormal.y + pz_[i] * f.planeNormal.z - f.planeOffset;
            if (d < 0.0f) {
                px_[i] -= d * f.planeNormal.x; py_[i] -= d * f.planeNormal.y; pz_[i] -= d * f.planeNormal.z;
                const float vn = vx_[i] * f.planeNormal.x + vy_[i] * f.planeNormal.y + vz_[i] * f.planeNormal.z;
                if (vn < 0.0f) { const float k = (1.0f + f.bounce) * vn; vx_[i] -= k * f.planeNormal.x; vy_[i] -= k * f.planeNormal.y; vz_[i] -= k * f.planeNormal.z; }
            }
        }
        if (f.sphereEnabled) {
            float dx = px_[i] - f.sphereCenter.x, dy = py_[i] - f.sphereCenter.y, dz = pz_[i] - f.sphereCenter.z;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d < f.sphereRadius && d > 1e-6f) {
                dx /= d; dy /= d; dz /= d;
                px_[i] = f.sphereCenter.x + dx * f.sphereRadius; py_[i] = f.sphereCenter.y + dy * f.sphereRadius; pz_[i] = f.sphereCenter.z + dz * f.sphereRadius;
                const float vn = vx_[i] * dx + vy_[i] * dy + vz_[i] * dz;
                if (vn < 0.0f) { const float k = (1.0f + f.bounce) * vn; vx_[i] -= k * dx; vy_[i] -= k * dy; vz_[i] -= k * dz; }
            }
        }
        ++i;
    }
}

void ParticleSystem::buildSprites(std::vector<Sprite>& out, const Float3* from) const {
    out.clear();
    order_.resize(n_);
    for (std::size_t i = 0; i < n_; ++i) order_[i] = static_cast<std::uint32_t>(i);
    if (from) {
        keys_.resize(n_);
        for (std::size_t i = 0; i < n_; ++i) {
            const float dx = px_[i] - from->x, dy = py_[i] - from->y, dz = pz_[i] - from->z;
            keys_[i] = dx * dx + dy * dy + dz * dz;
        }
        std::sort(order_.begin(), order_.end(), [&](std::uint32_t a, std::uint32_t b) { return keys_[a] > keys_[b]; });
    }
    const EmitterConfig& e = emitter;
    for (std::uint32_t i : order_) {
        const float t = std::min(1.0f, age_[i] / life_[i]);
        Sprite s;
        s.position = {px_[i], py_[i], pz_[i]};
        s.size = e.sizeStart + (e.sizeEnd - e.sizeStart) * t;
        s.color = {e.colorStart.x + (e.colorEnd.x - e.colorStart.x) * t, e.colorStart.y + (e.colorEnd.y - e.colorStart.y) * t,
                   e.colorStart.z + (e.colorEnd.z - e.colorStart.z) * t, e.colorStart.w + (e.colorEnd.w - e.colorStart.w) * t};
        out.push_back(s);
    }
}

}  // namespace particles
