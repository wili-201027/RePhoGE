#include "modules/physicsx/PhysicsShowcase.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>

int main() {
    physicsx::PhysicsShowcase show(Vec3(86, 0, -8), 0.0, 8);
    const std::size_t initial = show.mesh().size();
    assert(initial > 1000 && initial % 3 == 0);
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 60 * 14; ++i) {                      // 14 s simulados (2 roturas)
        show.step(1.0 / 60.0);
        for (const physicsx::RenderVertex& v : show.mesh()) {
            assert(std::isfinite(v.position[0]) && std::isfinite(v.position[1]) && std::isfinite(v.position[2]));
            assert(v.position[1] > -0.5f && v.position[1] < 6.0f);       // nada atraviesa el suelo ni sale volando
            assert(std::isfinite(v.positionDelta[0]) && std::abs(v.positionDelta[1]) < 1.0f);
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    assert(show.car().position.y > 0.2 && show.car().position.y < 2.0);   // el coche se apoya sobre el suelo
    assert(std::hypot(show.car().position.x - 86.0, show.car().position.z + 8.0) < 14.0);   // conduce en círculos cerca
    assert(show.cloth().maxStretchRatio() < 1.15);
    assert(show.shardCount() > 3);
    std::cout << "PhysicsShowcaseTests OK (" << ms / (60 * 14) << " ms/frame, " << show.mesh().size() << " verts)\n";
}