#pragma once

#include "render/VulkanRendererTypes.h"

#include <array>
#include <cstdint>
#include <vulkan/vulkan.h>

struct CameraFrame;
struct Vec3;

namespace VulkanRendererInternal {

float halton(std::uint32_t index, std::uint32_t base);
Mat4 applyJitter(
    Mat4 matrix,
    float jitterX,
    float jitterY,
    VkExtent2D targetExtent,
    float cameraOffsetX = 0.0f,
    float cameraOffsetY = 0.0f);
Mat4 multiply(const Mat4& left, const Mat4& right);
Mat4 makeView(const Vec3& position, const CameraFrame& camera);
Mat4 makeProjection(std::uint32_t width, std::uint32_t height);
Mat4 makeViewProjection(
    const Vec3& position,
    const CameraFrame& camera,
    std::uint32_t width,
    std::uint32_t height);
std::array<float, 2> cameraMotionCompensation(
    const Vec3& currentPosition,
    const CameraFrame& currentCamera,
    const Vec3& previousPosition,
    const CameraFrame& previousCamera,
    VkExtent2D renderExtent,
    VkExtent2D projectionExtent);

}
