#pragma once
// Layout std430 compartido entre C++ y los compute shaders (shaders/*.comp).
// Mantener sincronizado con particles_update.comp / particles_emit.comp.
#include <cstddef>
#include <cstdint>

namespace particles {

struct alignas(16) GpuParticle {
    float posLife[4];    // xyz posición, w vida total (0 = muerta)
    float velAge[4];     // xyz velocidad, w edad
    float color[4];      // color inicial rgba
    float sizeSeed[4];   // x tamaño inicial, y tamaño final, z semilla, w reservado
};
static_assert(sizeof(GpuParticle) == 64, "GpuParticle debe medir 64 bytes (std430)");
static_assert(offsetof(GpuParticle, posLife) == 0, "Unexpected std430 posLife offset");
static_assert(offsetof(GpuParticle, velAge) == 16, "Unexpected std430 velAge offset");
static_assert(offsetof(GpuParticle, color) == 32, "Unexpected std430 color offset");
static_assert(offsetof(GpuParticle, sizeSeed) == 48, "Unexpected std430 sizeSeed offset");

struct alignas(16) GpuFreeListHeader {
    std::int32_t count;
    std::int32_t pad[3];
};
static_assert(sizeof(GpuFreeListHeader) == 16, "Free-list indices must start at byte 16");
static_assert(offsetof(GpuFreeListHeader, count) == 0, "Unexpected free-list count offset");

struct alignas(16) GpuEmitParams {
    float origin[4];       // xyz origen, w radio de la forma
    float velocity[4];     // xyz dirección base, w velocidad mínima
    float lifeSpeed[4];    // x vida min, y vida max, z velocidad max, w semilla
    float colorStart[4];
    float sizes[4];        // x tamaño inicial, y tamaño final
    std::uint32_t count;   // partículas a emitir en este dispatch
    std::uint32_t shape;   // 0 punto, 1 esfera, 2 cono
    std::uint32_t pad[2];
};
static_assert(sizeof(GpuEmitParams) == 96, "GpuEmitParams debe medir 96 bytes");
static_assert(offsetof(GpuEmitParams, count) == 80, "Unexpected emit count offset");
static_assert(offsetof(GpuEmitParams, shape) == 84, "Unexpected emit shape offset");

struct alignas(16) GpuUpdateParams {
    float gravity[4];      // xyz, w drag
    float attractor[4];    // xyz posición, w fuerza (0 = sin atractor)
    float curl[4];         // x intensidad, y frecuencia, z tiempo
    float plane[4];        // normal xyz, offset w (colisión; normal 0 = desactivada)
    float dt;
    float bounce;
    std::uint32_t maxParticles;
    std::uint32_t pad;
};
static_assert(sizeof(GpuUpdateParams) == 80, "GpuUpdateParams debe medir 80 bytes");
static_assert(offsetof(GpuUpdateParams, dt) == 64, "Unexpected update dt offset");
static_assert(offsetof(GpuUpdateParams, maxParticles) == 72, "Unexpected update capacity offset");

}  // namespace particles
