#include "render/GpuInstanceTransforms.h"

#include <cassert>
#include <cmath>

using namespace rpge::render;

static bool near(float a, float b, float e = 1e-5f) {
    return std::abs(a-b) <= e;
}

int main() {
    InstanceTransform t;
    t.position = Vec3(3.0, 4.0, 5.0);
    t.scale = Vec3(2.0, 3.0, 4.0);
    t.orientation = Quat::fromAxisAngle(Vec3(0.0, 1.0, 0.0), 1.5707963267948966);

    const auto m = makeInstanceMatrix(t);
    assert(near(m[12], 3.0f) && near(m[13], 4.0f) && near(m[14], 5.0f));
    assert(near(m[3], 0.0f) && near(m[7], 0.0f) && near(m[11], 0.0f));
    assert(near(m[15], 1.0f));
    // Y rotation maps local +X to -Z; local scale is applied before rotation.
    assert(near(m[0], 0.0f));
    assert(near(m[2], -2.0f));
    assert(near(m[5], 3.0f));
    assert(near(m[8], 4.0f));

    InstanceTransformHistory history;
    auto first = history.resolve(17, t);
    assert(!first.hadPrevious);
    assert(first.current == first.previous);

    history.stage(17, t);
    history.commitFrame();
    assert(history.size() == 1);

    InstanceTransform moved = t;
    moved.position = Vec3(8.0, 4.0, 5.0);
    const auto second = history.resolve(17, moved);
    assert(second.hadPrevious);
    assert(near(second.previous[12], 3.0f));
    assert(near(second.current[12], 8.0f));

    history.stage(17, moved);
    history.commitFrame();
    const auto third = history.resolve(17, moved);
    assert(third.hadPrevious);
    assert(near(third.previous[12], 8.0f));

    // Staging a frame with no instance retires its temporal history on commit.
    history.commitFrame();
    assert(history.size() == 0);
    history.reset();
    assert(history.size() == 0);
    return 0;
}
