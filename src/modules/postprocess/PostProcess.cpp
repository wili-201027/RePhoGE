#include "modules/postprocess/PostProcess.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace postfx {
namespace {
float sat(float x) { return std::max(0.0f, std::min(1.0f, x)); }
}

std::vector<std::size_t> aliasTransientTargets(
    const std::vector<TargetLifetime>& targets) {
    struct Allocation {
        std::uint32_t width;
        std::uint32_t height;
        std::size_t lastUse;
    };

    std::vector<std::size_t> order(targets.size());
    std::iota(order.begin(), order.end(), 0);
    for (const TargetLifetime& target : targets) {
        if (target.width == 0 || target.height == 0 ||
            target.firstWrite > target.lastUse) {
            throw std::invalid_argument("Invalid transient target lifetime");
        }
    }
    std::stable_sort(
        order.begin(), order.end(),
        [&targets](std::size_t a, std::size_t b) {
            return targets[a].firstWrite < targets[b].firstWrite;
        });

    std::vector<Allocation> allocations;
    std::vector<std::size_t> assignment(targets.size());
    for (const std::size_t targetIndex : order) {
        const TargetLifetime& target = targets[targetIndex];
        std::size_t allocationIndex = 0;
        for (; allocationIndex < allocations.size(); ++allocationIndex) {
            Allocation& allocation = allocations[allocationIndex];
            if (allocation.width == target.width &&
                allocation.height == target.height &&
                allocation.lastUse < target.firstWrite) {
                allocation.lastUse = target.lastUse;
                break;
            }
        }
        if (allocationIndex == allocations.size()) {
            allocations.push_back(
                {target.width, target.height, target.lastUse});
        }
        assignment[targetIndex] = allocationIndex;
    }
    return assignment;
}

float luminance(Rgb c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }

Rgb tonemapAces(Rgb c) {
    auto f = [](float x) { return sat((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f)); };
    return {f(c.r), f(c.g), f(c.b)};
}
Rgb tonemapReinhard(Rgb c) { return {c.r / (1 + c.r), c.g / (1 + c.g), c.b / (1 + c.b)}; }

Rgb applyTonemap(Tonemap op, Rgb c, float exposure) {
    c = {c.r * exposure, c.g * exposure, c.b * exposure};
    switch (op) {
    case Tonemap::Reinhard: return tonemapReinhard(c);
    case Tonemap::ACES: return tonemapAces(c);
    case Tonemap::AgXLite: {   // curva sigmoide log-contrast sencilla, suave en highlights
        auto f = [](float x) { const float l = std::log2(std::max(x, 1e-6f) / 0.18f); return sat(1.0f / (1.0f + std::exp(-1.1f * l)) * 1.0f); };
        return {f(c.r), f(c.g), f(c.b)};
    }
    default: return {sat(c.r), sat(c.g), sat(c.b)};
    }
}

Rgb bloomPrefilter(Rgb c, float threshold, float knee) {
    const float brightness = std::max(c.r, std::max(c.g, c.b));
    float soft = brightness - threshold + knee;
    soft = sat(soft / (2.0f * knee + 1e-5f));
    soft = soft * soft * knee;
    const float contribution = std::max(soft, brightness - threshold) / std::max(brightness, 1e-5f);
    return {c.r * contribution, c.g * contribution, c.b * contribution};
}

float vignetteFactor(float u, float v, float intensity, float smoothness) {
    const float dx = u - 0.5f, dy = v - 0.5f;
    const float d = std::sqrt(dx * dx + dy * dy) * 1.41421356f;   // 0 centro, 1 esquina
    const float t = sat((d - (1.0f - smoothness)) / std::max(smoothness, 1e-4f));
    return 1.0f - intensity * t * t * (3.0f - 2.0f * t);
}

Rgb applyGrade(Rgb c, const ColorGrade& g) {
    if (!g.enabled) return c;
    float v[3] = {c.r, c.g, c.b};
    for (int i = 0; i < 3; ++i) {
        v[i] = v[i] * g.gain[i] + g.lift[i] * (1.0f - v[i]);
        v[i] = std::pow(std::max(v[i], 0.0f), 1.0f / std::max(g.gamma[i], 1e-3f));
        v[i] = (v[i] - 0.5f) * g.contrast + 0.5f;
    }
    const float l = luminance({v[0], v[1], v[2]});
    return {l + (v[0] - l) * g.saturation, l + (v[1] - l) * g.saturation, l + (v[2] - l) * g.saturation};
}

std::vector<PassDesc> PostProcessStack::buildPassList(std::uint32_t frameIndex) const {
    std::vector<PassDesc> passes;
    const Settings& s = settings;
    std::string color = "sceneColor";
    if (s.ssao.enabled) {
        PassDesc p; p.name = "ssao"; p.shader = "ssao.frag"; p.inputs = {"depth"}; p.output = "ao"; p.resolutionScale = 0.5f;
        p.push = {s.ssao.radius, s.ssao.bias, s.ssao.intensity, static_cast<float>(s.ssao.samples), static_cast<float>(frameIndex & 15u)};
        p.pushCount = 5; passes.push_back(p);
    }
    if (s.dof.enabled) {
        PassDesc p; p.name = "dof"; p.shader = "dof.frag"; p.inputs = {color, "depth"}; p.output = "dofColor";
        p.push = {s.dof.focusDistance, s.dof.focusRange, s.dof.maxBlurPixels}; p.pushCount = 3; passes.push_back(p);
        color = "dofColor";
    }
    std::string bloomTop;
    if (s.bloom.enabled) {
        const int mips = std::max(2, std::min(8, s.bloom.mips));
        PassDesc pre; pre.name = "bloom_prefilter"; pre.shader = "bloom_prefilter.frag"; pre.inputs = {color};
        pre.output = "bloom0"; pre.resolutionScale = 0.5f;
        pre.push = {s.bloom.threshold, s.bloom.knee}; pre.pushCount = 2; passes.push_back(pre);
        for (int i = 1; i < mips; ++i) {
            PassDesc d; d.name = "bloom_down" + std::to_string(i); d.shader = "bloom_down.frag";
            d.inputs = {"bloom" + std::to_string(i - 1)}; d.output = "bloom" + std::to_string(i);
            d.resolutionScale = 0.5f / static_cast<float>(1 << i); passes.push_back(d);
        }
        std::string bloomAccumulation = "bloom" + std::to_string(mips - 1);
        for (int i = mips - 2; i >= 0; --i) {
            PassDesc u; u.name = "bloom_up" + std::to_string(i); u.shader = "bloom_up.frag";
            u.inputs = {bloomAccumulation, "bloom" + std::to_string(i)};
            u.output = "bloomUp" + std::to_string(i); u.resolutionScale = 0.5f / static_cast<float>(1 << i);
            u.push = {1.0f}; u.pushCount = 1; passes.push_back(u);
            bloomAccumulation = u.output;
        }
        bloomTop = bloomAccumulation;
    }
    PassDesc c; c.name = "composite"; c.shader = "composite.frag";
    c.inputs = {color}; if (!bloomTop.empty()) c.inputs.push_back(bloomTop); if (s.ssao.enabled) c.inputs.push_back("ao");
    c.output = "postColor";
    const uint32_t flags = (s.bloom.enabled ? 1u : 0u) | (s.ssao.enabled ? 2u : 0u) | (s.vignette.enabled ? 4u : 0u) |
                           (s.chroma.enabled ? 8u : 0u) | (s.grain.enabled ? 16u : 0u) | (s.grade.enabled ? 32u : 0u);
    float* P = c.push.data();
    P[0] = s.exposure; P[1] = s.bloom.intensity; P[2] = s.vignette.intensity; P[3] = s.vignette.smoothness;
    P[4] = s.chroma.strength; P[5] = s.grain.amount; P[6] = static_cast<float>(frameIndex & 1023u);
    P[7] = static_cast<float>(static_cast<std::uint32_t>(s.tonemap)); P[8] = static_cast<float>(flags);
    P[9] = s.grade.saturation; P[10] = s.grade.contrast;
    for (int i = 0; i < 3; ++i) { P[11 + i] = s.grade.lift[i]; P[14 + i] = s.grade.gamma[i]; P[17 + i] = s.grade.gain[i]; }
    c.pushCount = 20; passes.push_back(c);
    return passes;
}

}  // namespace postfx
