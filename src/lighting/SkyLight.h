#pragma once

#include "lighting/Light.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace lighting {

inline double henyeyGreenstein(double cosTheta, double g) {
    const double denom = 1.0 + g * g - 2.0 * g * cosTheta;
    return (1.0 - g * g) / (4.0 * kPi * std::pow(std::max(denom, 1e-6), 1.5));
}

// ---------------------------------------------------------------------------
// Sky light: the ONLY source of ambient/environment illumination. If an
// Environment has no SkyLight (or the room doesn't receive it) ambient is zero.
// ---------------------------------------------------------------------------
class SkyLight : public Reflectable {
public:
    std::string name = "SkyLight";
    bool enabled = true;
    double intensity = 1.0;

    virtual std::unique_ptr<SkyLight> clone() const = 0;
    // Incoming radiance from world direction `dir` (already * intensity).
    virtual Vec3 radiance(const Vec3& dir) const = 0;

    // Mean radiance over the sphere (isotropic ambient approximation).
    Vec3 averageRadiance(int samples = 256) const {
        Vec3 sum;
        for (int i = 0; i < samples; ++i) {
            const Vec3 r = radiance(fibonacci(i, samples));
            sum.x += r.x; sum.y += r.y; sum.z += r.z;
        }
        return qmath::scale(sum, 1.0 / samples);
    }
    // Cosine-weighted irradiance / pi around `normal` (what a Lambertian
    // surface with albedo 1 reflects).
    Vec3 irradiance(const Vec3& normal, int samples = 96) const {
        const Vec3 n = qmath::normalize(normal);
        const Vec3 helper = std::abs(n.y) < 0.95 ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
        const Vec3 t = qmath::normalize(qmath::cross(helper, n));
        const Vec3 b = qmath::cross(n, t);
        Vec3 sum;
        for (int i = 0; i < samples; ++i) {
            const double xi = (i + 0.5) / samples;
            const double radius = std::sqrt(xi), angle = i * 2.39996322972865332;
            const Vec3 d = qmath::normalize(qmath::add(
                qmath::scale(n, std::sqrt(1.0 - xi)),
                qmath::add(qmath::scale(t, radius * std::cos(angle)),
                           qmath::scale(b, radius * std::sin(angle)))));
            const Vec3 r = radiance(d);
            sum.x += r.x; sum.y += r.y; sum.z += r.z;
        }
        return qmath::scale(sum, 1.0 / samples);
    }

    void collectProperties(std::vector<Property>& out) override {
        out.push_back(reflect::identityProp("name", &name, "Sky"));
        out.push_back(reflect::boolProp("enabled", &enabled, "Sky"));
        out.push_back(reflect::floatProp("intensity", &intensity, 0.0, 1000.0, "Sky"));
    }

protected:
    static Vec3 fibonacci(int i, int n) {
        const double y = 1.0 - 2.0 * (i + 0.5) / n;
        const double r = std::sqrt(std::max(0.0, 1.0 - y * y));
        const double a = i * 2.39996322972865332;
        return Vec3(r * std::cos(a), y, r * std::sin(a));
    }
};

// ---------------------------------------------------------------------------
// Procedural sky dome: realistic gradient (zenith -> horizon -> ground),
// sunset reddening, Mie glow around the sun and a sun disc.
// ---------------------------------------------------------------------------
class SkyDomeLight : public SkyLight {
public:
    Vec3 sunDirection{-0.35, 0.84, -0.41};  // unit vector TOWARDS the sun
    Vec3 sunColor{1.0, 0.92, 0.78};
    double sunDiscIntensity = 18.0;
    double sunAngularDiameterDeg = 1.6;     // exaggerated for visibility
    bool showSunDisc = true;

    bool autoFromSun = true;                // derive gradient from sun height
    Vec3 zenithColor{0.10, 0.26, 0.62};     // used when autoFromSun == false
    Vec3 horizonColor{0.55, 0.70, 0.90};
    Vec3 groundColor{0.08, 0.07, 0.055};
    double horizonSharpness = 0.45;         // gradient exponent
    double mieStrength = 0.12;

    SkyDomeLight() { name = "SkyDome"; }
    const char* className() const override { return "SkyDomeLight"; }
    std::unique_ptr<SkyLight> clone() const override { return std::make_unique<SkyDomeLight>(*this); }

    void syncWithSun(const SunLight& sun) {
        sunDirection = sun.directionToSun();
        sunColor = sun.color;
    }

    Vec3 radiance(const Vec3& dirIn) const override {
        const Vec3 d = qmath::normalize(dirIn);
        const Vec3 sun = qmath::normalize(sunDirection);
        const double sunH = sun.y;
        const double day = smoothstep(-0.12, 0.25, sunH);
        const double twilight = std::pow(std::max(0.0, 1.0 - std::abs(sunH) / 0.35), 2.0);

        Vec3 zenith = zenithColor, horizon = horizonColor;
        if (autoFromSun) {
            const Vec3 nightZ(0.002, 0.004, 0.012), nightH(0.006, 0.009, 0.020);
            const Vec3 dayZ(0.10, 0.26, 0.62), dayH(0.55, 0.70, 0.90);
            zenith = mix(nightZ, dayZ, day);
            horizon = mix(nightH, dayH, day);
            // Sunset/sunrise reddening, strongest towards the sun's azimuth.
            const Vec3 hd = qmath::normalize(Vec3(d.x, 0.0, d.z), Vec3(0, 0, 1));
            const Vec3 hs = qmath::normalize(Vec3(sun.x, 0.0, sun.z), Vec3(0, 0, 1));
            const double towardSun = std::max(0.0, qmath::dot(hd, hs));
            const Vec3 dusk(1.0, 0.42, 0.20);
            horizon = qmath::add(horizon, qmath::scale(dusk, twilight * (0.15 + 0.85 * towardSun * towardSun)));
            zenith = mix(zenith, Vec3(0.12, 0.10, 0.30), twilight * 0.35);
        }

        const double t = std::pow(std::max(0.0, std::min(1.0, d.y)), horizonSharpness);
        Vec3 color = mix(horizon, zenith, t);

        const double cosSun = qmath::dot(d, sun);
        const double glowDay = autoFromSun ? std::max(day, twilight * 0.6) : 1.0;
        color = qmath::add(color, qmath::scale(sunColor,
                    henyeyGreenstein(cosSun, 0.76) * mieStrength * glowDay));

        if (d.y < 0.0) {
            const double lit = autoFromSun ? (0.12 + 0.88 * day) : 1.0;
            const Vec3 ground = qmath::scale(groundColor, lit);
            color = mix(color, ground, smoothstep(0.0, -0.12, d.y));
        } else if (showSunDisc) {
            const double radius = 0.5 * sunAngularDiameterDeg * kDegToRad;
            const double edge = std::cos(radius), soft = std::cos(radius * 1.35);
            const double disc = smoothstep(soft, edge, cosSun);
            color = qmath::add(color, qmath::scale(sunColor, disc * sunDiscIntensity));
        }
        return qmath::scale(color, intensity);
    }

    void collectProperties(std::vector<Property>& out) override {
        SkyLight::collectProperties(out);
        using namespace reflect;
        out.push_back(vec3Prop("sunDirection", &sunDirection, "Sun"));
        out.push_back(colorProp("sunColor", &sunColor, "Sun"));
        out.push_back(floatProp("sunDiscIntensity", &sunDiscIntensity, 0.0, 1000.0, "Sun"));
        out.push_back(floatProp("sunAngularDiameterDeg", &sunAngularDiameterDeg, 0.1, 30.0, "Sun"));
        out.push_back(boolProp("showSunDisc", &showSunDisc, "Sun"));
        out.push_back(boolProp("autoFromSun", &autoFromSun, "Gradient"));
        out.push_back(colorProp("zenithColor", &zenithColor, "Gradient"));
        out.push_back(colorProp("horizonColor", &horizonColor, "Gradient"));
        out.push_back(colorProp("groundColor", &groundColor, "Gradient"));
        out.push_back(floatProp("horizonSharpness", &horizonSharpness, 0.05, 4.0, "Gradient"));
        out.push_back(floatProp("mieStrength", &mieStrength, 0.0, 5.0, "Gradient"));
    }

private:
    static Vec3 mix(const Vec3& a, const Vec3& b, double t) {
        return Vec3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
    }
};

// ---------------------------------------------------------------------------
// Cube-map sky (6 faces of linear RGB floats, GL face order +X -X +Y -Y +Z -Z,
// same layout the renderer uses to bake its irradiance/prefilter cubes).
// ---------------------------------------------------------------------------
class CubemapSkyLight : public SkyLight {
public:
    Quat rotation;                 // rotate the environment
    std::string facePrefix;        // <prefix>_{px,nx,py,ny,pz,nz}.{pfm|ppm}

    CubemapSkyLight() { name = "CubemapSky"; }
    const char* className() const override { return "CubemapSkyLight"; }
    std::unique_ptr<SkyLight> clone() const override { return std::make_unique<CubemapSkyLight>(*this); }

    int faceSize() const { return size_; }
    bool valid() const { return size_ > 0; }
    const std::array<std::vector<float>, 6>& faces() const { return faces_; }

    void setFace(int face, int size, std::vector<float> rgb) {
        if (face < 0 || face > 5 || size <= 0 || rgb.size() != std::size_t(size) * size * 3) return;
        if (size != size_) { for (auto& f : faces_) f.clear(); size_ = size; }
        faces_[face] = std::move(rgb);
    }
    void setUniformColor(int size, const Vec3& color) {
        for (int f = 0; f < 6; ++f) {
            std::vector<float> px(std::size_t(size) * size * 3);
            for (std::size_t i = 0; i < px.size(); i += 3) {
                px[i] = float(color.x); px[i + 1] = float(color.y); px[i + 2] = float(color.z);
            }
            setFace(f, size, std::move(px));
        }
    }

    bool loadFromPrefix(const std::string& prefix) {
        static const char* suffix[6] = {"px", "nx", "py", "ny", "pz", "nz"};
        std::array<std::vector<float>, 6> faces;
        int size = 0;
        for (int f = 0; f < 6; ++f) {
            int w = 0, h = 0;
            bool ok = loadImage(prefix + "_" + suffix[f] + ".pfm", w, h, faces[f]) ||
                      loadImage(prefix + "_" + suffix[f] + ".ppm", w, h, faces[f]);
            if (!ok || w != h || (f > 0 && w != size)) return false;
            size = w;
        }
        for (int f = 0; f < 6; ++f) setFace(f, size, std::move(faces[f]));
        facePrefix = prefix;
        return true;
    }

    Vec3 radiance(const Vec3& worldDir) const override {
        if (!valid()) return Vec3();
        const Vec3 d = qmath::normalize(rotation.conjugate().rotate(worldDir));
        int face; double u, v;
        directionToFace(d, face, u, v);
        const std::vector<float>& px = faces_[face];
        if (px.empty()) return Vec3();
        // Bilinear lookup.
        const double fx = (u + 1.0) * 0.5 * size_ - 0.5, fy = (v + 1.0) * 0.5 * size_ - 0.5;
        const int x0 = clampi(int(std::floor(fx))), y0 = clampi(int(std::floor(fy)));
        const int x1 = clampi(x0 + 1), y1 = clampi(y0 + 1);
        const double tx = std::max(0.0, std::min(1.0, fx - std::floor(fx)));
        const double ty = std::max(0.0, std::min(1.0, fy - std::floor(fy)));
        Vec3 result;
        const auto fetch = [&](int x, int y, double w) {
            const float* p = &px[(std::size_t(y) * size_ + x) * 3];
            result.x += p[0] * w; result.y += p[1] * w; result.z += p[2] * w;
        };
        fetch(x0, y0, (1 - tx) * (1 - ty)); fetch(x1, y0, tx * (1 - ty));
        fetch(x0, y1, (1 - tx) * ty);       fetch(x1, y1, tx * ty);
        return qmath::scale(result, intensity);
    }

    // Inverse of the renderer's cubeDirection(): direction -> (face, u, v) in [-1,1].
    static void directionToFace(const Vec3& d, int& face, double& u, double& v) {
        const double ax = std::abs(d.x), ay = std::abs(d.y), az = std::abs(d.z);
        if (ax >= ay && ax >= az) {
            if (d.x > 0) { face = 0; u = -d.z / ax; v = -d.y / ax; }
            else         { face = 1; u =  d.z / ax; v = -d.y / ax; }
        } else if (ay >= az) {
            if (d.y > 0) { face = 2; u = d.x / ay; v =  d.z / ay; }
            else         { face = 3; u = d.x / ay; v = -d.z / ay; }
        } else {
            if (d.z > 0) { face = 4; u =  d.x / az; v = -d.y / az; }
            else         { face = 5; u = -d.x / az; v = -d.y / az; }
        }
    }

    void collectProperties(std::vector<Property>& out) override {
        SkyLight::collectProperties(out);
        out.push_back(reflect::quatProp("rotation", &rotation, "Cubemap"));
        out.push_back(reflect::eulerDegProp("rotationEulerDeg", &rotation, "Cubemap"));
        Property p = reflect::stringProp("facePrefix", &facePrefix, "Cubemap");
        auto baseSet = p.set;
        p.set = [this, baseSet](const std::string& s) {
            baseSet(s);
            return s.empty() || loadFromPrefix(s);
        };
        out.push_back(p);
    }

private:
    int size_ = 0;
    std::array<std::vector<float>, 6> faces_;

    int clampi(int v) const { return v < 0 ? 0 : (v >= size_ ? size_ - 1 : v); }

    static double srgbToLinear(double c) {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }
    // Minimal PFM (float) / PPM P6 (8 bit sRGB) readers.
    static bool loadImage(const std::string& path, int& w, int& h, std::vector<float>& rgb) {
        std::ifstream file(path, std::ios::binary);
        if (!file) return false;
        std::string magic;
        file >> magic;
        if (magic == "PF") {
            double scale = 1.0;
            file >> w >> h >> scale;
            file.get();
            if (w <= 0 || h <= 0) return false;
            rgb.assign(std::size_t(w) * h * 3, 0.0f);
            std::vector<float> raw(rgb.size());
            file.read(reinterpret_cast<char*>(raw.data()), raw.size() * sizeof(float));
            if (!file) return false;
            for (int y = 0; y < h; ++y) {  // PFM rows are bottom-to-top
                std::copy(raw.begin() + std::size_t(h - 1 - y) * w * 3,
                          raw.begin() + std::size_t(h - y) * w * 3,
                          rgb.begin() + std::size_t(y) * w * 3);
            }
            return true;
        }
        if (magic == "P6") {
            int maxValue = 255;
            file >> w >> h >> maxValue;
            file.get();
            if (w <= 0 || h <= 0 || maxValue != 255) return false;
            std::vector<unsigned char> raw(std::size_t(w) * h * 3);
            file.read(reinterpret_cast<char*>(raw.data()), raw.size());
            if (!file) return false;
            rgb.resize(raw.size());
            for (std::size_t i = 0; i < raw.size(); ++i) rgb[i] = float(srgbToLinear(raw[i] / 255.0));
            return true;
        }
        return false;
    }
};

inline std::unique_ptr<SkyLight> createSkyLight(const std::string& className) {
    if (className == "SkyDomeLight") return std::make_unique<SkyDomeLight>();
    if (className == "CubemapSkyLight") return std::make_unique<CubemapSkyLight>();
    return nullptr;
}

}  // namespace lighting