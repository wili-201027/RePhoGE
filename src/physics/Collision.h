#pragma once
#include <algorithm>
#include <cmath>
#include "RigidBody.h"

namespace Collision {
namespace detail {
inline bool finiteVec3(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

inline double clampCoefficient(double value) {
    return std::isfinite(value) ? std::max(0.0, value) : 0.0;
}

inline double clampRestitution(double value) {
    return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0;
}
} // namespace detail

inline bool sphereSphere(const RigidBody& a, const RigidBody& b) {
    if (!detail::finiteVec3(a.pos) || !detail::finiteVec3(b.pos) ||
        !std::isfinite(a.radius) || !std::isfinite(b.radius)) {
        return false;
    }

    const double radiusSum = std::abs(a.radius) + std::abs(b.radius);
    if (!std::isfinite(radiusSum)) return false;
    const double dx = a.pos.x - b.pos.x;
    const double dy = a.pos.y - b.pos.y;
    const double dz = a.pos.z - b.pos.z;
    const double distance = std::hypot(dx, std::hypot(dy, dz));
    return std::isfinite(distance) && distance <= radiusSum;
}

// Resolve a spherical contact in one place for both the standalone collision
// API and PhysicsEngine. Static bodies have inverse mass zero and are never
// moved or assigned velocity. Friction is a Coulomb-limited tangential impulse.
inline void resolve(RigidBody& a, RigidBody& b) {
    if (!detail::finiteVec3(a.pos) || !detail::finiteVec3(b.pos) ||
        !detail::finiteVec3(a.vel) || !detail::finiteVec3(b.vel) ||
        !std::isfinite(a.radius) || !std::isfinite(b.radius)) {
        return;
    }

    const double invMassA = a.inverseMass();
    const double invMassB = b.inverseMass();
    const double inverseMassSum = invMassA + invMassB;
    if (!std::isfinite(inverseMassSum) || inverseMassSum <= 0.0) return;

    double nx = b.pos.x - a.pos.x;
    double ny = b.pos.y - a.pos.y;
    double nz = b.pos.z - a.pos.z;
    const double distance = std::hypot(nx, std::hypot(ny, nz));
    if (!std::isfinite(distance)) return;
    if (distance < 1e-8) {
        // Deterministic fallback for coincident centres; do not fake a distance.
        nx = 1.0;
        ny = 0.0;
        nz = 0.0;
    } else {
        nx /= distance;
        ny /= distance;
        nz /= distance;
    }

    const auto dot = [](const Vec3& lhs, const Vec3& rhs) {
        return lhs.x * rhs.x + lhs.y * rhs.y + lhs.z * rhs.z;
    };
    const Vec3 normal(nx, ny, nz);
    Vec3 relativeVelocity(
        b.vel.x - a.vel.x,
        b.vel.y - a.vel.y,
        b.vel.z - a.vel.z);
    const double normalVelocity = dot(relativeVelocity, normal);
    double normalImpulseMagnitude = 0.0;

    if (normalVelocity < 0.0) {
        const double restitutionA = detail::clampRestitution(a.material.restitution);
        const double restitutionB = detail::clampRestitution(b.material.restitution);
        const double restitution = std::min(restitutionA, restitutionB);
        normalImpulseMagnitude =
            -(1.0 + restitution) * normalVelocity / inverseMassSum;
        if (std::isfinite(normalImpulseMagnitude) && normalImpulseMagnitude > 0.0) {
            const Vec3 impulse(
                normal.x * normalImpulseMagnitude,
                normal.y * normalImpulseMagnitude,
                normal.z * normalImpulseMagnitude);
            a.applyImpulse(Vec3(-impulse.x, -impulse.y, -impulse.z));
            b.applyImpulse(impulse);

            // Recompute the relative velocity after the normal impulse.
            relativeVelocity = Vec3(
                b.vel.x - a.vel.x,
                b.vel.y - a.vel.y,
                b.vel.z - a.vel.z);
            const double tangentAlongNormal = dot(relativeVelocity, normal);
            Vec3 tangent(
                relativeVelocity.x - normal.x * tangentAlongNormal,
                relativeVelocity.y - normal.y * tangentAlongNormal,
                relativeVelocity.z - normal.z * tangentAlongNormal);
            const double tangentLength = std::hypot(
                tangent.x, std::hypot(tangent.y, tangent.z));

            if (std::isfinite(tangentLength) && tangentLength > 1e-8) {
                tangent.x /= tangentLength;
                tangent.y /= tangentLength;
                tangent.z /= tangentLength;
                double tangentImpulseMagnitude = -dot(relativeVelocity, tangent) /
                    inverseMassSum;
                const double frictionA = detail::clampCoefficient(a.material.friction);
                const double frictionB = detail::clampCoefficient(b.material.friction);
                const double friction = std::sqrt(frictionA) * std::sqrt(frictionB);
                const double maxFrictionImpulse = normalImpulseMagnitude * friction;
                tangentImpulseMagnitude = std::clamp(
                    tangentImpulseMagnitude,
                    -maxFrictionImpulse,
                    maxFrictionImpulse);
                if (std::isfinite(tangentImpulseMagnitude)) {
                    const Vec3 frictionImpulse(
                        tangent.x * tangentImpulseMagnitude,
                        tangent.y * tangentImpulseMagnitude,
                        tangent.z * tangentImpulseMagnitude);
                    a.applyImpulse(Vec3(
                        -frictionImpulse.x, -frictionImpulse.y, -frictionImpulse.z));
                    b.applyImpulse(frictionImpulse);
                }
            }
        }
    }

    // Baumgarte-style correction with a small slop to avoid jitter at contact.
    const double radiusSum = std::abs(a.radius) + std::abs(b.radius);
    if (!std::isfinite(radiusSum)) return;
    constexpr double penetrationSlop = 0.001;
    constexpr double correctionPercent = 0.2;
    const double penetration = std::max(0.0, radiusSum - distance - penetrationSlop);
    const double correction = penetration / inverseMassSum * correctionPercent;
    if (!std::isfinite(correction) || correction <= 0.0) return;

    if (invMassA > 0.0) {
        a.pos.x -= nx * correction * invMassA;
        a.pos.y -= ny * correction * invMassA;
        a.pos.z -= nz * correction * invMassA;
    }
    if (invMassB > 0.0) {
        b.pos.x += nx * correction * invMassB;
        b.pos.y += ny * correction * invMassB;
        b.pos.z += nz * correction * invMassB;
    }
}

} // namespace Collision
