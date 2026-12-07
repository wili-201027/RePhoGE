#pragma once

#include "Systems/PortalSystem.h"
#include "physics/Vec3.h"
#include "render/VulkanRendererTypes.h"
#include "world/world.h"

#include <array>
#include <cmath>
#include <vector>

namespace VulkanRendererInternal {

inline constexpr double LIGHTING_GRID_SPACING = 1.0;

float hashUnit(float x, float y, float z = 0.0f);
float cubeRoughness(const Vec3& center);
Vec3 portalPoint(const Portal& portal, double x, double y, double z);
Vec3 reflectVector(const Vec3& value, const Vec3& normal);
Vec3 reflectPoint(
    const Vec3& point,
    const Vec3& planePoint,
    const Vec3& normal);

struct MeshData {
    std::vector<Vertex> room;
    std::vector<Vertex> portals;
    std::vector<Vertex> mirrors;
    std::vector<Vertex> glass;
};

class MeshBuilder {
public:
    void quad(
        std::vector<Vertex>& output,
        const Vec3& a,
        const Vec3& b,
        const Vec3& c,
        const Vec3& d,
        const Vec3& normal,
        const std::array<float, 3>& color,
        float emissive = 0.0f,
        bool subdivide = true,
        float alpha = 1.0f,
        bool wallMaterial = true) {
        const double uLength = distance(a, b);
        const double vLength = distance(a, d);
        const int uSteps = subdivide
            ? std::max(1, static_cast<int>(std::ceil(uLength / LIGHTING_GRID_SPACING)))
            : 1;
        const int vSteps = subdivide
            ? std::max(1, static_cast<int>(std::ceil(vLength / LIGHTING_GRID_SPACING)))
            : 1;
        for (int v = 0; v < vSteps; ++v) {
            for (int u = 0; u < uSteps; ++u) {
                const double u0 = static_cast<double>(u) / uSteps;
                const double u1 = static_cast<double>(u + 1) / uSteps;
                const double v0 = static_cast<double>(v) / vSteps;
                const double v1 = static_cast<double>(v + 1) / vSteps;
                const Vec3 p00 = interpolate(
                    interpolate(a, b, u0), interpolate(d, c, u0), v0);
                const Vec3 p10 = interpolate(
                    interpolate(a, b, u1), interpolate(d, c, u1), v0);
                const Vec3 p11 = interpolate(
                    interpolate(a, b, u1), interpolate(d, c, u1), v1);
                const Vec3 p01 = interpolate(
                    interpolate(a, b, u0), interpolate(d, c, u0), v1);
                vertex(output, p00, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p10, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p11, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p00, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p11, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p01, normal, color, emissive, alpha, wallMaterial);
            }
        }
    }

    void box(
        std::vector<Vertex>& output,
        const Vec3& center,
        const Vec3& size,
        const std::array<float, 3>& color,
        float emissive = 0.0f,
        float metallic = 0.0f,
        double yaw = 0.0) {
        const std::size_t firstVertex = output.size();
        const double x0 = center.x - size.x * 0.5;
        const double x1 = center.x + size.x * 0.5;
        const double y0 = center.y - size.y * 0.5;
        const double y1 = center.y + size.y * 0.5;
        const double z0 = center.z - size.z * 0.5;
        const double z1 = center.z + size.z * 0.5;

        quad(output, Vec3(x0,y0,z1), Vec3(x1,y0,z1), Vec3(x1,y1,z1), Vec3(x0,y1,z1), Vec3(0,0,1), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x1,y0,z0), Vec3(x0,y0,z0), Vec3(x0,y1,z0), Vec3(x1,y1,z0), Vec3(0,0,-1), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y0,z0), Vec3(x0,y0,z1), Vec3(x0,y1,z1), Vec3(x0,y1,z0), Vec3(-1,0,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x1,y0,z1), Vec3(x1,y0,z0), Vec3(x1,y1,z0), Vec3(x1,y1,z1), Vec3(1,0,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y1,z1), Vec3(x1,y1,z1), Vec3(x1,y1,z0), Vec3(x0,y1,z0), Vec3(0,1,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y0,z0), Vec3(x1,y0,z0), Vec3(x1,y0,z1), Vec3(x0,y0,z1), Vec3(0,-1,0), color, emissive, false, 1.0f, false);
        const float roughness = cubeRoughness(center);
        for (std::size_t i = firstVertex; i < output.size(); ++i) {
            const double x = output[i].position[0] - center.x;
            const double z = output[i].position[2] - center.z;
            output[i].position[0] = static_cast<float>(
                center.x + std::cos(yaw) * x + std::sin(yaw) * z);
            output[i].position[2] = static_cast<float>(
                center.z - std::sin(yaw) * x + std::cos(yaw) * z);
            const double nx = output[i].normal[0];
            const double nz = output[i].normal[2];
            output[i].normal[0] = static_cast<float>(
                std::cos(yaw) * nx + std::sin(yaw) * nz);
            output[i].normal[2] = static_cast<float>(
                -std::sin(yaw) * nx + std::cos(yaw) * nz);
            output[i].pbrProperties[0] = roughness;
            output[i].pbrProperties[1] = metallic;
            output[i].pbrProperties[3] = 2.0f;
            output[i].surfaceEffects[0] = 0.035f;
            output[i].surfaceEffects[1] = 1.0f;
            output[i].textureOrigin[0] = static_cast<float>(center.x);
            output[i].textureOrigin[1] = static_cast<float>(center.y);
            output[i].textureOrigin[2] = static_cast<float>(center.z);
        }
    }

private:
    static double distance(const Vec3& a, const Vec3& b) {
        const double x = b.x - a.x;
        const double y = b.y - a.y;
        const double z = b.z - a.z;
        return std::sqrt(x * x + y * y + z * z);
    }

    static Vec3 interpolate(const Vec3& a, const Vec3& b, double alpha) {
        return Vec3(
            a.x + (b.x - a.x) * alpha,
            a.y + (b.y - a.y) * alpha,
            a.z + (b.z - a.z) * alpha);
    }

    static void vertex(
        std::vector<Vertex>& output,
        const Vec3& position,
        const Vec3& normal,
        const std::array<float, 3>& color,
        float emissive,
        float alpha,
        bool wallMaterial) {
        Vertex value = {};
        value.position[0] = static_cast<float>(position.x);
        value.position[1] = static_cast<float>(position.y);
        value.position[2] = static_cast<float>(position.z);
        value.normal[0] = static_cast<float>(normal.x);
        value.normal[1] = static_cast<float>(normal.y);
        value.normal[2] = static_cast<float>(normal.z);
        value.color[0] = color[0];
        value.color[1] = color[1];
        value.color[2] = color[2];
        value.emissive = emissive;
        value.alpha = alpha;
        value.roomId = -1.0f;
        value.pbrProperties[0] = 0.82f;
        value.pbrProperties[1] = 0.0f;
        value.pbrProperties[2] = 1.0f;
        value.pbrProperties[3] =
            wallMaterial && std::abs(normal.y) < 0.5 ? 1.0f : 0.0f;
        value.surfaceEffects[1] = 1.0f;
        output.push_back(value);
    }
};

MeshData buildWorldSceneMesh(
    const PortalSystem& portals,
    const World& portalWorld,
    const World& lightingWorld);

} // namespace VulkanRendererInternal
