#include "RigidBody.h"

namespace {
bool finiteVec3(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}
}

void RigidBody::integrate(double dt) {
    if (!isDynamic() || !std::isfinite(dt) || dt <= 0.0 ||
        !finiteVec3(pos) || !finiteVec3(vel)) {
        return;
    }

    const Vec3 displacement(vel.x * dt, vel.y * dt, vel.z * dt);
    const Vec3 nextPosition(
        pos.x + displacement.x,
        pos.y + displacement.y,
        pos.z + displacement.z);
    if (!finiteVec3(displacement) || !finiteVec3(nextPosition)) return;
    pos = nextPosition;

    // q' = exp(w*dt) * q (exact for constant angular velocity).
    if (finiteVec3(angularVelocity)) {
        const Vec3 rotation(
            angularVelocity.x * dt,
            angularVelocity.y * dt,
            angularVelocity.z * dt);
        if (finiteVec3(rotation)) {
            orientation = (Quat::expMap(rotation) * orientation).normalized();
        }
    }
}

void RigidBody::applyImpulse(const Vec3& impulse) {
    const double invMass = inverseMass();
    if (invMass <= 0.0 || !finiteVec3(impulse) || !finiteVec3(vel)) return;

    const Vec3 velocityDelta(
        impulse.x * invMass,
        impulse.y * invMass,
        impulse.z * invMass);
    const Vec3 nextVelocity(
        vel.x + velocityDelta.x,
        vel.y + velocityDelta.y,
        vel.z + velocityDelta.z);
    if (!finiteVec3(velocityDelta) || !finiteVec3(nextVelocity)) return;
    vel = nextVelocity;
}
