#pragma once
#include "Vec3.h"
#include "Material.h"
#include "math/Quat.h"
#include <cmath>

struct RigidBody {
    Vec3 pos;
    Vec3 vel;
    Quat orientation;          // unit quaternion, world space
    Vec3 angularVelocity;      // rad/s, world space
    double mass = 1.0;
    double radius = 0.3;
    Material material;

    void integrate(double dt);
    void applyImpulse(const Vec3& imp);

    // A non-positive or non-finite mass represents an immovable body.
    // Keeping this rule here prevents the collision and integration paths
    // from disagreeing about which bodies are static.
    double inverseMass() const {
        if (!std::isfinite(mass) || mass <= 0.0) return 0.0;
        const double value = 1.0 / mass;
        return std::isfinite(value) ? value : 0.0;
    }
    bool isDynamic() const { return inverseMass() > 0.0; }

    // Helper: set material and update mass from material density (sphere volume)
    void setMaterial(const Material& m) {
        material = m;
        constexpr double pi = 3.14159265358979323846;
        const double safeRadius = std::isfinite(radius) ? std::abs(radius) : 0.0;
        const double volume = (4.0 / 3.0) * pi * safeRadius * safeRadius * safeRadius;
        const double calculatedMass = material.density * volume;
        mass = std::isfinite(calculatedMass) && calculatedMass > 0.0
            ? calculatedMass : 1.0;
    }
};
