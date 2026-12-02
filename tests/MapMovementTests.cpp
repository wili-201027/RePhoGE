#include "scenes/MapMovement.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main() {
    // Walk straight through the fog door (z = 0, eye height 1.6) at max speed.
    Vec3 position(80.0, 1.6, 0.0);
    for (int frame = 0; frame < 400; ++frame) {
        const Vec3 previous = position;
        position.x += 0.2;
        position = mapmove::constrainOpenLighting(previous, position);
        if (position.x >= 100.0) break;
    }
    assert(position.x >= 100.05);   // regression: used to stall at 99.75

    // Keep walking: the player stays inside the chamber bounds.
    for (int frame = 0; frame < 200; ++frame) {
        const Vec3 previous = position;
        position.x += 0.2;
        position = mapmove::constrainOpenLighting(previous, position);
    }
    assert(position.x <= 109.75 && position.x >= 100.05);

    // Come back out through the same door.
    for (int frame = 0; frame < 200; ++frame) {
        const Vec3 previous = position;
        position.x -= 0.2;
        position = mapmove::constrainOpenLighting(previous, position);
    }
    assert(position.x < 100.0 && position.x >= 60.25);

    // Away from the door (z = 3) the wall still blocks.
    Vec3 blocked(90.0, 1.6, 3.0);
    for (int frame = 0; frame < 200; ++frame) {
        const Vec3 previous = blocked;
        blocked.x += 0.2;
        blocked = mapmove::constrainOpenLighting(previous, blocked);
    }
    assert(blocked.x < 100.0 && blocked.x > 99.9);

    // Crouching below / jumping above the opening also cannot pass.
    Vec3 high(99.9, 2.8, 0.0);
    high = mapmove::constrainOpenLighting(Vec3(99.9, 2.8, 0.0), Vec3(100.1, 2.8, 0.0));
    assert(high.x < 100.0);
}
