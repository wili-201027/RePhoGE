#include "render/AdaptiveRenderQuality.h"

#include <cassert>
#include <cmath>

using namespace rpge::render;

int main() {
    AdaptiveRenderQualityConfig config;
    config.targetGpuMilliseconds = 16.0;
    config.decreaseThreshold = 1.05;
    config.increaseThreshold = 0.75;
    config.framesToDecrease = 3;
    config.framesToIncrease = 4;
    config.cooldownFrames = 2;
    config.smoothing = 1.0;
    config.minimumLevel = 0;
    config.maximumLevel = 2;

    AdaptiveRenderQualityController controller(config);
    controller.reset(1);

    // Invalid timing samples must not change quality.
    assert(!controller.observe(0.0).changed);
    assert(!controller.observe(NAN).changed);
    assert(controller.level() == 1);

    assert(!controller.observe(20.0).changed);
    assert(!controller.observe(20.0).changed);
    const auto down = controller.observe(20.0);
    assert(down.changed && down.level == 0);
    assert(controller.cooldownRemaining() == 2);

    // Cooldown prevents immediate oscillation.
    assert(!controller.observe(5.0).changed);
    assert(!controller.observe(5.0).changed);
    assert(!controller.observe(5.0).changed);
    assert(!controller.observe(5.0).changed);
    assert(controller.level() == 0);

    // Sustained headroom increases quality one level at a time.
    controller.reset(0);
    for (int i = 0; i < 3; ++i)
        assert(!controller.observe(8.0).changed);
    const auto up = controller.observe(8.0);
    assert(up.changed && up.level == 1);

    // Bounds are enforced.
    controller.reset(2);
    for (int i = 0; i < 20; ++i)
        controller.observe(30.0);
    assert(controller.level() == 0);

    controller.reset(0);
    for (int i = 0; i < 200; ++i)
        controller.observe(1.0);
    assert(controller.level() <= 2);

    AdaptiveRenderQualityConfig invalid;
    invalid.targetGpuMilliseconds = -1.0;
    invalid.smoothing = 4.0;
    AdaptiveRenderQualityController sanitized(invalid);
    assert(std::isfinite(sanitized.observe(16.0).smoothedGpuMilliseconds));
    return 0;
}
