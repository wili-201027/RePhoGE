#include "render/ShadowVisibility.h"

#include <cassert>

int main() {
    const Vec3 halfExtent(0.4, 1.5, 0.4);
    const Vec3 direction(0.0, 0.0, -1.0);

    const double inside = projectedBoxSignedDistance(
        Vec3(0.2, 0.0, 0.0), direction, halfExtent);
    const double outside = projectedBoxSignedDistance(
        Vec3(0.6, 0.0, 0.0), direction, halfExtent);

    assert(inside < 0.0);
    assert(outside > 0.0);
}
