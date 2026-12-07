#include "modules/postprocess/PostProcess.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>

using namespace postfx;

int main() {
    const auto targetAllocations = aliasTransientTargets({
        {64, 64, 0, 2},
        {64, 64, 1, 1},
        {64, 64, 3, 5},
        {64, 64, 3, 4},
        {32, 32, 3, 4}
    });
    assert(targetAllocations.size() == 5);
    assert(targetAllocations[0] == targetAllocations[2]);
    assert(targetAllocations[1] == targetAllocations[3]);
    assert(targetAllocations[0] != targetAllocations[1]);
    assert(targetAllocations[4] != targetAllocations[1]);

    // Tonemap: f(0)=0, monótono, acotado en [0,1]
    for (Tonemap op : {Tonemap::Reinhard, Tonemap::ACES, Tonemap::AgXLite}) {
        float prev = -1.0f;
        for (float x = 0.0f; x <= 64.0f; x += 0.25f) {
            const Rgb c = applyTonemap(op, {x, x, x}, 1.0f);
            assert(c.g >= prev - 1e-6f && c.g >= 0.0f && c.g <= 1.0f);
            prev = c.g;
        }
    }
    assert(applyTonemap(Tonemap::ACES, {0, 0, 0}, 1.0f).r == 0.0f);
    assert(applyTonemap(Tonemap::ACES, {100, 100, 100}, 1.0f).r > 0.99f);
    assert(std::abs(applyTonemap(Tonemap::Reinhard, {1, 1, 1}, 1.0f).r - 0.5f) < 1e-6f);
    assert(applyTonemap(Tonemap::ACES, {0.5f, 0.5f, 0.5f}, 2.0f).r > applyTonemap(Tonemap::ACES, {0.5f, 0.5f, 0.5f}, 1.0f).r);   // exposición

    // Prefiltro de bloom: bajo el umbral no aporta; por encima conserva el tono
    const Rgb dark = bloomPrefilter({0.2f, 0.2f, 0.2f}, 1.0f, 0.1f);
    assert(dark.r == 0.0f);
    const Rgb bright = bloomPrefilter({4.0f, 2.0f, 1.0f}, 1.0f, 0.1f);
    assert(bright.r > 2.5f && std::abs(bright.r / bright.g - 2.0f) < 1e-4f);
    float last = -1.0f;
    for (float b = 0.0f; b < 3.0f; b += 0.05f) {
        const float v = bloomPrefilter({b, b, b}, 1.0f, 0.5f).r;
        assert(v >= last - 1e-6f); last = v;       // la rodilla suave es monótona
    }

    // Viñeta: 1 en el centro, menor en la esquina, sin salirse de [1-intensity, 1]
    assert(std::abs(vignetteFactor(0.5f, 0.5f, 0.5f, 0.6f) - 1.0f) < 1e-6f);
    assert(std::abs(vignetteFactor(0.0f, 0.0f, 0.5f, 0.6f) - 0.5f) < 1e-5f);

    // Grading neutro = identidad; saturación 0 = gris
    ColorGrade neutral;
    const Rgb id = applyGrade({0.3f, 0.5f, 0.7f}, neutral);
    assert(std::abs(id.r - 0.3f) < 1e-5f && std::abs(id.b - 0.7f) < 1e-5f);
    ColorGrade grey; grey.saturation = 0.0f;
    const Rgb g = applyGrade({0.9f, 0.1f, 0.4f}, grey);
    assert(std::abs(g.r - g.g) < 1e-5f && std::abs(g.g - g.b) < 1e-5f);

    // Lista de pasadas: orden, dependencias y escalas
    PostProcessStack stack;
    stack.settings.ssao.enabled = true;
    stack.settings.dof.enabled = true;
    stack.settings.bloom.mips = 5;
    auto passes = stack.buildPassList(3);
    assert(passes.front().name == "ssao" && passes.back().name == "composite");
    const auto bloomUp2 = std::find_if(
        passes.begin(), passes.end(),
        [](const PassDesc& pass) { return pass.name == "bloom_up2"; });
    const auto bloomUp1 = std::find_if(
        passes.begin(), passes.end(),
        [](const PassDesc& pass) { return pass.name == "bloom_up1"; });
    assert(bloomUp2 != passes.end() && bloomUp1 != passes.end());
    assert(bloomUp1->inputs[0] == bloomUp2->output);
    int ups = 0, downs = 0;
    for (const PassDesc& p : passes) { ups += p.name.rfind("bloom_up", 0) == 0; downs += p.name.rfind("bloom_down", 0) == 0; }
    assert(downs == 4 && ups == 4);                          // 5 mips => 4 bajadas y 4 subidas
    assert(passes.back().output == "postColor" && passes.back().pushCount == 20);
    assert(passes.back().inputs[0] == "dofColor");          // el composite lee la salida del DoF
    for (const PassDesc& p : passes) assert(p.resolutionScale > 0.0f && p.resolutionScale <= 1.0f);
    PostProcessStack off; off.settings.bloom.enabled = false; off.settings.vignette.enabled = false;
    auto minimal = off.buildPassList();
    assert(minimal.size() == 1 && static_cast<unsigned>(minimal[0].push[8]) == 32u);   // solo grading activo
    std::cout << "PostProcessTests OK (" << passes.size() << " passes)\n";
}
