#pragma once
#include <string>

struct Material {
    std::string name = "default";
    double density = 1000.0;      // kg/m^3 (typical default)
    double restitution = 0.5;     // coefficient of restitution [0..1]
    double friction = 0.5;        // simple friction coefficient

    Material() = default;
    Material(const std::string& n, double dens, double rest, double fr)
        : name(n), density(dens), restitution(rest), friction(fr) {}
};

struct SurfaceMaterial {
    float roughness = 0.8f;
    float metallic = 0.0f;
    float ambientOcclusion = 1.0f;
    float heightScale = 0.035f;
    float opacity = 1.0f;
    float transmission = 0.0f;
    bool alphaMasked = false;
};
