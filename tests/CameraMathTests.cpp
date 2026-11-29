#include "Systems/CameraMath.h"

#include <cassert>
#include <cmath>

namespace {
bool close(double a, double b) {
    return std::abs(a - b) < 1e-8;
}
}

int main() {
    const CameraBasis facingForward = cameraBasis(0.0);
    assert(close(facingForward.forwardX, 0.0));
    assert(close(facingForward.forwardZ, -1.0));
    assert(close(facingForward.rightX, 1.0));
    assert(close(facingForward.rightZ, 0.0));

    const double yawAfterTurningRight =
        applyMouseYawDelta(0.0, 100.0, 0.01);
    const CameraBasis turnedRight = cameraBasis(yawAfterTurningRight);
    assert(turnedRight.forwardX > 0.0);
    assert(turnedRight.forwardZ < 0.0);

    const CameraBasis facingLeft = cameraBasis(1.5707963267948966);
    assert(close(facingLeft.forwardX, -1.0));
    assert(close(facingLeft.forwardZ, 0.0));

    const CameraBasis facingRight = cameraBasis(-1.5707963267948966);
    assert(close(facingRight.forwardX, 1.0));
    assert(close(facingRight.forwardZ, 0.0));
}
