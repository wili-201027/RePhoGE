#pragma once
// Referencia CPU del Parallax Occlusion Mapping de render.frag
// (parallaxOcclusionUv). Mantener ambas implementaciones sincronizadas:
// los tests (ParallaxMathTests) validan esta versión y el shader la espeja.
//
// Convención: el heightfield h in [0,1] (canal alfa de wallNormalMap) describe un
// relieve de profundidad total `reliefDepth` (metros) centrado en el polígono:
// h = 0.5 coincide con el plano del polígono, h = 1 queda reliefDepth/2 por encima.
// La UV es la proyección planar de render.frag (wallTextureCoordinates).
#include <algorithm>
#include <cmath>
#include <functional>

namespace parallax {

struct V3 { float x, y, z; };
struct V2 { float x, y; };

constexpr float kWallUvScale = 0.45f;
constexpr int kMinLayers = 8;
constexpr int kMaxLayers = 40;

inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Idéntica a wallTextureCoordinates() del shader (lineal en la posición).
inline V2 wallUv(V3 p, V3 n) {
    const float ax = std::fabs(n.x), ay = std::fabs(n.y), az = std::fabs(n.z);
    if (ax >= ay && ax >= az) return {p.z * kWallUvScale, p.y * kWallUvScale};
    if (ay >= az) return {p.x * kWallUvScale, p.z * kWallUvScale};
    return {p.x * kWallUvScale, p.y * kWallUvScale};
}

// Desplazamiento UV por metro de altura sobre el polígono, a lo largo del rayo de visión.
inline V2 uvPerHeight(V3 normal, V3 view) {
    const float nv = std::max(dot(normal, view), 0.12f);
    return wallUv(view * (1.0f / nv) - normal, normal);
}

using HeightFn = std::function<float(V2)>;

// Devuelve la UV donde el rayo de visión corta el heightfield.
inline V2 occlusionUv(V2 uv, V3 normal, V3 view, float reliefDepth, const HeightFn& height) {
    const float nv = dot(normal, view);
    if (nv <= 0.0f || reliefDepth <= 0.0f) return uv;
    const V2 g = uvPerHeight(normal, view);
    const float layers = static_cast<float>(kMaxLayers) +
        (static_cast<float>(kMinLayers) - static_cast<float>(kMaxLayers)) * std::min(std::max(nv, 0.0f), 1.0f);
    const float layerDepth = 1.0f / layers;
    const V2 layerUv = {-g.x * reliefDepth * layerDepth, -g.y * reliefDepth * layerDepth};
    V2 current = {uv.x + g.x * reliefDepth * 0.5f, uv.y + g.y * reliefDepth * 0.5f};
    float rayDepth = 0.0f;
    float surfaceDepth = 1.0f - height(current);
    V2 previous = current;
    float previousRay = 0.0f, previousSurface = surfaceDepth;
    for (int i = 0; i < kMaxLayers; ++i) {
        if (static_cast<float>(i) >= layers || rayDepth >= surfaceDepth) break;
        previous = current; previousRay = rayDepth; previousSurface = surfaceDepth;
        rayDepth += layerDepth;
        current = {current.x + layerUv.x, current.y + layerUv.y};
        surfaceDepth = 1.0f - height(current);
    }
    const float before = previousSurface - previousRay;
    const float after = surfaceDepth - rayDepth;
    const float denom = before - after;
    const float w = denom > 1e-5f ? std::min(std::max(before / denom, 0.0f), 1.0f) : 1.0f;
    return {previous.x + (current.x - previous.x) * w, previous.y + (current.y - previous.y) * w};
}

}  // namespace parallax
