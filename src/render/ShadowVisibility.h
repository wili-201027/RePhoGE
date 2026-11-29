#pragma once

#include "physics/Vec3.h"

#include <algorithm>
#include <cmath>

inline double projectedBoxSignedDistance(
    const Vec3& pointOffset,
    const Vec3& rayDirection,
    const Vec3& halfExtent) {
    const Vec3 referenceAxis = std::abs(rayDirection.y) < 0.9
        ? Vec3(0.0, 1.0, 0.0)
        : Vec3(1.0, 0.0, 0.0);
    Vec3 tangent(
        rayDirection.y * referenceAxis.z -
            rayDirection.z * referenceAxis.y,
        rayDirection.z * referenceAxis.x -
            rayDirection.x * referenceAxis.z,
        rayDirection.x * referenceAxis.y -
            rayDirection.y * referenceAxis.x);
    const double tangentLength = std::sqrt(
        tangent.x * tangent.x +
        tangent.y * tangent.y +
        tangent.z * tangent.z);
    tangent = Vec3(
        tangent.x / tangentLength,
        tangent.y / tangentLength,
        tangent.z / tangentLength);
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
