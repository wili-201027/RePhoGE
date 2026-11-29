#include "RigidBody.h"

void RigidBody::integrate(double dt) {
    pos.addLocal(Vec3(vel.x * dt, vel.y * dt, vel.z * dt));
}

void RigidBody::applyImpulse(const Vec3& imp) {
    vel.x += imp.x / mass;
    vel.y += imp.y / mass;
    vel.z += imp.z / mass;
}
