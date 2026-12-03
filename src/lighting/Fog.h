#pragma once

#include "lighting/Light.h"

#include <array>
#include <cmath>
#include <memory>
#include <string>

namespace lighting {

// Different ways the fog "thickens". The light that reaches a surface and the
// light scattered towards the eye both depend on this (see render.frag).
enum class FogDensityType : int {
    None = 0,
    Exponential = 1,         // homogeneous medium, T = exp(-d*s)
    ExponentialSquared = 2,  // classic fog that builds up with distance, T = exp(-(d*s)^2)
    Linear = 3,              // clear until `start`, ramps to `density` at `end`
    Height = 4,              // exponentially thinner with altitude (ground fog)
    Layer = 5                // soft slab centred on `baseHeight` with half-thickness `thickness`
};

inline const char* fogTypeName(FogDensityType t) {
    switch (t) {
    case FogDensityType::None: return "None";
    case FogDensityType::Exponential: return "Exponential";
    case FogDensityType::ExponentialSquared: return "ExponentialSquared";
    case FogDensityType::Linear: return "Linear";
    case FogDensityType::Height: return "Height";
    case FogDensityType::Layer: return "Layer";
    }
    return "None";
}

// 48-byte block uploaded per room (std140 friendly: three vec4).
struct FogGpuData {
    float params0[4] = {0, 0, 0, 0};  // type, density, heightFalloff, baseHeight
    float params1[4] = {0, 0, 0, 0};  // start, endOrThickness, anisotropy, absorption
    float albedo[4] = {1, 1, 1, 1};   // scattering albedo rgb, ambientScatter
};
static_assert(sizeof(FogGpuData) == 48, "FogGpuData must stay std140 compatible");

class FogVolume : public Reflectable {
public:
    std::string name = "Fog";
    bool enabled = true;
    int room = 0;                       // renderer room the fog fills
    FogDensityType type = FogDensityType::Exponential;
    double density = 0.05;              // 1/units
    double heightFalloff = 0.35;        // Height
    double baseHeight = 0.0;            // Height / Layer centre
    double start = 2.0, end = 30.0;     // Linear
    double thickness = 1.5;             // Layer half thickness
    Vec3 albedo{0.62, 0.74, 0.82};      // tint of scattered light (NOT a light source)
    double absorption = 0.0;            // 0 = pure scattering, 1 = grey smoke
    double anisotropy = 0.35;           // Henyey-Greenstein g in (-1,1)
    double ambientScatter = 1.0;        // how much sky ambient is scattered

    const char* className() const override { return "FogVolume"; }

    // Density seen along the camera ray at point p, `cameraDistance` from the eye.
    double viewDensity(const Vec3& p, double cameraDistance) const {
        if (!enabled) return 0.0;
        switch (type) {
        case FogDensityType::None: return 0.0;
        case FogDensityType::Exponential: return density;
        case FogDensityType::ExponentialSquared: return 2.0 * density * density * cameraDistance;
        case FogDensityType::Linear:
            return density * std::max(0.0, std::min(1.0,
                (cameraDistance - start) / std::max(end - start, 1e-3)));
        case FogDensityType::Height:
        case FogDensityType::Layer: return mediumDensity(p);
        }
        return 0.0;
    }
    // Density of the medium itself (used for light paths, independent of the eye).
    double mediumDensity(const Vec3& p) const {
        if (!enabled) return 0.0;
        switch (type) {
        case FogDensityType::None: return 0.0;
        case FogDensityType::Exponential:
        case FogDensityType::ExponentialSquared: return density;
        case FogDensityType::Linear: return density * 0.5;
        case FogDensityType::Height:
            return density * std::exp(-heightFalloff * std::max(p.y - baseHeight, 0.0));
        case FogDensityType::Layer:
            return density * (1.0 - smoothstep(0.0, 1.0,
                std::abs(p.y - baseHeight) / std::max(thickness, 1e-3)));
        }
        return 0.0;
    }
    Vec3 extinctionTint() const {
        const auto channel = [&](double a) {
            return std::max(0.02, a + absorption * (1.0 - a));
        };
        return Vec3(channel(albedo.x), channel(albedo.y), channel(albedo.z));
    }

    // Optical depth along the camera ray a->b (a = eye).
    double viewOpticalDepth(const Vec3& a, const Vec3& b, int steps = 32) const {
        const Vec3 ab = qmath::sub(b, a);
        const double len = qmath::length(ab);
        if (len < 1e-9) return 0.0;
        double tau = 0.0;
        for (int i = 0; i < steps; ++i) {
            const double s = (i + 0.5) / steps * len;
            tau += viewDensity(qmath::add(a, qmath::scale(ab, (i + 0.5) / steps)), s) * len / steps;
        }
        return tau;
    }
    // Optical depth along a light path.
    double lightOpticalDepth(const Vec3& a, const Vec3& b, int steps = 8) const {
        const Vec3 ab = qmath::sub(b, a);
        const double len = qmath::length(ab);
        double tau = 0.0;
        for (int i = 0; i < steps; ++i) {
            tau += mediumDensity(qmath::add(a, qmath::scale(ab, (i + 0.5) / steps))) * len / steps;
        }
        return tau;
    }
    Vec3 transmittance(double opticalDepth) const {
        const Vec3 e = extinctionTint();
        return Vec3(std::exp(-opticalDepth * e.x), std::exp(-opticalDepth * e.y),
                    std::exp(-opticalDepth * e.z));
    }
    // Scalar (luminance-ish) factor by which fog dims a light travelling a->b.
    double lightTransmittance(const Vec3& a, const Vec3& b) const {
        const Vec3 t = transmittance(lightOpticalDepth(a, b));
        return 0.2126 * t.x + 0.7152 * t.y + 0.0722 * t.z;
    }

    FogGpuData toGpu() const {
        FogGpuData g;
        const bool active = enabled && type != FogDensityType::None;
        g.params0[0] = active ? float(static_cast<int>(type)) : 0.0f;
        g.params0[1] = float(density);
        g.params0[2] = float(heightFalloff);
        g.params0[3] = float(baseHeight);
        g.params1[0] = float(start);
        g.params1[1] = float(type == FogDensityType::Layer ? thickness : end);
        g.params1[2] = float(std::max(-0.95, std::min(0.95, anisotropy)));
        g.params1[3] = float(std::max(0.0, std::min(1.0, absorption)));
        g.albedo[0] = float(albedo.x); g.albedo[1] = float(albedo.y);
        g.albedo[2] = float(albedo.z); g.albedo[3] = float(ambientScatter);
        return g;
    }

    static FogVolume preset(FogDensityType t, int room = 0) {
        FogVolume f;
        f.type = t; f.room = room; f.name = std::string("Fog_") + fogTypeName(t);
        switch (t) {
        case FogDensityType::Exponential: f.density = 0.18; break;
        case FogDensityType::ExponentialSquared: f.density = 0.12; break;
        case FogDensityType::Linear: f.density = 0.9; f.start = 1.0; f.end = 14.0; break;
        case FogDensityType::Height: f.density = 0.5; f.heightFalloff = 1.1; f.baseHeight = 0.2; break;
        case FogDensityType::Layer: f.density = 0.7; f.baseHeight = 1.0; f.thickness = 1.0; break;
        case FogDensityType::None: f.density = 0.0; break;
        }
        return f;
    }

    void collectProperties(std::vector<Property>& out) override {
        using namespace reflect;
        out.push_back(identityProp("name", &name, "Fog"));
        out.push_back(boolProp("enabled", &enabled, "Fog"));
        out.push_back(intProp("room", &room, 0, 63, "Fog"));
        out.push_back(enumProp("type",
            {"None", "Exponential", "ExponentialSquared", "Linear", "Height", "Layer"},
            [this] { return static_cast<int>(type); },
            [this](int i) { type = static_cast<FogDensityType>(i); }, "Fog"));
        out.push_back(floatProp("density", &density, 0.0, 10.0, "Density"));
        out.push_back(floatProp("heightFalloff", &heightFalloff, 0.0, 10.0, "Density"));
        out.push_back(floatProp("baseHeight", &baseHeight, -1000.0, 1000.0, "Density"));
        out.push_back(floatProp("start", &start, 0.0, 10000.0, "Density"));
        out.push_back(floatProp("end", &end, 0.01, 10000.0, "Density"));
        out.push_back(floatProp("thickness", &thickness, 0.001, 1000.0, "Density"));
        out.push_back(colorProp("albedo", &albedo, "Scattering"));
        out.push_back(floatProp("absorption", &absorption, 0.0, 1.0, "Scattering"));
        out.push_back(floatProp("anisotropy", &anisotropy, -0.95, 0.95, "Scattering"));
        out.push_back(floatProp("ambientScatter", &ambientScatter, 0.0, 10.0, "Scattering"));
    }
};

}  // namespace lighting