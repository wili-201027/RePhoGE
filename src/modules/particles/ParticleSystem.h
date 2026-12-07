#pragma once
// Sistema de partículas de referencia en CPU (SoA contiguo, swap-remove, sin
// asignaciones por frame tras reserve) con la misma física que los compute
// shaders de GPU (particles_update.comp).
#include <algorithm>
#include <cstdint>
#include <vector>

namespace particles {

struct Float3 { float x = 0, y = 0, z = 0; };
struct Float4 { float x = 0, y = 0, z = 0, w = 1; };

enum class Shape { Point, Sphere, Cone, Box };

struct EmitterConfig {
    Shape shape = Shape::Point;
    Float3 position;
    float shapeSize = 0.5f;          // radio (esfera/cono) o semilado (caja)
    Float3 direction{0, 1, 0};
    float coneAngle = 0.4f;          // rad, semiángulo del cono
    float spawnRate = 50.0f;         // partículas/s
    float lifeMin = 1.0f, lifeMax = 2.0f;
    float speedMin = 1.0f, speedMax = 3.0f;
    float sizeStart = 0.1f, sizeEnd = 0.02f;
    Float4 colorStart{1, 0.8f, 0.3f, 1}, colorEnd{0.8f, 0.1f, 0.0f, 0};
};

struct ForceConfig {
    Float3 gravity{0, -9.81f, 0};
    float drag = 0.2f;
    float curlStrength = 0.0f, curlFrequency = 1.0f;
    Float3 attractor; float attractorStrength = 0.0f;
    Float3 vortexAxis{0, 1, 0}; float vortexStrength = 0.0f;
    bool planeEnabled = false; Float3 planeNormal{0, 1, 0}; float planeOffset = 0.0f;
    bool sphereEnabled = false; Float3 sphereCenter; float sphereRadius = 1.0f;
    float bounce = 0.5f;
};

struct Sprite { Float3 position; float size; Float4 color; };

class ParticleSystem {
public:
    explicit ParticleSystem(std::size_t maxParticles = 10000, std::uint32_t seed = 1);
    EmitterConfig emitter;
    ForceConfig forces;
    bool emitting = true;

    void burst(std::size_t count);
    void update(float dt);
    std::size_t count() const { return n_; }
    std::size_t capacity() const { return cap_; }
    // Rellena `out` (sin realocar si ya tiene capacidad) con las partículas vivas.
    // sortFrom: si no es nulo, las ordena de lejos a cerca respecto a esa posición (para alpha blending).
    void buildSprites(std::vector<Sprite>& out, const Float3* sortFrom = nullptr) const;
    // Acceso de solo lectura (tests / depuración)
    Float3 position(std::size_t i) const { return {px_[i], py_[i], pz_[i]}; }
    Float3 velocity(std::size_t i) const { return {vx_[i], vy_[i], vz_[i]}; }
    float age(std::size_t i) const { return age_[i]; }

private:
    float rand01();
    void spawn();
    void kill(std::size_t i);
    std::size_t cap_, n_ = 0;
    std::vector<float> px_, py_, pz_, vx_, vy_, vz_, age_, life_;
    float spawnAccumulator_ = 0.0f, time_ = 0.0f;
    std::uint32_t state_;
    mutable std::vector<std::uint32_t> order_;
    mutable std::vector<float> keys_;
};

// Curl noise 3D (divergencia nula) por diferencias finitas de un potencial de ruido de valor.
Float3 curlNoise(float x, float y, float z);

}  // namespace particles
