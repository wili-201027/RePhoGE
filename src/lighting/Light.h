#pragma once

#include "core/Reflection.h"
#include "math/Quat.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace lighting {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

enum class LightType : int { Point = 0, Sun = 1, Spot = 2 };

// Flat description handed to the renderer / GI system.
struct LightRenderData {
    LightType type = LightType::Point;
    Vec3 position;      // point/spot: world position, sun: focus point
    Vec3 direction;     // direction the light TRAVELS (unit)
    Vec3 color{1.0, 1.0, 1.0};
    double energy = 1.0;
    double cutoffRadius = 18.0;
    double sourceRadius = 0.75;  // soft-shadow radius (sun: derived from angular size)
    double innerCos = 1.0;       // spot
    double outerCos = 0.0;       // spot
    int room = 0;
    int portalIndex = -1;
    int role = 0;                // 0 general, 1 key, 2 fill, 3 rim
    bool castShadows = true;
};

inline double smoothstep(double a, double b, double x) {
    if (a == b) return x < a ? 0.0 : 1.0;
    const double t = std::max(0.0, std::min(1.0, (x - a) / (b - a)));
    return t * t * (3.0 - 2.0 * t);
}

// ---------------------------------------------------------------------------
// Base class. All lights are positioned with a Vec3 and oriented with a
// quaternion; the light "looks" along -Z of its rotation.
// ---------------------------------------------------------------------------
class Light : public Reflectable {
public:
    std::string name = "Light";
    bool enabled = true;
    bool castShadows = true;
    Vec3 color{1.0, 1.0, 1.0};
    double intensity = 1.0;
    int room = 0;  // renderer room the light illuminates
    int role = 0;
    Vec3 position;
    Quat rotation;

    virtual LightType type() const = 0;
    virtual std::unique_ptr<Light> clone() const = 0;

    Vec3 direction() const { return rotation.forward(); }  // travel direction

    // Unit vector from `surface` towards the light.
    virtual Vec3 directionToLight(const Vec3& surface) const {
        return qmath::normalize(qmath::sub(position, surface));
    }
    // Scalar irradiance factor at `surface` (before BRDF / N.L / visibility).
    // Mirrors render.frag and TFFSELSystem so CPU and GPU agree.
    virtual double attenuation(const Vec3& surface) const = 0;
    virtual double influenceRadius() const = 0;
    virtual LightRenderData renderData() const {
        LightRenderData d;
        d.type = type();
        d.position = position;
        d.direction = direction();
        d.color = color;
        d.energy = intensity;
        d.room = room;
        d.role = role;
        d.castShadows = castShadows;
        return d;
    }

    void collectProperties(std::vector<Property>& out) override {
        using namespace reflect;
        out.push_back(identityProp("name", &name, "Light"));
        out.push_back(boolProp("enabled", &enabled, "Light"));
        out.push_back(boolProp("castShadows", &castShadows, "Light"));
        out.push_back(colorProp("color", &color, "Light"));
        out.push_back(floatProp("intensity", &intensity, 0.0, 1.0e5, "Light"));
        out.push_back(intProp("room", &room, 0, 63, "Light"));
        Property roleProperty = intProp("role", &role, 0, 3, "Light");
        roleProperty.runtimeWritable = false;
        roleProperty.readOnlyReason = "Lighting roles are editor-managed classifications";
        out.push_back(roleProperty);
        out.push_back(vec3Prop("position", &position, "Transform"));
        out.push_back(quatProp("rotation", &rotation, "Transform"));
        out.push_back(eulerDegProp("rotationEulerDeg", &rotation, "Transform"));
    }

protected:
    void copyBaseTo(Light& other) const {
        other.name = name; other.enabled = enabled; other.castShadows = castShadows;
        other.color = color; other.intensity = intensity; other.room = room;
        other.role = role; other.position = position; other.rotation = rotation;
    }
};

// ---------------------------------------------------------------------------
// Point light (bulb).
// ---------------------------------------------------------------------------
class PointLight : public Light {
public:
    double radius = 18.0;        // influence/cutoff radius
    double sourceRadius = 0.75;  // physical size -> soft shadows

    PointLight() { name = "PointLight"; }
    const char* className() const override { return "PointLight"; }
    LightType type() const override { return LightType::Point; }
    std::unique_ptr<Light> clone() const override {
        auto c = std::make_unique<PointLight>(*this);
        return c;
    }
    double influenceRadius() const override { return radius; }

    double attenuation(const Vec3& surface) const override {
        const Vec3 d = qmath::sub(position, surface);
        const double dist = qmath::length(d);
        return distanceAttenuation(dist);
    }
    double distanceAttenuation(double dist) const {
        const double cutoffRadius = std::max(radius, 0.1);
        const double cutoff = 1.0 - smoothstep(0.45, 1.25, dist / cutoffRadius);
        const double sr = std::max(sourceRadius, 0.05);
        return intensity * 0.55 * 4.0 * kPi * cutoff * cutoff /
               std::max(dist * dist + sr * sr, 0.25);
    }
    LightRenderData renderData() const override {
        LightRenderData d = Light::renderData();
        d.cutoffRadius = radius;
        d.sourceRadius = sourceRadius;
        return d;
    }
    void collectProperties(std::vector<Property>& out) override {
        Light::collectProperties(out);
        out.push_back(reflect::floatProp("radius", &radius, 0.1, 1000.0, "Point"));
        out.push_back(reflect::floatProp("sourceRadius", &sourceRadius, 0.0, 50.0, "Point"));
    }
};

// ---------------------------------------------------------------------------
// Spot light (flashlight / stage light).
// ---------------------------------------------------------------------------
class SpotLight : public PointLight {
public:
    double innerAngleDeg = 18.0;
    double outerAngleDeg = 32.0;

    SpotLight() { name = "SpotLight"; sourceRadius = 0.25; }
    const char* className() const override { return "SpotLight"; }
    LightType type() const override { return LightType::Spot; }
    std::unique_ptr<Light> clone() const override { return std::make_unique<SpotLight>(*this); }

    double innerCos() const { return std::cos(std::min(innerAngleDeg, outerAngleDeg) * kDegToRad); }
    double outerCos() const { return std::cos(outerAngleDeg * kDegToRad); }

    double coneFactor(const Vec3& surface) const {
        const Vec3 toSurface = qmath::normalize(qmath::sub(surface, position));
        const double cosAngle = qmath::dot(toSurface, direction());
        return smoothstep(outerCos(), innerCos(), cosAngle);
    }
    double attenuation(const Vec3& surface) const override {
        return PointLight::attenuation(surface) * coneFactor(surface);
    }
    LightRenderData renderData() const override {
        LightRenderData d = PointLight::renderData();
        d.innerCos = innerCos();
        d.outerCos = outerCos();
        return d;
    }
    void collectProperties(std::vector<Property>& out) override {
        PointLight::collectProperties(out);
        out.push_back(reflect::floatProp("innerAngleDeg", &innerAngleDeg, 0.0, 89.0, "Spot"));
        out.push_back(reflect::floatProp("outerAngleDeg", &outerAngleDeg, 0.1, 89.9, "Spot"));
    }
};

// ---------------------------------------------------------------------------
// Sun: directional light with a finite angular size.
// `position` is only the focus point used to place far proxies / gizmos.
// ---------------------------------------------------------------------------
class SunLight : public Light {
public:
    double angularDiameterDeg = 0.53;  // real sun; raise for softer shadows
    bool autoColorFromElevation = false;
    static constexpr double kProxyDistance = 500.0;

    SunLight() { name = "Sun"; intensity = 3.0; role = 1; castShadows = true; }
    const char* className() const override { return "SunLight"; }
    LightType type() const override { return LightType::Sun; }
    std::unique_ptr<Light> clone() const override { return std::make_unique<SunLight>(*this); }

    Vec3 directionToLight(const Vec3&) const override {
        return qmath::scale(direction(), -1.0);
    }
    Vec3 directionToSun() const { return qmath::scale(direction(), -1.0); }
    double attenuation(const Vec3&) const override { return intensity; }
    double influenceRadius() const override { return 1.0e9; }
    double elevationRadians() const {
        return std::asin(std::max(-1.0, std::min(1.0, directionToSun().y)));
    }

    // azimuth: degrees clockwise from north (-Z); elevation: degrees above horizon.
    void setAzimuthElevation(double azimuthDeg, double elevationDeg) {
        const double az = azimuthDeg * kDegToRad, el = elevationDeg * kDegToRad;
        const Vec3 toSun(std::sin(az) * std::cos(el), std::sin(el), -std::cos(az) * std::cos(el));
        rotation = Quat::lookRotation(qmath::scale(toSun, -1.0), Vec3(0.0, 1.0, 0.0));
        if (autoColorFromElevation) color = colorForElevation(elevationDeg);
    }
    // Simple astronomical model. hours: local solar time 0..24.
    void setTimeOfDay(double hours, double latitudeDeg = 40.0, int dayOfYear = 172) {
        const double lat = latitudeDeg * kDegToRad;
        const double decl = 23.44 * kDegToRad * std::sin(2.0 * kPi * (284.0 + dayOfYear) / 365.0);
        const double hourAngle = (hours - 12.0) * 15.0 * kDegToRad;
        const double sinEl = std::sin(lat) * std::sin(decl) +
                             std::cos(lat) * std::cos(decl) * std::cos(hourAngle);
        const double el = std::asin(std::max(-1.0, std::min(1.0, sinEl)));
        const double cosEl = std::max(std::cos(el), 1e-6);
        double cosAz = (std::sin(decl) - sinEl * std::sin(lat)) / (cosEl * std::cos(lat));
        cosAz = std::max(-1.0, std::min(1.0, cosAz));
        double az = std::acos(cosAz);
        if (hourAngle > 0.0) az = 2.0 * kPi - az;
        setAzimuthElevation(az / kDegToRad, el / kDegToRad);
    }
    // Warm near the horizon, neutral at noon (cheap atmospheric extinction).
    static Vec3 colorForElevation(double elevationDeg) {
        const double t = smoothstep(0.0, 55.0, elevationDeg);
        const Vec3 low(1.0, 0.42, 0.18), high(1.0, 0.96, 0.90);
        return Vec3(low.x + (high.x - low.x) * t, low.y + (high.y - low.y) * t,
                    low.z + (high.z - low.z) * t);
    }
    double angularRadiusRad() const { return 0.5 * angularDiameterDeg * kDegToRad; }

    LightRenderData renderData() const override {
        LightRenderData d = Light::renderData();
        d.cutoffRadius = 1.0e6;
        d.sourceRadius = kProxyDistance * std::tan(angularRadiusRad());
        return d;
    }
    void collectProperties(std::vector<Property>& out) override {
        Light::collectProperties(out);
        out.push_back(reflect::floatProp("angularDiameterDeg", &angularDiameterDeg, 0.0, 20.0, "Sun"));
        out.push_back(reflect::boolProp("autoColorFromElevation", &autoColorFromElevation, "Sun"));
    }
};

inline std::unique_ptr<Light> createLight(const std::string& className) {
    if (className == "PointLight") return std::make_unique<PointLight>();
    if (className == "SpotLight") return std::make_unique<SpotLight>();
    if (className == "SunLight") return std::make_unique<SunLight>();
    return nullptr;
}

}  // namespace lighting