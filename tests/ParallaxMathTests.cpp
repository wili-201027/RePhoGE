#include "render/ParallaxMath.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace parallax;

static V3 normalized(V3 v) { const float l = std::sqrt(dot(v, v)); return v * (1.0f / l); }

int main() {
    const V3 n = {0, 0, 1};                       // cara +Z: UV = (x, y) * 0.45
    const float depth = 0.08f;

    // 1) Plano a la altura del polígono (h = 0.5): la UV no cambia, sea cual sea la vista.
    for (V3 v : {V3{0, 0, 1}, normalized({0.5f, 0.2f, 1.0f}), normalized({-1.0f, 0.5f, 0.3f})}) {
        const V2 uv = occlusionUv({0.3f, 0.7f}, n, v, depth, [](V2) { return 0.5f; });
        assert(std::fabs(uv.x - 0.3f) < 1e-4f && std::fabs(uv.y - 0.7f) < 1e-4f);
    }

    // 2) Vista frontal: sin paralaje.
    const V2 front = occlusionUv({1.0f, 2.0f}, n, {0, 0, 1}, depth, [](V2 p) { return 0.5f + 0.4f * std::sin(p.x * 9.0f); });
    assert(std::fabs(front.x - 1.0f) < 1e-4f && std::fabs(front.y - 2.0f) < 1e-4f);

    // 3) Signo físico: plano elevado (h = 1, +depth/2). El punto visto Q = P0 + V*t cae
    //    desplazado hacia el observador: uv = uv0 + g*(depth/2), g = 0.45*pair(V/(V.N) - N).
    const V3 v = normalized({0.6f, -0.3f, 0.7f});
    const V2 raised = occlusionUv({0.0f, 0.0f}, n, v, depth, [](V2) { return 1.0f; });
    const float t = (depth * 0.5f) / dot(n, v);
    const V3 q = v * t;                           // P0 = origen
    assert(std::fabs(raised.x - q.x * kWallUvScale) < 1e-4f);
    assert(std::fabs(raised.y - q.y * kWallUvScale) < 1e-4f);
    // Plano hundido (h = 0): desplazamiento opuesto.
    const V2 sunk = occlusionUv({0.0f, 0.0f}, n, v, depth, [](V2) { return 0.0f; });
    assert(std::fabs(sunk.x + raised.x) < 1e-3f && std::fabs(sunk.y + raised.y) < 1e-3f);

    // 4) Convergencia: contra un heightfield ondulado, el resultado coincide con una
    //    búsqueda de fuerza bruta (4000 pasos) con error de UV pequeño.
    const auto height = [](V2 p) { return 0.5f + 0.35f * std::sin(p.x * 25.0f) * std::cos(p.y * 17.0f); };
    float worst = 0.0f;
    for (float a = 0.0f; a < 6.28f; a += 0.7f) {
        for (float elevation : {0.9f, 0.6f, 0.35f}) {      // 0.35 ~ rasante
            const V3 view = normalized({std::cos(a) * std::cos(elevation), std::sin(a) * std::cos(elevation), std::sin(elevation)});
            const V2 uv0 = {0.2f + a * 0.1f, 0.4f};
            const V2 fast = occlusionUv(uv0, n, view, depth, height);
            const V2 gUv = uvPerHeight(n, view);
            V2 best = uv0;
            for (int i = 0; i <= 4000; ++i) {
                const float d = static_cast<float>(i) / 4000.0f;        // 0 = techo
                const float H = depth * (0.5f - d);
                const V2 p = {uv0.x + gUv.x * H, uv0.y + gUv.y * H};
                if (1.0f - d <= height(p)) { best = p; break; }
            }
            worst = std::max(worst, std::fabs(fast.x - best.x) + std::fabs(fast.y - best.y));
        }
    }
    assert(worst < 4e-3f);

    // 5) Caras no alineadas a ejes (propiedades rotadas): sigue siendo coherente (h=0.5 → identidad).
    const V3 tilted = normalized({0.3f, 0.9f, 0.2f});
    const V2 same = occlusionUv({0.1f, 0.2f}, tilted, normalized({0.2f, 0.8f, 0.4f}), depth, [](V2) { return 0.5f; });
    assert(std::fabs(same.x - 0.1f) < 1e-4f && std::fabs(same.y - 0.2f) < 1e-4f);

    // 6) Vista desde detrás de la cara: sin efecto.
    const V2 back = occlusionUv({0.5f, 0.5f}, n, {0, 0, -1}, depth, [](V2) { return 1.0f; });
    assert(back.x == 0.5f && back.y == 0.5f);

    std::cout << "ParallaxMathTests OK (worst uv error " << worst << ")\n";
}
