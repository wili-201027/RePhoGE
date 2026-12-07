#include "render/VulkanRendererGeometry.h"

#include <cmath>
#include <stdexcept>

namespace VulkanRendererInternal {
namespace {
constexpr double PI = 3.14159265358979323846;

std::size_t addPanelFrame(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    const Portal& panel,
    double front,
    double frameWidth,
    const std::array<float, 3>& color) {
    const std::size_t first = output.size();
    const double outerX = panel.halfWidth + frameWidth;
    const double outerY = panel.halfHeight + frameWidth;
    const Vec3 normal(
        std::sin(panel.yaw), 0.0, std::cos(panel.yaw));
    const auto frameQuad = [&](double x0, double y0, double x1, double y1) {
        builder.quad(
            output,
            portalPoint(panel, x0, y0, front),
            portalPoint(panel, x1, y0, front),
            portalPoint(panel, x1, y1, front),
            portalPoint(panel, x0, y1, front),
            normal, color, 0.0f, false, 1.0f, false);
    };
    frameQuad(-outerX, -outerY, -panel.halfWidth, outerY);
    frameQuad(panel.halfWidth, -outerY, outerX, outerY);
    frameQuad(-panel.halfWidth, panel.halfHeight, panel.halfWidth, outerY);
    frameQuad(-panel.halfWidth, -outerY, panel.halfWidth, -panel.halfHeight);
    return first;
}

void addPortalFrame(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    const Portal& portal,
    std::size_t index) {
    const std::array<float, 3> color = index == 0
        ? std::array<float, 3>{0.12f, 0.72f, 1.0f}
        : std::array<float, 3>{0.18f, 0.48f, 1.0f};
    const double outerX = portal.halfWidth + 0.09;
    const double outerY = portal.halfHeight + 0.09;
    const Vec3 normal(
        std::sin(portal.yaw), 0.0, std::cos(portal.yaw));
    const auto frameQuad = [&](double x0, double y0, double x1, double y1) {
        builder.quad(
            output,
            portalPoint(portal, x0, y0, 0.035),
            portalPoint(portal, x1, y0, 0.035),
            portalPoint(portal, x1, y1, 0.035),
            portalPoint(portal, x0, y1, 0.035),
            normal, color, 1.0f, true, 1.0f, false);
    };
    frameQuad(-outerX, -outerY, -portal.halfWidth, outerY);
    frameQuad(portal.halfWidth, -outerY, outerX, outerY);
    frameQuad(
        -portal.halfWidth, portal.halfHeight,
        portal.halfWidth, outerY);
    frameQuad(
        -portal.halfWidth, -outerY,
        portal.halfWidth, -portal.halfHeight);
}

void applyWorldSurface(
    std::vector<Vertex>& vertices,
    std::size_t first,
    const WorldGeometryObject& object) {
    const bool usesStoneTexture =
        object.material.find("Stone") != std::string::npos;
    for (std::size_t i = first; i < vertices.size(); ++i) {
        Vertex& vertex = vertices[i];
        vertex.roomId = static_cast<float>(object.room);
        vertex.pbrProperties[0] = static_cast<float>(object.roughness);
        vertex.pbrProperties[1] = static_cast<float>(object.metallic);
        vertex.pbrProperties[2] =
            static_cast<float>(object.ambientOcclusion);
        vertex.pbrProperties[3] = usesStoneTexture ? 2.0f : 0.0f;
        vertex.surfaceEffects[0] = usesStoneTexture ? 0.035f : 0.0f;
        vertex.surfaceEffects[1] = static_cast<float>(object.opacity);
        vertex.surfaceEffects[2] =
            static_cast<float>(object.transmission);
        vertex.surfaceEffects[3] = 0.0f;
        vertex.textureOrigin[0] = static_cast<float>(object.position.x);
        vertex.textureOrigin[1] = static_cast<float>(object.position.y);
        vertex.textureOrigin[2] = static_cast<float>(object.position.z);
    }
}

void appendWorldGeometry(
    MeshBuilder& builder,
    MeshData& mesh,
    const World& world) {
    for (const auto& entry : world.geometryObjects()) {
        const WorldGeometryObject& object = *entry;
        const std::array<float, 3> color = {
            static_cast<float>(object.color.x),
            static_cast<float>(object.color.y),
            static_cast<float>(object.color.z)
        };
        const double yaw = object.yaw * PI / 180.0;
        if (object.type == "Cube") {
            const std::size_t first = mesh.room.size();
            builder.box(
                mesh.room, object.position, object.size, color,
                static_cast<float>(object.emissive),
                static_cast<float>(object.metallic), yaw);
            applyWorldSurface(mesh.room, first, object);
        } else if (object.type == "Plane") {
            Portal transform;
            transform.center = object.position;
            transform.yaw = yaw;
            const std::size_t first = mesh.room.size();
            builder.quad(
                mesh.room,
                portalPoint(
                    transform, -object.size.x * 0.5, 0.0,
                    -object.size.z * 0.5),
                portalPoint(
                    transform, object.size.x * 0.5, 0.0,
                    -object.size.z * 0.5),
                portalPoint(
                    transform, object.size.x * 0.5, 0.0,
                    object.size.z * 0.5),
                portalPoint(
                    transform, -object.size.x * 0.5, 0.0,
                    object.size.z * 0.5),
                Vec3(0.0, 1.0, 0.0), color, 0.0f, true,
                static_cast<float>(object.opacity), false);
            applyWorldSurface(mesh.room, first, object);
        } else if (object.type == "Mirror" || object.type == "Glass") {
            Portal panel;
            panel.center = object.position;
            panel.yaw = yaw;
            panel.halfWidth = object.size.x * 0.5;
            panel.halfHeight = object.size.y * 0.5;
            std::vector<Vertex>& output = object.type == "Mirror"
                ? mesh.mirrors
                : mesh.glass;
            const std::size_t first = output.size();
            builder.quad(
                output,
                portalPoint(
                    panel, -panel.halfWidth, -panel.halfHeight, 0.0),
                portalPoint(
                    panel, panel.halfWidth, -panel.halfHeight, 0.0),
                portalPoint(
                    panel, panel.halfWidth, panel.halfHeight, 0.0),
                portalPoint(
                    panel, -panel.halfWidth, panel.halfHeight, 0.0),
                Vec3(std::sin(yaw), 0.0, std::cos(yaw)), color,
                0.0f, false, static_cast<float>(object.opacity), false);
            applyWorldSurface(output, first, object);
            const std::size_t frameFirst = addPanelFrame(
                builder, mesh.room, panel, -0.035, 0.07,
                object.type == "Mirror"
                    ? std::array<float, 3>{0.24f, 0.25f, 0.28f}
                    : std::array<float, 3>{0.35f, 0.76f, 0.83f});
            applyWorldSurface(mesh.room, frameFirst, object);
        } else if (object.type == "MovingCube" ||
                   object.type == "MovingLight") {
            continue;
        } else {
            throw std::runtime_error(
                "Unsupported world geometry type: " + object.type);
        }
    }
}
}

float hashUnit(float x, float y, float z) {
    const float value =
        std::sin(x * 127.1f + y * 311.7f + z * 74.7f) * 43758.5453f;
    return value - std::floor(value);
}

float cubeRoughness(const Vec3& center) {
    const float random = hashUnit(
        static_cast<float>(center.x),
        static_cast<float>(center.y),
        static_cast<float>(center.z));
    return 0.58f + random * 0.37f;
}

Vec3 portalPoint(const Portal& portal, double x, double y, double z) {
    const double c = std::cos(portal.yaw);
    const double s = std::sin(portal.yaw);
    return Vec3(
        portal.center.x + c * x + s * z,
        portal.center.y + y,
        portal.center.z - s * x + c * z);
}

Vec3 reflectVector(const Vec3& value, const Vec3& normal) {
    const double projection =
        value.x * normal.x + value.y * normal.y + value.z * normal.z;
    return Vec3(
        value.x - 2.0 * projection * normal.x,
        value.y - 2.0 * projection * normal.y,
        value.z - 2.0 * projection * normal.z);
}

Vec3 reflectPoint(
    const Vec3& point,
    const Vec3& planePoint,
    const Vec3& normal) {
    const Vec3 offset(
        point.x - planePoint.x,
        point.y - planePoint.y,
        point.z - planePoint.z);
    const Vec3 reflectedOffset = reflectVector(offset, normal);
    return Vec3(
        planePoint.x + reflectedOffset.x,
        planePoint.y + reflectedOffset.y,
        planePoint.z + reflectedOffset.z);
}

MeshData buildWorldSceneMesh(
    const PortalSystem& portals,
    const World& portalWorld,
    const World& lightingWorld) {
    MeshData mesh;
    MeshBuilder builder;
    mesh.room.reserve(12000);
    mesh.portals.reserve(12);
    for (std::size_t i = 0; i < 2; ++i) {
        const Portal& portal = portals.portal(i);
        const Vec3 normal(
            std::sin(portal.yaw), 0.0, std::cos(portal.yaw));
        const std::size_t first = mesh.portals.size();
        builder.quad(
            mesh.portals,
            portalPoint(
                portal, -portal.halfWidth, -portal.halfHeight, 0.0),
            portalPoint(
                portal, portal.halfWidth, -portal.halfHeight, 0.0),
            portalPoint(
                portal, portal.halfWidth, portal.halfHeight, 0.0),
            portalPoint(
                portal, -portal.halfWidth, portal.halfHeight, 0.0),
            normal, {1.0f, 1.0f, 1.0f}, 0.0f, false, 1.0f, false);
        if (mesh.portals.size() - first != 6) {
            throw std::runtime_error(
                "Portal mask vertex layout is inconsistent");
        }
        addPortalFrame(builder, mesh.room, portal, i);
    }

    appendWorldGeometry(builder, mesh, portalWorld);
    appendWorldGeometry(builder, mesh, lightingWorld);
    return mesh;
}

} // namespace VulkanRendererInternal
