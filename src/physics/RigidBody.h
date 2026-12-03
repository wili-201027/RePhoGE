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

    // Helper: set material and update mass from material density (sphere volume)
    void setMaterial(const Material& m) {
        material = m;
        constexpr double pi = 3.14159265358979323846;
        double volume = (4.0 / 3.0) * pi * radius * radius * radius;
        mass = material.density * volume;
        if (mass <= 0) mass = 1.0;
    }
};
