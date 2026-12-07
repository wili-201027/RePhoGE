#pragma once

#include "modules/animation/Animation.h"

#include <array>
#include <cstdint>
#include <vector>

namespace anim {

struct alignas(16) SkinVertex {
    std::array<float, 4> position{};
    std::array<float, 4> normal{};
    std::array<float, 4> uv{};
    std::array<std::uint32_t, 4> joints{};
    std::array<float, 4> weights{};
};
static_assert(sizeof(SkinVertex) == 80, "SkinVertex must match std430 layout");
static_assert(alignof(SkinVertex) == 16, "SkinVertex must be 16-byte aligned");

struct alignas(16) SkinnedVertex {
    std::array<float, 4> position{};
    std::array<float, 4> normal{};
    std::array<float, 4> uv{};
};
static_assert(sizeof(SkinnedVertex) == 48, "SkinnedVertex must match std430 layout");
static_assert(alignof(SkinnedVertex) == 16, "SkinnedVertex must be 16-byte aligned");

struct alignas(16) GpuSkinnedVertex {
    std::array<float, 4> position{};
    std::array<float, 4> normal{};
    std::array<float, 4> previousPosition{};
};
static_assert(sizeof(GpuSkinnedVertex) == 48, "GPU skinning output must match std430");

struct alignas(16) SkinMatrix {
    std::array<float, 16> elements{};
};
static_assert(sizeof(SkinMatrix) == 64, "SkinMatrix must match GLSL mat4");
static_assert(alignof(SkinMatrix) == 16, "SkinMatrix must be 16-byte aligned");

// Converts the current local skeleton pose to world-space skin matrices.
// inverseBind must contain one column-major inverse-bind matrix per joint.
bool buildSkinningPalette(
    const Skeleton& skeleton,
    const Pose& pose,
    const std::vector<SkinMatrix>& inverseBind,
    std::vector<SkinMatrix>& palette);

// CPU reference/fallback for skinning.comp. Palette matrices are column-major
// and already include each joint's inverse-bind transform.
bool skinVertices(
    const std::vector<SkinVertex>& input,
    const std::vector<SkinMatrix>& palette,
    std::vector<SkinnedVertex>& output);

}  // namespace anim
