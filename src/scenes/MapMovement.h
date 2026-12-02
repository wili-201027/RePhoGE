#pragma once

#include "physics/Vec3.h"

#include <algorithm>
#include <cmath>

// Pure movement-constraint helpers for the test maps (no GLFW dependency so
// they can be unit tested).
namespace mapmove {

inline double clampValue(double value, double minimum, double maximum) {
    return std::max(minimum, std::min(maximum, value));
}

inline bool crossesDoorway(
    double previous, double next, double plane,
    double alongPrevious, double alongNext,
    double verticalPrevious, double verticalNext,
    double halfWidth, double doorCenter) {
    const double denominator = next - previous;
    if (std::abs(denominator) < 1e-8) return false;
    const double fraction = (plane - previous) / denominator;
    const double along = alongPrevious + (alongNext - alongPrevious) * fraction;
    const double vertical =
        verticalPrevious + (verticalNext - verticalPrevious) * fraction;
    return std::abs(along - doorCenter) <= halfWidth &&
        vertical >= 0.4 && vertical <= 2.6;
}

constexpr double FOG_DOOR_PLANE = 100.0;
constexpr double WALL_SKIN = 0.05;

// Open lighting lab (x in [60,100]) plus the fog chamber (x in [100,110]).
//
// Bug fixed here: the lab used to clamp x to 99.75 *after* the doorway test.
// Since one frame moves at most ~0.2 units, the player could never reach
// x >= 100 and therefore could never cross the door into the fog chamber.
// The lab is now clamped to just short of the wall (99.95) so the door
// crossing test can fire.
inline Vec3 constrainOpenLighting(const Vec3& previous, Vec3 next) {
    const bool crossedDoor = crossesDoorway(
        previous.x, next.x, FOG_DOOR_PLANE,
        previous.z, next.z, previous.y, next.y, 1.3, 0.0);
    if (previous.x < FOG_DOOR_PLANE && next.x >= FOG_DOOR_PLANE && !crossedDoor) {
        next.x = FOG_DOOR_PLANE - WALL_SKIN;
    } else if (previous.x >= FOG_DOOR_PLANE && next.x < FOG_DOOR_PLANE && !crossedDoor) {
        next.x = FOG_DOOR_PLANE + WALL_SKIN;
    }
    if (next.x >= FOG_DOOR_PLANE) {
        next.x = clampValue(next.x, 100.05, 109.75);
        next.y = clampValue(next.y, 0.2, 2.8);
        next.z = clampValue(next.z, -4.75, 4.75);
    } else {
        next.x = clampValue(next.x, 60.25, FOG_DOOR_PLANE - WALL_SKIN);
        next.y = clampValue(next.y, 0.2, 16.0);
        next.z = clampValue(next.z, -17.5, 17.5);
    }
    return next;
}

}  // namespace mapmove
