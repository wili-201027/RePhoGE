#include "render/VulkanRendererGeometry.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace VulkanRendererInternal {
namespace {
constexpr double PI = 3.14159265358979323846;
}

float hashUnit(float x, float y, float z) {
    const float value = std::sin(x * 127.1f + y * 311.7f + z * 74.7f) *
        43758.5453f;
    return value - std::floor(value);
}

float cubeRoughness(const Vec3& center) {
    const float random = hashUnit(
        static_cast<float>(center.x),
        static_cast<float>(center.y),
        static_cast<float>(center.z));
    return 0.58f + random * 0.37f;
}

void addXWall(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    double x,
    double zMin,
    double zMax,
    double doorCenter,
    const Vec3& normal,
    const std::array<float, 3>& color,
    bool hasDoor) {
    const auto panel = [&](double y0, double y1, double z0, double z1) {
        if (z1 - z0 < 1e-4 || y1 - y0 < 1e-4) return;
        builder.quad(
            output,
            Vec3(x, y0, z0), Vec3(x, y0, z1),
            Vec3(x, y1, z1), Vec3(x, y1, z0),
            normal, color);
    };
    if (!hasDoor) {
        panel(0.0, 3.0, zMin, zMax);
        return;
    }

    constexpr double halfWidth = 1.3;
    const double openingMin = doorCenter - halfWidth;
    const double openingMax = doorCenter + halfWidth;
    panel(0.0, 3.0, zMin, openingMin);
    panel(0.0, 3.0, openingMax, zMax);
    panel(0.0, 0.4, openingMin, openingMax);
    panel(2.6, 3.0, openingMin, openingMax);
}

void addZWall(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    double z,
    double xMin,
    double xMax,
    double doorCenter,
    const Vec3& normal,
    const std::array<float, 3>& color,
    bool hasDoor) {
    const auto panel = [&](double y0, double y1, double x0, double x1) {
        if (x1 - x0 < 1e-4 || y1 - y0 < 1e-4) return;
        builder.quad(
            output,
            Vec3(x0, y0, z), Vec3(x1, y0, z),
            Vec3(x1, y1, z), Vec3(x0, y1, z),
            normal, color);
    };
    if (!hasDoor) {
        panel(0.0, 3.0, xMin, xMax);
        return;
    }

    constexpr double halfWidth = 1.3;
    const double openingMin = doorCenter - halfWidth;
    const double openingMax = doorCenter + halfWidth;
    panel(0.0, 3.0, xMin, openingMin);
    panel(0.0, 3.0, openingMax, xMax);
    panel(0.0, 0.4, openingMin, openingMax);
    panel(2.6, 3.0, openingMin, openingMax);
}

void addRoomShell(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    double xMin,
    double xMax,
    double zMin,
    double zMax,
    const std::array<float, 3>& floorColor,
    const std::array<float, 3>& wallColor,
    bool westDoor,
    bool eastDoor,
    bool northDoor,
    bool southDoor,
    double sideDoorCenter = 30.0,
    double westDoorCenter = 0.0,
    double eastDoorCenter = 0.0) {
    const std::array<float, 3> ceiling = {0.36f, 0.38f, 0.44f};
    builder.quad(
        output, Vec3(xMin,0,zMin), Vec3(xMax,0,zMin),
        Vec3(xMax,0,zMax), Vec3(xMin,0,zMax), Vec3(0,1,0), floorColor);
    builder.quad(
        output, Vec3(xMin,3,zMin), Vec3(xMax,3,zMin),
        Vec3(xMax,3,zMax), Vec3(xMin,3,zMax), Vec3(0,-1,0), ceiling);
    addXWall(
        builder, output, xMin, zMin, zMax, westDoorCenter,
        Vec3(1,0,0), wallColor, westDoor);
    addXWall(
        builder, output, xMax, zMin, zMax, eastDoorCenter,
        Vec3(-1,0,0), wallColor, eastDoor);
    addZWall(
        builder, output, zMin, xMin, xMax, sideDoorCenter,
        Vec3(0,0,1), wallColor, northDoor);
    addZWall(
        builder, output, zMax, xMin, xMax, sideDoorCenter,
        Vec3(0,0,-1), wallColor, southDoor);
}

Vec3 portalPoint(const Portal& portal, double x, double y, double z) {
    const double c = std::cos(portal.yaw);
    const double s = std::sin(portal.yaw);
    return Vec3(
        portal.center.x + c * x + s * z,
        portal.center.y + y,
        portal.center.z - s * x + c * z);
}

Portal mirrorSurface() {
        Portal mirror;
        mirror.center = Vec3(40.0, 1.55, -4.98);
        mirror.yaw = 0.0;
        mirror.halfWidth = 0.9;
        mirror.halfHeight = 1.05;
        return mirror;
}

Portal glassSurface() {
        Portal glass;
        glass.center = Vec3(12.0, 1.5, 0.0);
        glass.yaw = PI * 0.5;
        glass.halfWidth = 0.9;
        glass.halfHeight = 1.05;
        return glass;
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

void addPanelFrame(
        MeshBuilder& builder,
        std::vector<Vertex>& output,
        const Portal& panel,
        double front,
        double frameWidth,
        const std::array<float, 3>& color) {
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
    const double innerX = portal.halfWidth;
    const double innerY = portal.halfHeight;
    const double front = 0.035;
    const Vec3 normal(
        std::sin(portal.yaw),
        0.0,
        std::cos(portal.yaw));

    const auto frameQuad = [&](double x0, double y0, double x1, double y1) {
        builder.quad(
            output,
            portalPoint(portal, x0, y0, front),
            portalPoint(portal, x1, y0, front),
            portalPoint(portal, x1, y1, front),
            portalPoint(portal, x0, y1, front),
            normal,
            color,
            1.0f,
            true,
            1.0f,
            false);
    };
    frameQuad(-outerX, -outerY, -innerX, outerY);
    frameQuad(innerX, -outerY, outerX, outerY);
    frameQuad(-innerX, innerY, innerX, outerY);
    frameQuad(-innerX, -outerY, innerX, -innerY);
}

MeshData buildSceneMesh(const PortalSystem& portals) {
    MeshData mesh;
    mesh.room.reserve(30000);
    mesh.portals.reserve(12);
    MeshBuilder builder;
    const std::array<float, 3> roomAFloor = {0.45f, 0.42f, 0.36f};
    const std::array<float, 3> roomAWall = {0.62f, 0.48f, 0.34f};
    const std::array<float, 3> roomBFloor = {0.34f, 0.40f, 0.50f};
    const std::array<float, 3> roomBWall = {0.30f, 0.45f, 0.56f};
    const std::array<float, 3> roomCFloor = {0.39f, 0.45f, 0.35f};
    const std::array<float, 3> roomCWall = {0.39f, 0.54f, 0.34f};
    const std::array<float, 3> hubFloor = {0.42f, 0.40f, 0.36f};
    const std::array<float, 3> hubWall = {0.54f, 0.42f, 0.30f};
    const std::array<float, 3> mixFloor = {0.62f, 0.62f, 0.62f};
    const std::array<float, 3> mixWall = {0.56f, 0.56f, 0.58f};
    const std::array<float, 3> movingFloor = {0.38f, 0.40f, 0.46f};
    const std::array<float, 3> movingWall = {0.32f, 0.40f, 0.54f};
    const std::array<float, 3> routeFloor = {0.34f, 0.42f, 0.38f};
    const std::array<float, 3> routeWall = {0.28f, 0.46f, 0.42f};
    const std::array<float, 3> ceiling = {0.36f, 0.38f, 0.44f};
    const Portal mirror = mirrorSurface();
    const Portal glass = glassSurface();

    builder.quad(mesh.room, Vec3(-5,0,-5), Vec3(5,0,-5), Vec3(5,0,5), Vec3(-5,0,5), Vec3(0,1,0), roomAFloor);
    builder.quad(mesh.room, Vec3(-5,3,-5), Vec3(5,3,-5), Vec3(5,3,5), Vec3(-5,3,5), Vec3(0,-1,0), ceiling);
    builder.quad(mesh.room, Vec3(-5,0,5), Vec3(5,0,5), Vec3(5,3,5), Vec3(-5,3,5), Vec3(0,0,-1), roomAWall);
    builder.quad(mesh.room, Vec3(-5,0,-5), Vec3(-5,0,5), Vec3(-5,3,5), Vec3(-5,3,-5), Vec3(1,0,0), roomAWall);

    // Both sides of the shared wall are offset from the same plane.
    builder.quad(mesh.room, Vec3(-5,0,-5), Vec3(-1,0,-5), Vec3(-1,3,-5), Vec3(-5,3,-5), Vec3(0,0,1), roomAWall);
    builder.quad(mesh.room, Vec3(1,0,-5), Vec3(5,0,-5), Vec3(5,3,-5), Vec3(1,3,-5), Vec3(0,0,1), roomAWall);
    builder.quad(mesh.room, Vec3(-1,2.6,-5), Vec3(1,2.6,-5), Vec3(1,3,-5), Vec3(-1,3,-5), Vec3(0,0,1), roomAWall);
    builder.quad(mesh.room, Vec3(-1,0,-5), Vec3(1,0,-5), Vec3(1,0.4,-5), Vec3(-1,0.4,-5), Vec3(0,0,1), roomAWall);

    builder.quad(mesh.room, Vec3(4.99,0,-5), Vec3(4.99,0,-1), Vec3(4.99,3,-1), Vec3(4.99,3,-5), Vec3(-1,0,0), roomAWall);
    builder.quad(mesh.room, Vec3(4.99,0,1), Vec3(4.99,0,5), Vec3(4.99,3,5), Vec3(4.99,3,1), Vec3(-1,0,0), roomAWall);
    builder.quad(mesh.room, Vec3(4.99,2.6,-1), Vec3(4.99,2.6,1), Vec3(4.99,3,1), Vec3(4.99,3,-1), Vec3(-1,0,0), roomAWall);
    builder.quad(mesh.room, Vec3(4.99,0,-1), Vec3(4.99,0.4,-1), Vec3(4.99,0.4,1), Vec3(4.99,0,1), Vec3(-1,0,0), roomAWall);

    builder.quad(mesh.room, Vec3(5,0,-5), Vec3(15,0,-5), Vec3(15,0,5), Vec3(5,0,5), Vec3(0,1,0), roomBFloor);
    builder.quad(mesh.room, Vec3(5,3,-5), Vec3(15,3,-5), Vec3(15,3,5), Vec3(5,3,5), Vec3(0,-1,0), ceiling);
    builder.quad(mesh.room, Vec3(5,0,-5), Vec3(15,0,-5), Vec3(15,3,-5), Vec3(5,3,-5), Vec3(0,0,1), roomBWall);
    builder.quad(mesh.room, Vec3(5,0,5), Vec3(15,0,5), Vec3(15,3,5), Vec3(5,3,5), Vec3(0,0,-1), roomBWall);

    builder.quad(mesh.room, Vec3(5.01,0,-5), Vec3(5.01,0,-1), Vec3(5.01,3,-1), Vec3(5.01,3,-5), Vec3(1,0,0), roomBWall);
    builder.quad(mesh.room, Vec3(5.01,0,1), Vec3(5.01,0,5), Vec3(5.01,3,5), Vec3(5.01,3,1), Vec3(1,0,0), roomBWall);
    builder.quad(mesh.room, Vec3(5.01,2.6,-1), Vec3(5.01,2.6,1), Vec3(5.01,3,1), Vec3(5.01,3,-1), Vec3(1,0,0), roomBWall);
    builder.quad(mesh.room, Vec3(5.01,0,-1), Vec3(5.01,0.4,-1), Vec3(5.01,0.4,1), Vec3(5.01,0,1), Vec3(1,0,0), roomBWall);

    addXWall(
        builder, mesh.room, 14.99, -5.0, 5.0, 2.0,
        Vec3(-1,0,0), roomBWall, true);

    builder.quad(mesh.room, Vec3(15,0,-5), Vec3(25,0,-5), Vec3(25,0,5), Vec3(15,0,5), Vec3(0,1,0), roomCFloor);
    builder.quad(mesh.room, Vec3(15,3,-5), Vec3(25,3,-5), Vec3(25,3,5), Vec3(15,3,5), Vec3(0,-1,0), ceiling);
    builder.quad(mesh.room, Vec3(15,0,-5), Vec3(25,0,-5), Vec3(25,3,-5), Vec3(15,3,-5), Vec3(0,0,1), roomCWall);
    builder.quad(mesh.room, Vec3(15,0,5), Vec3(25,0,5), Vec3(25,3,5), Vec3(15,3,5), Vec3(0,0,-1), roomCWall);
    addXWall(
        builder, mesh.room, 24.99, -5.0, 5.0, -2.0,
        Vec3(-1,0,0), roomCWall, true);

    addXWall(
        builder, mesh.room, 9.99, -5.0, 5.0, 2.0,
        Vec3(-1,0,0), roomBWall, true);
    addXWall(
        builder, mesh.room, 10.01, -5.0, 5.0, 2.0,
        Vec3(1,0,0), roomBWall, true);
    addXWall(
        builder, mesh.room, 19.99, -5.0, 5.0, -2.0,
        Vec3(-1,0,0), roomCWall, true);
    addXWall(
        builder, mesh.room, 20.01, -5.0, 5.0, -2.0,
        Vec3(1,0,0), roomCWall, true);
    addRoomShell(
        builder, mesh.room, 25.01, 34.99, -5.0, 5.0,
        hubFloor, hubWall, true, true, true, true, 30.0, -2.0, 2.0);
    addRoomShell(
        builder, mesh.room, 35.01, 44.99, -5.0, 5.0,
        mixFloor, mixWall, true, true, false, false, 30.0, 2.0, -2.0);
    addRoomShell(
        builder, mesh.room, 45.01, 54.99, -5.0, 5.0,
        movingFloor, movingWall, true, false, false, false, 30.0, -2.0);
    addRoomShell(
        builder, mesh.room, 25.01, 34.99, -14.99, -5.01,
        routeFloor, routeWall, false, false, false, true);
    addRoomShell(
        builder, mesh.room, 25.01, 34.99, 5.01, 14.99,
        routeFloor, routeWall, false, false, true, false);

    addXWall(
        builder, mesh.room, 15.01, -5.0, 5.0, 2.0,
        Vec3(1,0,0), roomCWall, true);

    builder.box(mesh.room, Vec3(-2.2,0.8,-1.2), Vec3(1.0,1.6,1.0), {0.78f,0.32f,0.18f});
    builder.box(mesh.room, Vec3(12.0,0.45,2.2), Vec3(0.9,0.9,0.9), {0.72f,0.62f,0.20f});
    builder.box(mesh.room, Vec3(7.5,0.35,2.0), Vec3(2.4,0.7,0.7), {0.42f,0.32f,0.22f});
    builder.box(mesh.room, Vec3(18.0,1.5,-3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(22.0,1.5,-3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(18.0,1.5,3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(22.0,1.5,3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(20.0,0.55,0.0), Vec3(2.8,1.1,1.7), {0.48f,0.42f,0.28f});
    builder.box(mesh.room, Vec3(20.0,1.65,0.0), Vec3(1.6,1.1,0.9), {0.30f,0.42f,0.26f});
    builder.box(mesh.room, Vec3(27.5,1.5,-3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(32.5,1.5,-3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(27.5,1.5,3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(32.5,1.5,3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(29.0,0.6,0.0), Vec3(1.2,1.2,1.2), {0.62f,0.40f,0.20f});
    builder.box(mesh.room, Vec3(31.0,0.6,0.0), Vec3(1.2,1.2,1.2), {0.20f,0.42f,0.70f});
    builder.box(mesh.room, Vec3(30.0,1.1,-10.0), Vec3(1.4,2.2,1.0), {0.52f,0.24f,0.64f});
    builder.box(mesh.room, Vec3(30.0,0.8,10.0), Vec3(1.4,1.6,1.0), {0.24f,0.62f,0.36f});
    builder.box(mesh.room, Vec3(48.0,0.7,-2.0), Vec3(2.2,1.4,1.0), {0.72f,0.34f,0.20f});
    builder.box(mesh.room, Vec3(52.0,1.1,2.0), Vec3(1.0,2.2,1.0), {0.28f,0.48f,0.72f});

    addPanelFrame(
        builder, mesh.room, mirror, 0.07, 0.09, {0.10f,0.13f,0.17f});
    builder.quad(
        mesh.mirrors,
        portalPoint(mirror, -mirror.halfWidth, -mirror.halfHeight, 0.035),
        portalPoint(mirror, mirror.halfWidth, -mirror.halfHeight, 0.035),
        portalPoint(mirror, mirror.halfWidth, mirror.halfHeight, 0.035),
        portalPoint(mirror, -mirror.halfWidth, mirror.halfHeight, 0.035),
        Vec3(0,0,1), {0.08f,0.10f,0.13f},
        0.0f, false, 1.0f, false);

    addPanelFrame(
        builder, mesh.room, glass, 0.07, 0.09, {0.12f,0.20f,0.24f});
    builder.quad(
        mesh.glass,
        portalPoint(glass, -glass.halfWidth, -glass.halfHeight, 0.035),
        portalPoint(glass, glass.halfWidth, -glass.halfHeight, 0.035),
        portalPoint(glass, glass.halfWidth, glass.halfHeight, 0.035),
        portalPoint(glass, -glass.halfWidth, glass.halfHeight, 0.035),
        Vec3(1,0,0), {0.30f,0.72f,0.88f},
        0.0f, false, 0.28f, false);

    for (std::size_t i = 0; i < 2; ++i) {
        const Portal& portal = portals.portal(i);
        const Vec3 normal(std::sin(portal.yaw), 0.0, std::cos(portal.yaw));
        const Vec3 a = portalPoint(portal, -portal.halfWidth, -portal.halfHeight, 0.0);
        const Vec3 b = portalPoint(portal, portal.halfWidth, -portal.halfHeight, 0.0);
        const Vec3 c = portalPoint(portal, portal.halfWidth, portal.halfHeight, 0.0);
        const Vec3 d = portalPoint(portal, -portal.halfWidth, portal.halfHeight, 0.0);
        const std::size_t firstVertex = mesh.portals.size();
        builder.quad(
            mesh.portals, a, b, c, d, normal,
            {1.0f,1.0f,1.0f}, 0.0f, false, 1.0f, false);
        if (firstVertex != i * 6) {
            throw std::runtime_error("Portal mask vertex layout is inconsistent");
        }
        addPortalFrame(builder, mesh.room, portal, i);
    }

    // The open-lab ground is virtualized geometry (see VirtualTerrain below):
    // it is selected per frame by screen-space error, not baked here.

    const std::array<std::array<float, 3>, 3> skyColors = {{
        {0.22f, 0.37f, 0.52f},
        {0.11f, 0.28f, 0.48f},
        {0.055f, 0.14f, 0.31f}
    }};
    const auto skyWall = [&](const Vec3& bottomLeft,
                             const Vec3& bottomRight,
                             const Vec3& topRight,
                             const Vec3& topLeft,
                             const Vec3& normal) {
        for (int band = 0; band < 3; ++band) {
            const double lower = static_cast<double>(band) / 3.0;
            const double upper = static_cast<double>(band + 1) / 3.0;
            const auto interpolatePoint = [](const Vec3& a,
                                             const Vec3& b,
                                             double t) {
                return Vec3(
                    a.x + (b.x - a.x) * t,
                    a.y + (b.y - a.y) * t,
                    a.z + (b.z - a.z) * t);
            };
            builder.quad(
                mesh.room,
                interpolatePoint(bottomLeft, topLeft, lower),
                interpolatePoint(bottomRight, topRight, lower),
                interpolatePoint(bottomRight, topRight, upper),
                interpolatePoint(bottomLeft, topLeft, upper),
                normal, skyColors[band], 2.0f, false, 1.0f, false);
        }
    };
    const std::array<float, 3> fogFloor = {0.24f, 0.34f, 0.40f};
    const std::array<float, 3> fogWall = {0.20f, 0.36f, 0.44f};
    addXWall(
        builder, mesh.room, 99.99, -18.0, 18.0, 0.0,
        Vec3(-1, 0, 0), fogWall, true);
    builder.quad(
        mesh.room,
        Vec3(99.99, 3, -18), Vec3(99.99, 3, 18),
        Vec3(99.99, 18, 18), Vec3(99.99, 18, -18),
        Vec3(-1, 0, 0), skyColors[0], 2.0f, false, 1.0f, false);
    // Sky walls reach below the lowest terrain point so no gap shows at the horizon.
    skyWall(
        Vec3(60, -0.6, 18), Vec3(60, -0.6, -18),
        Vec3(60, 18, -18), Vec3(60, 18, 18), Vec3(1, 0, 0));
    skyWall(
        Vec3(60, -0.6, 18), Vec3(100, -0.6, 18),
        Vec3(100, 18, 18), Vec3(60, 18, 18), Vec3(0, 0, -1));
    skyWall(
        Vec3(100, -0.6, -18), Vec3(60, -0.6, -18),
        Vec3(60, 18, -18), Vec3(100, 18, -18), Vec3(0, 0, 1));
    builder.quad(
        mesh.room,
        Vec3(60, 18, -18), Vec3(100, 18, -18),
        Vec3(100, 18, 18), Vec3(60, 18, 18),
        Vec3(0, -1, 0), skyColors[2], 2.0f, false, 1.0f, false);

    builder.box(mesh.room, Vec3(74, 0.9, -2), Vec3(2.0, 1.8, 2.0), {0.68f, 0.24f, 0.16f});
    builder.box(mesh.room, Vec3(78, 0.7, 3), Vec3(1.4, 1.4, 1.4), {0.16f, 0.45f, 0.72f});
    builder.box(
        mesh.room, Vec3(87, 1.2, 1), Vec3(2.2, 2.4, 2.2),
        {0.62f, 0.58f, 0.42f}, 0.0f, 0.82f);
    builder.box(mesh.room, Vec3(93, 0.65, -4), Vec3(1.3, 1.3, 1.3), {0.42f, 0.66f, 0.28f});
    builder.box(
        mesh.room, Vec3(82, 2.0, -1), Vec3(0.28, 2.4, 0.28),
        {0.06f, 0.85f, 1.4f}, 1.0f);
    // (The fake sun billboard is gone: the sun is a SunLight + sky dome disc.)

    addRoomShell(
        builder, mesh.room, 100.01, 109.99, -5.0, 5.0,
        fogFloor, fogWall, true, false, false, false, 0.0, 0.0);
    builder.box(
        mesh.room, Vec3(103.2, 0.75, -1.6), Vec3(1.2, 1.5, 1.2),
        {0.48f, 0.30f, 0.18f});
    builder.box(
        mesh.room, Vec3(107.0, 1.0, 1.6), Vec3(1.2, 2.0, 1.2),
        {0.18f, 0.42f, 0.58f});
    builder.box(
        mesh.room, Vec3(108.4, 2.65, 0.0), Vec3(0.10, 0.08, 3.2),
        {0.10f, 0.90f, 1.5f}, 1.0f);

    return mesh;
}



} // namespace VulkanRendererInternal
