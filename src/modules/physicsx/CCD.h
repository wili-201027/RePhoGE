#pragma once
// Detección continua de colisiones (CCD): barridos esfera-esfera/plano/AABB con
// tiempo de impacto analítico, y un paso que evita el tunneling.
#include "math/Quat.h"
#include "physics/RigidBody.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace physicsx {

struct SweepHit {
    bool hit = false;
    double t = 1.0;  // fracción del desplazamiento [0,1]
    Vec3 normal{0.0, 1.0, 0.0};
};

// Esfera (p0, radio r) con desplazamiento d contra esfera estática (c, rc).
inline SweepHit sweepSphereSphere(const Vec3& p0, const Vec3& d, double r, const Vec3& c, double rc) {
    SweepHit out;
    const Vec3 m = qmath::sub(p0, c);
    const double R = r + rc;
    const double a = qmath::dot(d, d);
    const double cc = qmath::dot(m, m) - R * R;
    if (cc <= 0.0) { out = {true, 0.0, qmath::normalize(m)}; return out; }  // ya solapan
    if (a < 1e-18) return out;
    const double b = qmath::dot(m, d);
    if (b >= 0.0) return out;  // se aleja
    const double disc = b * b - a * cc;
    if (disc < 0.0) return out;
    const double t = (-b - std::sqrt(disc)) / a;
    if (t < 0.0 || t > 1.0) return out;
    const Vec3 hitPos = qmath::add(p0, qmath::scale(d, t));
    return {true, t, qmath::normalize(qmath::sub(hitPos, c))};
}

// Plano n·x = offset (n unitaria, cara frontal hacia +n).
inline SweepHit sweepSpherePlane(const Vec3& p0, const Vec3& d, double r, const Vec3& n, double offset) {
    SweepHit out;
    const double d0 = qmath::dot(n, p0) - offset;
    const double dn = qmath::dot(n, d);
    if (d0 < r) { if (d0 > -r) out = {true, 0.0, n}; return out; }
    if (dn >= 0.0) return out;
    const double t = (d0 - r) / -dn;
    if (t <= 1.0) out = {true, std::max(t, 0.0), n};
    return out;
}

// AABB estática (expandida por r: conservador en las esquinas).
inline SweepHit sweepSphereAabb(const Vec3& p0, const Vec3& d, double r, const Vec3& mn, const Vec3& mx) {
    SweepHit out;
    const double o[3] = {p0.x, p0.y, p0.z}, v[3] = {d.x, d.y, d.z};
    const double lo[3] = {mn.x - r, mn.y - r, mn.z - r}, hi[3] = {mx.x + r, mx.y + r, mx.z + r};
    double tEnter = 0.0, tExit = 1.0;
    int axis = -1; double sign = 0.0;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(v[i]) < 1e-15) {
            if (o[i] < lo[i] || o[i] > hi[i]) return out;
            continue;
        }
        double t1 = (lo[i] - o[i]) / v[i], t2 = (hi[i] - o[i]) / v[i];
        double s = -1.0;  // entra por la cara baja => normal -axis
        if (t1 > t2) { std::swap(t1, t2); s = 1.0; }
        if (t1 > tEnter) { tEnter = t1; axis = i; sign = s; }
        tExit = std::min(tExit, t2);
        if (tEnter > tExit) return out;
    }
    out.hit = true; out.t = tEnter;
    if (axis < 0) { out.normal = Vec3(0, 1, 0); return out; }  // empieza dentro
    double nrm[3] = {0, 0, 0}; nrm[axis] = sign;
    out.normal = Vec3(nrm[0], nrm[1], nrm[2]);
    return out;
}

struct StaticBox { Vec3 min, max; };
struct StaticPlane { Vec3 normal{0, 1, 0}; double offset = 0.0; };
struct StaticSphere { Vec3 center; double radius = 1.0; };

struct CcdWorld {
    std::vector<StaticBox> boxes;
    std::vector<StaticPlane> planes;
    std::vector<StaticSphere> spheres;
    double restitution = 0.3;
    int maxIterations = 4;
    int lastHitCount = 0;
};

// Avanza el cuerpo dt segundos sin atravesar la geometría estática: avanza
// hasta el primer impacto, refleja la velocidad con restitución y repite con el
// tiempo restante. También integra la orientación.
inline void stepWithCCD(RigidBody& body, CcdWorld& world, double dt) {
    world.lastHitCount = 0;
    double remaining = dt;
    constexpr double skin = 1e-4;
    for (int it = 0; it < world.maxIterations && remaining > 1e-12; ++it) {
        const Vec3 disp = qmath::scale(body.vel, remaining);
        SweepHit best;
        best.t = std::numeric_limits<double>::max();
        auto consider = [&](const SweepHit& h) { if (h.hit && h.t < best.t) best = h; };
        for (const StaticBox& b : world.boxes) consider(sweepSphereAabb(body.pos, disp, body.radius, b.min, b.max));
        for (const StaticPlane& p : world.planes) consider(sweepSpherePlane(body.pos, disp, body.radius, p.normal, p.offset));
        for (const StaticSphere& s : world.spheres) consider(sweepSphereSphere(body.pos, disp, body.radius, s.center, s.radius));
        if (best.t > 1.0) {
            body.integrate(remaining);
            return;
        }
        ++world.lastHitCount;
        const double t = std::max(0.0, best.t);
        const Vec3 advance = qmath::scale(disp, t);
        body.pos = qmath::add(body.pos, advance);
        body.pos = qmath::add(body.pos, qmath::scale(best.normal, skin));  // separa un poco
        const double vn = qmath::dot(body.vel, best.normal);
        if (vn < 0.0)
            body.vel = qmath::sub(body.vel, qmath::scale(best.normal, (1.0 + world.restitution) * vn));
        remaining *= (1.0 - t);
    }
}

}  // namespace physicsx
