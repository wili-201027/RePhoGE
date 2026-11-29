#include "Systems/GravityConfig.h"

#include <cassert>
#include <cmath>

namespace {
bool close(double a, double b) {
    return std::abs(a - b) < 1e-8;
}
}

int main() {
    GravityConfig gravity;
    gravity.load("config/gravity.cfg");

    assert(close(gravity.direction().x, 0.0));
    assert(close(gravity.direction().y, -1.0));
    assert(close(gravity.direction().z, 0.0));
    assert(close(gravity.strength(), 9.81));
    assert(close(gravity.up().y, 1.0));
    assert(close(gravity.acceleration().y, -9.81));
}
