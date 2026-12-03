#include "render/VulkanRendererMath.h"

#include "scenes/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace VulkanRendererInternal {
namespace {
constexpr float PI = 3.14159265358979323846f;
}


float halton(std::uint32_t index, std::uint32_t base) {
    float result = 0.0f;
    float fraction = 1.0f;
    while (index > 0) {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
        index /= base;
    }
    return result;
}

Mat4 applyJitter(
    Mat4 matrix,
    float jitterX,
    float jitterY,
    VkExtent2D targetExtent,
    float cameraOffsetX,
    float cameraOffsetY) {
    const float clipJitterX =
        2.0f * (jitterX + cameraOffsetX) /
        static_cast<float>(targetExtent.width);
    const float clipJitterY =
        2.0f * (jitterY + cameraOffsetY) /
        static_cast<float>(targetExtent.height);
    for (std::size_t column = 0; column < 4; ++column) {
        const std::size_t offset = column * 4;
        matrix.values[offset] += clipJitterX * matrix.values[offset + 3];
        matrix.values[offset + 1] += clipJitterY * matrix.values[offset + 3];
    }
    return matrix;
}

Mat4 multiply(const Mat4& left, const Mat4& right) {
    Mat4 result;
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            for (int k = 0; k < 4; ++k) {
                result.values[column * 4 + row] +=
                    left.values[k * 4 + row] *
                    right.values[column * 4 + k];
            }
        }
    }
    return result;
}

Mat4 makeView(const Vec3& position, const CameraFrame& camera) {
    const float right[3] = {
        static_cast<float>(camera.right.x),
        static_cast<float>(camera.right.y),
        static_cast<float>(camera.right.z)
    };
    const float up[3] = {
        static_cast<float>(camera.up.x),
        static_cast<float>(camera.up.y),
        static_cast<float>(camera.up.z)
    };
    const float back[3] = {
        static_cast<float>(-camera.forward.x),
        static_cast<float>(-camera.forward.y),
        static_cast<float>(-camera.forward.z)
    };
    Mat4 view;
    view.values[0] = right[0];
    view.values[4] = right[1];
    view.values[8] = right[2];
    view.values[12] = static_cast<float>(
        -(right[0] * position.x + right[1] * position.y + right[2] * position.z));
    view.values[1] = up[0];
    view.values[5] = up[1];
    view.values[9] = up[2];
    view.values[13] = static_cast<float>(
        -(up[0] * position.x + up[1] * position.y + up[2] * position.z));
    view.values[2] = back[0];
    view.values[6] = back[1];
    view.values[10] = back[2];
    view.values[14] = static_cast<float>(
        -(back[0] * position.x + back[1] * position.y + back[2] * position.z));
    view.values[15] = 1.0f;
    return view;
}

Mat4 makeProjection(std::uint32_t width, std::uint32_t height) {
    const float f = 1.0f / std::tan(PI / 6.0f);
    const float aspect = static_cast<float>(width) / static_cast<float>(height);

    Mat4 projection;
    projection.values[0] = f / aspect;
    projection.values[5] = -f;
    projection.values[10] =
        CAMERA_FAR_PLANE / (CAMERA_NEAR_PLANE - CAMERA_FAR_PLANE);
    projection.values[11] = -1.0f;
    projection.values[14] =
        (CAMERA_FAR_PLANE * CAMERA_NEAR_PLANE) /
        (CAMERA_NEAR_PLANE - CAMERA_FAR_PLANE);
    return projection;
}

Mat4 makeViewProjection(
    const Vec3& position,
    const CameraFrame& camera,
    std::uint32_t width,
    std::uint32_t height) {
    return multiply(makeProjection(width, height), makeView(position, camera));
}

std::array<float, 2> cameraMotionCompensation(
    const Vec3& currentPosition,
    const CameraFrame& currentCamera,
    const Vec3& previousPosition,
    const CameraFrame& previousCamera,
    VkExtent2D renderExtent,
    VkExtent2D projectionExtent) {
    constexpr double anchorDistance = 10.0;
    constexpr float maxCompensationPixels = 1.5f;
    const Vec3 anchor = qmath::add(
        previousPosition,
        qmath::scale(previousCamera.forward, anchorDistance));
    const Mat4 viewProjection = makeViewProjection(
        currentPosition, currentCamera,
        projectionExtent.width, projectionExtent.height);
    const float x =
        static_cast<float>(anchor.x) * viewProjection.values[0] +
        static_cast<float>(anchor.y) * viewProjection.values[4] +
        static_cast<float>(anchor.z) * viewProjection.values[8] +
        viewProjection.values[12];
    const float y =
        static_cast<float>(anchor.x) * viewProjection.values[1] +
        static_cast<float>(anchor.y) * viewProjection.values[5] +
        static_cast<float>(anchor.z) * viewProjection.values[9] +
        viewProjection.values[13];
    const float w =
        static_cast<float>(anchor.x) * viewProjection.values[3] +
        static_cast<float>(anchor.y) * viewProjection.values[7] +
        static_cast<float>(anchor.z) * viewProjection.values[11] +
        viewProjection.values[15];
    if (w <= 1e-3f) return {0.0f, 0.0f};

    const float offsetX = -(x / w) * 0.5f *
        static_cast<float>(renderExtent.width);
    const float offsetY = -(y / w) * 0.5f *
        static_cast<float>(renderExtent.height);
    return {
        std::max(-maxCompensationPixels,
            std::min(maxCompensationPixels, offsetX)),
        std::max(-maxCompensationPixels,
            std::min(maxCompensationPixels, offsetY))
    };
}


} // namespace VulkanRendererInternal
