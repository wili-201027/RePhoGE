#include "RigidBody.h"

void RigidBody::integrate(double dt) {
    pos.addLocal(Vec3(vel.x * dt, vel.y * dt, vel.z * dt));
    // q' = exp(w*dt) * q  (exact for constant angular velocity, always unit).
    orientation = (Quat::expMap(Vec3(
        angularVelocity.x * dt, angularVelocity.y * dt,
        angularVelocity.z * dt)) * orientation).normalized();
}

void RigidBody::applyImpulse(const Vec3& imp) {
    if (mass <= 0.0) return;  // BUGFIX: mass<=0 means static in PhysicsEngine::step; dividing produced inf/NaN.
    vel.x += imp.x / mass;
    vel.y += imp.y / mass;
    vel.z += imp.z / mass;
}
