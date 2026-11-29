#pragma once

#include "physics/Vec3.h"

#include <algorithm>
#include <cmath>

inline double projectedBoxSignedDistance(
    const Vec3& pointOffset,
    const Vec3& rayDirection,
    const Vec3& halfExtent) {
    auto makeTangent = [](const Vec3& dir, const Vec3& refAxis) -> Vec3 {
        Vec3 t(
            dir.y * refAxis.z - dir.z * refAxis.y,
            dir.z * refAxis.x - dir.x * refAxis.z,
            dir.x * refAxis.y - dir.y * refAxis.x);
        const double len = std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z);
        if (len < 1e-8) {
            return Vec3(0.0, 0.0, 0.0);
        }
        return Vec3(t.x / len, t.y / len, t.z / len);
    };

    const Vec3 primaryAxis = std::abs(rayDirection.y) < 0.9
        ? Vec3(0.0, 1.0, 0.0)
        : Vec3(1.0, 0.0, 0.0);
    Vec3 tangent = makeTangent(rayDirection, primaryAxis);
    if (tangent.x == 0.0 && tangent.y == 0.0 && tangent.z == 0.0) {
        const Vec3 fallbackAxis = (std::abs(rayDirection.z) < 0.9)
            ? Vec3(0.0, 0.0, 1.0)
            : Vec3(1.0, 0.0, 0.0);
        tangent = makeTangent(rayDirection, fallbackAxis);
    }
    const Vec3 bitangent(
        rayDirection.y * tangent.z - rayDirection.z * tangent.y,
        rayDirection.z * tangent.x - rayDirection.x * tangent.z,
        rayDirection.x * tangent.y - rayDirection.y * tangent.x);

    const double halfWidth =
        std::abs(tangent.x) * halfExtent.x +
        std::abs(tangent.y) * halfExtent.y +
        std::abs(tangent.z) * halfExtent.z;
    const double halfHeight =
        std::abs(bitangent.x) * halfExtent.x +
        std::abs(bitangent.y) * halfExtent.y +
        std::abs(bitangent.z) * halfExtent.z;
    const double localX =
        pointOffset.x * tangent.x +
        pointOffset.y * tangent.y +
        pointOffset.z * tangent.z;
    const double localY =
        pointOffset.x * bitangent.x +
        pointOffset.y * bitangent.y +
        pointOffset.z * bitangent.z;
    return std::max(
        std::abs(localX) - halfWidth,
        std::abs(localY) - halfHeight);
}
