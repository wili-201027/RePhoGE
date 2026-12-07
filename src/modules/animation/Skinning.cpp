#include "modules/animation/Skinning.h"

#include <cmath>
#include <limits>

namespace anim {
namespace {

SkinMatrix multiply(const SkinMatrix& left, const SkinMatrix& right) {
    SkinMatrix result;
    for (std::size_t column = 0; column < 4; ++column) {
        for (std::size_t row = 0; row < 4; ++row) {
            for (std::size_t inner = 0; inner < 4; ++inner) {
                result.elements[column * 4 + row] +=
                    left.elements[inner * 4 + row] *
                    right.elements[column * 4 + inner];
            }
        }
    }
    return result;
}

bool toMatrix(const Transform& value, SkinMatrix& matrix) {
    const Quat rotation = value.r.normalized();
    const double xx = rotation.x * rotation.x;
    const double yy = rotation.y * rotation.y;
    const double zz = rotation.z * rotation.z;
    const double xy = rotation.x * rotation.y;
    const double xz = rotation.x * rotation.z;
    const double yz = rotation.y * rotation.z;
    const double wx = rotation.w * rotation.x;
    const double wy = rotation.w * rotation.y;
    const double wz = rotation.w * rotation.z;
    const double elements[16] = {
        (1.0 - 2.0 * (yy + zz)) * value.s.x,
        (2.0 * (xy + wz)) * value.s.x,
        (2.0 * (xz - wy)) * value.s.x,
        0.0,
        (2.0 * (xy - wz)) * value.s.y,
        (1.0 - 2.0 * (xx + zz)) * value.s.y,
        (2.0 * (yz + wx)) * value.s.y,
        0.0,
        (2.0 * (xz + wy)) * value.s.z,
        (2.0 * (yz - wx)) * value.s.z,
        (1.0 - 2.0 * (xx + yy)) * value.s.z,
        0.0,
        value.t.x,
        value.t.y,
        value.t.z,
        1.0
    };
    for (std::size_t index = 0; index < matrix.elements.size(); ++index) {
        if (!std::isfinite(elements[index]) ||
            std::abs(elements[index]) > std::numeric_limits<float>::max()) {
            return false;
        }
        matrix.elements[index] = static_cast<float>(elements[index]);
    }
    return true;
}

std::array<float, 4> transform(
    const SkinMatrix& matrix,
    const std::array<float, 4>& vector) {
    std::array<float, 4> result{};
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            result[row] += matrix.elements[column * 4 + row] * vector[column];
        }
    }
    return result;
}

bool finite(const SkinVertex& vertex) {
    for (float value : vertex.position) {
        if (!std::isfinite(value)) return false;
    }
    for (float value : vertex.normal) {
        if (!std::isfinite(value)) return false;
    }
    for (float value : vertex.uv) {
        if (!std::isfinite(value)) return false;
    }
    for (float weight : vertex.weights) {
        if (!std::isfinite(weight) || weight < 0.0f) return false;
    }
    return true;
}

}  // namespace

bool buildSkinningPalette(
    const Skeleton& skeleton,
    const Pose& pose,
    const std::vector<SkinMatrix>& inverseBind,
    std::vector<SkinMatrix>& palette) {
    if (pose.size() != skeleton.size() || inverseBind.size() != skeleton.size()) {
        return false;
    }
    for (std::size_t joint = 0; joint < skeleton.size(); ++joint) {
        const int parent = skeleton.joint(static_cast<int>(joint)).parent;
        if (parent < -1 || parent >= static_cast<int>(joint)) return false;
    }

    Pose worldPose;
    skeleton.toWorld(pose, worldPose);
    std::vector<SkinMatrix> result(skeleton.size());
    for (std::size_t joint = 0; joint < skeleton.size(); ++joint) {
        SkinMatrix worldMatrix;
        if (!toMatrix(worldPose[joint], worldMatrix)) return false;
        result[joint] = multiply(worldMatrix, inverseBind[joint]);
        for (float value : result[joint].elements) {
            if (!std::isfinite(value)) return false;
        }
    }
    palette.swap(result);
    return true;
}

bool skinVertices(
    const std::vector<SkinVertex>& input,
    const std::vector<SkinMatrix>& palette,
    std::vector<SkinnedVertex>& output) {
    for (const SkinVertex& vertex : input) {
        if (!finite(vertex)) return false;
        float weightSum = 0.0f;
        for (std::size_t influence = 0; influence < vertex.weights.size(); ++influence) {
            weightSum += vertex.weights[influence];
            if (vertex.weights[influence] > 0.0f &&
                vertex.joints[influence] >= palette.size()) {
                return false;
            }
        }
        if (!std::isfinite(weightSum)) return false;
        for (std::size_t influence = 0; influence < vertex.weights.size(); ++influence) {
            if (vertex.weights[influence] == 0.0f) continue;
            for (float value :
                 palette[vertex.joints[influence]].elements) {
                if (!std::isfinite(value)) return false;
            }
        }
    }

    std::vector<SkinnedVertex> result;
    result.reserve(input.size());
    for (const SkinVertex& vertex : input) {
        float weightSum = 0.0f;
        for (float weight : vertex.weights) weightSum += weight;

        SkinnedVertex skinned{};
        if (weightSum <= 1e-7f) {
            skinned.position = vertex.position;
            skinned.normal = vertex.normal;
            skinned.uv = vertex.uv;
            result.push_back(skinned);
            continue;
        }

        std::array<float, 4> position{};
        std::array<float, 4> normal{};
        for (std::size_t influence = 0; influence < vertex.weights.size(); ++influence) {
            const float weight = vertex.weights[influence] / weightSum;
            if (weight == 0.0f) continue;
            const SkinMatrix& matrix = palette[vertex.joints[influence]];
            const std::array<float, 4> transformedPosition =
                transform(matrix, vertex.position);
            const std::array<float, 4> transformedNormal =
                transform(matrix, {vertex.normal[0], vertex.normal[1],
                                   vertex.normal[2], 0.0f});
            for (std::size_t component = 0; component < 4; ++component) {
                position[component] += transformedPosition[component] * weight;
                normal[component] += transformedNormal[component] * weight;
            }
        }
        for (float value : position) {
            if (!std::isfinite(value)) return false;
        }
        for (float value : normal) {
            if (!std::isfinite(value)) return false;
        }

        const float normalLength = std::sqrt(
            normal[0] * normal[0] + normal[1] * normal[1] +
            normal[2] * normal[2]);
        const std::array<float, 3> fallbackNormal = {
            vertex.normal[0], vertex.normal[1], vertex.normal[2]
        };
        const float fallbackLength = std::sqrt(
            fallbackNormal[0] * fallbackNormal[0] +
            fallbackNormal[1] * fallbackNormal[1] +
            fallbackNormal[2] * fallbackNormal[2]);
        skinned.position = {position[0], position[1], position[2], 1.0f};
        if (normalLength > 1e-20f) {
            skinned.normal = {
                normal[0] / normalLength,
                normal[1] / normalLength,
                normal[2] / normalLength,
                0.0f
            };
        } else if (fallbackLength > 1e-20f) {
            skinned.normal = {
                fallbackNormal[0] / fallbackLength,
                fallbackNormal[1] / fallbackLength,
                fallbackNormal[2] / fallbackLength,
                0.0f
            };
        } else {
            skinned.normal = {0.0f, 1.0f, 0.0f, 0.0f};
        }
        skinned.uv = vertex.uv;
        result.push_back(skinned);
    }
    output.swap(result);
    return true;
}

}  // namespace anim
