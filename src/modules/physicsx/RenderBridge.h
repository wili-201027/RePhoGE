#pragma once
// Puente física -> render. Convierte la salida de physicsx (tela XPBD, fragmentos
// de fractura, vehículo raycast) en vértices de mundo con el MISMO diseño que
// VulkanRendererInternal::Vertex (29 floats), listos para añadir al mesh dinámico
// que reconstruye el renderer cada frame (buildDynamicSceneMesh).
// `positionDelta` = posición actual - posición del frame anterior: alimenta los
// motion vectors del TAAU. Sin dependencias de Vulkan; probado en RenderBridgeTests.
#include "modules/physicsx/Cloth.h"
#include "modules/physicsx/Fracture.h"
#include "modules/physicsx/Vehicle.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace physicsx {

struct RenderVertex {                 // == VulkanRendererInternal::Vertex
    float position[3], normal[3], color[3];
    float emissive, alpha;
    float indirectColor[3];
    float roomId;
    float pbrProperties[4];           // roughness, metallic, ao, modo (>1.5 = textura de pared)
    float surfaceEffects[4];
    float textureOrigin[3];
    float positionDelta[3];
};

struct RenderMaterial {
    std::array<float, 3> color{0.7f, 0.7f, 0.75f};
    float roughness = 0.6f, metallic = 0.0f, ao = 1.0f, alpha = 1.0f;
    int room = 0;
    bool wallTexture = false;
};

inline RenderVertex makeVertex(const Vec3& p, const Vec3& n, const Vec3& previous, const RenderMaterial& m) {
    RenderVertex v = {};
    v.position[0] = float(p.x); v.position[1] = float(p.y); v.position[2] = float(p.z);
    v.normal[0] = float(n.x); v.normal[1] = float(n.y); v.normal[2] = float(n.z);
    for (int i = 0; i < 3; ++i) { v.color[i] = m.color[i]; v.indirectColor[i] = 0.0f; }
    v.alpha = m.alpha; v.roomId = float(m.room);
    v.pbrProperties[0] = m.roughness; v.pbrProperties[1] = m.metallic; v.pbrProperties[2] = m.ao;
    v.pbrProperties[3] = m.wallTexture ? 2.0f : 0.0f;
    v.surfaceEffects[1] = 1.0f;
    v.positionDelta[0] = float(p.x - previous.x); v.positionDelta[1] = float(p.y - previous.y);
    v.positionDelta[2] = float(p.z - previous.z);
    return v;
}

inline void pushTriangle(std::vector<RenderVertex>& out, const Vec3& a, const Vec3& b, const Vec3& c,
                         const Vec3& pa, const Vec3& pb, const Vec3& pc, const RenderMaterial& m) {
    const Vec3 n = qmath::normalize(qmath::cross(qmath::sub(b, a), qmath::sub(c, a)), Vec3(0, 1, 0));
    out.push_back(makeVertex(a, n, pa, m));
    out.push_back(makeVertex(b, n, pb, m));
    out.push_back(makeVertex(c, n, pc, m));
}

// Tela: normales suaves por vértice (promedio de las caras vecinas), doble cara.
// `previous` = posiciones del frame anterior (vacío -> sin velocidad).
inline void appendCloth(std::vector<RenderVertex>& out, const Cloth& cloth, const std::vector<Vec3>& previous,
                        const RenderMaterial& material) {
    const std::vector<Vec3>& P = cloth.positions();
    const int w = cloth.width(), h = cloth.height();
    if (w < 2 || h < 2) return;
    const bool hasPrev = previous.size() == P.size();
    std::vector<Vec3> normals(P.size(), Vec3(0, 0, 0));
    for (int y = 0; y + 1 < h; ++y) for (int x = 0; x + 1 < w; ++x) {
        const int i00 = cloth.index(x, y), i10 = cloth.index(x + 1, y), i01 = cloth.index(x, y + 1), i11 = cloth.index(x + 1, y + 1);
        const Vec3 n1 = qmath::cross(qmath::sub(P[i01], P[i00]), qmath::sub(P[i10], P[i00]));
        const Vec3 n2 = qmath::cross(qmath::sub(P[i01], P[i10]), qmath::sub(P[i11], P[i10]));
        for (int i : {i00, i10, i01}) normals[i] = qmath::add(normals[i], n1);
        for (int i : {i10, i01, i11}) normals[i] = qmath::add(normals[i], n2);
    }
    for (Vec3& n : normals) n = qmath::normalize(n, Vec3(0, 1, 0));
    out.reserve(out.size() + std::size_t(w - 1) * (h - 1) * 12);
    auto emit = [&](int i, bool back) {
        const Vec3 n = back ? qmath::scale(normals[i], -1.0) : normals[i];
        out.push_back(makeVertex(P[i], n, hasPrev ? previous[i] : P[i], material));
    };
    for (int y = 0; y + 1 < h; ++y) for (int x = 0; x + 1 < w; ++x) {
        const int a = cloth.index(x, y), b = cloth.index(x + 1, y), c = cloth.index(x, y + 1), d = cloth.index(x + 1, y + 1);
        for (int i : {a, c, b}) emit(i, false);
        for (int i : {b, c, d}) emit(i, false);
        for (int i : {a, b, c}) emit(i, true);      // cara trasera, orden invertido
        for (int i : {b, d, c}) emit(i, true);
    }
}

// Casco convexo (vértices de la celda) -> triángulos con normales planas hacia fuera.
// Cada plano soporte se agrupa y se triangula en abanico ordenando por ángulo.
inline void appendConvexHull(std::vector<RenderVertex>& out, const std::vector<Vec3>& pts, const Vec3& translation,
                             const Vec3& previousTranslation, const RenderMaterial& material) {
    const std::size_t n = pts.size();
    if (n < 4) return;
    Vec3 centroid(0, 0, 0);
    for (const Vec3& p : pts) centroid = qmath::add(centroid, p);
    centroid = qmath::scale(centroid, 1.0 / double(n));
    std::vector<std::vector<std::size_t>> faces;
    std::vector<Vec3> faceNormals;
    for (std::size_t a = 0; a < n; ++a) for (std::size_t b = a + 1; b < n; ++b) for (std::size_t c = b + 1; c < n; ++c) {
        Vec3 nrm = qmath::cross(qmath::sub(pts[b], pts[a]), qmath::sub(pts[c], pts[a]));
        const double len = qmath::length(nrm);
        if (len < 1e-12) continue;
        nrm = qmath::scale(nrm, 1.0 / len);
        const double d = qmath::dot(nrm, pts[a]);
        bool pos = false, neg = false;
        for (std::size_t k = 0; k < n && !(pos && neg); ++k) {
            const double s = qmath::dot(nrm, pts[k]) - d;
            if (s > 1e-6) pos = true; else if (s < -1e-6) neg = true;
        }
        if (pos && neg) continue;                      // no es plano soporte
        if (pos) nrm = qmath::scale(nrm, -1.0);        // orientar hacia fuera
        if (qmath::dot(nrm, qmath::sub(pts[a], centroid)) < 0.0) nrm = qmath::scale(nrm, -1.0);
        bool known = false;
        for (std::size_t f = 0; f < faces.size() && !known; ++f)
            known = qmath::dot(faceNormals[f], nrm) > 1.0 - 1e-6 &&
                    std::abs(qmath::dot(faceNormals[f], qmath::sub(pts[faces[f][0]], pts[a]))) < 1e-6;
        if (known) continue;
        std::vector<std::size_t> on;
        for (std::size_t k = 0; k < n; ++k)
            if (std::abs(qmath::dot(nrm, qmath::sub(pts[k], pts[a]))) < 1e-6) on.push_back(k);
        if (on.size() < 3) continue;
        faces.push_back(on); faceNormals.push_back(nrm);
    }
    const Vec3 delta = qmath::sub(translation, previousTranslation);
    for (std::size_t f = 0; f < faces.size(); ++f) {
        std::vector<std::size_t> idx = faces[f];
        Vec3 fc(0, 0, 0);
        for (std::size_t i : idx) fc = qmath::add(fc, pts[i]);
        fc = qmath::scale(fc, 1.0 / double(idx.size()));
        const Vec3 nrm = faceNormals[f];
        const Vec3 u = qmath::normalize(qmath::sub(pts[idx[0]], fc), Vec3(1, 0, 0));
        const Vec3 v = qmath::cross(nrm, u);
        std::sort(idx.begin(), idx.end(), [&](std::size_t p, std::size_t q) {
            const Vec3 dp = qmath::sub(pts[p], fc), dq = qmath::sub(pts[q], fc);
            return std::atan2(qmath::dot(dp, v), qmath::dot(dp, u)) < std::atan2(qmath::dot(dq, v), qmath::dot(dq, u));
        });
        for (std::size_t i = 1; i + 1 < idx.size(); ++i) {
            const Vec3 a = qmath::add(pts[idx[0]], translation), b = qmath::add(pts[idx[i]], translation),
                       c = qmath::add(pts[idx[i + 1]], translation);
            out.push_back(makeVertex(a, nrm, qmath::sub(a, delta), material));
            out.push_back(makeVertex(b, nrm, qmath::sub(b, delta), material));
            out.push_back(makeVertex(c, nrm, qmath::sub(c, delta), material));
        }
    }
}

// Caja orientada (12 triángulos). `previousCenter/Rotation` -> velocidad exacta por vértice.
inline void appendOrientedBox(std::vector<RenderVertex>& out, const Vec3& center, const Quat& rotation, const Vec3& half,
                              const Vec3& previousCenter, const Quat& previousRotation, const RenderMaterial& material) {
    static const int sx[8] = {-1, 1, 1, -1, -1, 1, 1, -1}, sy[8] = {-1, -1, 1, 1, -1, -1, 1, 1},
                     sz[8] = {-1, -1, -1, -1, 1, 1, 1, 1};
    static const int faces[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 4, 7, 3}, {1, 2, 6, 5}, {3, 7, 6, 2}, {0, 1, 5, 4}};
    Vec3 cur[8], prev[8];
    for (int i = 0; i < 8; ++i) {
        const Vec3 l(sx[i] * half.x, sy[i] * half.y, sz[i] * half.z);
        cur[i] = qmath::add(center, rotation.rotate(l));
        prev[i] = qmath::add(previousCenter, previousRotation.rotate(l));
    }
    for (const auto& f : faces) {
        pushTriangle(out, cur[f[0]], cur[f[1]], cur[f[2]], prev[f[0]], prev[f[1]], prev[f[2]], material);
        pushTriangle(out, cur[f[0]], cur[f[2]], cur[f[3]], prev[f[0]], prev[f[2]], prev[f[3]], material);
    }
}

struct VehicleSnapshot { Vec3 position; Quat orientation; };

// Chasis + 4 ruedas (cajas planas que giran con la dirección y siguen la suspensión).
inline void appendVehicle(std::vector<RenderVertex>& out, const RaycastVehicle& car, const VehicleSnapshot& previous,
                          const RenderMaterial& bodyMaterial, const RenderMaterial& wheelMaterial) {
    appendOrientedBox(out, car.position, car.orientation, car.halfExtents, previous.position, previous.orientation,
                      bodyMaterial);
    for (const VehicleWheel& w : car.wheels) {
        const double drop = std::max(0.0, w.suspensionRest - w.compression);
        const Vec3 local(w.anchor.x, w.anchor.y - drop, w.anchor.z);
        const Quat steer = Quat::fromAxisAngle(Vec3(0, 1, 0), -w.steerAngle);
        const Quat rot = car.orientation * steer;
        const Vec3 half(0.12, w.radius, w.radius);
        const Vec3 prevLocal = local;
        appendOrientedBox(out, qmath::add(car.position, car.orientation.rotate(local)), rot, half,
                          qmath::add(previous.position, previous.orientation.rotate(prevLocal)),
                          previous.orientation * steer, wheelMaterial);
    }
}

}  // namespace physicsx