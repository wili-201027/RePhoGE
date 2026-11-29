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

inline void resolve(RigidBody& a, RigidBody& b) {
    double nx = b.pos.x - a.pos.x;
    double mag = std::sqrt(nx*nx);
    if (mag < 1e-8) return;

    nx /= mag;

    double va = a.vel.x;
    double vb = b.vel.x;

    double p = (2 * (va - vb) / (a.mass + b.mass));

    a.vel.x = va - p * b.mass * nx;
    b.vel.x = vb + p * a.mass * nx;
}

}
