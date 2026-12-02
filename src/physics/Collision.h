#pragma once
#include <cmath>
#include "RigidBody.h"

namespace Collision {

inline bool sphereSphere(const RigidBody& a, const RigidBody& b) {
    double dx = a.pos.x - b.pos.x;
    double dy = a.pos.y - b.pos.y;
    double dz = a.pos.z - b.pos.z;
    double r = a.radius + b.radius;
    return dx*dx + dy*dy + dz*dz < r*r;
}

// Elastic response along the contact normal (full 3D). Previously only the
// x axis was resolved, so spheres colliding along y or z passed through each
// other, and separating bodies were pulled back together.
inline void resolve(RigidBody& a, RigidBody& b) {
    double nx = b.pos.x - a.pos.x;
    double ny = b.pos.y - a.pos.y;
    double nz = b.pos.z - a.pos.z;
    double mag = std::sqrt(nx*nx + ny*ny + nz*nz);
    if (mag < 1e-8) return;

    nx /= mag; ny /= mag; nz /= mag;

    double vn = (a.vel.x - b.vel.x) * nx +
                (a.vel.y - b.vel.y) * ny +
                (a.vel.z - b.vel.z) * nz;
    if (vn <= 0.0) return;  // already separating

    double p = 2.0 * vn / (a.mass + b.mass);
    a.vel.x -= p * b.mass * nx; a.vel.y -= p * b.mass * ny; a.vel.z -= p * b.mass * nz;
    b.vel.x += p * a.mass * nx; b.vel.y += p * a.mass * ny; b.vel.z += p * a.mass * nz;
}

}
