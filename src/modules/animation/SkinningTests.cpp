#include "modules/animation/Skinning.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

namespace {
anim::SkinMatrix identity() {
    anim::SkinMatrix matrix;
    matrix.elements = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    return matrix;
}
}

int main() {
    anim::Skeleton skeleton;
    skeleton.addJoint("root", -1, anim::Transform{});
    anim::Transform childBind;
    childBind.t = Vec3(0, 2, 0);
    skeleton.addJoint("child", 0, childBind);
    anim::Pose pose = skeleton.bindPose();
    pose[0].t = Vec3(3, 0, 0);
    std::vector<anim::SkinMatrix> palette;
    assert(anim::buildSkinningPalette(skeleton, pose, {identity(), identity()}, palette));
    assert(palette.size() == 2);
    assert(std::abs(palette[1].elements[12] - 3.0f) < 1e-6f);
    assert(std::abs(palette[1].elements[13] - 2.0f) < 1e-6f);
    const auto previousPalette = palette;
    assert(!anim::buildSkinningPalette(skeleton, pose, {identity()}, palette));
    assert(palette.size() == previousPalette.size());
    anim::Skeleton invalidSkeleton;
    invalidSkeleton.addJoint("invalid", 0, anim::Transform{});
    assert(!anim::buildSkinningPalette(
        invalidSkeleton, invalidSkeleton.bindPose(), {identity()}, palette));
    assert(palette.size() == previousPalette.size());

    anim::SkinVertex vertex;
    vertex.position = {1, 2, 3, 1};
    vertex.normal = {0, 1, 0, 0};
    vertex.uv = {0.25f, 0.75f, 0, 0};
    vertex.joints = {0, 1, 0, 0};
    vertex.weights = {0.25f, 0.75f, 0, 0};

    anim::SkinMatrix first = identity();
    anim::SkinMatrix second = identity();
    second.elements[12] = 4.0f;
    std::vector<anim::SkinnedVertex> output;
    assert(anim::skinVertices({vertex}, {first, second}, output));
    assert(output.size() == 1);
    assert(std::abs(output[0].position[0] - 4.0f) < 1e-6f);
    assert(std::abs(output[0].position[1] - 2.0f) < 1e-6f);
    assert(std::abs(output[0].normal[1] - 1.0f) < 1e-6f);
    assert(output[0].uv[0] == vertex.uv[0]);

    vertex.weights = {};
    assert(anim::skinVertices({vertex}, {}, output));
    assert(output[0].position == vertex.position);

    vertex.weights = {1, 0, 0, 0};
    vertex.joints[0] = 2;
    const auto previous = output;
    assert(!anim::skinVertices({vertex}, {first}, output));
    assert(output.size() == previous.size());
    assert(output[0].position == previous[0].position);

    vertex.joints[0] = 0;
    vertex.weights[0] = -1.0f;
    assert(!anim::skinVertices({vertex}, {first}, output));
    std::cout << "SkinningTests OK\n";
}
