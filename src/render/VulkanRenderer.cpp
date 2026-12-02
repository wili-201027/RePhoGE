#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <vulkan/vulkan.h>

#include "VulkanRenderer.h"
#include "scenes/Scene.h"
#include "render/ShadowVisibility.h"
#include "render/VirtualGeometry.h"
#include "lighting/Environment.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
constexpr std::size_t MAX_FRAMES_IN_FLIGHT = 2;
constexpr std::size_t MAX_RENDER_ROOMS = 10;
constexpr std::size_t TERRAIN_ROOM = 8;
constexpr std::size_t TERRAIN_TRIANGLE_BUDGET = 24000;
constexpr float PI = 3.14159265358979323846f;
constexpr float TFF_INDIRECT_INTENSITY = 3.0f;
constexpr float CAMERA_NEAR_PLANE = 0.08f;
constexpr float CAMERA_FAR_PLANE = 100.0f;
constexpr double LIGHTING_GRID_SPACING = 1.0;
constexpr double RENDER_CHUNK_SIZE = 4.0;
constexpr std::size_t MAX_LIGHTING_LIGHTS = 32;
constexpr std::size_t MAX_LIGHTING_OCCLUDERS = 64;
constexpr std::size_t MAX_PREV_MVP_PASSES = 8;
constexpr std::uint32_t GPU_TIMESTAMP_COUNT = 4;
constexpr std::array<float, 3> INTERNAL_RENDER_SCALES = {
    0.50f, 0.75f, 1.00f
};
constexpr std::array<const char*, 3> INTERNAL_RENDER_SCALE_LABELS = {
    "50 PCT", "75 PCT", "100 PCT"
};
constexpr std::uint32_t SURFACE_MAP_SIZE = 128;
constexpr std::uint32_t ENVIRONMENT_MAP_SIZE = 64;
constexpr std::uint32_t IRRADIANCE_MAP_SIZE = 16;
constexpr std::uint32_t BRDF_LUT_SIZE = 64;
constexpr std::uint32_t PREFILTER_MIP_LEVELS = 7;

struct Vertex {
    float position[3];
    float normal[3];
    float color[3];
    float emissive;
    float alpha;
    float indirectColor[3];
    float roomId;
    float pbrProperties[4];
    float surfaceEffects[4];
    float textureOrigin[3];
};

struct PushConstants {
    float mvp[16];
    float clipPlane[4];
    std::uint32_t clipEnabled;
    std::uint32_t debugMode;
    float depthParams[2];
    float cameraPosition[4];
    std::uint32_t passIndex;
};
static_assert(sizeof(PushConstants) == 116, "Unexpected Vulkan push constant size");

struct TaauPushConstants {
    float jitterLowRes[2];
    float previousJitterLowRes[2];
    float lowResSize[2];
    float highResSize[2];
    std::uint32_t historyValid;
    std::uint32_t debugMode;
};
static_assert(sizeof(TaauPushConstants) == 40, "Unexpected TAAU push constant size");

struct PostProcessPushConstants {
    float exposure;
    std::uint32_t diagnosticMode;
    std::uint32_t fxaaEnabled;
};
static_assert(
    sizeof(PostProcessPushConstants) == 12,
    "Unexpected post-process push constant size");

struct alignas(16) GpuLightData {
    float positionEnergy[4];
    float colorRadius[4];
    float parameters[4];       // x cutoff, y role, z cosInner (spot), w cosOuter (spot)
    std::int32_t metadata[4];  // x room, y portal index, z role, w type (0 point, 1 sun, 2 spot)
    float direction[4];        // xyz: direction the light travels
};
static_assert(sizeof(GpuLightData) == 80, "Unexpected GPU light layout");

struct alignas(16) GpuOccluderData {
    float minimum[4];
    float maximum[4];
    std::int32_t metadata[4];
};
static_assert(sizeof(GpuOccluderData) == 48, "Unexpected GPU occluder layout");

struct alignas(16) GpuPortalData {
    float centerYaw[4];
    float extents[4];
};
static_assert(sizeof(GpuPortalData) == 32, "Unexpected GPU portal layout");

struct alignas(16) GpuLightingData {
    float prevMvps[MAX_PREV_MVP_PASSES][16];
    std::int32_t counts[4];
    GpuLightData lights[MAX_LIGHTING_LIGHTS];
    GpuOccluderData occluders[MAX_LIGHTING_OCCLUDERS];
    GpuPortalData portals[2];
    // Three vec4 per room (see lighting::FogGpuData). counts[2] = sky room mask.
    float fogParams[MAX_RENDER_ROOMS * 3][4];
};

struct Mat4 {
    float values[16] = {};
};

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
    float cameraOffsetX = 0.0f,
    float cameraOffsetY = 0.0f) {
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

struct MeshData {
    std::vector<Vertex> room;
    std::vector<Vertex> portals;
    std::vector<Vertex> mirrors;
    std::vector<Vertex> glass;
};

void checkVk(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(
            std::string(operation) + " failed with VkResult " +
            std::to_string(static_cast<int>(result)));
    }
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
    VkExtent2D renderExtent) {
    constexpr double anchorDistance = 10.0;
    constexpr float maxCompensationPixels = 1.5f;
    const Vec3 anchor = qmath::add(
        previousPosition,
        qmath::scale(previousCamera.forward, anchorDistance));
    const Mat4 viewProjection = makeViewProjection(
        currentPosition, currentCamera,
        renderExtent.width, renderExtent.height);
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

float hashUnit(float x, float y, float z = 0.0f) {
    const float value = std::sin(x * 127.1f + y * 311.7f + z * 74.7f) *
        43758.5453f;
    return value - std::floor(value);
}

float cubeRoughness(const Vec3& center) {
    const float random = hashUnit(
        static_cast<float>(center.x),
        static_cast<float>(center.y),
        static_cast<float>(center.z));
    return 0.58f + random * 0.37f;
}

struct Float3 {
    float x;
    float y;
    float z;
};

struct TextureUploadData {
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t layers = 1;
    std::uint32_t mipLevels = 1;
    bool cube = false;
    std::vector<std::uint8_t> pixels;
    std::vector<VkBufferImageCopy> regions;
};

Float3 add(Float3 a, Float3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Float3 scale(Float3 value, float amount) {
    return {value.x * amount, value.y * amount, value.z * amount};
}

float dot(Float3 a, Float3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Float3 cross(Float3 a, Float3 b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

Float3 normalize(Float3 value) {
    const float magnitude = std::sqrt(std::max(dot(value, value), 1e-12f));
    return scale(value, 1.0f / magnitude);
}

// Sky used while baking the environment cubes. nullptr = no sky light, in which
// case the environment contributes NO light at all.
const lighting::SkyLight* gBakeSky = nullptr;

Float3 environmentRadiance(Float3 direction) {
    if (!gBakeSky) return {0.0f, 0.0f, 0.0f};
    direction = normalize(direction);
    const Vec3 radiance = gBakeSky->radiance(
        Vec3(direction.x, direction.y, direction.z));
    const auto finite = [](double v) {
        return static_cast<float>(std::min(std::max(v, 0.0), 60000.0));
    };
    return {finite(radiance.x), finite(radiance.y), finite(radiance.z)};
}

Float3 cubeDirection(
    std::uint32_t face,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t size) {
    const float u = 2.0f * (static_cast<float>(x) + 0.5f) /
        static_cast<float>(size) - 1.0f;
    const float v = 2.0f * (static_cast<float>(y) + 0.5f) /
        static_cast<float>(size) - 1.0f;
    switch (face) {
    case 0: return normalize({1.0f, -v, -u});
    case 1: return normalize({-1.0f, -v, u});
    case 2: return normalize({u, 1.0f, v});
    case 3: return normalize({u, -1.0f, -v});
    case 4: return normalize({u, -v, 1.0f});
    default: return normalize({-u, -v, -1.0f});
    }
}

void appendSubresource(
    TextureUploadData& texture,
    std::uint32_t mipLevel,
    std::uint32_t layer,
    std::uint32_t width,
    std::uint32_t height,
    const std::vector<std::uint8_t>& pixels) {
    VkBufferImageCopy region = {};
    region.bufferOffset = static_cast<VkDeviceSize>(texture.pixels.size());
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = mipLevel;
    region.imageSubresource.baseArrayLayer = layer;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {width, height, 1};
    texture.regions.push_back(region);
    texture.pixels.insert(
        texture.pixels.end(), pixels.begin(), pixels.end());
}

std::vector<std::uint8_t> makeCrackNormalPixels(std::uint32_t size) {
    constexpr int cellCount = 16;
    const auto crackHeight = [](float u, float v) {
        const float scaledX = u * cellCount;
        const float scaledY = v * cellCount;
        const int baseX = static_cast<int>(std::floor(scaledX));
        const int baseY = static_cast<int>(std::floor(scaledY));
        const float localX = scaledX - static_cast<float>(baseX);
        const float localY = scaledY - static_cast<float>(baseY);
        float nearest = std::numeric_limits<float>::max();
        float second = std::numeric_limits<float>::max();
        for (int oy = -1; oy <= 1; ++oy) {
            for (int ox = -1; ox <= 1; ++ox) {
                const int cellX = (baseX + ox + cellCount * 2) % cellCount;
                const int cellY = (baseY + oy + cellCount * 2) % cellCount;
                const float pointX =
                    static_cast<float>(ox) +
                    0.2f + 0.6f * hashUnit(
                        static_cast<float>(cellX),
                        static_cast<float>(cellY), 1.0f);
                const float pointY =
                    static_cast<float>(oy) +
                    0.2f + 0.6f * hashUnit(
                        static_cast<float>(cellX),
                        static_cast<float>(cellY), 2.0f);
                const float dx = localX - pointX;
                const float dy = localY - pointY;
                const float distance = std::sqrt(dx * dx + dy * dy);
                if (distance < nearest) {
                    second = nearest;
                    nearest = distance;
                } else if (distance < second) {
                    second = distance;
                }
            }
        }
        const float edgeDistance = second - nearest;
        const float t = std::clamp((edgeDistance - 0.018f) / 0.065f, 0.0f, 1.0f);
        const float crack = 1.0f - t * t * (3.0f - 2.0f * t);
        return 1.0f - crack * 0.035f;
    };

    std::vector<std::uint8_t> pixels(
        static_cast<std::size_t>(size) * size * 4);
    for (std::uint32_t y = 0; y < size; ++y) {
        for (std::uint32_t x = 0; x < size; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / size;
            const float v = (static_cast<float>(y) + 0.5f) / size;
            const float du = 1.0f / size;
            const float dv = 1.0f / size;
            const float gradientX =
                (crackHeight(u + du, v) - crackHeight(u - du, v)) *
                static_cast<float>(size) * 0.11f;
            const float gradientY =
                (crackHeight(u, v + dv) - crackHeight(u, v - dv)) *
                static_cast<float>(size) * 0.11f;
            const Float3 normal = normalize({-gradientX, -gradientY, 1.0f});
            const std::size_t offset =
                (static_cast<std::size_t>(y) * size + x) * 4;
            pixels[offset] = static_cast<std::uint8_t>(
                std::clamp(normal.x * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f);
            pixels[offset + 1] = static_cast<std::uint8_t>(
                std::clamp(normal.y * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f);
            pixels[offset + 2] = static_cast<std::uint8_t>(
                std::clamp(normal.z * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f);
            const float height = 0.5f * std::clamp(
                (crackHeight(u, v) - 0.965f) / 0.035f, 0.0f, 1.0f);
            pixels[offset + 3] = static_cast<std::uint8_t>(
                height * 255.0f);
        }
    }
    return pixels;
}

std::vector<std::uint8_t> makeCrackAoPixels(std::uint32_t size) {
    constexpr int cellCount = 16;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * size);
    for (std::uint32_t y = 0; y < size; ++y) {
        for (std::uint32_t x = 0; x < size; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / size;
            const float v = (static_cast<float>(y) + 0.5f) / size;
            const float scaledX = u * cellCount;
            const float scaledY = v * cellCount;
            const int baseX = static_cast<int>(std::floor(scaledX));
            const int baseY = static_cast<int>(std::floor(scaledY));
            const float localX = scaledX - static_cast<float>(baseX);
            const float localY = scaledY - static_cast<float>(baseY);
            float nearest = std::numeric_limits<float>::max();
            float second = std::numeric_limits<float>::max();
            for (int oy = -1; oy <= 1; ++oy) {
                for (int ox = -1; ox <= 1; ++ox) {
                    const int cellX = (baseX + ox + cellCount * 2) % cellCount;
                    const int cellY = (baseY + oy + cellCount * 2) % cellCount;
                    const float dx = localX -
                        (static_cast<float>(ox) + 0.2f + 0.6f *
                         hashUnit(static_cast<float>(cellX),
                                  static_cast<float>(cellY), 1.0f));
                    const float dy = localY -
                        (static_cast<float>(oy) + 0.2f + 0.6f *
                         hashUnit(static_cast<float>(cellX),
                                  static_cast<float>(cellY), 2.0f));
                    const float distance = std::sqrt(dx * dx + dy * dy);
                    if (distance < nearest) {
                        second = nearest;
                        nearest = distance;
                    } else if (distance < second) {
                        second = distance;
                    }
                }
            }
            const float edgeDistance = second - nearest;
            const float t = std::clamp((edgeDistance - 0.018f) / 0.065f, 0.0f, 1.0f);
            const float crack = 1.0f - t * t * (3.0f - 2.0f * t);
            const float ao = 1.0f - crack * 0.08f;
            pixels[static_cast<std::size_t>(y) * size + x] =
                static_cast<std::uint8_t>(ao * 255.0f);
        }
    }
    return pixels;
}

std::vector<std::uint8_t> makeCubeMaskPixels(std::uint32_t size) {
    constexpr int cellCount = 16;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * size, 255);
    for (std::uint32_t y = 0; y < size; ++y) {
        for (std::uint32_t x = 0; x < size; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / size;
            const float v = (static_cast<float>(y) + 0.5f) / size;
            const float cellX = u * cellCount;
            const float cellY = v * cellCount;
            const int ix = static_cast<int>(std::floor(cellX));
            const int iy = static_cast<int>(std::floor(cellY));
            const float localX = cellX - static_cast<float>(ix);
            const float localY = cellY - static_cast<float>(iy);
            const float seed = hashUnit(
                static_cast<float>((ix + cellCount) % cellCount),
                static_cast<float>((iy + cellCount) % cellCount),
                7.0f);
            if (seed < 0.94f) continue;

            const float centerX = 0.2f + 0.6f * hashUnit(
                static_cast<float>(ix), static_cast<float>(iy), 8.0f);
            const float centerY = 0.2f + 0.6f * hashUnit(
                static_cast<float>(ix), static_cast<float>(iy), 9.0f);
            const float dx = localX - centerX;
            const float dy = localY - centerY;
            const float radius = 0.12f + 0.10f * seed;
            const float irregularity = 0.025f * hashUnit(
                static_cast<float>(ix), static_cast<float>(iy), 10.0f);
            if (dx * dx + dy * dy < radius * radius + irregularity) {
                pixels[static_cast<std::size_t>(y) * size + x] = 0;
            }
        }
    }
    return pixels;
}

std::vector<std::uint8_t> downsampleTexture(
    const std::vector<std::uint8_t>& source,
    std::uint32_t sourceSize,
    std::uint32_t channels,
    bool normalMap) {
    const std::uint32_t size = std::max(1u, sourceSize / 2);
    std::vector<std::uint8_t> result(
        static_cast<std::size_t>(size) * size * channels);
    for (std::uint32_t y = 0; y < size; ++y) {
        for (std::uint32_t x = 0; x < size; ++x) {
            std::array<float, 4> sum = {};
            for (std::uint32_t oy = 0; oy < 2; ++oy) {
                for (std::uint32_t ox = 0; ox < 2; ++ox) {
                    const std::size_t sourceIndex =
                        (static_cast<std::size_t>(y * 2 + oy) *
                             sourceSize +
                         x * 2 + ox) * channels;
                    for (std::uint32_t channel = 0;
                         channel < channels; ++channel) {
                        sum[channel] +=
                            static_cast<float>(source[sourceIndex + channel]) /
                            255.0f;
                    }
                }
            }
            for (std::uint32_t channel = 0;
                 channel < channels; ++channel) {
                sum[channel] *= 0.25f;
            }
            if (normalMap) {
                const Float3 normal = normalize({
                    sum[0] * 2.0f - 1.0f,
                    sum[1] * 2.0f - 1.0f,
                    sum[2] * 2.0f - 1.0f
                });
                sum[0] = normal.x * 0.5f + 0.5f;
                sum[1] = normal.y * 0.5f + 0.5f;
                sum[2] = normal.z * 0.5f + 0.5f;
            }
            const std::size_t destinationIndex =
                (static_cast<std::size_t>(y) * size + x) * channels;
            for (std::uint32_t channel = 0;
                 channel < channels; ++channel) {
                result[destinationIndex + channel] =
                    static_cast<std::uint8_t>(
                        std::clamp(sum[channel], 0.0f, 1.0f) * 255.0f);
            }
        }
    }
    return result;
}

std::uint16_t floatToHalf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::uint32_t mantissa = bits & 0x007fffffu;
    const int exponent =
        static_cast<int>((bits >> 23) & 0xffu) - 127 + 15;
    if (exponent <= 0) {
        if (exponent < -10) return static_cast<std::uint16_t>(sign);
        const std::uint32_t shifted =
            (mantissa | 0x00800000u) >> (1 - exponent);
        return static_cast<std::uint16_t>(
            sign | ((shifted + 0x00001000u) >> 13));
    }
    if (exponent >= 31) {
        return static_cast<std::uint16_t>(sign | 0x7c00u);
    }
    return static_cast<std::uint16_t>(
        sign | (static_cast<std::uint32_t>(exponent) << 10) |
        ((mantissa + 0x00001000u) >> 13));
}

void appendHalfPixel(
    std::vector<std::uint8_t>& pixels,
    Float3 color) {
    const std::uint16_t channels[] = {
        floatToHalf(color.x),
        floatToHalf(color.y),
        floatToHalf(color.z),
        floatToHalf(1.0f)
    };
    const std::uint8_t* bytes =
        reinterpret_cast<const std::uint8_t*>(channels);
    pixels.insert(pixels.end(), bytes, bytes + sizeof(channels));
}

Float3 samplePrefilteredEnvironment(Float3 normal, float roughness) {
    if (roughness < 0.001f) return environmentRadiance(normal);
    const Float3 up = std::abs(normal.y) < 0.95f
        ? Float3{0.0f, 1.0f, 0.0f}
        : Float3{1.0f, 0.0f, 0.0f};
    const Float3 tangent = normalize(cross(up, normal));
    const Float3 bitangent = cross(normal, tangent);
    constexpr int sampleCount = 24;
    constexpr float goldenAngle = 2.39996323f;
    Float3 result = {};
    for (int i = 0; i < sampleCount; ++i) {
        const float radial = std::sqrt(
            (static_cast<float>(i) + 0.5f) / sampleCount) *
            roughness * 0.95f;
        const float angle = static_cast<float>(i) * goldenAngle;
        const Float3 sampleDirection = normalize(add(
            normal,
            add(scale(tangent, radial * std::cos(angle)),
                scale(bitangent, radial * std::sin(angle)))));
        result = add(result, environmentRadiance(sampleDirection));
    }
    return scale(result, 1.0f / sampleCount);
}

TextureUploadData makePrefilteredCube() {
    TextureUploadData texture;
    texture.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    texture.width = ENVIRONMENT_MAP_SIZE;
    texture.height = ENVIRONMENT_MAP_SIZE;
    texture.layers = 6;
    texture.mipLevels = PREFILTER_MIP_LEVELS;
    texture.cube = true;
    for (std::uint32_t mip = 0; mip < texture.mipLevels; ++mip) {
        const std::uint32_t size = std::max(1u, texture.width >> mip);
        const float roughness = static_cast<float>(mip) /
            static_cast<float>(texture.mipLevels - 1);
        for (std::uint32_t face = 0; face < 6; ++face) {
            std::vector<std::uint8_t> facePixels;
            facePixels.reserve(static_cast<std::size_t>(size) * size * 8);
            for (std::uint32_t y = 0; y < size; ++y) {
                for (std::uint32_t x = 0; x < size; ++x) {
                    appendHalfPixel(
                        facePixels,
                        samplePrefilteredEnvironment(
                            cubeDirection(face, x, y, size), roughness));
                }
            }
            appendSubresource(
                texture, mip, face, size, size, facePixels);
        }
    }
    return texture;
}

TextureUploadData makeIrradianceCube() {
    TextureUploadData texture;
    texture.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    texture.width = IRRADIANCE_MAP_SIZE;
    texture.height = IRRADIANCE_MAP_SIZE;
    texture.layers = 6;
    texture.cube = true;
    constexpr int sampleCount = 32;
    constexpr float goldenRatio = 0.618033989f;
    for (std::uint32_t face = 0; face < 6; ++face) {
        std::vector<std::uint8_t> facePixels;
        facePixels.reserve(
            static_cast<std::size_t>(texture.width) * texture.height * 8);
        for (std::uint32_t y = 0; y < texture.height; ++y) {
            for (std::uint32_t x = 0; x < texture.width; ++x) {
                const Float3 normal = cubeDirection(
                    face, x, y, texture.width);
                const Float3 up = std::abs(normal.y) < 0.95f
                    ? Float3{0.0f, 1.0f, 0.0f}
                    : Float3{1.0f, 0.0f, 0.0f};
                const Float3 tangent = normalize(cross(up, normal));
                const Float3 bitangent = cross(normal, tangent);
                Float3 irradiance = {};
                for (int i = 0; i < sampleCount; ++i) {
                    const float xiX =
                        (static_cast<float>(i) + 0.5f) / sampleCount;
                    const float xiY = std::fmod(
                        static_cast<float>(i) * goldenRatio, 1.0f);
                    const float radius = std::sqrt(xiX);
                    const float angle = 2.0f * PI * xiY;
                    const Float3 sampleDirection = normalize(add(
                        scale(normal, std::sqrt(1.0f - xiX)),
                        add(scale(tangent, radius * std::cos(angle)),
                            scale(bitangent, radius * std::sin(angle)))));
                    irradiance = add(
                        irradiance,
                        environmentRadiance(sampleDirection));
                }
                appendHalfPixel(
                    facePixels, scale(irradiance, 1.0f / sampleCount));
            }
        }
        appendSubresource(
            texture, 0, face, texture.width, texture.height, facePixels);
    }
    return texture;
}

TextureUploadData makeBrdfLut() {
    TextureUploadData texture;
    texture.format = VK_FORMAT_R8G8_UNORM;
    texture.width = BRDF_LUT_SIZE;
    texture.height = BRDF_LUT_SIZE;
    std::vector<std::uint8_t> pixels(
        static_cast<std::size_t>(texture.width) * texture.height * 2);
    constexpr int sampleCount = 64;
    for (std::uint32_t y = 0; y < texture.height; ++y) {
        const float roughness =
            (static_cast<float>(y) + 0.5f) / texture.height;
        const float alpha = roughness * roughness;
        const float alphaSquared = alpha * alpha;
        for (std::uint32_t x = 0; x < texture.width; ++x) {
            const float normalView =
                (static_cast<float>(x) + 0.5f) / texture.width;
            const Float3 view = {
                std::sqrt(std::max(0.0f, 1.0f - normalView * normalView)),
                0.0f,
                normalView
            };
            float scaleTerm = 0.0f;
            float biasTerm = 0.0f;
            for (int i = 0; i < sampleCount; ++i) {
                const float xiX =
                    (static_cast<float>(i) + 0.5f) / sampleCount;
                const float xiY = std::fmod(
                    static_cast<float>(i) * 0.618033989f, 1.0f);
                const float angle = 2.0f * PI * xiX;
                const float cosTheta = std::sqrt(
                    (1.0f - xiY) /
                    (1.0f + (alphaSquared - 1.0f) * xiY));
                const float sinTheta = std::sqrt(
                    std::max(0.0f, 1.0f - cosTheta * cosTheta));
                const Float3 halfVector = {
                    sinTheta * std::cos(angle),
                    sinTheta * std::sin(angle),
                    cosTheta
                };
                const float viewHalf = std::max(dot(view, halfVector), 0.0f);
                const Float3 light = add(
                    scale(halfVector, 2.0f * viewHalf),
                    scale(view, -1.0f));
                const float normalLight = std::max(light.z, 0.0f);
                const float normalHalf = std::max(halfVector.z, 0.0f);
                if (normalLight <= 0.0f || normalHalf <= 0.0f) continue;

                const float geometryK = alpha * 0.5f;
                const auto geometrySchlick = [geometryK](float value) {
                    return value / std::max(
                        value * (1.0f - geometryK) + geometryK, 1e-5f);
                };
                const float geometry =
                    geometrySchlick(normalView) *
                    geometrySchlick(normalLight);
                const float visibility = geometry * viewHalf /
                    std::max(normalHalf * normalView, 1e-5f);
                const float fresnel = std::pow(
                    1.0f - viewHalf, 5.0f);
                scaleTerm += (1.0f - fresnel) * visibility;
                biasTerm += fresnel * visibility;
            }
            const std::size_t offset =
                (static_cast<std::size_t>(y) * texture.width + x) * 2;
            pixels[offset] = static_cast<std::uint8_t>(
                std::clamp(scaleTerm / sampleCount, 0.0f, 1.0f) * 255.0f);
            pixels[offset + 1] = static_cast<std::uint8_t>(
                std::clamp(biasTerm / sampleCount, 0.0f, 1.0f) * 255.0f);
        }
    }
    appendSubresource(
        texture, 0, 0, texture.width, texture.height, pixels);
    return texture;
}

class MeshBuilder {
public:
    void quad(
        std::vector<Vertex>& output,
        const Vec3& a,
        const Vec3& b,
        const Vec3& c,
        const Vec3& d,
        const Vec3& normal,
        const std::array<float, 3>& color,
        float emissive = 0.0f,
        bool subdivide = true,
        float alpha = 1.0f,
        bool wallMaterial = true) {
        const double uLength = distance(a, b);
        const double vLength = distance(a, d);
        const int uSteps = subdivide
            ? std::max(1, static_cast<int>(std::ceil(uLength / LIGHTING_GRID_SPACING)))
            : 1;
        const int vSteps = subdivide
            ? std::max(1, static_cast<int>(std::ceil(vLength / LIGHTING_GRID_SPACING)))
            : 1;
        for (int v = 0; v < vSteps; ++v) {
            for (int u = 0; u < uSteps; ++u) {
                const double u0 = static_cast<double>(u) / uSteps;
                const double u1 = static_cast<double>(u + 1) / uSteps;
                const double v0 = static_cast<double>(v) / vSteps;
                const double v1 = static_cast<double>(v + 1) / vSteps;
                const Vec3 p00 = interpolate(
                    interpolate(a, b, u0), interpolate(d, c, u0), v0);
                const Vec3 p10 = interpolate(
                    interpolate(a, b, u1), interpolate(d, c, u1), v0);
                const Vec3 p11 = interpolate(
                    interpolate(a, b, u1), interpolate(d, c, u1), v1);
                const Vec3 p01 = interpolate(
                    interpolate(a, b, u0), interpolate(d, c, u0), v1);
                vertex(output, p00, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p10, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p11, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p00, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p11, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p01, normal, color, emissive, alpha, wallMaterial);
            }
        }
    }

    void box(
        std::vector<Vertex>& output,
        const Vec3& center,
        const Vec3& size,
        const std::array<float, 3>& color,
        float emissive = 0.0f,
        float metallic = 0.0f) {
        const double x0 = center.x - size.x * 0.5;
        const double x1 = center.x + size.x * 0.5;
        const double y0 = center.y - size.y * 0.5;
        const double y1 = center.y + size.y * 0.5;
        const double z0 = center.z - size.z * 0.5;
        const double z1 = center.z + size.z * 0.5;

        const std::size_t firstVertex = output.size();
        quad(output, Vec3(x0,y0,z1), Vec3(x1,y0,z1), Vec3(x1,y1,z1), Vec3(x0,y1,z1), Vec3(0,0,1), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x1,y0,z0), Vec3(x0,y0,z0), Vec3(x0,y1,z0), Vec3(x1,y1,z0), Vec3(0,0,-1), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y0,z0), Vec3(x0,y0,z1), Vec3(x0,y1,z1), Vec3(x0,y1,z0), Vec3(-1,0,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x1,y0,z1), Vec3(x1,y0,z0), Vec3(x1,y1,z0), Vec3(x1,y1,z1), Vec3(1,0,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y1,z1), Vec3(x1,y1,z1), Vec3(x1,y1,z0), Vec3(x0,y1,z0), Vec3(0,1,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y0,z0), Vec3(x1,y0,z0), Vec3(x1,y0,z1), Vec3(x0,y0,z1), Vec3(0,-1,0), color, emissive, false, 1.0f, false);
        const float roughness = cubeRoughness(center);
        for (std::size_t i = firstVertex; i < output.size(); ++i) {
            output[i].pbrProperties[0] = roughness;
            output[i].pbrProperties[1] = metallic;
            output[i].pbrProperties[3] = 2.0f;
            output[i].surfaceEffects[0] = 0.035f;
            output[i].surfaceEffects[1] = 1.0f;
            output[i].textureOrigin[0] = static_cast<float>(center.x);
            output[i].textureOrigin[1] = static_cast<float>(center.y);
            output[i].textureOrigin[2] = static_cast<float>(center.z);
        }
    }

private:
    static double distance(const Vec3& a, const Vec3& b) {
        const double x = b.x - a.x;
        const double y = b.y - a.y;
        const double z = b.z - a.z;
        return std::sqrt(x * x + y * y + z * z);
    }

    static Vec3 interpolate(const Vec3& a, const Vec3& b, double alpha) {
        return Vec3(
            a.x + (b.x - a.x) * alpha,
            a.y + (b.y - a.y) * alpha,
            a.z + (b.z - a.z) * alpha);
    }

    static void vertex(
        std::vector<Vertex>& output,
        const Vec3& position,
        const Vec3& normal,
        const std::array<float, 3>& color,
        float emissive,
        float alpha,
        bool wallMaterial) {
        Vertex value = {};
        value.position[0] = static_cast<float>(position.x);
        value.position[1] = static_cast<float>(position.y);
        value.position[2] = static_cast<float>(position.z);
        value.normal[0] = static_cast<float>(normal.x);
        value.normal[1] = static_cast<float>(normal.y);
        value.normal[2] = static_cast<float>(normal.z);
        value.color[0] = color[0];
        value.color[1] = color[1];
        value.color[2] = color[2];
        value.emissive = emissive;
        value.alpha = alpha;
        value.roomId = -1.0f;
        value.pbrProperties[0] = 0.82f;
        value.pbrProperties[1] = 0.0f;
        value.pbrProperties[2] = 1.0f;
        value.pbrProperties[3] =
            wallMaterial && std::abs(normal.y) < 0.5 ? 1.0f : 0.0f;
        value.surfaceEffects[1] = 1.0f;
        output.push_back(value);
    }
};

void addXWall(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    double x,
    double zMin,
    double zMax,
    double doorCenter,
    const Vec3& normal,
    const std::array<float, 3>& color,
    bool hasDoor) {
    const auto panel = [&](double y0, double y1, double z0, double z1) {
        if (z1 - z0 < 1e-4 || y1 - y0 < 1e-4) return;
        builder.quad(
            output,
            Vec3(x, y0, z0), Vec3(x, y0, z1),
            Vec3(x, y1, z1), Vec3(x, y1, z0),
            normal, color);
    };
    if (!hasDoor) {
        panel(0.0, 3.0, zMin, zMax);
        return;
    }

    constexpr double halfWidth = 1.3;
    const double openingMin = doorCenter - halfWidth;
    const double openingMax = doorCenter + halfWidth;
    panel(0.0, 3.0, zMin, openingMin);
    panel(0.0, 3.0, openingMax, zMax);
    panel(0.0, 0.4, openingMin, openingMax);
    panel(2.6, 3.0, openingMin, openingMax);
}

void addZWall(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    double z,
    double xMin,
    double xMax,
    double doorCenter,
    const Vec3& normal,
    const std::array<float, 3>& color,
    bool hasDoor) {
    const auto panel = [&](double y0, double y1, double x0, double x1) {
        if (x1 - x0 < 1e-4 || y1 - y0 < 1e-4) return;
        builder.quad(
            output,
            Vec3(x0, y0, z), Vec3(x1, y0, z),
            Vec3(x1, y1, z), Vec3(x0, y1, z),
            normal, color);
    };
    if (!hasDoor) {
        panel(0.0, 3.0, xMin, xMax);
        return;
    }

    constexpr double halfWidth = 1.3;
    const double openingMin = doorCenter - halfWidth;
    const double openingMax = doorCenter + halfWidth;
    panel(0.0, 3.0, xMin, openingMin);
    panel(0.0, 3.0, openingMax, xMax);
    panel(0.0, 0.4, openingMin, openingMax);
    panel(2.6, 3.0, openingMin, openingMax);
}

void addRoomShell(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    double xMin,
    double xMax,
    double zMin,
    double zMax,
    const std::array<float, 3>& floorColor,
    const std::array<float, 3>& wallColor,
    bool westDoor,
    bool eastDoor,
    bool northDoor,
    bool southDoor,
    double sideDoorCenter = 30.0,
    double westDoorCenter = 0.0,
    double eastDoorCenter = 0.0) {
    const std::array<float, 3> ceiling = {0.36f, 0.38f, 0.44f};
    builder.quad(
        output, Vec3(xMin,0,zMin), Vec3(xMax,0,zMin),
        Vec3(xMax,0,zMax), Vec3(xMin,0,zMax), Vec3(0,1,0), floorColor);
    builder.quad(
        output, Vec3(xMin,3,zMin), Vec3(xMax,3,zMin),
        Vec3(xMax,3,zMax), Vec3(xMin,3,zMax), Vec3(0,-1,0), ceiling);
    addXWall(
        builder, output, xMin, zMin, zMax, westDoorCenter,
        Vec3(1,0,0), wallColor, westDoor);
    addXWall(
        builder, output, xMax, zMin, zMax, eastDoorCenter,
        Vec3(-1,0,0), wallColor, eastDoor);
    addZWall(
        builder, output, zMin, xMin, xMax, sideDoorCenter,
        Vec3(0,0,1), wallColor, northDoor);
    addZWall(
        builder, output, zMax, xMin, xMax, sideDoorCenter,
        Vec3(0,0,-1), wallColor, southDoor);
}

Vec3 portalPoint(const Portal& portal, double x, double y, double z) {
    const double c = std::cos(portal.yaw);
    const double s = std::sin(portal.yaw);
    return Vec3(
        portal.center.x + c * x + s * z,
        portal.center.y + y,
        portal.center.z - s * x + c * z);
}

Portal mirrorSurface() {
        Portal mirror;
        mirror.center = Vec3(40.0, 1.55, -4.98);
        mirror.yaw = 0.0;
        mirror.halfWidth = 0.9;
        mirror.halfHeight = 1.05;
        return mirror;
}

Portal glassSurface() {
        Portal glass;
        glass.center = Vec3(12.0, 1.5, 0.0);
        glass.yaw = PI * 0.5;
        glass.halfWidth = 0.9;
        glass.halfHeight = 1.05;
        return glass;
}

Vec3 reflectVector(const Vec3& value, const Vec3& normal) {
        const double projection =
            value.x * normal.x + value.y * normal.y + value.z * normal.z;
        return Vec3(
            value.x - 2.0 * projection * normal.x,
            value.y - 2.0 * projection * normal.y,
            value.z - 2.0 * projection * normal.z);
}

Vec3 reflectPoint(
        const Vec3& point,
        const Vec3& planePoint,
        const Vec3& normal) {
        const Vec3 offset(
            point.x - planePoint.x,
            point.y - planePoint.y,
            point.z - planePoint.z);
        const Vec3 reflectedOffset = reflectVector(offset, normal);
        return Vec3(
            planePoint.x + reflectedOffset.x,
            planePoint.y + reflectedOffset.y,
            planePoint.z + reflectedOffset.z);
}

void addPanelFrame(
        MeshBuilder& builder,
        std::vector<Vertex>& output,
        const Portal& panel,
        double front,
        double frameWidth,
        const std::array<float, 3>& color) {
        const double outerX = panel.halfWidth + frameWidth;
        const double outerY = panel.halfHeight + frameWidth;
        const Vec3 normal(
            std::sin(panel.yaw), 0.0, std::cos(panel.yaw));
        const auto frameQuad = [&](double x0, double y0, double x1, double y1) {
            builder.quad(
                output,
                portalPoint(panel, x0, y0, front),
                portalPoint(panel, x1, y0, front),
                portalPoint(panel, x1, y1, front),
                portalPoint(panel, x0, y1, front),
                normal, color, 0.0f, false, 1.0f, false);
        };
        frameQuad(-outerX, -outerY, -panel.halfWidth, outerY);
        frameQuad(panel.halfWidth, -outerY, outerX, outerY);
        frameQuad(-panel.halfWidth, panel.halfHeight, panel.halfWidth, outerY);
        frameQuad(-panel.halfWidth, -outerY, panel.halfWidth, -panel.halfHeight);
}

void addPortalFrame(
    MeshBuilder& builder,
    std::vector<Vertex>& output,
    const Portal& portal,
    std::size_t index) {
    const std::array<float, 3> color = index == 0
        ? std::array<float, 3>{0.12f, 0.72f, 1.0f}
        : std::array<float, 3>{0.18f, 0.48f, 1.0f};
    const double outerX = portal.halfWidth + 0.09;
    const double outerY = portal.halfHeight + 0.09;
    const double innerX = portal.halfWidth;
    const double innerY = portal.halfHeight;
    const double front = 0.035;
    const Vec3 normal(
        std::sin(portal.yaw),
        0.0,
        std::cos(portal.yaw));

    const auto frameQuad = [&](double x0, double y0, double x1, double y1) {
        builder.quad(
            output,
            portalPoint(portal, x0, y0, front),
            portalPoint(portal, x1, y0, front),
            portalPoint(portal, x1, y1, front),
            portalPoint(portal, x0, y1, front),
            normal,
            color,
            1.0f,
            true,
            1.0f,
            false);
    };
    frameQuad(-outerX, -outerY, -innerX, outerY);
    frameQuad(innerX, -outerY, outerX, outerY);
    frameQuad(-innerX, innerY, innerX, outerY);
    frameQuad(-innerX, -outerY, innerX, -innerY);
}

MeshData buildSceneMesh(const PortalSystem& portals) {
    MeshData mesh;
    mesh.room.reserve(30000);
    mesh.portals.reserve(12);
    MeshBuilder builder;
    const std::array<float, 3> roomAFloor = {0.45f, 0.42f, 0.36f};
    const std::array<float, 3> roomAWall = {0.62f, 0.48f, 0.34f};
    const std::array<float, 3> roomBFloor = {0.34f, 0.40f, 0.50f};
    const std::array<float, 3> roomBWall = {0.30f, 0.45f, 0.56f};
    const std::array<float, 3> roomCFloor = {0.39f, 0.45f, 0.35f};
    const std::array<float, 3> roomCWall = {0.39f, 0.54f, 0.34f};
    const std::array<float, 3> hubFloor = {0.42f, 0.40f, 0.36f};
    const std::array<float, 3> hubWall = {0.54f, 0.42f, 0.30f};
    const std::array<float, 3> mixFloor = {0.62f, 0.62f, 0.62f};
    const std::array<float, 3> mixWall = {0.56f, 0.56f, 0.58f};
    const std::array<float, 3> movingFloor = {0.38f, 0.40f, 0.46f};
    const std::array<float, 3> movingWall = {0.32f, 0.40f, 0.54f};
    const std::array<float, 3> routeFloor = {0.34f, 0.42f, 0.38f};
    const std::array<float, 3> routeWall = {0.28f, 0.46f, 0.42f};
    const std::array<float, 3> ceiling = {0.36f, 0.38f, 0.44f};
    const Portal mirror = mirrorSurface();
    const Portal glass = glassSurface();

    builder.quad(mesh.room, Vec3(-5,0,-5), Vec3(5,0,-5), Vec3(5,0,5), Vec3(-5,0,5), Vec3(0,1,0), roomAFloor);
    builder.quad(mesh.room, Vec3(-5,3,-5), Vec3(5,3,-5), Vec3(5,3,5), Vec3(-5,3,5), Vec3(0,-1,0), ceiling);
    builder.quad(mesh.room, Vec3(-5,0,5), Vec3(5,0,5), Vec3(5,3,5), Vec3(-5,3,5), Vec3(0,0,-1), roomAWall);
    builder.quad(mesh.room, Vec3(-5,0,-5), Vec3(-5,0,5), Vec3(-5,3,5), Vec3(-5,3,-5), Vec3(1,0,0), roomAWall);

    // Both sides of the shared wall are offset from the same plane.
    builder.quad(mesh.room, Vec3(-5,0,-5), Vec3(-1,0,-5), Vec3(-1,3,-5), Vec3(-5,3,-5), Vec3(0,0,1), roomAWall);
    builder.quad(mesh.room, Vec3(1,0,-5), Vec3(5,0,-5), Vec3(5,3,-5), Vec3(1,3,-5), Vec3(0,0,1), roomAWall);
    builder.quad(mesh.room, Vec3(-1,2.6,-5), Vec3(1,2.6,-5), Vec3(1,3,-5), Vec3(-1,3,-5), Vec3(0,0,1), roomAWall);
    builder.quad(mesh.room, Vec3(-1,0,-5), Vec3(1,0,-5), Vec3(1,0.4,-5), Vec3(-1,0.4,-5), Vec3(0,0,1), roomAWall);

    builder.quad(mesh.room, Vec3(4.99,0,-5), Vec3(4.99,0,-1), Vec3(4.99,3,-1), Vec3(4.99,3,-5), Vec3(-1,0,0), roomAWall);
    builder.quad(mesh.room, Vec3(4.99,0,1), Vec3(4.99,0,5), Vec3(4.99,3,5), Vec3(4.99,3,1), Vec3(-1,0,0), roomAWall);
    builder.quad(mesh.room, Vec3(4.99,2.6,-1), Vec3(4.99,2.6,1), Vec3(4.99,3,1), Vec3(4.99,3,-1), Vec3(-1,0,0), roomAWall);
    builder.quad(mesh.room, Vec3(4.99,0,-1), Vec3(4.99,0.4,-1), Vec3(4.99,0.4,1), Vec3(4.99,0,1), Vec3(-1,0,0), roomAWall);

    builder.quad(mesh.room, Vec3(5,0,-5), Vec3(15,0,-5), Vec3(15,0,5), Vec3(5,0,5), Vec3(0,1,0), roomBFloor);
    builder.quad(mesh.room, Vec3(5,3,-5), Vec3(15,3,-5), Vec3(15,3,5), Vec3(5,3,5), Vec3(0,-1,0), ceiling);
    builder.quad(mesh.room, Vec3(5,0,-5), Vec3(15,0,-5), Vec3(15,3,-5), Vec3(5,3,-5), Vec3(0,0,1), roomBWall);
    builder.quad(mesh.room, Vec3(5,0,5), Vec3(15,0,5), Vec3(15,3,5), Vec3(5,3,5), Vec3(0,0,-1), roomBWall);

    builder.quad(mesh.room, Vec3(5.01,0,-5), Vec3(5.01,0,-1), Vec3(5.01,3,-1), Vec3(5.01,3,-5), Vec3(1,0,0), roomBWall);
    builder.quad(mesh.room, Vec3(5.01,0,1), Vec3(5.01,0,5), Vec3(5.01,3,5), Vec3(5.01,3,1), Vec3(1,0,0), roomBWall);
    builder.quad(mesh.room, Vec3(5.01,2.6,-1), Vec3(5.01,2.6,1), Vec3(5.01,3,1), Vec3(5.01,3,-1), Vec3(1,0,0), roomBWall);
    builder.quad(mesh.room, Vec3(5.01,0,-1), Vec3(5.01,0.4,-1), Vec3(5.01,0.4,1), Vec3(5.01,0,1), Vec3(1,0,0), roomBWall);

    addXWall(
        builder, mesh.room, 14.99, -5.0, 5.0, 2.0,
        Vec3(-1,0,0), roomBWall, true);

    builder.quad(mesh.room, Vec3(15,0,-5), Vec3(25,0,-5), Vec3(25,0,5), Vec3(15,0,5), Vec3(0,1,0), roomCFloor);
    builder.quad(mesh.room, Vec3(15,3,-5), Vec3(25,3,-5), Vec3(25,3,5), Vec3(15,3,5), Vec3(0,-1,0), ceiling);
    builder.quad(mesh.room, Vec3(15,0,-5), Vec3(25,0,-5), Vec3(25,3,-5), Vec3(15,3,-5), Vec3(0,0,1), roomCWall);
    builder.quad(mesh.room, Vec3(15,0,5), Vec3(25,0,5), Vec3(25,3,5), Vec3(15,3,5), Vec3(0,0,-1), roomCWall);
    addXWall(
        builder, mesh.room, 24.99, -5.0, 5.0, -2.0,
        Vec3(-1,0,0), roomCWall, true);

    addXWall(
        builder, mesh.room, 9.99, -5.0, 5.0, 2.0,
        Vec3(-1,0,0), roomBWall, true);
    addXWall(
        builder, mesh.room, 10.01, -5.0, 5.0, 2.0,
        Vec3(1,0,0), roomBWall, true);
    addXWall(
        builder, mesh.room, 19.99, -5.0, 5.0, -2.0,
        Vec3(-1,0,0), roomCWall, true);
    addXWall(
        builder, mesh.room, 20.01, -5.0, 5.0, -2.0,
        Vec3(1,0,0), roomCWall, true);
    addRoomShell(
        builder, mesh.room, 25.01, 34.99, -5.0, 5.0,
        hubFloor, hubWall, true, true, true, true, 30.0, -2.0, 2.0);
    addRoomShell(
        builder, mesh.room, 35.01, 44.99, -5.0, 5.0,
        mixFloor, mixWall, true, true, false, false, 30.0, 2.0, -2.0);
    addRoomShell(
        builder, mesh.room, 45.01, 54.99, -5.0, 5.0,
        movingFloor, movingWall, true, false, false, false, 30.0, -2.0);
    addRoomShell(
        builder, mesh.room, 25.01, 34.99, -14.99, -5.01,
        routeFloor, routeWall, false, false, false, true);
    addRoomShell(
        builder, mesh.room, 25.01, 34.99, 5.01, 14.99,
        routeFloor, routeWall, false, false, true, false);

    addXWall(
        builder, mesh.room, 15.01, -5.0, 5.0, 2.0,
        Vec3(1,0,0), roomCWall, true);

    builder.box(mesh.room, Vec3(-2.2,0.8,-1.2), Vec3(1.0,1.6,1.0), {0.78f,0.32f,0.18f});
    builder.box(mesh.room, Vec3(12.0,0.45,2.2), Vec3(0.9,0.9,0.9), {0.72f,0.62f,0.20f});
    builder.box(mesh.room, Vec3(7.5,0.35,2.0), Vec3(2.4,0.7,0.7), {0.42f,0.32f,0.22f});
    builder.box(mesh.room, Vec3(18.0,1.5,-3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(22.0,1.5,-3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(18.0,1.5,3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(22.0,1.5,3.0), Vec3(0.65,3.0,0.65), {0.36f,0.48f,0.30f});
    builder.box(mesh.room, Vec3(20.0,0.55,0.0), Vec3(2.8,1.1,1.7), {0.48f,0.42f,0.28f});
    builder.box(mesh.room, Vec3(20.0,1.65,0.0), Vec3(1.6,1.1,0.9), {0.30f,0.42f,0.26f});
    builder.box(mesh.room, Vec3(27.5,1.5,-3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(32.5,1.5,-3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(27.5,1.5,3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(32.5,1.5,3.0), Vec3(0.6,3.0,0.6), {0.52f,0.38f,0.24f});
    builder.box(mesh.room, Vec3(29.0,0.6,0.0), Vec3(1.2,1.2,1.2), {0.62f,0.40f,0.20f});
    builder.box(mesh.room, Vec3(31.0,0.6,0.0), Vec3(1.2,1.2,1.2), {0.20f,0.42f,0.70f});
    builder.box(mesh.room, Vec3(30.0,1.1,-10.0), Vec3(1.4,2.2,1.0), {0.52f,0.24f,0.64f});
    builder.box(mesh.room, Vec3(30.0,0.8,10.0), Vec3(1.4,1.6,1.0), {0.24f,0.62f,0.36f});
    builder.box(mesh.room, Vec3(48.0,0.7,-2.0), Vec3(2.2,1.4,1.0), {0.72f,0.34f,0.20f});
    builder.box(mesh.room, Vec3(52.0,1.1,2.0), Vec3(1.0,2.2,1.0), {0.28f,0.48f,0.72f});

    addPanelFrame(
        builder, mesh.room, mirror, 0.07, 0.09, {0.10f,0.13f,0.17f});
    builder.quad(
        mesh.mirrors,
        portalPoint(mirror, -mirror.halfWidth, -mirror.halfHeight, 0.035),
        portalPoint(mirror, mirror.halfWidth, -mirror.halfHeight, 0.035),
        portalPoint(mirror, mirror.halfWidth, mirror.halfHeight, 0.035),
        portalPoint(mirror, -mirror.halfWidth, mirror.halfHeight, 0.035),
        Vec3(0,0,1), {0.08f,0.10f,0.13f},
        0.0f, false, 1.0f, false);

    addPanelFrame(
        builder, mesh.room, glass, 0.07, 0.09, {0.12f,0.20f,0.24f});
    builder.quad(
        mesh.glass,
        portalPoint(glass, -glass.halfWidth, -glass.halfHeight, 0.035),
        portalPoint(glass, glass.halfWidth, -glass.halfHeight, 0.035),
        portalPoint(glass, glass.halfWidth, glass.halfHeight, 0.035),
        portalPoint(glass, -glass.halfWidth, glass.halfHeight, 0.035),
        Vec3(1,0,0), {0.30f,0.72f,0.88f},
        0.0f, false, 0.28f, false);

    for (std::size_t i = 0; i < 2; ++i) {
        const Portal& portal = portals.portal(i);
        const Vec3 normal(std::sin(portal.yaw), 0.0, std::cos(portal.yaw));
        const Vec3 a = portalPoint(portal, -portal.halfWidth, -portal.halfHeight, 0.0);
        const Vec3 b = portalPoint(portal, portal.halfWidth, -portal.halfHeight, 0.0);
        const Vec3 c = portalPoint(portal, portal.halfWidth, portal.halfHeight, 0.0);
        const Vec3 d = portalPoint(portal, -portal.halfWidth, portal.halfHeight, 0.0);
        const std::size_t firstVertex = mesh.portals.size();
        builder.quad(
            mesh.portals, a, b, c, d, normal,
            {1.0f,1.0f,1.0f}, 0.0f, false, 1.0f, false);
        if (firstVertex != i * 6) {
            throw std::runtime_error("Portal mask vertex layout is inconsistent");
        }
        addPortalFrame(builder, mesh.room, portal, i);
    }

    // The open-lab ground is virtualized geometry (see VirtualTerrain below):
    // it is selected per frame by screen-space error, not baked here.

    const std::array<std::array<float, 3>, 3> skyColors = {{
        {0.22f, 0.37f, 0.52f},
        {0.11f, 0.28f, 0.48f},
        {0.055f, 0.14f, 0.31f}
    }};
    const auto skyWall = [&](const Vec3& bottomLeft,
                             const Vec3& bottomRight,
                             const Vec3& topRight,
                             const Vec3& topLeft,
                             const Vec3& normal) {
        for (int band = 0; band < 3; ++band) {
            const double lower = static_cast<double>(band) / 3.0;
            const double upper = static_cast<double>(band + 1) / 3.0;
            const auto interpolatePoint = [](const Vec3& a,
                                             const Vec3& b,
                                             double t) {
                return Vec3(
                    a.x + (b.x - a.x) * t,
                    a.y + (b.y - a.y) * t,
                    a.z + (b.z - a.z) * t);
            };
            builder.quad(
                mesh.room,
                interpolatePoint(bottomLeft, topLeft, lower),
                interpolatePoint(bottomRight, topRight, lower),
                interpolatePoint(bottomRight, topRight, upper),
                interpolatePoint(bottomLeft, topLeft, upper),
                normal, skyColors[band], 2.0f, false, 1.0f, false);
        }
    };
    const std::array<float, 3> fogFloor = {0.24f, 0.34f, 0.40f};
    const std::array<float, 3> fogWall = {0.20f, 0.36f, 0.44f};
    addXWall(
        builder, mesh.room, 99.99, -18.0, 18.0, 0.0,
        Vec3(-1, 0, 0), fogWall, true);
    builder.quad(
        mesh.room,
        Vec3(99.99, 3, -18), Vec3(99.99, 3, 18),
        Vec3(99.99, 18, 18), Vec3(99.99, 18, -18),
        Vec3(-1, 0, 0), skyColors[0], 2.0f, false, 1.0f, false);
    // Sky walls reach below the lowest terrain point so no gap shows at the horizon.
    skyWall(
        Vec3(60, -0.6, 18), Vec3(60, -0.6, -18),
        Vec3(60, 18, -18), Vec3(60, 18, 18), Vec3(1, 0, 0));
    skyWall(
        Vec3(60, -0.6, 18), Vec3(100, -0.6, 18),
        Vec3(100, 18, 18), Vec3(60, 18, 18), Vec3(0, 0, -1));
    skyWall(
        Vec3(100, -0.6, -18), Vec3(60, -0.6, -18),
        Vec3(60, 18, -18), Vec3(100, 18, -18), Vec3(0, 0, 1));
    builder.quad(
        mesh.room,
        Vec3(60, 18, -18), Vec3(100, 18, -18),
        Vec3(100, 18, 18), Vec3(60, 18, 18),
        Vec3(0, -1, 0), skyColors[2], 2.0f, false, 1.0f, false);

    builder.box(mesh.room, Vec3(74, 0.9, -2), Vec3(2.0, 1.8, 2.0), {0.68f, 0.24f, 0.16f});
    builder.box(mesh.room, Vec3(78, 0.7, 3), Vec3(1.4, 1.4, 1.4), {0.16f, 0.45f, 0.72f});
    builder.box(
        mesh.room, Vec3(87, 1.2, 1), Vec3(2.2, 2.4, 2.2),
        {0.62f, 0.58f, 0.42f}, 0.0f, 0.82f);
    builder.box(mesh.room, Vec3(93, 0.65, -4), Vec3(1.3, 1.3, 1.3), {0.42f, 0.66f, 0.28f});
    builder.box(
        mesh.room, Vec3(82, 2.0, -1), Vec3(0.28, 2.4, 0.28),
        {0.06f, 0.85f, 1.4f}, 1.0f);
    // (The fake sun billboard is gone: the sun is a SunLight + sky dome disc.)

    addRoomShell(
        builder, mesh.room, 100.01, 109.99, -5.0, 5.0,
        fogFloor, fogWall, true, false, false, false, 0.0, 0.0);
    builder.box(
        mesh.room, Vec3(103.2, 0.75, -1.6), Vec3(1.2, 1.5, 1.2),
        {0.48f, 0.30f, 0.18f});
    builder.box(
        mesh.room, Vec3(107.0, 1.0, 1.6), Vec3(1.2, 2.0, 1.2),
        {0.18f, 0.42f, 0.58f});
    builder.box(
        mesh.room, Vec3(108.4, 2.65, 0.0), Vec3(0.10, 0.08, 3.2),
        {0.10f, 0.90f, 1.5f}, 1.0f);

    return mesh;
}

struct LightingOccluder {
    Vec3 minimum;
    Vec3 maximum;
    int room;
};

struct LightingTriangle {
    Vec3 a;
    Vec3 b;
    Vec3 c;
    Vec3 minimum;
    Vec3 maximum;
    Vec3 centroid;
};

struct TriangleBvhNode {
    Vec3 minimum;
    Vec3 maximum;
    std::size_t begin = 0;
    std::size_t count = 0;
    std::size_t left = 0;
    std::size_t right = 0;
};

class TriangleBvh {
public:
    void build(std::vector<LightingTriangle> triangles) {
        triangles_ = std::move(triangles);
        nodes_.clear();
        if (!triangles_.empty()) {
            nodes_.reserve(triangles_.size() / 4 + 1);
            buildRange(0, triangles_.size());
        }
    }

    bool occluded(
        const Vec3& start,
        const Vec3& end,
        double maxFraction = 1.0) const {
        if (nodes_.empty() || maxFraction <= 0.0) return false;

        std::array<std::size_t, 128> pending = {};
        std::size_t pendingCount = 1;
        pending[0] = 0;
        while (pendingCount > 0) {
            const std::size_t nodeIndex = pending[--pendingCount];
            const TriangleBvhNode& node = nodes_[nodeIndex];
            if (!intersectsBounds(
                    start, end, node.minimum, node.maximum, maxFraction)) {
                continue;
            }

            if (node.count > 0) {
                for (std::size_t i = node.begin; i < node.begin + node.count; ++i) {
                    if (intersectsTriangle(start, end, triangles_[i], maxFraction)) {
                        return true;
                    }
                }
            } else {
                pending[pendingCount++] = node.left;
                pending[pendingCount++] = node.right;
            }
        }
        return false;
    }

private:
    std::vector<LightingTriangle> triangles_;
    std::vector<TriangleBvhNode> nodes_;

    static double component(const Vec3& value, int axis) {
        return axis == 0 ? value.x : axis == 1 ? value.y : value.z;
    }

    std::size_t buildRange(std::size_t begin, std::size_t end) {
        TriangleBvhNode node;
        node.minimum = Vec3(
            std::numeric_limits<double>::max(),
            std::numeric_limits<double>::max(),
            std::numeric_limits<double>::max());
        node.maximum = Vec3(
            std::numeric_limits<double>::lowest(),
            std::numeric_limits<double>::lowest(),
            std::numeric_limits<double>::lowest());
        Vec3 centroidMinimum = node.minimum;
        Vec3 centroidMaximum = node.maximum;
        for (std::size_t i = begin; i < end; ++i) {
            const LightingTriangle& triangle = triangles_[i];
            node.minimum.x = std::min(node.minimum.x, triangle.minimum.x);
            node.minimum.y = std::min(node.minimum.y, triangle.minimum.y);
            node.minimum.z = std::min(node.minimum.z, triangle.minimum.z);
            node.maximum.x = std::max(node.maximum.x, triangle.maximum.x);
            node.maximum.y = std::max(node.maximum.y, triangle.maximum.y);
            node.maximum.z = std::max(node.maximum.z, triangle.maximum.z);
            centroidMinimum.x =
                std::min(centroidMinimum.x, triangle.centroid.x);
            centroidMinimum.y =
                std::min(centroidMinimum.y, triangle.centroid.y);
            centroidMinimum.z =
                std::min(centroidMinimum.z, triangle.centroid.z);
            centroidMaximum.x =
                std::max(centroidMaximum.x, triangle.centroid.x);
            centroidMaximum.y =
                std::max(centroidMaximum.y, triangle.centroid.y);
            centroidMaximum.z =
                std::max(centroidMaximum.z, triangle.centroid.z);
        }

        const std::size_t nodeIndex = nodes_.size();
        nodes_.push_back(node);
        const std::size_t count = end - begin;
        if (count <= 8) {
            nodes_[nodeIndex].begin = begin;
            nodes_[nodeIndex].count = count;
            return nodeIndex;
        }

        const double extents[] = {
            centroidMaximum.x - centroidMinimum.x,
            centroidMaximum.y - centroidMinimum.y,
            centroidMaximum.z - centroidMinimum.z
        };
        int axis = 0;
        if (extents[1] > extents[axis]) axis = 1;
        if (extents[2] > extents[axis]) axis = 2;
        const std::size_t middle = begin + count / 2;
        std::nth_element(
            triangles_.begin() + static_cast<std::ptrdiff_t>(begin),
            triangles_.begin() + static_cast<std::ptrdiff_t>(middle),
            triangles_.begin() + static_cast<std::ptrdiff_t>(end),
            [axis](const LightingTriangle& left, const LightingTriangle& right) {
                return component(left.centroid, axis) <
                    component(right.centroid, axis);
            });
        const std::size_t left = buildRange(begin, middle);
        const std::size_t right = buildRange(middle, end);
        nodes_[nodeIndex].left = left;
        nodes_[nodeIndex].right = right;
        return nodeIndex;
    }

    static bool intersectsBounds(
        const Vec3& start,
        const Vec3& end,
        const Vec3& minimum,
        const Vec3& maximum,
        double maxFraction) {
        double nearFraction = 0.0;
        double farFraction = maxFraction;
        const double starts[] = {start.x, start.y, start.z};
        const double ends[] = {end.x, end.y, end.z};
        const double minimums[] = {minimum.x, minimum.y, minimum.z};
        const double maximums[] = {maximum.x, maximum.y, maximum.z};
        for (int axis = 0; axis < 3; ++axis) {
            const double direction = ends[axis] - starts[axis];
            if (std::abs(direction) < 1e-10) {
                if (starts[axis] < minimums[axis] ||
                    starts[axis] > maximums[axis]) {
                    return false;
                }
                continue;
            }
            double first = (minimums[axis] - starts[axis]) / direction;
            double second = (maximums[axis] - starts[axis]) / direction;
            if (first > second) std::swap(first, second);
            nearFraction = std::max(nearFraction, first);
            farFraction = std::min(farFraction, second);
            if (nearFraction > farFraction) return false;
        }
        return farFraction > 1e-5 && nearFraction < maxFraction;
    }

    static bool intersectsTriangle(
        const Vec3& start,
        const Vec3& end,
        const LightingTriangle& triangle,
        double maxFraction) {
        const Vec3 direction(
            end.x - start.x, end.y - start.y, end.z - start.z);
        const Vec3 edge1(
            triangle.b.x - triangle.a.x,
            triangle.b.y - triangle.a.y,
            triangle.b.z - triangle.a.z);
        const Vec3 edge2(
            triangle.c.x - triangle.a.x,
            triangle.c.y - triangle.a.y,
            triangle.c.z - triangle.a.z);
        const Vec3 p(
            direction.y * edge2.z - direction.z * edge2.y,
            direction.z * edge2.x - direction.x * edge2.z,
            direction.x * edge2.y - direction.y * edge2.x);
        const double determinant =
            edge1.x * p.x + edge1.y * p.y + edge1.z * p.z;
        if (std::abs(determinant) < 1e-10) return false;

        const double inverseDeterminant = 1.0 / determinant;
        const Vec3 fromA(
            start.x - triangle.a.x,
            start.y - triangle.a.y,
            start.z - triangle.a.z);
        const double u = (
            fromA.x * p.x + fromA.y * p.y + fromA.z * p.z) *
            inverseDeterminant;
        if (u < 0.0 || u > 1.0) return false;

        const Vec3 q(
            fromA.y * edge1.z - fromA.z * edge1.y,
            fromA.z * edge1.x - fromA.x * edge1.z,
            fromA.x * edge1.y - fromA.y * edge1.x);
        const double v = (
            direction.x * q.x + direction.y * q.y + direction.z * q.z) *
            inverseDeterminant;
        if (v < 0.0 || u + v > 1.0) return false;
        const double fraction = (
            edge2.x * q.x + edge2.y * q.y + edge2.z * q.z) *
            inverseDeterminant;
        return fraction > 1e-4 && fraction < maxFraction - 1e-4;
    }
};

struct LightingContext {
    const PortalSystem* portals;
    std::vector<LightingOccluder> occluders;
    TriangleBvh staticTriangles;
    TriangleBvh dynamicTriangles;
};

struct RenderSection {
    int room = 0;
    Vec3 minimum;
    Vec3 maximum;
    std::size_t offset = 0;
    std::size_t vertexCount = 0;
};

int roomForPosition(const Vec3& position) {
    if (position.x >= 100.0 && position.x < 110.0) return 9;
    if (position.x >= 60.0 && position.x < 100.0) return 8;
    if (position.x >= 25.0 && position.x < 35.0 &&
        position.z < -5.0) return 6;
    if (position.x >= 25.0 && position.x < 35.0 &&
        position.z > 5.0) return 7;
    if (position.x < 5.0) return 0;
    if (position.x < 15.0) return 1;
    if (position.x < 25.0) return 2;
    if (position.x < 35.0) return 3;
    if (position.x < 45.0) return 4;
    return 5;
}

bool boundsIntersectFrustum(
    const Vec3& minimum,
    const Vec3& maximum,
    const Mat4& viewProjection) {
    bool outsideLeft = true;
    bool outsideRight = true;
    bool outsideTop = true;
    bool outsideBottom = true;
    bool outsideNear = true;
    bool outsideFar = true;
    for (int corner = 0; corner < 8; ++corner) {
        const float x = static_cast<float>(
            (corner & 1) != 0 ? maximum.x : minimum.x);
        const float y = static_cast<float>(
            (corner & 2) != 0 ? maximum.y : minimum.y);
        const float z = static_cast<float>(
            (corner & 4) != 0 ? maximum.z : minimum.z);
        const float clipX =
            viewProjection.values[0] * x +
            viewProjection.values[4] * y +
            viewProjection.values[8] * z +
            viewProjection.values[12];
        const float clipY =
            viewProjection.values[1] * x +
            viewProjection.values[5] * y +
            viewProjection.values[9] * z +
            viewProjection.values[13];
        const float clipZ =
            viewProjection.values[2] * x +
            viewProjection.values[6] * y +
            viewProjection.values[10] * z +
            viewProjection.values[14];
        const float clipW =
            viewProjection.values[3] * x +
            viewProjection.values[7] * y +
            viewProjection.values[11] * z +
            viewProjection.values[15];
        outsideLeft = outsideLeft && clipX < -clipW;
        outsideRight = outsideRight && clipX > clipW;
        outsideTop = outsideTop && clipY < -clipW;
        outsideBottom = outsideBottom && clipY > clipW;
        outsideNear = outsideNear && clipZ < 0.0f;
        outsideFar = outsideFar && clipZ > clipW;
    }

    return !(outsideLeft || outsideRight || outsideTop ||
             outsideBottom || outsideNear || outsideFar);
}

bool roomIntersectsFrustum(int room, const Mat4& viewProjection) {
    static const std::array<Vec3, MAX_RENDER_ROOMS> minimums = {
        Vec3(-5.0, 0.0, -5.0), Vec3(5.0, 0.0, -5.0),
        Vec3(15.0, 0.0, -5.0), Vec3(25.0, 0.0, -5.0),
        Vec3(35.0, 0.0, -5.0), Vec3(45.0, 0.0, -5.0),
        Vec3(25.0, 0.0, -15.0), Vec3(25.0, 0.0, 5.0),
        Vec3(60.0, 0.0, -18.0), Vec3(100.0, 0.0, -5.0)
    };
    static const std::array<Vec3, MAX_RENDER_ROOMS> maximums = {
        Vec3(5.0, 3.0, 5.0), Vec3(15.0, 3.0, 5.0),
        Vec3(25.0, 3.0, 5.0), Vec3(35.0, 3.0, 5.0),
        Vec3(45.0, 3.0, 5.0), Vec3(55.0, 3.0, 5.0),
        Vec3(35.0, 3.0, -5.0), Vec3(35.0, 3.0, 15.0),
        Vec3(100.0, 18.0, 18.0), Vec3(110.0, 3.0, 5.0)
    };
    if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS)) return false;
    return boundsIntersectFrustum(
        minimums[room], maximums[room], viewProjection);
}

void appendLightingTriangle(
    std::vector<LightingTriangle>& triangles,
    const Vec3& a,
    const Vec3& b,
    const Vec3& c) {
    LightingTriangle triangle;
    triangle.a = a;
    triangle.b = b;
    triangle.c = c;
    triangle.minimum = Vec3(
        std::min(a.x, std::min(b.x, c.x)),
        std::min(a.y, std::min(b.y, c.y)),
        std::min(a.z, std::min(b.z, c.z)));
    triangle.maximum = Vec3(
        std::max(a.x, std::max(b.x, c.x)),
        std::max(a.y, std::max(b.y, c.y)),
        std::max(a.z, std::max(b.z, c.z)));
    triangle.centroid = Vec3(
        (a.x + b.x + c.x) / 3.0,
        (a.y + b.y + c.y) / 3.0,
        (a.z + b.z + c.z) / 3.0);
    triangles.push_back(triangle);
}

void appendMeshTriangles(
    const std::vector<Vertex>& vertices,
    std::vector<LightingTriangle>& triangles) {
    for (std::size_t i = 0; i + 2 < vertices.size(); i += 3) {
        const auto position = [](const Vertex& vertex) {
            return Vec3(
                vertex.position[0],
                vertex.position[1],
                vertex.position[2]);
        };
        appendLightingTriangle(
            triangles,
            position(vertices[i]),
            position(vertices[i + 1]),
            position(vertices[i + 2]));
    }
}

void appendBoxTriangles(
    std::vector<LightingTriangle>& triangles,
    const Vec3& center,
    const Vec3& size) {
    const double x0 = center.x - size.x * 0.5;
    const double x1 = center.x + size.x * 0.5;
    const double y0 = center.y - size.y * 0.5;
    const double y1 = center.y + size.y * 0.5;
    const double z0 = center.z - size.z * 0.5;
    const double z1 = center.z + size.z * 0.5;
    const Vec3 p000(x0, y0, z0);
    const Vec3 p001(x0, y0, z1);
    const Vec3 p010(x0, y1, z0);
    const Vec3 p011(x0, y1, z1);
    const Vec3 p100(x1, y0, z0);
    const Vec3 p101(x1, y0, z1);
    const Vec3 p110(x1, y1, z0);
    const Vec3 p111(x1, y1, z1);
    const Vec3 faces[6][4] = {
        {p001, p101, p111, p011},
        {p100, p000, p010, p110},
        {p000, p001, p011, p010},
        {p101, p100, p110, p111},
        {p011, p111, p110, p010},
        {p000, p100, p101, p001}
    };
    for (const auto& face : faces) {
        appendLightingTriangle(triangles, face[0], face[1], face[2]);
        appendLightingTriangle(triangles, face[0], face[2], face[3]);
    }
}

bool segmentPassesOpening(
    const Vec3& surface,
    const Vec3& light,
    int portalIndex,
    const LightingContext& context,
    double& maxFraction,
    double& crossingFraction) {
    maxFraction = 1.0;
    crossingFraction = 1.0;
    if (portalIndex >= 0) {
        const Portal& portal =
            context.portals->portal(static_cast<std::size_t>(portalIndex));
        const double cosine = std::cos(portal.yaw);
        const double sine = std::sin(portal.yaw);
        const auto localCoordinates = [&](const Vec3& point) {
            const double dx = point.x - portal.center.x;
            const double dz = point.z - portal.center.z;
            return Vec3(
                cosine * dx - sine * dz,
                point.y - portal.center.y,
                sine * dx + cosine * dz);
        };
        const Vec3 start = localCoordinates(surface);
        const Vec3 end = localCoordinates(light);
        if (start.z * end.z >= 0.0) return false;

        const double crossing = start.z / (start.z - end.z);
        crossingFraction = crossing;
        const double x = start.x + (end.x - start.x) * crossing;
        const double y = start.y + (end.y - start.y) * crossing;
        if (std::abs(x) > portal.halfWidth - 0.025 ||
            std::abs(y) > portal.halfHeight - 0.025) {
            return false;
        }
        maxFraction = std::max(0.0, crossing - 0.01);
    } else if (portalIndex <= -2 && portalIndex != TFFSEL_PORTAL_OPEN_AIR) {
        const bool xDoor = portalIndex >= -5;
        const double plane = xDoor
            ? -10.0 * portalIndex - 5.0
            : (portalIndex == -6 ? -5.0 : 5.0);
        const double startAxis = xDoor ? surface.x : surface.z;
        const double endAxis = xDoor ? light.x : light.z;
        const double denominator = endAxis - startAxis;
        if ((startAxis - plane) * (endAxis - plane) >= 0.0 ||
            std::abs(denominator) < 1e-8) {
            return false;
        }
        const double crossing = (plane - startAxis) / denominator;
        crossingFraction = crossing;
        const double alongStart = xDoor ? surface.z : surface.x;
        const double alongEnd = xDoor ? light.z : light.x;
        const double along = alongStart + (alongEnd - alongStart) * crossing;
        const double y = surface.y + (light.y - surface.y) * crossing;
        const double doorCenter = plane == 15.0 || plane == 35.0
            ? 2.0
            : (plane == 25.0 || plane == 45.0 ? -2.0 : 0.0);
        if (y < 0.425 || y > 2.575 ||
            std::abs(along - doorCenter) > 1.275) {
            return false;
        }
        maxFraction = std::max(0.0, crossing - 0.01);
    }
    if (portalIndex == -1) {
        const double partitionPlanes[] = {10.0, 20.0};
        const double doorCenters[] = {2.0, -2.0};
        for (std::size_t i = 0; i < 2; ++i) {
            const double denominator = light.x - surface.x;
            if (std::abs(denominator) < 1e-8) continue;
            const double crossing =
                (partitionPlanes[i] - surface.x) / denominator;
            if (crossing <= 0.0 || crossing >= 1.0) continue;
            const double z = surface.z + (light.z - surface.z) * crossing;
            const double y = surface.y + (light.y - surface.y) * crossing;
            if (std::abs(z - doorCenters[i]) > 1.275 ||
                y < 0.425 || y > 2.575) {
                return false;
            }
        }
    }
    return true;
}

Vec3 interpolate(const Vec3& start, const Vec3& end, double fraction) {
    return Vec3(
        start.x + (end.x - start.x) * fraction,
        start.y + (end.y - start.y) * fraction,
        start.z + (end.z - start.z) * fraction);
}

bool sceneOccluded(
    const LightingContext& context,
    const Vec3& start,
    const Vec3& end,
    double maxFraction) {
    return context.staticTriangles.occluded(start, end, maxFraction) ||
        context.dynamicTriangles.occluded(start, end, maxFraction);
}

bool lightingVisibilityQuery(
    const Vec3& surface,
    const Vec3& light,
    int portalIndex,
    void* opaqueContext) {
    const LightingContext& context =
        *static_cast<const LightingContext*>(opaqueContext);
    double maxFraction = 1.0;
    double crossingFraction = 1.0;
    if (!segmentPassesOpening(
            surface, light, portalIndex, context,
            maxFraction, crossingFraction)) {
        return false;
    }

    const double receiverSegmentEnd =
        portalIndex >= 0 ? maxFraction : 1.0;
    if (sceneOccluded(context, surface, light, receiverSegmentEnd)) {
        return false;
    }

    if (portalIndex >= 0) {
        const Vec3 crossing = interpolate(surface, light, crossingFraction);
        const Vec3 sourceCrossing =
            context.portals->mapPosition(crossing, portalIndex);
        const Vec3 sourceLight =
            context.portals->mapPosition(light, portalIndex);
        const Portal& sourcePortal =
            context.portals->portal(static_cast<std::size_t>(portalIndex ^ 1));
        const Vec3 sourceNormal(
            std::sin(sourcePortal.yaw), 0.0, std::cos(sourcePortal.yaw));
        const Vec3 sourceStart(
            sourceCrossing.x + sourceNormal.x * 0.02,
            sourceCrossing.y + sourceNormal.y * 0.02,
            sourceCrossing.z + sourceNormal.z * 0.02);
        if (sceneOccluded(context, sourceStart, sourceLight, 1.0)) {
            return false;
        }
    }
    return true;
}

double smoothstep(double edge0, double edge1, double value) {
    const double t = std::max(
        0.0, std::min(1.0, (value - edge0) / (edge1 - edge0)));
    return t * t * (3.0 - 2.0 * t);
}

double dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

double smoothSegmentVisibility(
    const LightingContext& context,
    const Vec3& start,
    const Vec3& end,
    double maxFraction,
    int room) {
    const Vec3 ray(
        end.x - start.x, end.y - start.y, end.z - start.z);
    const double rayLengthSquared = dot(ray, ray);
    if (rayLengthSquared < 1e-8) return 1.0;

    const double inverseRayLength = 1.0 / std::sqrt(rayLengthSquared);
    const Vec3 direction(
        ray.x * inverseRayLength,
        ray.y * inverseRayLength,
        ray.z * inverseRayLength);
    double visibility = 1.0;
    for (const LightingOccluder& occluder : context.occluders) {
        if (occluder.room != room) continue;
        const Vec3 center(
            (occluder.minimum.x + occluder.maximum.x) * 0.5,
            (occluder.minimum.y + occluder.maximum.y) * 0.5,
            (occluder.minimum.z + occluder.maximum.z) * 0.5);
        const double fraction = dot(
            Vec3(
                center.x - start.x,
                center.y - start.y,
                center.z - start.z),
            ray) / rayLengthSquared;
        if (fraction <= 0.0 || fraction >= maxFraction) continue;

        const Vec3 closest(
            start.x + ray.x * fraction,
            start.y + ray.y * fraction,
            start.z + ray.z * fraction);
        const double dx = closest.x - center.x;
        const double dy = closest.y - center.y;
        const double dz = closest.z - center.z;
        const double halfX =
            (occluder.maximum.x - occluder.minimum.x) * 0.5;
        const double halfY =
            (occluder.maximum.y - occluder.minimum.y) * 0.5;
        const double halfZ =
            (occluder.maximum.z - occluder.minimum.z) * 0.5;
        const double distanceToSilhouette = projectedBoxSignedDistance(
            Vec3(dx, dy, dz),
            direction,
            Vec3(halfX, halfY, halfZ));
        visibility *= smoothstep(-0.24, 0.24, distanceToSilhouette);
        if (visibility <= 0.001) return 0.0;
    }
    return visibility;
}

double lightingSmoothVisibilityQuery(
    const Vec3& surface,
    const Vec3& light,
    int portalIndex,
    void* opaqueContext) {
    const LightingContext& context =
        *static_cast<const LightingContext*>(opaqueContext);
    double maxFraction = 1.0;
    double crossingFraction = 1.0;
    if (!segmentPassesOpening(
            surface, light, portalIndex, context,
            maxFraction, crossingFraction)) {
        return 0.0;
    }

    double visibility = smoothSegmentVisibility(
        context, surface, light, maxFraction, roomForPosition(surface));
    if (portalIndex >= 0) {
        const Vec3 crossing = interpolate(surface, light, crossingFraction);
        const Vec3 sourceCrossing =
            context.portals->mapPosition(crossing, portalIndex);
        const Vec3 sourceLight =
            context.portals->mapPosition(light, portalIndex);
        const Portal& sourcePortal =
            context.portals->portal(static_cast<std::size_t>(portalIndex ^ 1));
        const Vec3 sourceNormal(
            std::sin(sourcePortal.yaw), 0.0, std::cos(sourcePortal.yaw));
        const Vec3 sourceStart(
            sourceCrossing.x + sourceNormal.x * 0.02,
            sourceCrossing.y + sourceNormal.y * 0.02,
            sourceCrossing.z + sourceNormal.z * 0.02);
        visibility *= smoothSegmentVisibility(
            context,
            sourceStart,
            sourceLight,
            1.0,
            roomForPosition(sourceStart));
    }
    return visibility;
}

struct SurfaceVertexKeyHash {
    std::size_t operator()(const std::array<int, 10>& key) const {
        std::size_t value = 0;
        for (int component : key) {
            value ^= std::hash<int>{}(component) +
                0x9e3779b9u + (value << 6) + (value >> 2);
        }
        return value;
    }
};

struct SurfaceLightingState {
    TFFSELSystem system;
    LightingContext context;
    std::vector<Vertex> sourceVertices;
    std::vector<std::size_t> anchorForVertex;
    std::array<std::size_t, MAX_RENDER_ROOMS> roomOffsets = {};
    std::array<std::size_t, MAX_RENDER_ROOMS> roomVertexCounts = {};
    std::vector<RenderSection> renderSections;
    std::vector<LightingOccluder> staticOccluders;
    std::vector<TFFSELDirectLight> staticLights;
    std::vector<TFFSELDirectLight> virtualLights;
    std::vector<TFFSELDirectLight> currentLights;
    std::array<Vec3, MAX_RENDER_ROOMS> roomIndirectRadiance = {};
};

void addBoxOccluder(
    std::vector<LightingOccluder>& output,
    const Vec3& center,
    const Vec3& size,
    int room) {
    output.push_back({
        Vec3(
            center.x - size.x * 0.5,
            center.y - size.y * 0.5,
            center.z - size.z * 0.5),
        Vec3(
            center.x + size.x * 0.5,
            center.y + size.y * 0.5,
            center.z + size.z * 0.5),
        room
    });
}

std::array<int, 10> surfaceVertexKey(const Vertex& vertex, int room) {
    constexpr double scale = 10000.0;
    return {
        static_cast<int>(std::lround(vertex.position[0] * scale)),
        static_cast<int>(std::lround(vertex.position[1] * scale)),
        static_cast<int>(std::lround(vertex.position[2] * scale)),
        static_cast<int>(std::lround(vertex.normal[0] * scale)),
        static_cast<int>(std::lround(vertex.normal[1] * scale)),
        static_cast<int>(std::lround(vertex.normal[2] * scale)),
        static_cast<int>(std::lround(vertex.color[0] * scale)),
        static_cast<int>(std::lround(vertex.color[1] * scale)),
        static_cast<int>(std::lround(vertex.color[2] * scale)),
        room
    };
}

void initializeSurfaceLighting(
    MeshData& mesh,
    const PortalSystem& portals,
    SurfaceLightingState& lighting) {
    lighting.context.portals = &portals;
    std::vector<LightingTriangle> staticTriangles;
    staticTriangles.reserve((mesh.room.size() + mesh.mirrors.size()) / 3);
    appendMeshTriangles(mesh.room, staticTriangles);
    appendMeshTriangles(mesh.mirrors, staticTriangles);
    lighting.context.staticTriangles.build(std::move(staticTriangles));
    if (mesh.room.size() % 3 != 0) {
        throw std::runtime_error("Static room mesh is not a triangle list");
    }

    struct ChunkData {
        std::vector<Vertex> vertices;
        Vec3 minimum{
            std::numeric_limits<double>::max(),
            std::numeric_limits<double>::max(),
            std::numeric_limits<double>::max()};
        Vec3 maximum{
            std::numeric_limits<double>::lowest(),
            std::numeric_limits<double>::lowest(),
            std::numeric_limits<double>::lowest()};
    };
    std::map<std::tuple<int, int, int, int>, ChunkData> chunks;
    for (std::size_t i = 0; i < mesh.room.size(); i += 3) {
        const Vertex& a = mesh.room[i];
        const Vertex& b = mesh.room[i + 1];
        const Vertex& c = mesh.room[i + 2];
        const Vec3 center(
            (a.position[0] + b.position[0] + c.position[0]) / 3.0,
            (a.position[1] + b.position[1] + c.position[1]) / 3.0,
            (a.position[2] + b.position[2] + c.position[2]) / 3.0);
        const int room = roomForPosition(center);
        if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS)) {
            throw std::runtime_error("Static geometry has an invalid room id");
        }
        const int chunkX = static_cast<int>(
            std::floor(center.x / RENDER_CHUNK_SIZE));
        const int chunkY = static_cast<int>(
            std::floor(center.y / RENDER_CHUNK_SIZE));
        const int chunkZ = static_cast<int>(
            std::floor(center.z / RENDER_CHUNK_SIZE));
        ChunkData& chunk = chunks[
            std::make_tuple(room, chunkX, chunkY, chunkZ)];
        for (std::size_t vertexIndex = i; vertexIndex < i + 3; ++vertexIndex) {
            Vertex vertex = mesh.room[vertexIndex];
            vertex.roomId = static_cast<float>(room);
            chunk.vertices.push_back(vertex);
            chunk.minimum.x = std::min(
                chunk.minimum.x, static_cast<double>(vertex.position[0]));
            chunk.minimum.y = std::min(
                chunk.minimum.y, static_cast<double>(vertex.position[1]));
            chunk.minimum.z = std::min(
                chunk.minimum.z, static_cast<double>(vertex.position[2]));
            chunk.maximum.x = std::max(
                chunk.maximum.x, static_cast<double>(vertex.position[0]));
            chunk.maximum.y = std::max(
                chunk.maximum.y, static_cast<double>(vertex.position[1]));
            chunk.maximum.z = std::max(
                chunk.maximum.z, static_cast<double>(vertex.position[2]));
        }
    }

    for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
        lighting.roomOffsets[room] = lighting.sourceVertices.size();
        for (const auto& entry : chunks) {
            if (std::get<0>(entry.first) != static_cast<int>(room)) continue;
            RenderSection section;
            section.room = static_cast<int>(room);
            section.minimum = entry.second.minimum;
            section.maximum = entry.second.maximum;
            section.offset = lighting.sourceVertices.size();
            section.vertexCount = entry.second.vertices.size();
            lighting.sourceVertices.insert(
                lighting.sourceVertices.end(),
                entry.second.vertices.begin(),
                entry.second.vertices.end());
            lighting.renderSections.push_back(section);
        }
        lighting.roomVertexCounts[room] =
            lighting.sourceVertices.size() - lighting.roomOffsets[room];
    }
    lighting.anchorForVertex.resize(lighting.sourceVertices.size());

    std::unordered_map<
        std::array<int, 10>, std::size_t, SurfaceVertexKeyHash> anchorIndices;
    anchorIndices.reserve(lighting.sourceVertices.size());
    std::vector<TFFSELAnchor> anchors;
    anchors.reserve(lighting.sourceVertices.size() / 4);
    for (std::size_t i = 0; i < lighting.sourceVertices.size(); ++i) {
        const Vertex& vertex = lighting.sourceVertices[i];
        const Vec3 position(
            vertex.position[0], vertex.position[1], vertex.position[2]);
        const int room = static_cast<int>(vertex.roomId);
        const auto key = surfaceVertexKey(vertex, room);
        const auto found = anchorIndices.find(key);
        if (found != anchorIndices.end()) {
            lighting.anchorForVertex[i] = found->second;
            continue;
        }

        TFFSELAnchor anchor;
        anchor.position = position;
        anchor.normal = Vec3(
            vertex.normal[0], vertex.normal[1], vertex.normal[2]);
        anchor.albedo = Vec3(
            vertex.color[0], vertex.color[1], vertex.color[2]);
        anchor.confidence = 1.0f;
        anchor.room = room;
        const std::size_t index = anchors.size();
        anchors.push_back(anchor);
        anchorIndices.emplace(key, index);
        lighting.anchorForVertex[i] = index;
    }
    lighting.system.setSurfaceAnchors(std::move(anchors));

    addBoxOccluder(
        lighting.staticOccluders, Vec3(-2.2,0.8,-1.2), Vec3(1.0,1.6,1.0), 0);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(12.0,0.45,2.2), Vec3(0.9,0.9,0.9), 1);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(7.5,0.35,2.0), Vec3(2.4,0.7,0.7), 1);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(18.0,1.5,-3.0), Vec3(0.65,3.0,0.65), 2);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(22.0,1.5,-3.0), Vec3(0.65,3.0,0.65), 2);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(18.0,1.5,3.0), Vec3(0.65,3.0,0.65), 2);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(22.0,1.5,3.0), Vec3(0.65,3.0,0.65), 2);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(20.0,0.55,0.0), Vec3(2.8,1.1,1.7), 2);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(20.0,1.65,0.0), Vec3(1.6,1.1,0.9), 2);
    for (const Vec3& position : {
             Vec3(27.5,1.5,-3.0), Vec3(32.5,1.5,-3.0),
             Vec3(27.5,1.5,3.0), Vec3(32.5,1.5,3.0)}) {
        addBoxOccluder(
            lighting.staticOccluders, position, Vec3(0.6,3.0,0.6), 3);
    }
    addBoxOccluder(
        lighting.staticOccluders, Vec3(29.0,0.6,0.0), Vec3(1.2,1.2,1.2), 3);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(31.0,0.6,0.0), Vec3(1.2,1.2,1.2), 3);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(30.0,1.1,-10.0), Vec3(1.4,2.2,1.0), 6);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(30.0,0.8,10.0), Vec3(1.4,1.6,1.0), 7);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(48.0,0.7,-2.0), Vec3(2.2,1.4,1.0), 5);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(52.0,1.1,2.0), Vec3(1.0,2.2,1.0), 5);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(74.0,0.9,-2.0), Vec3(2.0,1.8,2.0), 8);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(78.0,0.7,3.0), Vec3(1.4,1.4,1.4), 8);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(87.0,1.2,1.0), Vec3(2.2,2.4,2.2), 8);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(93.0,0.65,-4.0), Vec3(1.3,1.3,1.3), 8);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(103.2,0.75,-1.6),
        Vec3(1.2,1.5,1.2), 9);
    addBoxOccluder(
        lighting.staticOccluders, Vec3(107.0,1.0,1.6),
        Vec3(1.2,2.0,1.2), 9);

    const TFFSELDirectLight lightA = {
        Vec3(-2.0, 2.7, 1.0), Vec3(1.0, 0.58, 0.30), 3.2, 0, -1
    };
    const TFFSELDirectLight lightB = {
        Vec3(7.5, 2.65, -2.5), Vec3(0.32, 0.62, 1.0),
        2.2, 1, -1, 0.9, 10.0
    };
    const TFFSELDirectLight lightC = {
        Vec3(17.5, 2.65, 1.0), Vec3(0.62, 1.0, 0.48),
        2.2, 2, -1, 0.9, 10.0
    };
    lighting.staticLights = {
        lightA,
        lightB,
        lightC,
        {Vec3(30.0, 2.7, 1.0), Vec3(1.0, 0.72, 0.30), 2.6, 3, -1},
        {Vec3(37.0, 2.7, 0.0), Vec3(1.0, 0.005, 0.002), 3.2, 4, -1},
        {Vec3(43.0, 2.7, 0.0), Vec3(0.002, 0.02, 1.0), 3.2, 4, -1},
        {Vec3(30.0, 2.7, -10.0), Vec3(0.72, 0.28, 1.0), 2.7, 6, -1},
        {Vec3(30.0, 2.7, 10.0), Vec3(0.30, 1.0, 0.48), 2.7, 7, -1},
        {Vec3(47.0, 3.2, -2.0), Vec3(1.0, 0.78, 0.58), 4.0, 5, -1,
         0.42, 18.0, TFFSELLightRole::Key},
        {Vec3(52.0, 1.8, 2.0), Vec3(0.42, 0.62, 1.0), 1.0, 5, -1,
         0.30, 14.0, TFFSELLightRole::Fill},
        {Vec3(48.0, 2.8, 3.8), Vec3(0.68, 0.82, 1.0), 1.8, 5, -1,
         0.36, 16.0, TFFSELLightRole::Rim},
        // Rooms 8 (open lab) and 9 (fog chamber) are lit by the
        // lighting::Environment owned by the Scene (sun, point, spot lights).
        {lightB.position, lightB.color, 2.2, 2, -2},
        {lightC.position, lightC.color, 2.2, 1, -2},
        {lightC.position, lightC.color, 2.0, 3, -3}
    };
    lighting.virtualLights = {
        {Vec3(30.0, 2.7, 1.0), Vec3(1.0, 0.72, 0.30), 1.8, 2, -3},
        {Vec3(30.0, 2.7, 1.0), Vec3(1.0, 0.72, 0.30), 1.8, 4, -4},
        {Vec3(37.0, 2.7, 0.0), Vec3(1.0, 0.005, 0.002), 2.2, 3, -4},
        {Vec3(43.0, 2.7, 0.0), Vec3(0.002, 0.02, 1.0), 2.2, 3, -4}
    };
    mesh.room = lighting.sourceVertices;
}

TFFSELDirectLight toDirectLight(const lighting::LightRenderData& source) {
    TFFSELDirectLight light;
    light.color = source.color;
    light.energy = source.energy;
    light.targetRoom = source.room;
    light.portalIndex = source.portalIndex;
    light.sourceRadius = source.sourceRadius;
    light.cutoffRadius = source.cutoffRadius;
    light.role = static_cast<TFFSELLightRole>(source.role);
    light.type = static_cast<int>(source.type);
    light.direction = source.direction;
    light.innerCos = source.innerCos;
    light.outerCos = source.outerCos;
    light.position = source.position;
    if (source.type == lighting::LightType::Sun) {
        // Far proxy position along the sun direction; the sun has no falloff.
        const Vec3 toSun = qmath::scale(source.direction, -1.0);
        light.position = qmath::add(
            source.position,
            qmath::scale(toSun, lighting::SunLight::kProxyDistance));
        light.portalIndex = TFFSEL_PORTAL_OPEN_AIR;
    }
    return light;
}

double environmentMediumTransmittance(
    const Vec3& surface, const TFFSELDirectLight& light, void* context) {
    const auto* environment =
        static_cast<const lighting::Environment*>(context);
    lighting::LightRenderData data;
    data.type = static_cast<lighting::LightType>(light.type);
    data.position = light.position;
    data.direction = light.direction;
    data.room = light.targetRoom;
    return environment->fogLightTransmittance(data, surface);
}

std::vector<TFFSELDirectLight> buildLightingSources(
    const SurfaceLightingState& lighting,
    const Scene& scene) {
    std::vector<TFFSELDirectLight> lights = lighting.staticLights;
    lights.insert(
        lights.end(), lighting.virtualLights.begin(), lighting.virtualLights.end());
    const TFFSELDirectLight lightA = lights.front();
    const TFFSELDirectLight lightB = lights[1];
    lights.push_back({
        lighting.context.portals->mapPosition(lightA.position, 0),
        lightA.color, 2.4, 1, 1
    });
    lights.push_back({
        lighting.context.portals->mapPosition(lightB.position, 1),
        lightB.color, 2.4, 0, 0
    });
    for (const lighting::LightRenderData& source :
         scene.environment(TestMap::OpenLighting).gatherLights()) {
        lights.push_back(toDirectLight(source));
    }
    for (const MovingTestLight& source : scene.movingLights()) {
        lights.push_back({
            source.position, source.color, source.energy, source.room, -1
        });
        if (source.room == 3) {
            lights.push_back({
                source.position, source.color, source.energy * 0.75, 4, -4
            });
        } else if (source.room == 5) {
            lights.push_back({
                source.position, source.color, source.energy * 0.75, 4, -5
            });
        }
    }
    return lights;
}

void updateLightingContext(
    SurfaceLightingState& lighting,
    const Scene& scene,
    bool rebuildDynamicTriangles) {
    lighting.context.occluders = lighting.staticOccluders;
    std::vector<LightingTriangle> dynamicTriangles;
    if (rebuildDynamicTriangles) {
        dynamicTriangles.reserve(scene.movingProps().size() * 12);
    }
    for (const MovingTestProp& prop : scene.movingProps()) {
        addBoxOccluder(
            lighting.context.occluders,
            prop.center,
            prop.size,
            prop.room);
        if (rebuildDynamicTriangles) {
            appendBoxTriangles(dynamicTriangles, prop.center, prop.size);
        }
    }
    if (rebuildDynamicTriangles) {
        lighting.context.dynamicTriangles.build(std::move(dynamicTriangles));
    }
}

void applySurfaceLighting(
    SurfaceLightingState& lighting,
    const std::vector<int>& activeRooms) {
    const std::vector<TFFSELAnchor>& anchors =
        lighting.system.surfaceAnchors();
    // No constant ambient term: ambient light exists only if the Environment
    // has a SkyLight (applied in the shader through the baked sky cubes).
    constexpr double ambient = 0.0;
    std::array<Vec3, MAX_RENDER_ROOMS> roomRadiance = {};
    std::array<std::size_t, MAX_RENDER_ROOMS> roomAnchorCounts = {};
    for (const TFFSELAnchor& anchor : anchors) {
        if (anchor.room < 0 ||
            anchor.room >= static_cast<int>(MAX_RENDER_ROOMS) ||
            anchor.confidence <= 0.0f) {
            continue;
        }
        Vec3& radiance = roomRadiance[anchor.room];
        radiance.x += anchor.indirectRadiance.x;
        radiance.y += anchor.indirectRadiance.y;
        radiance.z += anchor.indirectRadiance.z;
        ++roomAnchorCounts[anchor.room];
    }
    for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
        lighting.roomIndirectRadiance[room] =
            roomAnchorCounts[room] == 0
            ? Vec3()
            : Vec3(
                roomRadiance[room].x / roomAnchorCounts[room],
                roomRadiance[room].y / roomAnchorCounts[room],
                roomRadiance[room].z / roomAnchorCounts[room]);
    }
    for (int room : activeRooms) {
        if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS)) continue;
        const std::size_t begin = lighting.roomOffsets[room];
        const std::size_t end = begin + lighting.roomVertexCounts[room];
        for (std::size_t i = begin; i < end; ++i) {
            const TFFSELAnchor& anchor =
                anchors[lighting.anchorForVertex[i]];
            lighting.sourceVertices[i].color[0] =
                static_cast<float>(anchor.albedo.x);
            lighting.sourceVertices[i].color[1] =
                static_cast<float>(anchor.albedo.y);
            lighting.sourceVertices[i].color[2] =
                static_cast<float>(anchor.albedo.z);
            lighting.sourceVertices[i].indirectColor[0] = static_cast<float>(
                ambient * anchor.albedo.x +
                TFF_INDIRECT_INTENSITY * anchor.indirectRadiance.x);
            lighting.sourceVertices[i].indirectColor[1] = static_cast<float>(
                ambient * anchor.albedo.y +
                TFF_INDIRECT_INTENSITY * anchor.indirectRadiance.y);
            lighting.sourceVertices[i].indirectColor[2] = static_cast<float>(
                ambient * anchor.albedo.z +
                TFF_INDIRECT_INTENSITY * anchor.indirectRadiance.z);
        }
    }
}

std::array<std::uint8_t, 7> glyphPattern(char character) {
    switch (character) {
    case 'A': return {14,17,17,31,17,17,17};
    case 'B': return {30,17,17,30,17,17,30};
    case 'C': return {14,17,16,16,16,17,14};
    case 'D': return {30,17,17,17,17,17,30};
    case 'E': return {31,16,16,30,16,16,31};
    case 'F': return {31,16,16,30,16,16,16};
    case 'G': return {14,17,16,23,17,17,15};
    case 'H': return {17,17,17,31,17,17,17};
    case 'I': return {14,4,4,4,4,4,14};
    case 'J': return {7,2,2,2,18,18,12};
    case 'K': return {17,18,20,24,20,18,17};
    case 'L': return {16,16,16,16,16,16,31};
    case 'M': return {17,27,21,21,17,17,17};
    case 'N': return {17,25,21,19,17,17,17};
    case 'O': return {14,17,17,17,17,17,14};
    case 'P': return {30,17,17,30,16,16,16};
    case 'Q': return {14,17,17,17,21,18,13};
    case 'R': return {30,17,17,30,20,18,17};
    case 'S': return {15,16,16,14,1,1,30};
    case 'T': return {31,4,4,4,4,4,4};
    case 'U': return {17,17,17,17,17,17,14};
    case 'V': return {17,17,17,17,17,10,4};
    case 'W': return {17,17,17,21,21,21,10};
    case 'X': return {17,17,10,4,10,17,17};
    case 'Y': return {17,17,10,4,4,4,4};
    case 'Z': return {31,1,2,4,8,16,31};
    case '0': return {14,17,19,21,25,17,14};
    case '1': return {4,12,4,4,4,4,14};
    case '2': return {14,17,1,2,4,8,31};
    case '3': return {30,1,1,14,1,1,30};
    case '4': return {2,6,10,18,31,2,2};
    case '5': return {31,16,16,30,1,1,30};
    case '6': return {14,16,16,30,17,17,14};
    case '7': return {31,1,2,4,8,8,8};
    case '8': return {14,17,17,14,17,17,14};
    case '9': return {14,17,17,15,1,1,14};
    case ':': return {0,4,4,0,4,4,0};
    case '+': return {0,4,4,31,4,4,0};
    case '|': return {4,4,4,4,4,4,4};
    case '-': return {0,0,0,31,0,0,0};
    default: return {0,0,0,0,0,0,0};
    }
}

void appendScreenQuad(
    std::vector<Vertex>& output,
    double x0,
    double y0,
    double x1,
    double y1,
    std::uint32_t width,
    std::uint32_t height,
    const std::array<float, 3>& color) {
    const float left = static_cast<float>(2.0 * x0 / width - 1.0);
    const float right = static_cast<float>(2.0 * x1 / width - 1.0);
    const float top = static_cast<float>(2.0 * y0 / height - 1.0);
    const float bottom = static_cast<float>(2.0 * y1 / height - 1.0);
    const auto vertex = [&](float x, float y) {
        Vertex result = {};
        result.position[0] = x;
        result.position[1] = y;
        result.position[2] = 0.0f;
        result.normal[1] = 1.0f;
        result.color[0] = color[0];
        result.color[1] = color[1];
        result.color[2] = color[2];
        result.emissive = 1.0f;
        result.alpha = 1.0f;
        result.roomId = -1.0f;
        output.push_back(result);
    };
    vertex(left, top);
    vertex(right, top);
    vertex(right, bottom);
    vertex(left, top);
    vertex(right, bottom);
    vertex(left, bottom);
}

void appendScreenText(
    std::vector<Vertex>& output,
    const std::string& text,
    double x,
    double y,
    double pixelSize,
    std::uint32_t width,
    std::uint32_t height,
    const std::array<float, 3>& color) {
    double cursor = x;
    for (char character : text) {
        const auto pattern = glyphPattern(character);
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 5; ++column) {
                if ((pattern[row] & (1u << (4 - column))) == 0) continue;
                const double left = cursor + column * pixelSize;
                const double top = y + row * pixelSize;
                appendScreenQuad(
                    output, left, top, left + pixelSize, top + pixelSize,
                    width, height, color);
            }
        }
        cursor += pixelSize * 6.0;
    }
}

std::vector<Vertex> buildOverlayMesh(
    const Scene& scene,
    int fps,
    std::uint32_t width,
    std::uint32_t height,
    const std::string& extraStatus = std::string()) {
    std::vector<Vertex> vertices;
    const std::array<float, 3> panel = {0.025f, 0.035f, 0.055f};
    const std::array<float, 3> textColor = {0.92f, 0.95f, 1.0f};
    const std::uint32_t panelWidth = std::min<std::uint32_t>(width - 16, 1040);
    const std::uint32_t panelHeight = scene.helpVisible() ? 110 : 25;
    appendScreenQuad(
        vertices, 8, 8, 8 + panelWidth, 8 + panelHeight,
        width, height, panel);

    appendScreenText(
        vertices,
        "FPS " + std::to_string(fps) + " | MAP " + scene.zoneName() +
            " | VIEW " + scene.debugViewName() + extraStatus,
        14, 12, 1.5, width, height, textColor);
    if (scene.helpVisible()) {
        appendScreenText(
            vertices, "F1 HIDE | WASD MOVE | MOUSE LOOK",
            14, 34, 1.5, width, height, textColor);
        appendScreenText(
            vertices, "SPACE UP | CTRL DOWN | BRACKETS EXPOSURE | ESC EXIT",
            14, 50, 1.5, width, height, textColor);
        appendScreenText(
            vertices,
            "PBR: ROUGHNESS / METAL | HEIGHT / MASK / TRANSMISSION | HDR + ACES",
            14, 66, 1.5, width, height, textColor);
        appendScreenText(
            vertices, "1 PORTALS | 2 OPEN | F FOG | F7 TAAU VIEW | F8 FXAA | R RES | WHEEL VIEW",
            14, 82, 1.5, width, height, textColor);
        appendScreenText(
            vertices, "TAAU SPLIT: INPUT LEFT | RESOLVED RIGHT | MOTION MAGENTA = INVALID",
            14, 98, 1.5, width, height, textColor);
    }
    return vertices;
}

std::vector<Vertex> buildDynamicSceneMesh(
    const Scene& scene,
    const SurfaceLightingState& lighting,
    int room,
    bool translucent) {
    std::vector<Vertex> vertices;
    MeshBuilder builder;
    if (!translucent) {
        for (const lighting::LightRenderData& light :
             scene.environment(TestMap::OpenLighting).gatherLights()) {
            if (light.type == lighting::LightType::Sun) continue;
            if (roomForPosition(light.position) != room) continue;
            const std::array<float, 3> color = {
                static_cast<float>(light.color.x),
                static_cast<float>(light.color.y),
                static_cast<float>(light.color.z)
            };
            builder.box(
                vertices, light.position, Vec3(0.18, 0.18, 0.18), color, 1.0f);
        }
        for (const TFFSELDirectLight& light : lighting.staticLights) {
            if (light.portalIndex != -1) continue;
            if (roomForPosition(light.position) != room) continue;
            const std::array<float, 3> color = {
                static_cast<float>(light.color.x),
                static_cast<float>(light.color.y),
                static_cast<float>(light.color.z)
            };
            builder.box(
                vertices, light.position, Vec3(0.18, 0.18, 0.18), color, 1.0f);
        }
    }
    for (const MovingTestProp& prop : scene.movingProps()) {
        if (prop.room != room) continue;
        const bool propIsTranslucent =
            prop.surfaceMaterial.opacity < 0.999f ||
            prop.surfaceMaterial.transmission > 0.0f;
        if (propIsTranslucent != translucent) continue;
        const std::size_t firstVertex = vertices.size();
        builder.box(vertices, prop.center, prop.size, prop.color);
        const float roughnessVariation = 0.72f + 0.28f * hashUnit(
            static_cast<float>(prop.center.x),
            static_cast<float>(prop.center.y),
            static_cast<float>(prop.center.z));
        for (std::size_t i = firstVertex; i < vertices.size(); ++i) {
            vertices[i].pbrProperties[0] = std::clamp(
                prop.surfaceMaterial.roughness * roughnessVariation,
                0.045f, 1.0f);
            vertices[i].pbrProperties[1] = prop.surfaceMaterial.metallic;
            vertices[i].pbrProperties[2] =
                prop.surfaceMaterial.ambientOcclusion;
            vertices[i].surfaceEffects[0] =
                prop.surfaceMaterial.heightScale;
            vertices[i].surfaceEffects[1] =
                prop.surfaceMaterial.opacity;
            vertices[i].surfaceEffects[2] =
                prop.surfaceMaterial.transmission;
            vertices[i].surfaceEffects[3] =
                prop.surfaceMaterial.alphaMasked ? 1.0f : 0.0f;
        }
    }
    if (!translucent) {
        for (const MovingTestLight& light : scene.movingLights()) {
            if (light.room != room) continue;
            const std::array<float, 3> color = {
                static_cast<float>(light.color.x),
                static_cast<float>(light.color.y),
                static_cast<float>(light.color.z)
            };
            builder.box(
                vertices, light.position, Vec3(0.28, 0.28, 0.28), color, 1.0f);
        }
    }
    for (Vertex& vertex : vertices) {
        vertex.roomId = static_cast<float>(room);
        if (vertex.emissive <= 0.5f &&
            room >= 0 && room < static_cast<int>(MAX_RENDER_ROOMS)) {
            constexpr float ambient = 0.0f;
            constexpr float indirectGain = TFF_INDIRECT_INTENSITY;
            const Vec3& roomRadiance = lighting.roomIndirectRadiance[room];
            vertex.indirectColor[0] =
                ambient * vertex.color[0] +
                indirectGain * vertex.color[0] *
                    static_cast<float>(roomRadiance.x);
            vertex.indirectColor[1] =
                ambient * vertex.color[1] +
                indirectGain * vertex.color[1] *
                    static_cast<float>(roomRadiance.y);
            vertex.indirectColor[2] =
                ambient * vertex.color[2] +
                indirectGain * vertex.color[2] *
                    static_cast<float>(roomRadiance.z);
        }
    }
    return vertices;
}

std::vector<char> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file) {
        throw std::runtime_error("Could not open Vulkan shader: " + path);
    }

    const std::streamsize size = file.tellg();
    if (size <= 0 || size % 4 != 0) {
        throw std::runtime_error("Invalid SPIR-V shader size: " + path);
    }

    std::vector<char> data(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(data.data(), size)) {
        throw std::runtime_error("Could not read Vulkan shader: " + path);
    }
    return data;
}
}

struct VulkanRenderer::Impl {
    struct Buffer {
        VkBuffer handle = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        std::uint32_t vertexCount = 0;
    };

    struct DepthTarget {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkImageView sampledView = VK_NULL_HANDLE;
    };

    struct ColorTarget {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    struct SampledImage {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    struct FrameSync {
        VkSemaphore imageAvailable = VK_NULL_HANDLE;
        VkSemaphore renderFinished = VK_NULL_HANDLE;
        VkFence inFlight = VK_NULL_HANDLE;
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    };

    using Clock = std::chrono::steady_clock;

    GLFWwindow* window = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    std::uint32_t graphicsFamily = 0;
    std::uint32_t presentFamily = 0;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    VkQueue presentQueue = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchainFormat = VK_FORMAT_UNDEFINED;
    VkFormat sceneColorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkExtent2D extent = {};
    VkExtent2D renderExtent = {};
    VkExtent2D taauExtent = {};
    std::size_t internalRenderScaleIndex = 1;
    bool resolutionKeyWasDown = false;
    bool taauDebugKeyWasDown = false;
    bool fxaaToggleKeyWasDown = false;
    std::uint32_t taauDebugMode = 0;
    bool fxaaEnabled = false;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    std::vector<VkImage> swapchainImages;
    std::vector<VkImageView> swapchainImageViews;
    std::vector<DepthTarget> depthTargets;
    std::vector<ColorTarget> sceneColorTargets;
    std::vector<ColorTarget> sceneVelocityTargets;
    std::array<ColorTarget, 2> taauHistory;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkFramebuffer> fxaaFramebuffers;
    std::array<VkFramebuffer, 2> taauFramebuffers = {};
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkRenderPass fxaaRenderPass = VK_NULL_HANDLE;
    VkRenderPass taauRenderPass = VK_NULL_HANDLE;
    VkDescriptorSetLayout lightingDescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool lightingDescriptorPool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> lightingDescriptorSets = {};
    SampledImage wallNormalMap;
    SampledImage wallAoMap;
    SampledImage cubeAlphaMask;
    SampledImage irradianceCube;
    bool environmentBaked = false;
    std::uint64_t environmentSkyRevision = 0;
    // Virtual (cluster LOD) terrain of the open lab.
    vgeo::VirtualMesh terrainMesh;
    std::vector<Vertex> terrainSource;       // one entry per terrainMesh vertex
    std::vector<Vertex> terrainVertices;     // expanded selection, drawn each frame
    std::vector<std::uint32_t> terrainSelection;
    std::vector<std::uint32_t> terrainIndices;
    vgeo::SelectionStats terrainStats;
    Vec3 terrainCameraPosition = Vec3(1e9, 0.0, 0.0);
    Quat terrainCameraRotation;
    std::uint32_t terrainExtentWidth = 0;
    std::uint32_t terrainExtentHeight = 0;
    SampledImage prefilteredEnvironment;
    SampledImage brdfLookup;
    VkSampler surfaceMapSampler = VK_NULL_HANDLE;
    VkSampler environmentMapSampler = VK_NULL_HANDLE;
    VkSampler brdfLutSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout fxaaDescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool fxaaDescriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> fxaaDescriptorSets;
    VkPipelineLayout fxaaPipelineLayout = VK_NULL_HANDLE;
    VkSampler fxaaSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout taauDescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool taauDescriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> taauDescriptorSets;
    VkPipelineLayout taauPipelineLayout = VK_NULL_HANDLE;
    VkSampler taauSampler = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline roomPipeline = VK_NULL_HANDLE;
    VkPipeline translucentPipeline = VK_NULL_HANDLE;
    VkPipeline translucentPortalPipeline = VK_NULL_HANDLE;
    VkPipeline portalMaskPipeline = VK_NULL_HANDLE;
    VkPipeline portalScenePipeline = VK_NULL_HANDLE;
    VkPipeline glassPipeline = VK_NULL_HANDLE;
    VkPipeline glassStencilPipeline = VK_NULL_HANDLE;
    VkPipeline overlayPostPipeline = VK_NULL_HANDLE;
    VkPipeline fxaaPipeline = VK_NULL_HANDLE;
    VkPipeline taauPipeline = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    std::array<
        std::array<Buffer, MAX_RENDER_ROOMS>,
        MAX_FRAMES_IN_FLIGHT> roomBuffers;
    std::array<
        std::array<Buffer, MAX_RENDER_ROOMS>,
        MAX_FRAMES_IN_FLIGHT> dynamicBuffers;
    std::array<
        std::array<Buffer, MAX_RENDER_ROOMS>,
        MAX_FRAMES_IN_FLIGHT> translucentBuffers;
    std::array<Buffer, MAX_FRAMES_IN_FLIGHT> overlayBuffers;
    std::array<Buffer, MAX_FRAMES_IN_FLIGHT> lightingBuffers;
    Buffer portalBuffer;
    Buffer mirrorBuffer;
    Buffer glassBuffer;
    MeshData sceneMesh;
    SurfaceLightingState surfaceLighting;
    PortalSystem portalLayout;
    std::array<FrameSync, MAX_FRAMES_IN_FLIGHT> frames = {};
    std::vector<VkFence> imagesInFlight;
    std::size_t currentFrame = 0;
    std::uint64_t taaFrameCounter = 0;
    bool taauHistoryValid = false;
    bool taauHistoryInitialized = false;
    Vec3 previousCameraPosition;
    CameraFrame previousCameraFrame;
    bool hasPreviousCamera = false;
    float previousCameraCompensationX = 0.0f;
    float previousCameraCompensationY = 0.0f;
    float pendingCameraCompensationX = 0.0f;
    float pendingCameraCompensationY = 0.0f;
    std::array<VkQueryPool, MAX_FRAMES_IN_FLIGHT> timestampQueryPools = {};
    std::array<bool, MAX_FRAMES_IN_FLIGHT> timestampQueriesSubmitted = {};
    PFN_vkCmdBeginDebugUtilsLabelEXT cmdBeginDebugLabel = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT cmdEndDebugLabel = nullptr;
    std::uint32_t timestampValidBits = 0;
    double timestampPeriodNanoseconds = 0.0;
    bool debugUtilsEnabled = false;
    double tffselCpuMilliseconds = 0.0;
    double uploadCpuMilliseconds = 0.0;
    double framePreparationMilliseconds = 0.0;
    double sceneGpuMilliseconds = 0.0;
    double postGpuMilliseconds = 0.0;
    double lastPerformanceReport = 0.0;
    double lastLightingUpdate = 0.0;
    std::uint32_t activeDebugMode = 0;
    std::uint64_t lightingRevision = 0;
    std::array<
        std::array<std::uint64_t, MAX_RENDER_ROOMS>,
        MAX_FRAMES_IN_FLIGHT> roomBufferRevisions = {};
    std::array<std::uint64_t, MAX_RENDER_ROOMS> roomLightingRevisions = {};
    bool lightingInitialized = false;
    bool initialized = false;

    ~Impl() {
        cleanup();
    }

    void initialize(GLFWwindow* targetWindow) {
        window = targetWindow;
        createInstance();
        checkVk(
            glfwCreateWindowSurface(instance, window, nullptr, &surface),
            "glfwCreateWindowSurface");
        selectPhysicalDevice();
        createDevice();
        createPerformanceResources();
        createCommandPool();
        createMaterialTextures();
        createLightingDescriptorSetLayout();
        createPipelineLayout();
        createFxaaResources();
        createTaauResources();
        createGeometryBuffers();
        createLightingResources();
        createSwapchainResources();
        createFrameSync();
        initialized = true;
    }

    void cleanup() {
        if (device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device);
            for (FrameSync& frame : frames) {
                if (frame.imageAvailable != VK_NULL_HANDLE) {
                    vkDestroySemaphore(device, frame.imageAvailable, nullptr);
                }
                if (frame.renderFinished != VK_NULL_HANDLE) {
                    vkDestroySemaphore(device, frame.renderFinished, nullptr);
                }
                if (frame.inFlight != VK_NULL_HANDLE) {
                    vkDestroyFence(device, frame.inFlight, nullptr);
                }
            }

            destroySwapchainResources();
            for (VkQueryPool& queryPool : timestampQueryPools) {
                if (queryPool != VK_NULL_HANDLE) {
                    vkDestroyQueryPool(device, queryPool, nullptr);
                    queryPool = VK_NULL_HANDLE;
                }
            }
            if (fxaaSampler != VK_NULL_HANDLE) {
                vkDestroySampler(device, fxaaSampler, nullptr);
                fxaaSampler = VK_NULL_HANDLE;
            }
            if (taauSampler != VK_NULL_HANDLE) {
                vkDestroySampler(device, taauSampler, nullptr);
                taauSampler = VK_NULL_HANDLE;
            }
            if (fxaaPipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(device, fxaaPipelineLayout, nullptr);
                fxaaPipelineLayout = VK_NULL_HANDLE;
            }
            if (taauPipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(device, taauPipelineLayout, nullptr);
                taauPipelineLayout = VK_NULL_HANDLE;
            }
            if (fxaaDescriptorSetLayout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(
                    device, fxaaDescriptorSetLayout, nullptr);
                fxaaDescriptorSetLayout = VK_NULL_HANDLE;
            }
            if (taauDescriptorSetLayout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(
                device, taauDescriptorSetLayout, nullptr);
                taauDescriptorSetLayout = VK_NULL_HANDLE;
            }
            for (auto& frameBuffers : roomBuffers) {
                for (Buffer& buffer : frameBuffers) destroyBuffer(buffer);
            }
            for (auto& frameBuffers : dynamicBuffers) {
                for (Buffer& buffer : frameBuffers) destroyBuffer(buffer);
            }
            for (auto& frameBuffers : translucentBuffers) {
                for (Buffer& buffer : frameBuffers) destroyBuffer(buffer);
            }
            for (Buffer& buffer : overlayBuffers) destroyBuffer(buffer);
            destroyBuffer(portalBuffer);
            destroyBuffer(mirrorBuffer);
            destroyBuffer(glassBuffer);
            if (lightingDescriptorPool != VK_NULL_HANDLE) {
                vkDestroyDescriptorPool(device, lightingDescriptorPool, nullptr);
                lightingDescriptorPool = VK_NULL_HANDLE;
            }
            destroySampledImage(wallNormalMap);
            destroySampledImage(wallAoMap);
            destroySampledImage(cubeAlphaMask);
            destroySampledImage(irradianceCube);
            destroySampledImage(prefilteredEnvironment);
            destroySampledImage(brdfLookup);
            if (surfaceMapSampler != VK_NULL_HANDLE) {
                vkDestroySampler(device, surfaceMapSampler, nullptr);
                surfaceMapSampler = VK_NULL_HANDLE;
            }
            if (environmentMapSampler != VK_NULL_HANDLE) {
                vkDestroySampler(device, environmentMapSampler, nullptr);
                environmentMapSampler = VK_NULL_HANDLE;
            }
            if (brdfLutSampler != VK_NULL_HANDLE) {
                vkDestroySampler(device, brdfLutSampler, nullptr);
                brdfLutSampler = VK_NULL_HANDLE;
            }
            for (Buffer& buffer : lightingBuffers) destroyBuffer(buffer);
            if (pipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
                pipelineLayout = VK_NULL_HANDLE;
            }
            if (lightingDescriptorSetLayout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(
                    device, lightingDescriptorSetLayout, nullptr);
                lightingDescriptorSetLayout = VK_NULL_HANDLE;
            }
            if (commandPool != VK_NULL_HANDLE) {
                vkDestroyCommandPool(device, commandPool, nullptr);
                commandPool = VK_NULL_HANDLE;
            }
            vkDestroyDevice(device, nullptr);
            device = VK_NULL_HANDLE;
        }

        if (surface != VK_NULL_HANDLE && instance != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(instance, surface, nullptr);
            surface = VK_NULL_HANDLE;
        }
        if (instance != VK_NULL_HANDLE) {
            vkDestroyInstance(instance, nullptr);
            instance = VK_NULL_HANDLE;
        }
        initialized = false;
    }

    void createInstance() {
        std::uint32_t extensionCount = 0;
        const char** extensions = glfwGetRequiredInstanceExtensions(&extensionCount);
        if (!extensions || extensionCount == 0) {
            throw std::runtime_error("GLFW did not provide Vulkan instance extensions");
        }
        std::uint32_t availableExtensionCount = 0;
        checkVk(
            vkEnumerateInstanceExtensionProperties(
                nullptr, &availableExtensionCount, nullptr),
            "vkEnumerateInstanceExtensionProperties");
        std::vector<VkExtensionProperties> availableExtensions(
            availableExtensionCount);
        checkVk(
            vkEnumerateInstanceExtensionProperties(
                nullptr, &availableExtensionCount, availableExtensions.data()),
            "vkEnumerateInstanceExtensionProperties");
        debugUtilsEnabled = std::any_of(
            availableExtensions.begin(),
            availableExtensions.end(),
            [](const VkExtensionProperties& extension) {
                return std::strcmp(
                    extension.extensionName,
                    VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
            });
        std::vector<const char*> enabledExtensions(
            extensions, extensions + extensionCount);
        if (debugUtilsEnabled && std::none_of(
                enabledExtensions.begin(),
                enabledExtensions.end(),
                [](const char* extension) {
                    return std::strcmp(
                        extension, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
                })) {
            enabledExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }

        VkApplicationInfo application = {};
        application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        application.pApplicationName = "Folded Rooms";
        application.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        application.pEngineName = "Game3DBase";
        application.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        application.apiVersion = VK_API_VERSION_1_0;

        VkInstanceCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        createInfo.pApplicationInfo = &application;
        createInfo.enabledExtensionCount =
            static_cast<std::uint32_t>(enabledExtensions.size());
        createInfo.ppEnabledExtensionNames = enabledExtensions.data();
        checkVk(vkCreateInstance(&createInfo, nullptr, &instance), "vkCreateInstance");
        if (debugUtilsEnabled) {
            cmdBeginDebugLabel =
                reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
                    vkGetInstanceProcAddr(
                        instance, "vkCmdBeginDebugUtilsLabelEXT"));
            cmdEndDebugLabel =
                reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
                    vkGetInstanceProcAddr(
                        instance, "vkCmdEndDebugUtilsLabelEXT"));
            debugUtilsEnabled =
                cmdBeginDebugLabel != nullptr && cmdEndDebugLabel != nullptr;
        }
    }

    struct QueueFamilies {
        std::uint32_t graphics = std::numeric_limits<std::uint32_t>::max();
        std::uint32_t present = std::numeric_limits<std::uint32_t>::max();
        bool complete() const {
            return graphics != std::numeric_limits<std::uint32_t>::max() &&
                present != std::numeric_limits<std::uint32_t>::max();
        }
    };

    QueueFamilies findQueueFamilies(VkPhysicalDevice candidate) const {
        QueueFamilies families;
        std::uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, nullptr);
        std::vector<VkQueueFamilyProperties> properties(count);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, properties.data());

        for (std::uint32_t i = 0; i < count; ++i) {
            if ((properties[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
                families.graphics = i;
            }
            VkBool32 supportsPresent = VK_FALSE;
            checkVk(
                vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &supportsPresent),
                "vkGetPhysicalDeviceSurfaceSupportKHR");
            if (supportsPresent == VK_TRUE) {
                families.present = i;
            }
            if (families.complete()) break;
        }
        return families;
    }

    bool supportsSwapchain(VkPhysicalDevice candidate) const {
        std::uint32_t count = 0;
        checkVk(
            vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, nullptr),
            "vkEnumerateDeviceExtensionProperties");
        std::vector<VkExtensionProperties> extensions(count);
        checkVk(
            vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, extensions.data()),
            "vkEnumerateDeviceExtensionProperties");
        return std::any_of(
            extensions.begin(), extensions.end(),
            [](const VkExtensionProperties& extension) {
                return std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
            });
    }

    bool hasUsableSurface(VkPhysicalDevice candidate) const {
        std::uint32_t formatCount = 0;
        std::uint32_t modeCount = 0;
        checkVk(
            vkGetPhysicalDeviceSurfaceFormatsKHR(candidate, surface, &formatCount, nullptr),
            "vkGetPhysicalDeviceSurfaceFormatsKHR");
        checkVk(
            vkGetPhysicalDeviceSurfacePresentModesKHR(candidate, surface, &modeCount, nullptr),
            "vkGetPhysicalDeviceSurfacePresentModesKHR");
        return formatCount > 0 && modeCount > 0;
    }

    void selectPhysicalDevice() {
        std::uint32_t count = 0;
        checkVk(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        if (count == 0) {
            throw std::runtime_error("No Vulkan-capable GPU was found");
        }

        std::vector<VkPhysicalDevice> devices(count);
        checkVk(
            vkEnumeratePhysicalDevices(instance, &count, devices.data()),
            "vkEnumeratePhysicalDevices");
        int bestScore = std::numeric_limits<int>::min();
        for (VkPhysicalDevice candidate : devices) {
            if (!findQueueFamilies(candidate).complete() ||
                !supportsSwapchain(candidate) ||
                !hasUsableSurface(candidate)) {
                continue;
            }

            const VkFormat depthCandidates[] = {
                VK_FORMAT_D32_SFLOAT_S8_UINT,
                VK_FORMAT_D24_UNORM_S8_UINT
            };
            VkFormat selectedDepthFormat = VK_FORMAT_UNDEFINED;
            for (VkFormat format : depthCandidates) {
                VkFormatProperties properties = {};
                vkGetPhysicalDeviceFormatProperties(candidate, format, &properties);
                const VkFormatFeatureFlags requiredFeatures =
                    VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
                if ((properties.optimalTilingFeatures & requiredFeatures) ==
                    requiredFeatures) {
                    selectedDepthFormat = format;
                    break;
                }
            }
            if (selectedDepthFormat == VK_FORMAT_UNDEFINED) continue;

            const VkFormat hdrCandidates[] = {
                VK_FORMAT_R16G16B16A16_SFLOAT,
                VK_FORMAT_R32G32B32A32_SFLOAT
            };
            VkFormat selectedSceneFormat = VK_FORMAT_UNDEFINED;
            for (VkFormat format : hdrCandidates) {
                VkFormatProperties properties = {};
                vkGetPhysicalDeviceFormatProperties(candidate, format, &properties);
                const VkFormatFeatureFlags requiredFeatures =
                    VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
                if ((properties.optimalTilingFeatures & requiredFeatures) ==
                    requiredFeatures) {
                    selectedSceneFormat = format;
                    break;
                }
            }
            if (selectedSceneFormat == VK_FORMAT_UNDEFINED) continue;

            VkFormatProperties velocityProperties = {};
            vkGetPhysicalDeviceFormatProperties(
                candidate, VK_FORMAT_R16G16_SFLOAT, &velocityProperties);
            const VkFormatFeatureFlags velocityFeatures =
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if ((velocityProperties.optimalTilingFeatures &
                 velocityFeatures) != velocityFeatures) {
                continue;
            }

            VkPhysicalDeviceProperties deviceProperties = {};
            vkGetPhysicalDeviceProperties(candidate, &deviceProperties);
            int score = 0;
            switch (deviceProperties.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
                score = 1000;
                break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
                score = 700;
                break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
                score = 500;
                break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU:
                score = 100;
                break;
            default:
                score = 300;
                break;
            }
            score += static_cast<int>(std::min<std::uint32_t>(
                deviceProperties.limits.maxImageDimension2D / 1024,
                32));

            VkPhysicalDeviceMemoryProperties memoryProperties = {};
            vkGetPhysicalDeviceMemoryProperties(candidate, &memoryProperties);
            VkDeviceSize localMemoryBytes = 0;
            for (std::uint32_t heap = 0;
                 heap < memoryProperties.memoryHeapCount;
                 ++heap) {
                if ((memoryProperties.memoryHeaps[heap].flags &
                     VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
                    localMemoryBytes +=
                        memoryProperties.memoryHeaps[heap].size;
                }
            }
            score += static_cast<int>(std::min<VkDeviceSize>(
                localMemoryBytes / (512ull * 1024ull * 1024ull), 64));
            if (score > bestScore) {
                bestScore = score;
                physicalDevice = candidate;
                depthFormat = selectedDepthFormat;
                sceneColorFormat = selectedSceneFormat;
                const QueueFamilies families = findQueueFamilies(candidate);
                graphicsFamily = families.graphics;
                presentFamily = families.present;
                timestampPeriodNanoseconds =
                    deviceProperties.limits.timestampPeriod;
                std::uint32_t familyCount = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(
                    candidate, &familyCount, nullptr);
                std::vector<VkQueueFamilyProperties> queueProperties(
                    familyCount);
                vkGetPhysicalDeviceQueueFamilyProperties(
                    candidate, &familyCount, queueProperties.data());
                timestampValidBits =
                    queueProperties[graphicsFamily].timestampValidBits;
            }
        }
        if (physicalDevice != VK_NULL_HANDLE) return;
        throw std::runtime_error(
            "No Vulkan GPU supports swapchains and a depth/stencil attachment");
    }

    void createPerformanceResources() {
        if (timestampValidBits == 0 || timestampPeriodNanoseconds <= 0.0) {
            return;
        }

        VkQueryPoolCreateInfo queryPoolInfo = {};
        queryPoolInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        queryPoolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queryPoolInfo.queryCount = GPU_TIMESTAMP_COUNT;
        for (VkQueryPool& queryPool : timestampQueryPools) {
            checkVk(
                vkCreateQueryPool(
                    device, &queryPoolInfo, nullptr, &queryPool),
                "vkCreateQueryPool(frame timestamps)");
        }
    }

    static double elapsedMilliseconds(Clock::time_point start) {
        return std::chrono::duration<double, std::milli>(
            Clock::now() - start).count();
    }

    void beginDebugLabel(
        VkCommandBuffer commandBuffer,
        const char* name,
        const std::array<float, 4>& color) const {
        if (!debugUtilsEnabled) return;
        VkDebugUtilsLabelEXT label = {};
        label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
        label.pLabelName = name;
        std::copy(color.begin(), color.end(), label.color);
        cmdBeginDebugLabel(commandBuffer, &label);
    }

    void endDebugLabel(VkCommandBuffer commandBuffer) const {
        if (debugUtilsEnabled) cmdEndDebugLabel(commandBuffer);
    }

    void writeTimestamp(
        VkCommandBuffer commandBuffer,
        std::size_t frameIndex,
        std::uint32_t queryIndex) const {
        const VkQueryPool queryPool = timestampQueryPools[frameIndex];
        if (queryPool == VK_NULL_HANDLE) return;
        vkCmdWriteTimestamp(
            commandBuffer,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            queryPool,
            queryIndex);
    }

    void collectGpuTimings(std::size_t frameIndex) {
        const VkQueryPool queryPool = timestampQueryPools[frameIndex];
        if (queryPool == VK_NULL_HANDLE ||
            !timestampQueriesSubmitted[frameIndex]) {
            return;
        }

        std::array<std::uint64_t, GPU_TIMESTAMP_COUNT> timestamps = {};
        checkVk(
            vkGetQueryPoolResults(
                device,
                queryPool,
                0,
                GPU_TIMESTAMP_COUNT,
                sizeof(timestamps),
                timestamps.data(),
                sizeof(std::uint64_t),
                VK_QUERY_RESULT_64_BIT),
            "vkGetQueryPoolResults(frame timestamps)");

        const std::uint64_t mask = timestampValidBits >= 64
            ? std::numeric_limits<std::uint64_t>::max()
            : (std::uint64_t{1} << timestampValidBits) - 1;
        const auto toMilliseconds = [this, mask](
            std::uint64_t start, std::uint64_t end) {
            const std::uint64_t ticks = (end - start) & mask;
            return static_cast<double>(ticks) *
                timestampPeriodNanoseconds / 1'000'000.0;
        };
        sceneGpuMilliseconds = toMilliseconds(timestamps[0], timestamps[1]);
        postGpuMilliseconds = toMilliseconds(timestamps[2], timestamps[3]);
        timestampQueriesSubmitted[frameIndex] = false;
    }

    void reportPerformance() {
        const double now = glfwGetTime();
        if (now - lastPerformanceReport < 1.0) return;
        lastPerformanceReport = now;

        std::cout << std::fixed << std::setprecision(3)
                  << "[Perf] anchors="
                  << surfaceLighting.system.surfaceAnchors().size()
                  << " TFFSEL CPU=" << tffselCpuMilliseconds
                  << " ms host-upload CPU=" << uploadCpuMilliseconds
                  << " ms prep CPU=" << framePreparationMilliseconds
                  << " ms";
        if (timestampQueryPools[0] != VK_NULL_HANDLE) {
            std::cout << " scene GPU=" << sceneGpuMilliseconds
                      << " ms post GPU=" << postGpuMilliseconds << " ms";
        } else {
            std::cout << " GPU timestamps unavailable";
        }
        std::cout << std::endl;
    }

    void createDevice() {
        const float priority = 1.0f;
        std::vector<VkDeviceQueueCreateInfo> queues;
        const std::array<std::uint32_t, 2> families = {
            graphicsFamily, presentFamily
        };
        for (std::size_t i = 0; i < families.size(); ++i) {
            if (i == 1 && families[1] == families[0]) continue;
            VkDeviceQueueCreateInfo queueInfo = {};
            queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            queueInfo.queueFamilyIndex = families[i];
            queueInfo.queueCount = 1;
            queueInfo.pQueuePriorities = &priority;
            queues.push_back(queueInfo);
        }

        VkPhysicalDeviceFeatures features = {};
        const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        createInfo.queueCreateInfoCount = static_cast<std::uint32_t>(queues.size());
        createInfo.pQueueCreateInfos = queues.data();
        createInfo.pEnabledFeatures = &features;
        createInfo.enabledExtensionCount = 1;
        createInfo.ppEnabledExtensionNames = extensions;
        checkVk(vkCreateDevice(physicalDevice, &createInfo, nullptr, &device), "vkCreateDevice");
        vkGetDeviceQueue(device, graphicsFamily, 0, &graphicsQueue);
        vkGetDeviceQueue(device, presentFamily, 0, &presentQueue);
    }

    void createCommandPool() {
        VkCommandPoolCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        createInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        createInfo.queueFamilyIndex = graphicsFamily;
        checkVk(
            vkCreateCommandPool(device, &createInfo, nullptr, &commandPool),
            "vkCreateCommandPool");
    }

    void createLightingDescriptorSetLayout() {
        std::array<VkDescriptorSetLayoutBinding, 7> bindings = {};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        for (std::uint32_t i = 1; i < bindings.size(); ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType =
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        VkDescriptorSetLayoutCreateInfo createInfo = {};
        createInfo.sType =
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        createInfo.bindingCount =
            static_cast<std::uint32_t>(bindings.size());
        createInfo.pBindings = bindings.data();
        checkVk(
            vkCreateDescriptorSetLayout(
                device, &createInfo, nullptr, &lightingDescriptorSetLayout),
            "vkCreateDescriptorSetLayout(lighting)");
    }

    void createPipelineLayout() {
        VkPushConstantRange range = {};
        range.stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        range.offset = 0;
        range.size = sizeof(PushConstants);

        VkPipelineLayoutCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = &lightingDescriptorSetLayout;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &range;
        checkVk(
            vkCreatePipelineLayout(device, &createInfo, nullptr, &pipelineLayout),
            "vkCreatePipelineLayout");
    }

    void createFxaaResources() {
        VkDescriptorSetLayoutBinding binding = {};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo descriptorLayoutInfo = {};
        descriptorLayoutInfo.sType =
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        descriptorLayoutInfo.bindingCount = 1;
        descriptorLayoutInfo.pBindings = &binding;
        checkVk(
            vkCreateDescriptorSetLayout(
                device, &descriptorLayoutInfo, nullptr,
                &fxaaDescriptorSetLayout),
            "vkCreateDescriptorSetLayout(FXAA)");

        VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
        pipelineLayoutInfo.sType =
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &fxaaDescriptorSetLayout;
        VkPushConstantRange exposureRange = {};
        exposureRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        exposureRange.offset = 0;
        exposureRange.size = sizeof(PostProcessPushConstants);
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &exposureRange;
        checkVk(
            vkCreatePipelineLayout(
                device, &pipelineLayoutInfo, nullptr, &fxaaPipelineLayout),
            "vkCreatePipelineLayout(FXAA)");

        VkSamplerCreateInfo samplerInfo = {};
        samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samplerInfo.magFilter = VK_FILTER_LINEAR;
        samplerInfo.minFilter = VK_FILTER_LINEAR;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.maxAnisotropy = 1.0f;
        samplerInfo.minLod = 0.0f;
        samplerInfo.maxLod = 0.0f;
        checkVk(
            vkCreateSampler(device, &samplerInfo, nullptr, &fxaaSampler),
            "vkCreateSampler(FXAA)");
    }

    void createTaauResources() {
        std::array<VkDescriptorSetLayoutBinding, 4> bindings = {};
        for (std::uint32_t i = 0; i < bindings.size(); ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType =
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        VkDescriptorSetLayoutCreateInfo descriptorLayoutInfo = {};
        descriptorLayoutInfo.sType =
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        descriptorLayoutInfo.bindingCount =
            static_cast<std::uint32_t>(bindings.size());
        descriptorLayoutInfo.pBindings = bindings.data();
        checkVk(
            vkCreateDescriptorSetLayout(
                device, &descriptorLayoutInfo, nullptr,
                &taauDescriptorSetLayout),
            "vkCreateDescriptorSetLayout(TAAU)");

        VkPushConstantRange constantsRange = {};
        constantsRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        constantsRange.offset = 0;
        constantsRange.size = sizeof(TaauPushConstants);
        VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
        pipelineLayoutInfo.sType =
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &taauDescriptorSetLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &constantsRange;
        checkVk(
            vkCreatePipelineLayout(
                device, &pipelineLayoutInfo, nullptr, &taauPipelineLayout),
            "vkCreatePipelineLayout(TAAU)");

        VkSamplerCreateInfo samplerInfo = {};
        samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samplerInfo.magFilter = VK_FILTER_LINEAR;
        samplerInfo.minFilter = VK_FILTER_LINEAR;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.maxAnisotropy = 1.0f;
        samplerInfo.minLod = 0.0f;
        samplerInfo.maxLod = 0.0f;
        checkVk(
            vkCreateSampler(device, &samplerInfo, nullptr, &taauSampler),
            "vkCreateSampler(TAAU)");
    }

    std::uint32_t findMemoryType(
        std::uint32_t typeFilter,
        VkMemoryPropertyFlags properties) const {
        VkPhysicalDeviceMemoryProperties memoryProperties = {};
        vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memoryProperties);
        for (std::uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
            if ((typeFilter & (1u << i)) != 0 &&
                (memoryProperties.memoryTypes[i].propertyFlags & properties) == properties) {
                return i;
            }
        }
        throw std::runtime_error("No compatible Vulkan memory type was found");
    }

    SampledImage createSampledImage(const TextureUploadData& texture) {
        if (texture.pixels.empty() || texture.regions.empty()) {
            throw std::runtime_error("Cannot upload an empty material texture");
        }
        VkFormatProperties formatProperties = {};
        vkGetPhysicalDeviceFormatProperties(
            physicalDevice, texture.format, &formatProperties);
        const VkFormatFeatureFlags requiredFeatures =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((formatProperties.optimalTilingFeatures & requiredFeatures) !=
            requiredFeatures) {
            throw std::runtime_error(
                "The selected device cannot linearly sample a required material texture format");
        }

        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        VkBufferCreateInfo stagingInfo = {};
        stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = static_cast<VkDeviceSize>(texture.pixels.size());
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateBuffer(device, &stagingInfo, nullptr, &stagingBuffer),
            "vkCreateBuffer(material texture staging)");
        VkMemoryRequirements stagingRequirements = {};
        vkGetBufferMemoryRequirements(
            device, stagingBuffer, &stagingRequirements);
        VkMemoryAllocateInfo stagingAllocation = {};
        stagingAllocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stagingAllocation.allocationSize = stagingRequirements.size;
        stagingAllocation.memoryTypeIndex = findMemoryType(
            stagingRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        checkVk(
            vkAllocateMemory(
                device, &stagingAllocation, nullptr, &stagingMemory),
            "vkAllocateMemory(material texture staging)");
        checkVk(
            vkBindBufferMemory(
                device, stagingBuffer, stagingMemory, 0),
            "vkBindBufferMemory(material texture staging)");
        void* mapped = nullptr;
        checkVk(
            vkMapMemory(
                device, stagingMemory, 0,
                static_cast<VkDeviceSize>(texture.pixels.size()),
                0, &mapped),
            "vkMapMemory(material texture staging)");
        std::memcpy(mapped, texture.pixels.data(), texture.pixels.size());
        vkUnmapMemory(device, stagingMemory);

        SampledImage image;
        VkImageCreateInfo imageInfo = {};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.flags = texture.cube
            ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT
            : 0;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent = {texture.width, texture.height, 1};
        imageInfo.mipLevels = texture.mipLevels;
        imageInfo.arrayLayers = texture.layers;
        imageInfo.format = texture.format;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage =
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateImage(device, &imageInfo, nullptr, &image.image),
            "vkCreateImage(material texture)");
        VkMemoryRequirements imageRequirements = {};
        vkGetImageMemoryRequirements(device, image.image, &imageRequirements);
        VkMemoryAllocateInfo imageAllocation = {};
        imageAllocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        imageAllocation.allocationSize = imageRequirements.size;
        imageAllocation.memoryTypeIndex = findMemoryType(
            imageRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(
            vkAllocateMemory(
                device, &imageAllocation, nullptr, &image.memory),
            "vkAllocateMemory(material texture)");
        checkVk(
            vkBindImageMemory(device, image.image, image.memory, 0),
            "vkBindImageMemory(material texture)");

        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo commandAllocation = {};
        commandAllocation.sType =
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        commandAllocation.commandPool = commandPool;
        commandAllocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandAllocation.commandBufferCount = 1;
        checkVk(
            vkAllocateCommandBuffers(
                device, &commandAllocation, &commandBuffer),
            "vkAllocateCommandBuffers(material texture)");
        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        checkVk(
            vkBeginCommandBuffer(commandBuffer, &beginInfo),
            "vkBeginCommandBuffer(material texture)");

        VkImageMemoryBarrier toTransfer = {};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.srcAccessMask = 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = image.image;
        toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.baseMipLevel = 0;
        toTransfer.subresourceRange.levelCount = texture.mipLevels;
        toTransfer.subresourceRange.baseArrayLayer = 0;
        toTransfer.subresourceRange.layerCount = texture.layers;
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toTransfer);
        vkCmdCopyBufferToImage(
            commandBuffer, stagingBuffer, image.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            static_cast<std::uint32_t>(texture.regions.size()),
            texture.regions.data());

        VkImageMemoryBarrier toShader = {};
        toShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShader.image = image.image;
        toShader.subresourceRange = toTransfer.subresourceRange;
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toShader);
        checkVk(
            vkEndCommandBuffer(commandBuffer),
            "vkEndCommandBuffer(material texture)");
        VkSubmitInfo submit = {};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commandBuffer;
        checkVk(
            vkQueueSubmit(graphicsQueue, 1, &submit, VK_NULL_HANDLE),
            "vkQueueSubmit(material texture)");
        checkVk(
            vkQueueWaitIdle(graphicsQueue),
            "vkQueueWaitIdle(material texture)");
        vkFreeCommandBuffers(device, commandPool, 1, &commandBuffer);
        vkDestroyBuffer(device, stagingBuffer, nullptr);
        vkFreeMemory(device, stagingMemory, nullptr);

        VkImageViewCreateInfo viewInfo = {};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = image.image;
        viewInfo.viewType = texture.cube
            ? VK_IMAGE_VIEW_TYPE_CUBE
            : VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = texture.format;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = texture.mipLevels;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = texture.layers;
        checkVk(
            vkCreateImageView(
                device, &viewInfo, nullptr, &image.view),
            "vkCreateImageView(material texture)");
        return image;
    }

    VkSampler createMaterialSampler(
        VkSamplerAddressMode addressMode,
        float maxLod,
        VkSamplerMipmapMode mipmapMode) {
        VkSamplerCreateInfo samplerInfo = {};
        samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samplerInfo.magFilter = VK_FILTER_LINEAR;
        samplerInfo.minFilter = VK_FILTER_LINEAR;
        samplerInfo.mipmapMode = mipmapMode;
        samplerInfo.addressModeU = addressMode;
        samplerInfo.addressModeV = addressMode;
        samplerInfo.addressModeW = addressMode;
        samplerInfo.maxAnisotropy = 1.0f;
        samplerInfo.minLod = 0.0f;
        samplerInfo.maxLod = maxLod;
        VkSampler sampler = VK_NULL_HANDLE;
        checkVk(
            vkCreateSampler(device, &samplerInfo, nullptr, &sampler),
            "vkCreateSampler(material texture)");
        return sampler;
    }

    void createMaterialTextures() {
        TextureUploadData normal;
        normal.format = VK_FORMAT_R8G8B8A8_UNORM;
        normal.width = SURFACE_MAP_SIZE;
        normal.height = SURFACE_MAP_SIZE;
        normal.mipLevels = 8;
        std::vector<std::uint8_t> normalPixels =
            makeCrackNormalPixels(normal.width);
        std::uint32_t mipSize = normal.width;
        for (std::uint32_t mip = 0; mip < normal.mipLevels; ++mip) {
            appendSubresource(
                normal, mip, 0, mipSize, mipSize, normalPixels);
            if (mip + 1 < normal.mipLevels) {
                normalPixels = downsampleTexture(
                    normalPixels, mipSize, 4, true);
                mipSize = std::max(1u, mipSize / 2);
            }
        }
        wallNormalMap = createSampledImage(normal);

        TextureUploadData ao;
        ao.format = VK_FORMAT_R8_UNORM;
        ao.width = SURFACE_MAP_SIZE;
        ao.height = SURFACE_MAP_SIZE;
        ao.mipLevels = 8;
        std::vector<std::uint8_t> aoPixels =
            makeCrackAoPixels(ao.width);
        mipSize = ao.width;
        for (std::uint32_t mip = 0; mip < ao.mipLevels; ++mip) {
            appendSubresource(ao, mip, 0, mipSize, mipSize, aoPixels);
            if (mip + 1 < ao.mipLevels) {
                aoPixels = downsampleTexture(aoPixels, mipSize, 1, false);
                mipSize = std::max(1u, mipSize / 2);
            }
        }
        wallAoMap = createSampledImage(ao);

        TextureUploadData mask;
        mask.format = VK_FORMAT_R8_UNORM;
        mask.width = SURFACE_MAP_SIZE;
        mask.height = SURFACE_MAP_SIZE;
        mask.mipLevels = 8;
        std::vector<std::uint8_t> maskPixels =
            makeCubeMaskPixels(mask.width);
        mipSize = mask.width;
        for (std::uint32_t mip = 0; mip < mask.mipLevels; ++mip) {
            appendSubresource(mask, mip, 0, mipSize, mipSize, maskPixels);
            if (mip + 1 < mask.mipLevels) {
                maskPixels = downsampleTexture(
                    maskPixels, mipSize, 1, false);
                mipSize = std::max(1u, mipSize / 2);
            }
        }
        cubeAlphaMask = createSampledImage(mask);

        irradianceCube = createSampledImage(makeIrradianceCube());
        prefilteredEnvironment =
            createSampledImage(makePrefilteredCube());
        brdfLookup = createSampledImage(makeBrdfLut());

        surfaceMapSampler = createMaterialSampler(
            VK_SAMPLER_ADDRESS_MODE_REPEAT, 7.0f,
            VK_SAMPLER_MIPMAP_MODE_LINEAR);
        environmentMapSampler = createMaterialSampler(
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            static_cast<float>(PREFILTER_MIP_LEVELS - 1),
            VK_SAMPLER_MIPMAP_MODE_LINEAR);
        brdfLutSampler = createMaterialSampler(
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0.0f,
            VK_SAMPLER_MIPMAP_MODE_NEAREST);
    }

    void destroySampledImage(SampledImage& image) {
        if (image.view != VK_NULL_HANDLE) {
            vkDestroyImageView(device, image.view, nullptr);
            image.view = VK_NULL_HANDLE;
        }
        if (image.image != VK_NULL_HANDLE) {
            vkDestroyImage(device, image.image, nullptr);
            image.image = VK_NULL_HANDLE;
        }
        if (image.memory != VK_NULL_HANDLE) {
            vkFreeMemory(device, image.memory, nullptr);
            image.memory = VK_NULL_HANDLE;
        }
    }

    Buffer createVertexBuffer(const std::vector<Vertex>& vertices) {
        if (vertices.empty()) {
            throw std::runtime_error("Cannot upload an empty scene vertex buffer");
        }

        Buffer buffer;
        buffer.size = static_cast<VkDeviceSize>(vertices.size() * sizeof(Vertex));
        buffer.vertexCount = static_cast<std::uint32_t>(vertices.size());

        VkBufferCreateInfo bufferInfo = {};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = buffer.size;
        bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateBuffer(device, &bufferInfo, nullptr, &buffer.handle), "vkCreateBuffer");

        VkMemoryRequirements requirements = {};
        vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        checkVk(
            vkAllocateMemory(device, &allocation, nullptr, &buffer.memory),
            "vkAllocateMemory(vertex buffer)");
        checkVk(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0), "vkBindBufferMemory");

        void* mapped = nullptr;
        checkVk(
            vkMapMemory(device, buffer.memory, 0, buffer.size, 0, &mapped),
            "vkMapMemory(vertex buffer)");
        std::memcpy(mapped, vertices.data(), static_cast<std::size_t>(buffer.size));
        vkUnmapMemory(device, buffer.memory);
        return buffer;
    }

    void createLightingResources() {
        for (Buffer& buffer : lightingBuffers) {
            buffer.size = sizeof(GpuLightingData);
            VkBufferCreateInfo bufferInfo = {};
            bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bufferInfo.size = buffer.size;
            bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            checkVk(
                vkCreateBuffer(device, &bufferInfo, nullptr, &buffer.handle),
                "vkCreateBuffer(lighting)");

            VkMemoryRequirements requirements = {};
            vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
            VkMemoryAllocateInfo allocation = {};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = findMemoryType(
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            checkVk(
                vkAllocateMemory(device, &allocation, nullptr, &buffer.memory),
                "vkAllocateMemory(lighting)");
            checkVk(
                vkBindBufferMemory(device, buffer.handle, buffer.memory, 0),
                "vkBindBufferMemory(lighting)");
        }

        std::array<VkDescriptorPoolSize, 2> poolSizes = {};
        poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        poolSizes[0].descriptorCount =
            static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT);
        poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSizes[1].descriptorCount =
            static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT * 6);
        VkDescriptorPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets =
            static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT);
        poolInfo.poolSizeCount =
            static_cast<std::uint32_t>(poolSizes.size());
        poolInfo.pPoolSizes = poolSizes.data();
        checkVk(
            vkCreateDescriptorPool(
                device, &poolInfo, nullptr, &lightingDescriptorPool),
            "vkCreateDescriptorPool(lighting)");

        std::array<VkDescriptorSetLayout, MAX_FRAMES_IN_FLIGHT> layouts;
        layouts.fill(lightingDescriptorSetLayout);
        VkDescriptorSetAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocation.descriptorPool = lightingDescriptorPool;
        allocation.descriptorSetCount =
            static_cast<std::uint32_t>(layouts.size());
        allocation.pSetLayouts = layouts.data();
        checkVk(
            vkAllocateDescriptorSets(
                device, &allocation, lightingDescriptorSets.data()),
            "vkAllocateDescriptorSets(lighting)");

        for (std::size_t i = 0; i < lightingDescriptorSets.size(); ++i) {
            VkDescriptorBufferInfo bufferInfo = {};
            bufferInfo.buffer = lightingBuffers[i].handle;
            bufferInfo.offset = 0;
            bufferInfo.range = sizeof(GpuLightingData);
            const VkDescriptorImageInfo imageInfos[] = {
                {surfaceMapSampler, wallNormalMap.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {surfaceMapSampler, wallAoMap.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {environmentMapSampler, irradianceCube.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {environmentMapSampler, prefilteredEnvironment.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {brdfLutSampler, brdfLookup.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {surfaceMapSampler, cubeAlphaMask.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
            };
            std::array<VkWriteDescriptorSet, 7> writes = {};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = lightingDescriptorSets[i];
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[0].pBufferInfo = &bufferInfo;
            for (std::size_t binding = 1; binding < writes.size(); ++binding) {
                VkWriteDescriptorSet& write = writes[binding];
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = lightingDescriptorSets[i];
                write.dstBinding = static_cast<std::uint32_t>(binding);
                write.descriptorCount = 1;
                write.descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &imageInfos[binding - 1];
            }
            vkUpdateDescriptorSets(
                device, static_cast<std::uint32_t>(writes.size()),
                writes.data(), 0, nullptr);
        }
    }

    void updateLightingBuffer(const Scene& scene, std::size_t frameIndex) {
        const std::vector<TFFSELDirectLight>& lights =
            surfaceLighting.currentLights;
        const std::vector<LightingOccluder>& occluders =
            surfaceLighting.context.occluders;
        if (lights.size() > MAX_LIGHTING_LIGHTS ||
            occluders.size() > MAX_LIGHTING_OCCLUDERS) {
            throw std::runtime_error(
                "TFFSEL lighting data exceeds Vulkan shader buffer capacity");
        }

        GpuLightingData data = {};
        data.counts[0] = static_cast<std::int32_t>(lights.size());
        data.counts[1] = static_cast<std::int32_t>(occluders.size());
        for (std::size_t i = 0; i < lights.size(); ++i) {
            const TFFSELDirectLight& source = lights[i];
            GpuLightData& target = data.lights[i];
            target.positionEnergy[0] = static_cast<float>(source.position.x);
            target.positionEnergy[1] = static_cast<float>(source.position.y);
            target.positionEnergy[2] = static_cast<float>(source.position.z);
            target.positionEnergy[3] = static_cast<float>(source.energy);
            target.colorRadius[0] = static_cast<float>(source.color.x);
            target.colorRadius[1] = static_cast<float>(source.color.y);
            target.colorRadius[2] = static_cast<float>(source.color.z);
            target.colorRadius[3] = static_cast<float>(source.sourceRadius);
            target.parameters[0] = static_cast<float>(source.cutoffRadius);
            target.parameters[1] = static_cast<float>(
                static_cast<int>(source.role));
            target.parameters[2] = static_cast<float>(source.innerCos);
            target.parameters[3] = static_cast<float>(source.outerCos);
            target.metadata[0] = source.targetRoom;
            target.metadata[1] = source.portalIndex;
            target.metadata[2] = static_cast<int>(source.role);
            target.metadata[3] = source.type;
            target.direction[0] = static_cast<float>(source.direction.x);
            target.direction[1] = static_cast<float>(source.direction.y);
            target.direction[2] = static_cast<float>(source.direction.z);
        }
        const lighting::Environment& environment = scene.environment();
        data.counts[2] = static_cast<std::int32_t>(environment.skyRoomMask());
        for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
            const lighting::FogVolume* fog =
                environment.fogForRoom(static_cast<int>(room));
            const lighting::FogGpuData gpu =
                fog ? fog->toGpu() : lighting::FogGpuData();
            std::memcpy(data.fogParams[room * 3 + 0], gpu.params0, sizeof(float) * 4);
            std::memcpy(data.fogParams[room * 3 + 1], gpu.params1, sizeof(float) * 4);
            std::memcpy(data.fogParams[room * 3 + 2], gpu.albedo, sizeof(float) * 4);
        }
        for (std::size_t i = 0; i < occluders.size(); ++i) {
            const LightingOccluder& source = occluders[i];
            GpuOccluderData& target = data.occluders[i];
            target.minimum[0] = static_cast<float>(source.minimum.x);
            target.minimum[1] = static_cast<float>(source.minimum.y);
            target.minimum[2] = static_cast<float>(source.minimum.z);
            target.maximum[0] = static_cast<float>(source.maximum.x);
            target.maximum[1] = static_cast<float>(source.maximum.y);
            target.maximum[2] = static_cast<float>(source.maximum.z);
            target.metadata[0] = source.room;
        }
        if (!surfaceLighting.context.portals) {
            throw std::runtime_error("TFFSEL portal data is not initialized");
        }
        for (std::size_t i = 0; i < 2; ++i) {
            const Portal& source = surfaceLighting.context.portals->portal(i);
            GpuPortalData& target = data.portals[i];
            target.centerYaw[0] = static_cast<float>(source.center.x);
            target.centerYaw[1] = static_cast<float>(source.center.y);
            target.centerYaw[2] = static_cast<float>(source.center.z);
            target.centerYaw[3] = static_cast<float>(source.yaw);
            target.extents[0] = static_cast<float>(source.halfWidth);
            target.extents[1] = static_cast<float>(source.halfHeight);
        }

        const Clock::time_point uploadStart = Clock::now();
        void* mapped = nullptr;
        checkVk(
            vkMapMemory(
                device, lightingBuffers[frameIndex].memory, 0,
                sizeof(data), 0, &mapped),
            "vkMapMemory(lighting)");
        std::memcpy(mapped, &data, sizeof(data));
        vkUnmapMemory(device, lightingBuffers[frameIndex].memory);
        uploadCpuMilliseconds += elapsedMilliseconds(uploadStart);
    }

    // ---- environment (sky light) baking -----------------------------------
    // The irradiance / prefiltered cubes are baked from the lab Environment's
    // SkyLight. With no sky light they are black: no ambient light at all.
    void refreshEnvironment(const Scene& scene) {
        const lighting::Environment& environment =
            scene.environment(TestMap::OpenLighting);
        const std::uint64_t revision = environment.skyRevision();
        if (environmentBaked && environmentSkyRevision == revision) return;

        checkVk(vkDeviceWaitIdle(device), "vkDeviceWaitIdle(environment)");
        destroySampledImage(irradianceCube);
        destroySampledImage(prefilteredEnvironment);
        gBakeSky = environment.hasSky() ? environment.skyLight() : nullptr;
        irradianceCube = createSampledImage(makeIrradianceCube());
        prefilteredEnvironment = createSampledImage(makePrefilteredCube());
        gBakeSky = nullptr;

        for (std::size_t i = 0; i < lightingDescriptorSets.size(); ++i) {
            const VkDescriptorImageInfo imageInfos[2] = {
                {environmentMapSampler, irradianceCube.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {environmentMapSampler, prefilteredEnvironment.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
            };
            std::array<VkWriteDescriptorSet, 2> writes = {};
            for (std::size_t k = 0; k < 2; ++k) {
                writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[k].dstSet = lightingDescriptorSets[i];
                writes[k].dstBinding = static_cast<std::uint32_t>(3 + k);
                writes[k].descriptorCount = 1;
                writes[k].descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[k].pImageInfo = &imageInfos[k];
            }
            vkUpdateDescriptorSets(
                device, static_cast<std::uint32_t>(writes.size()),
                writes.data(), 0, nullptr);
        }
        environmentBaked = true;
        environmentSkyRevision = revision;
    }

    // ---- virtual (cluster LOD) terrain ------------------------------------
    static double terrainHeightAt(double x, double z) {
        return 0.08 * std::sin(x * 0.32) * std::cos(z * 0.28) +
            0.035 * std::sin(x * 2.3) * std::cos(z * 1.9) +
            0.012 * std::sin(x * 7.1 + z * 3.3);
    }

    void buildVirtualTerrain() {
        constexpr double minX = 60.0, maxX = 100.0;
        constexpr double minZ = -18.0, maxZ = 18.0;
        constexpr double spacing = 0.2;
        const int cellsX = static_cast<int>(std::lround((maxX - minX) / spacing));
        const int cellsZ = static_cast<int>(std::lround((maxZ - minZ) / spacing));
        std::vector<vgeo::V3> positions;
        positions.reserve(static_cast<std::size_t>(cellsX + 1) * (cellsZ + 1));
        terrainSource.clear();
        terrainSource.reserve(positions.capacity());
        for (int iz = 0; iz <= cellsZ; ++iz) {
            for (int ix = 0; ix <= cellsX; ++ix) {
                const double x = minX + ix * spacing;
                const double z = minZ + iz * spacing;
                const double h = terrainHeightAt(x, z);
                const double dhx =
                    0.08 * 0.32 * std::cos(x * 0.32) * std::cos(z * 0.28) +
                    0.035 * 2.3 * std::cos(x * 2.3) * std::cos(z * 1.9) +
                    0.012 * 7.1 * std::cos(x * 7.1 + z * 3.3);
                const double dhz =
                    -0.08 * 0.28 * std::sin(x * 0.32) * std::sin(z * 0.28) -
                    0.035 * 1.9 * std::sin(x * 2.3) * std::sin(z * 1.9) +
                    0.012 * 3.3 * std::cos(x * 7.1 + z * 3.3);
                const Vec3 normal = qmath::normalize(Vec3(-dhx, 1.0, -dhz));
                const float variation = hashUnit(
                    std::floor(static_cast<float>(x - minX) / 4.0f),
                    std::floor(static_cast<float>(z - minZ) / 4.0f));
                const float shade = 1.0f + 2.2f * static_cast<float>(h);
                Vertex vertex = {};
                vertex.position[0] = static_cast<float>(x);
                vertex.position[1] = static_cast<float>(h);
                vertex.position[2] = static_cast<float>(z);
                vertex.normal[0] = static_cast<float>(normal.x);
                vertex.normal[1] = static_cast<float>(normal.y);
                vertex.normal[2] = static_cast<float>(normal.z);
                vertex.color[0] = (0.16f + variation * 0.045f) * shade;
                vertex.color[1] = (0.25f + variation * 0.07f) * shade;
                vertex.color[2] = (0.12f + variation * 0.035f) * shade;
                vertex.alpha = 1.0f;
                vertex.roomId = static_cast<float>(TERRAIN_ROOM);
                vertex.pbrProperties[0] = 0.88f;
                vertex.pbrProperties[2] = 1.0f;
                vertex.surfaceEffects[1] = 1.0f;
                terrainSource.push_back(vertex);
                positions.push_back({static_cast<float>(x),
                                     static_cast<float>(h),
                                     static_cast<float>(z)});
            }
        }
        std::vector<std::uint32_t> indices;
        indices.reserve(static_cast<std::size_t>(cellsX) * cellsZ * 6);
        const std::uint32_t stride = static_cast<std::uint32_t>(cellsX + 1);
        for (int iz = 0; iz < cellsZ; ++iz) {
            for (int ix = 0; ix < cellsX; ++ix) {
                const std::uint32_t v00 = iz * stride + ix, v10 = v00 + 1;
                const std::uint32_t v01 = v00 + stride, v11 = v01 + 1;
                indices.insert(indices.end(), {v00, v10, v11, v00, v11, v01});
            }
        }
        terrainMesh.build(positions, indices);
    }

    // Selects the clusters whose projected error fits the pixel threshold and
    // expands them into the room-8 dynamic vertex stream.
    void updateVirtualTerrain(const Scene& scene) {
        if (scene.map() != TestMap::OpenLighting ||
            terrainMesh.clusters().empty()) {
            terrainVertices.clear();
            terrainCameraPosition = Vec3(1e9, 0.0, 0.0);
            return;
        }
        const Vec3& position = scene.cameraPosition();
        const Quat& rotation = scene.cameraRotation();
        const double moved = qmath::length(
            qmath::sub(position, terrainCameraPosition));
        const double turned = Quat::angleBetween(rotation, terrainCameraRotation);
        if (!terrainVertices.empty() && moved < 0.05 && turned < 0.008 &&
            terrainExtentWidth == extent.width &&
            terrainExtentHeight == extent.height) {
            return;
        }
        terrainCameraPosition = position;
        terrainCameraRotation = rotation;
        terrainExtentWidth = extent.width;
        terrainExtentHeight = extent.height;

        vgeo::View view;
        view.cameraPosition = {static_cast<float>(position.x),
                               static_cast<float>(position.y),
                               static_cast<float>(position.z)};
        const Mat4 viewProjection = makeViewProjection(
            position, scene.cameraFrame(),
            renderExtent.width, renderExtent.height);
        view.frustum = vgeo::extractFrustumPlanes(viewProjection.values);
        view.focalPixels = 0.5f * static_cast<float>(renderExtent.height) /
            std::tan(PI / 6.0f);
        view.pixelErrorThreshold = 1.0f;
        view.nearPlane = CAMERA_NEAR_PLANE;
        terrainMesh.select(
            view, static_cast<std::uint32_t>(TERRAIN_TRIANGLE_BUDGET),
            terrainSelection, terrainStats);
        terrainIndices.clear();
        terrainMesh.appendIndices(terrainSelection, terrainIndices);
        terrainVertices.resize(terrainIndices.size());
        for (std::size_t i = 0; i < terrainIndices.size(); ++i) {
            terrainVertices[i] = terrainSource[terrainIndices[i]];
        }
    }

    Buffer createDynamicVertexBuffer(std::size_t capacity) {
        std::vector<Vertex> initialData(capacity);
        Buffer buffer = createVertexBuffer(initialData);
        buffer.vertexCount = 0;
        return buffer;
    }

    void updateVertexBuffer(
        Buffer& buffer,
        const std::vector<Vertex>& vertices) {
        const VkDeviceSize requiredSize =
            static_cast<VkDeviceSize>(vertices.size() * sizeof(Vertex));
        if (requiredSize > buffer.size) {
            throw std::runtime_error("Dynamic scene vertex buffer capacity exceeded");
        }
        if (vertices.empty()) {
            buffer.vertexCount = 0;
            return;
        }

        const Clock::time_point uploadStart = Clock::now();
        void* mapped = nullptr;
        checkVk(
            vkMapMemory(device, buffer.memory, 0, requiredSize, 0, &mapped),
            "vkMapMemory(dynamic vertex buffer)");
        std::memcpy(mapped, vertices.data(), static_cast<std::size_t>(requiredSize));
        vkUnmapMemory(device, buffer.memory);
        buffer.vertexCount = static_cast<std::uint32_t>(vertices.size());
        uploadCpuMilliseconds += elapsedMilliseconds(uploadStart);
    }

    void updateVertexBufferRange(
        Buffer& buffer,
        const std::vector<Vertex>& vertices,
        std::size_t offset,
        std::size_t count) {
        if (offset > vertices.size() || count > vertices.size() - offset) {
            throw std::runtime_error("Static room vertex range is invalid");
        }
        const VkDeviceSize requiredSize =
            static_cast<VkDeviceSize>(count * sizeof(Vertex));
        if (requiredSize > buffer.size) {
            throw std::runtime_error("Static room vertex buffer capacity exceeded");
        }
        if (count == 0) {
            buffer.vertexCount = 0;
            return;
        }

        const Clock::time_point uploadStart = Clock::now();
        void* mapped = nullptr;
        checkVk(
            vkMapMemory(device, buffer.memory, 0, requiredSize, 0, &mapped),
            "vkMapMemory(room buffer)");
        std::memcpy(
            mapped,
            vertices.data() + offset,
            static_cast<std::size_t>(requiredSize));
        vkUnmapMemory(device, buffer.memory);
        buffer.vertexCount = static_cast<std::uint32_t>(count);
        uploadCpuMilliseconds += elapsedMilliseconds(uploadStart);
    }

    void createGeometryBuffers() {
        sceneMesh = buildSceneMesh(portalLayout);
        initializeSurfaceLighting(sceneMesh, portalLayout, surfaceLighting);
        portalBuffer = createVertexBuffer(sceneMesh.portals);
        mirrorBuffer = createVertexBuffer(sceneMesh.mirrors);
        glassBuffer = createVertexBuffer(sceneMesh.glass);
        for (std::size_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
                const std::size_t count =
                    surfaceLighting.roomVertexCounts[room];
                if (count > 0) {
                    const auto begin = surfaceLighting.sourceVertices.begin() +
                        static_cast<std::ptrdiff_t>(
                            surfaceLighting.roomOffsets[room]);
                    roomBuffers[i][room] = createVertexBuffer(
                        std::vector<Vertex>(
                            begin,
                            begin + static_cast<std::ptrdiff_t>(count)));
                }
                dynamicBuffers[i][room] = createDynamicVertexBuffer(
                    room == TERRAIN_ROOM
                        ? 4096 + TERRAIN_TRIANGLE_BUDGET * 3
                        : 4096);
                translucentBuffers[i][room] =
                    createDynamicVertexBuffer(4096);
            }
            overlayBuffers[i] = createDynamicVertexBuffer(30000);
        }
    }

    std::vector<int> visibleLightingRooms(const Scene& scene) const {
        if (scene.map() == TestMap::OpenLighting) return {8, 9};
        std::array<bool, MAX_RENDER_ROOMS> visible = {};
        const CameraFrame camera = scene.cameraFrame();
        const Mat4 mainViewProjection = makeViewProjection(
            scene.cameraPosition(), camera,
            renderExtent.width, renderExtent.height);
        const auto markFrustumRooms = [&](const Mat4& viewProjection) {
            for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
                if (roomIntersectsFrustum(
                        static_cast<int>(room), viewProjection)) {
                    visible[room] = true;
                }
            }
        };
        markFrustumRooms(mainViewProjection);

        const Portal& mirror = mirrorSurface();
        const Vec3 mirrorNormal(
            std::sin(mirror.yaw), 0.0, std::cos(mirror.yaw));
        if (portalDepthRect(mirror, mainViewProjection)) {
            const Vec3 reflectedPosition =
                reflectPoint(scene.cameraPosition(), mirror.center, mirrorNormal);
            const CameraFrame reflectedCamera = {
                reflectVector(camera.forward, mirrorNormal),
                reflectVector(camera.right, mirrorNormal),
                reflectVector(camera.up, mirrorNormal)
            };
            markFrustumRooms(makeViewProjection(
                reflectedPosition, reflectedCamera,
                renderExtent.width, renderExtent.height));
        }

        for (std::size_t i = 0; i < 2; ++i) {
            const Portal& entry = scene.portals.portal(i);
            if (!portalDepthRect(entry, mainViewProjection)) continue;
            const Vec3 remotePosition =
                scene.portals.mapPosition(scene.cameraPosition(), i);
            const CameraFrame remoteCamera = {
                scene.portals.mapDirection(camera.forward, i),
                scene.portals.mapDirection(camera.right, i),
                scene.portals.mapDirection(camera.up, i)
            };
            markFrustumRooms(makeViewProjection(
                remotePosition, remoteCamera,
                renderExtent.width, renderExtent.height));
        }

        const int currentRoom = roomForPosition(scene.cameraPosition());
        if (currentRoom >= 0 &&
            currentRoom < static_cast<int>(MAX_RENDER_ROOMS)) {
            visible[currentRoom] = true;
        }

        std::vector<int> activeRooms;
        for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
            if (visible[room]) activeRooms.push_back(static_cast<int>(room));
        }
        return activeRooms;
    }

    void updateSceneLighting(
        const Scene& scene,
        std::size_t frameIndex) {
        const double now = glfwGetTime();
        constexpr double updateInterval = 0.10;
        const bool updateTransport = !lightingInitialized ||
            now - lastLightingUpdate >= updateInterval;
        updateLightingContext(surfaceLighting, scene, updateTransport);
        surfaceLighting.currentLights = buildLightingSources(
            surfaceLighting, scene);
        surfaceLighting.system.mediumTransmittance =
            environmentMediumTransmittance;
        surfaceLighting.system.mediumContext =
            const_cast<lighting::Environment*>(&scene.environment());
        updateVirtualTerrain(scene);
        if (updateTransport) {
            const double deltaTime = lightingInitialized
                ? std::min(now - lastLightingUpdate, 0.5)
                : 0.15;
            const std::vector<int> activeRooms =
                visibleLightingRooms(scene);
            const Clock::time_point tffselStart = Clock::now();
            surfaceLighting.system.updateSurfaceLighting(
                surfaceLighting.currentLights,
                deltaTime,
                lightingSmoothVisibilityQuery,
                lightingVisibilityQuery,
                &surfaceLighting.context,
                &activeRooms);
            tffselCpuMilliseconds = elapsedMilliseconds(tffselStart);
            applySurfaceLighting(surfaceLighting, activeRooms);
            lastLightingUpdate = now;
            ++lightingRevision;
            for (int room : activeRooms) {
                if (room >= 0 &&
                    room < static_cast<int>(MAX_RENDER_ROOMS)) {
                    roomLightingRevisions[room] = lightingRevision;
                }
            }
            lightingInitialized = true;
        }

        for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
            if (roomBufferRevisions[frameIndex][room] !=
                roomLightingRevisions[room]) {
                const std::size_t count =
                    surfaceLighting.roomVertexCounts[room];
                if (count > 0) {
                    updateVertexBufferRange(
                        roomBuffers[frameIndex][room],
                        surfaceLighting.sourceVertices,
                        surfaceLighting.roomOffsets[room],
                        count);
                }
                roomBufferRevisions[frameIndex][room] =
                    roomLightingRevisions[room];
            }
            std::vector<Vertex> dynamicMesh =
                buildDynamicSceneMesh(
                    scene, surfaceLighting, static_cast<int>(room), false);
            if (room == TERRAIN_ROOM && !terrainVertices.empty()) {
                const std::size_t first = dynamicMesh.size();
                dynamicMesh.insert(
                    dynamicMesh.end(), terrainVertices.begin(),
                    terrainVertices.end());
                const Vec3& bounce = surfaceLighting.roomIndirectRadiance[room];
                constexpr float indirectGain = TFF_INDIRECT_INTENSITY;
                for (std::size_t i = first; i < dynamicMesh.size(); ++i) {
                    Vertex& v = dynamicMesh[i];
                    v.indirectColor[0] = indirectGain * v.color[0] *
                        static_cast<float>(bounce.x);
                    v.indirectColor[1] = indirectGain * v.color[1] *
                        static_cast<float>(bounce.y);
                    v.indirectColor[2] = indirectGain * v.color[2] *
                        static_cast<float>(bounce.z);
                }
            }
            updateVertexBuffer(
                dynamicBuffers[frameIndex][room], dynamicMesh);
            const std::vector<Vertex> translucentMesh =
                buildDynamicSceneMesh(
                    scene, surfaceLighting, static_cast<int>(room), true);
            updateVertexBuffer(
                translucentBuffers[frameIndex][room], translucentMesh);
        }
    }

    void updateOverlay(
        const Scene& scene,
        int fps,
        std::size_t frameIndex) {
        std::string extra = " | RES " +
            std::string(INTERNAL_RENDER_SCALE_LABELS[internalRenderScaleIndex]) +
            " R | TAAU ";
        switch (taauDebugMode) {
        case 1: extra += "SPLIT"; break;
        case 2: extra += "MOTION"; break;
        default: extra += "FINAL"; break;
        }
        extra += " F7 | FXAA ";
        extra += fxaaEnabled ? "ON F8" : "OFF F8";
        if (scene.map() == TestMap::OpenLighting) {
            std::string fog = lighting::fogTypeName(scene.chamberFogType());
            for (char& c : fog) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            extra += " | FOG " + fog + " | VG " +
                std::to_string(terrainStats.triangles) + "/" +
                std::to_string(terrainStats.totalTriangles) + " TRIS";
        }
        const std::vector<Vertex> overlay = buildOverlayMesh(
            scene, fps, extent.width, extent.height, extra);
        updateVertexBuffer(overlayBuffers[frameIndex], overlay);
    }

    void destroyBuffer(Buffer& buffer) {
        if (buffer.handle != VK_NULL_HANDLE) {
            vkDestroyBuffer(device, buffer.handle, nullptr);
            buffer.handle = VK_NULL_HANDLE;
        }
        if (buffer.memory != VK_NULL_HANDLE) {
            vkFreeMemory(device, buffer.memory, nullptr);
            buffer.memory = VK_NULL_HANDLE;
        }
    }

    VkSurfaceFormatKHR chooseSurfaceFormat(
        const std::vector<VkSurfaceFormatKHR>& formats) const {
        for (const VkSurfaceFormatKHR& format : formats) {
            if (format.format == VK_FORMAT_B8G8R8A8_SRGB &&
                format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                return format;
            }
        }
        return formats.front();
    }

    VkPresentModeKHR choosePresentMode(
        const std::vector<VkPresentModeKHR>& modes) const {
        for (VkPresentModeKHR mode : modes) {
            if (mode == VK_PRESENT_MODE_IMMEDIATE_KHR) return mode;
        }
        for (VkPresentModeKHR mode : modes) {
            if (mode == VK_PRESENT_MODE_MAILBOX_KHR) return mode;
        }
        return VK_PRESENT_MODE_FIFO_KHR;
    }

    VkExtent2D chooseExtent(const VkSurfaceCapabilitiesKHR& capabilities) const {
        if (capabilities.currentExtent.width !=
            std::numeric_limits<std::uint32_t>::max()) {
            return capabilities.currentExtent;
        }

        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        VkExtent2D result = {
            static_cast<std::uint32_t>(std::max(width, 1)),
            static_cast<std::uint32_t>(std::max(height, 1))
        };
        result.width = std::max(
            capabilities.minImageExtent.width,
            std::min(capabilities.maxImageExtent.width, result.width));
        result.height = std::max(
            capabilities.minImageExtent.height,
            std::min(capabilities.maxImageExtent.height, result.height));
        return result;
    }

    void createSwapchainResources() {
        VkSurfaceCapabilitiesKHR capabilities = {};
        checkVk(
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
                physicalDevice, surface, &capabilities),
            "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");

        std::uint32_t formatCount = 0;
        checkVk(
            vkGetPhysicalDeviceSurfaceFormatsKHR(
                physicalDevice, surface, &formatCount, nullptr),
            "vkGetPhysicalDeviceSurfaceFormatsKHR");
        std::vector<VkSurfaceFormatKHR> formats(formatCount);
        checkVk(
            vkGetPhysicalDeviceSurfaceFormatsKHR(
                physicalDevice, surface, &formatCount, formats.data()),
            "vkGetPhysicalDeviceSurfaceFormatsKHR");

        std::uint32_t modeCount = 0;
        checkVk(
            vkGetPhysicalDeviceSurfacePresentModesKHR(
                physicalDevice, surface, &modeCount, nullptr),
            "vkGetPhysicalDeviceSurfacePresentModesKHR");
        std::vector<VkPresentModeKHR> modes(modeCount);
        checkVk(
            vkGetPhysicalDeviceSurfacePresentModesKHR(
                physicalDevice, surface, &modeCount, modes.data()),
            "vkGetPhysicalDeviceSurfacePresentModesKHR");

        const VkSurfaceFormatKHR surfaceFormat = chooseSurfaceFormat(formats);
        swapchainFormat = surfaceFormat.format;
        extent = chooseExtent(capabilities);
        const float renderScale =
            INTERNAL_RENDER_SCALES[internalRenderScaleIndex];
        renderExtent = {
            static_cast<std::uint32_t>(
                std::ceil(static_cast<double>(extent.width) * renderScale)) + 4,
            static_cast<std::uint32_t>(
                std::ceil(static_cast<double>(extent.height) * renderScale)) + 4
        };
        taauExtent = {renderExtent.width * 2, renderExtent.height * 2};
        std::uint32_t imageCount = capabilities.minImageCount + 1;
        if (capabilities.maxImageCount > 0) {
            imageCount = std::min(imageCount, capabilities.maxImageCount);
        }

        VkSwapchainCreateInfoKHR createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        createInfo.surface = surface;
        createInfo.minImageCount = imageCount;
        createInfo.imageFormat = surfaceFormat.format;
        createInfo.imageColorSpace = surfaceFormat.colorSpace;
        createInfo.imageExtent = extent;
        createInfo.imageArrayLayers = 1;
        createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

        const std::uint32_t queueIndices[] = {graphicsFamily, presentFamily};
        if (graphicsFamily != presentFamily) {
            createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
            createInfo.queueFamilyIndexCount = 2;
            createInfo.pQueueFamilyIndices = queueIndices;
        } else {
            createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        }
        createInfo.preTransform = capabilities.currentTransform;
        createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        createInfo.presentMode = choosePresentMode(modes);
        createInfo.clipped = VK_TRUE;
        checkVk(
            vkCreateSwapchainKHR(device, &createInfo, nullptr, &swapchain),
            "vkCreateSwapchainKHR");

        std::uint32_t actualImageCount = 0;
        checkVk(
            vkGetSwapchainImagesKHR(device, swapchain, &actualImageCount, nullptr),
            "vkGetSwapchainImagesKHR");
        swapchainImages.resize(actualImageCount);
        checkVk(
            vkGetSwapchainImagesKHR(
                device, swapchain, &actualImageCount, swapchainImages.data()),
            "vkGetSwapchainImagesKHR");
        createImageViews();
        createSceneColorTargets();
        createSceneVelocityTargets();
        createTaauHistoryTargets();
        createRenderPass();
        createFxaaRenderPass();
        createTaauRenderPass();
        createDepthTargets();
        createFramebuffers();
        createTaauFramebuffers();
        createFxaaDescriptorSets();
        createTaauDescriptorSets();
        createPipelines();
        imagesInFlight.assign(swapchainImages.size(), VK_NULL_HANDLE);
        taaFrameCounter = 0;
        taauHistoryValid = false;
        taauHistoryInitialized = false;
        hasPreviousCamera = false;
        previousCameraCompensationX = 0.0f;
        previousCameraCompensationY = 0.0f;
        pendingCameraCompensationX = 0.0f;
        pendingCameraCompensationY = 0.0f;
    }

    void createImageViews() {
        swapchainImageViews.resize(swapchainImages.size());
        for (std::size_t i = 0; i < swapchainImages.size(); ++i) {
            VkImageViewCreateInfo createInfo = {};
            createInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            createInfo.image = swapchainImages[i];
            createInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            createInfo.format = swapchainFormat;
            createInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
            createInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
            createInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
            createInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
            createInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            createInfo.subresourceRange.baseMipLevel = 0;
            createInfo.subresourceRange.levelCount = 1;
            createInfo.subresourceRange.baseArrayLayer = 0;
            createInfo.subresourceRange.layerCount = 1;
            checkVk(
                vkCreateImageView(
                    device, &createInfo, nullptr, &swapchainImageViews[i]),
                "vkCreateImageView(swapchain)");
        }
    }

    void createColorTarget(
        ColorTarget& target,
        VkExtent2D targetExtent,
        VkFormat format,
        const char* label) {
        VkImageCreateInfo imageInfo = {};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent = {targetExtent.width, targetExtent.height, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.format = format;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage =
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateImage(device, &imageInfo, nullptr, &target.image),
            (std::string("vkCreateImage(") + label + ")").c_str());

        VkMemoryRequirements requirements = {};
        vkGetImageMemoryRequirements(device, target.image, &requirements);
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(
            vkAllocateMemory(device, &allocation, nullptr, &target.memory),
            (std::string("vkAllocateMemory(") + label + ")").c_str());
        checkVk(
            vkBindImageMemory(device, target.image, target.memory, 0),
            (std::string("vkBindImageMemory(") + label + ")").c_str());

        VkImageViewCreateInfo viewInfo = {};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = target.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;
        checkVk(
            vkCreateImageView(device, &viewInfo, nullptr, &target.view),
            (std::string("vkCreateImageView(") + label + ")").c_str());
    }

    void createSceneColorTargets() {
        VkFormatProperties formatProperties = {};
        vkGetPhysicalDeviceFormatProperties(
            physicalDevice, sceneColorFormat, &formatProperties);
        const VkFormatFeatureFlags requiredFeatures =
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((formatProperties.optimalTilingFeatures & requiredFeatures) !=
            requiredFeatures) {
            throw std::runtime_error(
                "The selected device does not support filtered HDR color targets");
        }
        sceneColorTargets.resize(swapchainImages.size());
        for (ColorTarget& target : sceneColorTargets) {
            createColorTarget(
                target, renderExtent, sceneColorFormat, "scene color");
        }
    }

    void createSceneVelocityTargets() {
        constexpr VkFormat velocityFormat = VK_FORMAT_R16G16_SFLOAT;
        VkFormatProperties properties = {};
        vkGetPhysicalDeviceFormatProperties(
            physicalDevice, velocityFormat, &properties);
        const VkFormatFeatureFlags requiredFeatures =
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((properties.optimalTilingFeatures & requiredFeatures) !=
            requiredFeatures) {
            throw std::runtime_error(
                "The selected device does not support filtered velocity targets");
        }
        sceneVelocityTargets.resize(swapchainImages.size());
        for (ColorTarget& target : sceneVelocityTargets) {
            createColorTarget(
                target, renderExtent, velocityFormat, "scene velocity");
        }
    }

    void createTaauHistoryTargets() {
        for (ColorTarget& target : taauHistory) {
            createColorTarget(target, taauExtent, sceneColorFormat, "TAAU history");
        }
    }

    void createFxaaDescriptorSets() {
        VkDescriptorPoolSize poolSize = {};
        poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSize.descriptorCount =
            static_cast<std::uint32_t>(taauHistory.size());

        VkDescriptorPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = static_cast<std::uint32_t>(taauHistory.size());
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        checkVk(
            vkCreateDescriptorPool(
                device, &poolInfo, nullptr, &fxaaDescriptorPool),
            "vkCreateDescriptorPool(FXAA)");

        std::vector<VkDescriptorSetLayout> layouts(
            taauHistory.size(), fxaaDescriptorSetLayout);
        fxaaDescriptorSets.resize(taauHistory.size());
        VkDescriptorSetAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocation.descriptorPool = fxaaDescriptorPool;
        allocation.descriptorSetCount =
            static_cast<std::uint32_t>(layouts.size());
        allocation.pSetLayouts = layouts.data();
        checkVk(
            vkAllocateDescriptorSets(
                device, &allocation, fxaaDescriptorSets.data()),
            "vkAllocateDescriptorSets(FXAA)");

        for (std::size_t i = 0; i < taauHistory.size(); ++i) {
            VkDescriptorImageInfo imageInfo = {};
            imageInfo.sampler = fxaaSampler;
            imageInfo.imageView = taauHistory[i].view;
            imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            VkWriteDescriptorSet write = {};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = fxaaDescriptorSets[i];
            write.dstBinding = 0;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &imageInfo;
            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        }
    }

    void createTaauDescriptorSets() {
        constexpr std::uint32_t bindingsPerSet = 4;
        const std::uint32_t setCount =
            static_cast<std::uint32_t>(sceneColorTargets.size() * 2);
        VkDescriptorPoolSize poolSize = {};
        poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSize.descriptorCount = setCount * bindingsPerSet;
        VkDescriptorPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = setCount;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        checkVk(
            vkCreateDescriptorPool(
                device, &poolInfo, nullptr, &taauDescriptorPool),
            "vkCreateDescriptorPool(TAAU)");

        std::vector<VkDescriptorSetLayout> layouts(
            setCount, taauDescriptorSetLayout);
        taauDescriptorSets.resize(setCount);
        VkDescriptorSetAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocation.descriptorPool = taauDescriptorPool;
        allocation.descriptorSetCount = setCount;
        allocation.pSetLayouts = layouts.data();
        checkVk(
            vkAllocateDescriptorSets(
                device, &allocation, taauDescriptorSets.data()),
            "vkAllocateDescriptorSets(TAAU)");

        for (std::size_t imageIndex = 0;
             imageIndex < sceneColorTargets.size();
             ++imageIndex) {
            for (std::size_t historyIndex = 0;
                 historyIndex < taauHistory.size();
                 ++historyIndex) {
                const std::size_t descriptorIndex =
                    imageIndex * taauHistory.size() + historyIndex;
                const VkDescriptorImageInfo imageInfos[] = {
                    {taauSampler, sceneColorTargets[imageIndex].view,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                    {taauSampler, depthTargets[imageIndex].sampledView,
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
                    {taauSampler, taauHistory[historyIndex].view,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                    {taauSampler, sceneVelocityTargets[imageIndex].view,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
                };
                VkWriteDescriptorSet writes[bindingsPerSet] = {};
                for (std::uint32_t binding = 0;
                     binding < bindingsPerSet;
                     ++binding) {
                    writes[binding].sType =
                        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    writes[binding].dstSet =
                        taauDescriptorSets[descriptorIndex];
                    writes[binding].dstBinding = binding;
                    writes[binding].descriptorCount = 1;
                    writes[binding].descriptorType =
                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    writes[binding].pImageInfo = &imageInfos[binding];
                }
                vkUpdateDescriptorSets(
                    device, bindingsPerSet, writes, 0, nullptr);
            }
        }
    }

    void createRenderPass() {
        VkAttachmentDescription sceneColorAttachment = {};
        sceneColorAttachment.format = sceneColorFormat;
        sceneColorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        sceneColorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        sceneColorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        sceneColorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        sceneColorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        sceneColorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        sceneColorAttachment.finalLayout =
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkAttachmentDescription velocityAttachment = {};
        velocityAttachment.format = VK_FORMAT_R16G16_SFLOAT;
        velocityAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        velocityAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        velocityAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        velocityAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        velocityAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        velocityAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        velocityAttachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkAttachmentDescription depthAttachment = {};
        depthAttachment.format = depthFormat;
        depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        depthAttachment.finalLayout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

        VkAttachmentDescription attachments[] = {
            sceneColorAttachment, velocityAttachment, depthAttachment
        };
        VkAttachmentReference colorReferences[2] = {};
        colorReferences[0].attachment = 0;
        colorReferences[0].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorReferences[1].attachment = 1;
        colorReferences[1].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkAttachmentReference depthReference = {};
        depthReference.attachment = 2;
        depthReference.layout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass = {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 2;
        subpass.pColorAttachments = colorReferences;
        subpass.pDepthStencilAttachment = &depthReference;

        VkSubpassDependency dependencies[2] = {};
        dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        dependencies[0].dstSubpass = 0;
        dependencies[0].srcStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        dependencies[0].dstStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        dependencies[0].dstAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dependencies[1].srcSubpass = 0;
        dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        dependencies[1].srcStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies[1].srcAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        VkRenderPassCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        createInfo.attachmentCount = 3;
        createInfo.pAttachments = attachments;
        createInfo.subpassCount = 1;
        createInfo.pSubpasses = &subpass;
        createInfo.dependencyCount = 2;
        createInfo.pDependencies = dependencies;
        checkVk(
            vkCreateRenderPass(device, &createInfo, nullptr, &renderPass),
            "vkCreateRenderPass");
    }

    void createFxaaRenderPass() {
        VkAttachmentDescription colorAttachment = {};
        colorAttachment.format = swapchainFormat;
        colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference colorReference = {};
        colorReference.attachment = 0;
        colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkSubpassDescription subpass = {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorReference;
        VkSubpassDependency dependency = {};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &colorAttachment;
        createInfo.subpassCount = 1;
        createInfo.pSubpasses = &subpass;
        createInfo.dependencyCount = 1;
        createInfo.pDependencies = &dependency;
        checkVk(
            vkCreateRenderPass(
                device, &createInfo, nullptr, &fxaaRenderPass),
            "vkCreateRenderPass(FXAA)");
    }

    void createTaauRenderPass() {
        VkAttachmentDescription colorAttachment = {};
        colorAttachment.format = sceneColorFormat;
        colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        colorAttachment.finalLayout =
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkAttachmentReference colorReference = {};
        colorReference.attachment = 0;
        colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkSubpassDescription subpass = {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorReference;

        VkSubpassDependency dependencies[2] = {};
        dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        dependencies[0].dstSubpass = 0;
        dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies[0].dstStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependencies[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dependencies[1].srcSubpass = 0;
        dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        dependencies[1].srcStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        VkRenderPassCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &colorAttachment;
        createInfo.subpassCount = 1;
        createInfo.pSubpasses = &subpass;
        createInfo.dependencyCount = 2;
        createInfo.pDependencies = dependencies;
        checkVk(
            vkCreateRenderPass(
                device, &createInfo, nullptr, &taauRenderPass),
            "vkCreateRenderPass(TAAU)");
    }

    void createDepthTargets() {
        depthTargets.resize(swapchainImages.size());
        for (DepthTarget& target : depthTargets) {
            VkImageCreateInfo imageInfo = {};
            imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.extent.width = renderExtent.width;
            imageInfo.extent.height = renderExtent.height;
            imageInfo.extent.depth = 1;
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.format = depthFormat;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            imageInfo.usage =
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            checkVk(vkCreateImage(device, &imageInfo, nullptr, &target.image), "vkCreateImage(depth)");

            VkMemoryRequirements requirements = {};
            vkGetImageMemoryRequirements(device, target.image, &requirements);
            VkMemoryAllocateInfo allocation = {};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = findMemoryType(
                requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            checkVk(
                vkAllocateMemory(device, &allocation, nullptr, &target.memory),
                "vkAllocateMemory(depth)");
            checkVk(
                vkBindImageMemory(device, target.image, target.memory, 0),
                "vkBindImageMemory(depth)");

            VkImageViewCreateInfo viewInfo = {};
            viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            viewInfo.image = target.image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = depthFormat;
            viewInfo.subresourceRange.aspectMask =
                VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            viewInfo.subresourceRange.baseMipLevel = 0;
            viewInfo.subresourceRange.levelCount = 1;
            viewInfo.subresourceRange.baseArrayLayer = 0;
            viewInfo.subresourceRange.layerCount = 1;
            checkVk(
                vkCreateImageView(device, &viewInfo, nullptr, &target.view),
                "vkCreateImageView(depth)");

            viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            checkVk(
                vkCreateImageView(
                    device, &viewInfo, nullptr, &target.sampledView),
                "vkCreateImageView(sampled depth)");
        }
    }

    void createFramebuffers() {
        framebuffers.resize(swapchainImageViews.size());
        fxaaFramebuffers.resize(swapchainImageViews.size());
        for (std::size_t i = 0; i < swapchainImageViews.size(); ++i) {
            VkImageView sceneAttachments[] = {
                sceneColorTargets[i].view,
                sceneVelocityTargets[i].view,
                depthTargets[i].view
            };
            VkFramebufferCreateInfo createInfo = {};
            createInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            createInfo.renderPass = renderPass;
            createInfo.attachmentCount = 3;
            createInfo.pAttachments = sceneAttachments;
            createInfo.width = renderExtent.width;
            createInfo.height = renderExtent.height;
            createInfo.layers = 1;
            checkVk(
                vkCreateFramebuffer(device, &createInfo, nullptr, &framebuffers[i]),
                "vkCreateFramebuffer");

            createInfo.renderPass = fxaaRenderPass;
            createInfo.attachmentCount = 1;
            createInfo.pAttachments = &swapchainImageViews[i];
            createInfo.width = extent.width;
            createInfo.height = extent.height;
            checkVk(
                vkCreateFramebuffer(
                    device, &createInfo, nullptr, &fxaaFramebuffers[i]),
                "vkCreateFramebuffer(FXAA)");
        }
    }

    void createTaauFramebuffers() {
        for (std::size_t i = 0; i < taauHistory.size(); ++i) {
            VkFramebufferCreateInfo createInfo = {};
            createInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            createInfo.renderPass = taauRenderPass;
            createInfo.attachmentCount = 1;
            createInfo.pAttachments = &taauHistory[i].view;
            createInfo.width = taauExtent.width;
            createInfo.height = taauExtent.height;
            createInfo.layers = 1;
            checkVk(
                vkCreateFramebuffer(
                    device, &createInfo, nullptr, &taauFramebuffers[i]),
                "vkCreateFramebuffer(TAAU)");
        }
    }

    VkShaderModule createShaderModule(const std::string& path) const {
        const std::vector<char> code = readFile(path);
        VkShaderModuleCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        createInfo.codeSize = code.size();
        createInfo.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        checkVk(
            vkCreateShaderModule(device, &createInfo, nullptr, &module),
            "vkCreateShaderModule");
        return module;
    }

    VkPipeline createGraphicsPipeline(
        VkShaderModule vertexShader,
        VkShaderModule fragmentShader,
        bool stencilEnabled,
        bool stencilWrite,
        bool depthWrite,
        bool colorWrite,
        bool depthTest = true,
        bool blending = false,
        VkPipelineLayout layout = VK_NULL_HANDLE,
        std::uint32_t subpass = 0,
        bool vertexInputEnabled = true,
        VkRenderPass targetRenderPass = VK_NULL_HANDLE,
        bool writeVelocity = true) const {
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertexShader;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragmentShader;
        stages[1].pName = "main";

        VkVertexInputBindingDescription binding = {};
        binding.binding = 0;
        binding.stride = sizeof(Vertex);
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        std::array<VkVertexInputAttributeDescription, 10> attributes = {};
        attributes[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)};
        attributes[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)};
        attributes[2] = {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, color)};
        attributes[3] = {3, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, emissive)};
        attributes[4] = {4, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, alpha)};
        attributes[5] = {
            5, 0, VK_FORMAT_R32G32B32_SFLOAT,
            offsetof(Vertex, indirectColor)};
        attributes[6] = {6, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, roomId)};
        attributes[7] = {
            7, 0, VK_FORMAT_R32G32B32A32_SFLOAT,
            offsetof(Vertex, pbrProperties)};
        attributes[8] = {
            8, 0, VK_FORMAT_R32G32B32A32_SFLOAT,
            offsetof(Vertex, surfaceEffects)};
        attributes[9] = {
            9, 0, VK_FORMAT_R32G32B32_SFLOAT,
            offsetof(Vertex, textureOrigin)};

        VkPipelineVertexInputStateCreateInfo vertexInput = {};
        vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vertexInput.vertexBindingDescriptionCount = vertexInputEnabled ? 1u : 0u;
        vertexInput.pVertexBindingDescriptions = &binding;
        vertexInput.vertexAttributeDescriptionCount = vertexInputEnabled
            ? static_cast<std::uint32_t>(attributes.size())
            : 0u;
        vertexInput.pVertexAttributeDescriptions = attributes.data();

        VkPipelineInputAssemblyStateCreateInfo assembly = {};
        assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        assembly.primitiveRestartEnable = VK_FALSE;

        VkPipelineViewportStateCreateInfo viewport = {};
        viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo raster = {};
        raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        raster.depthClampEnable = VK_FALSE;
        raster.rasterizerDiscardEnable = VK_FALSE;
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.depthBiasEnable = VK_FALSE;
        raster.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample = {};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo depthStencil = {};
        depthStencil.sType =
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depthStencil.depthTestEnable = depthTest ? VK_TRUE : VK_FALSE;
        depthStencil.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
        depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
        depthStencil.depthBoundsTestEnable = VK_FALSE;
        depthStencil.stencilTestEnable = stencilEnabled ? VK_TRUE : VK_FALSE;
        VkStencilOpState stencil = {};
        stencil.failOp = VK_STENCIL_OP_KEEP;
        stencil.depthFailOp = VK_STENCIL_OP_KEEP;
        stencil.passOp = stencilWrite ? VK_STENCIL_OP_REPLACE : VK_STENCIL_OP_KEEP;
        stencil.compareOp = stencilWrite
            ? VK_COMPARE_OP_ALWAYS
            : VK_COMPARE_OP_EQUAL;
        stencil.compareMask = 0xFF;
        stencil.writeMask = stencilWrite ? 0xFF : 0;
        stencil.reference = 0;
        depthStencil.front = stencil;
        depthStencil.back = stencil;

        VkPipelineColorBlendAttachmentState colorAttachment = {};
        colorAttachment.blendEnable = blending ? VK_TRUE : VK_FALSE;
        colorAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        colorAttachment.dstColorBlendFactor =
            VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        colorAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        colorAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        colorAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        colorAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        colorAttachment.colorWriteMask = colorWrite
            ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT)
            : 0;

        const bool isSceneRenderPass =
            (targetRenderPass == VK_NULL_HANDLE || targetRenderPass == renderPass);

        VkPipelineColorBlendAttachmentState colorBlendAttachments[2] = {};
        colorBlendAttachments[0] = colorAttachment;

        colorBlendAttachments[1].blendEnable = VK_FALSE;
        colorBlendAttachments[1].colorWriteMask = (isSceneRenderPass && writeVelocity)
            ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT)
            : 0;

        VkPipelineColorBlendStateCreateInfo colorBlend = {};
        colorBlend.sType =
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.logicOpEnable = VK_FALSE;
        colorBlend.attachmentCount = isSceneRenderPass ? 2u : 1u;
        colorBlend.pAttachments = colorBlendAttachments;

        const VkDynamicState dynamicStates[] = {
            VK_DYNAMIC_STATE_VIEWPORT,
            VK_DYNAMIC_STATE_SCISSOR,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE
        };
        VkPipelineDynamicStateCreateInfo dynamic = {};
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = 3;
        dynamic.pDynamicStates = dynamicStates;

        VkGraphicsPipelineCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        createInfo.stageCount = 2;
        createInfo.pStages = stages;
        createInfo.pVertexInputState = &vertexInput;
        createInfo.pInputAssemblyState = &assembly;
        createInfo.pViewportState = &viewport;
        createInfo.pRasterizationState = &raster;
        createInfo.pMultisampleState = &multisample;
        createInfo.pDepthStencilState = &depthStencil;
        createInfo.pColorBlendState = &colorBlend;
        createInfo.pDynamicState = &dynamic;
        createInfo.layout = layout != VK_NULL_HANDLE ? layout : pipelineLayout;
        createInfo.renderPass = targetRenderPass != VK_NULL_HANDLE
            ? targetRenderPass
            : renderPass;
        createInfo.subpass = subpass;

        VkPipeline pipeline = VK_NULL_HANDLE;
        checkVk(
            vkCreateGraphicsPipelines(
                device, VK_NULL_HANDLE, 1, &createInfo, nullptr, &pipeline),
            "vkCreateGraphicsPipelines");
        return pipeline;
    }

    void createPipelines() {
        const std::string shaderDir = TFFSEL_SHADER_DIR;
        const VkShaderModule vertex =
            createShaderModule(shaderDir + "/render.vert.spv");
        VkShaderModule fragment = VK_NULL_HANDLE;
        try {
            fragment = createShaderModule(shaderDir + "/render.frag.spv");
            roomPipeline = createGraphicsPipeline(
                vertex, fragment, false, false, true, true,
                true, false, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, true);
            translucentPipeline = createGraphicsPipeline(
                vertex, fragment, false, false, false, true,
                true, true, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, false);
            translucentPortalPipeline = createGraphicsPipeline(
                vertex, fragment, true, false, false, true,
                true, true, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, false);
            portalMaskPipeline = createGraphicsPipeline(
                vertex, fragment, true, true, false, false,
                true, false, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, false);
            portalScenePipeline = createGraphicsPipeline(
                vertex, fragment, true, false, true, true,
                true, false, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, true);
            glassPipeline = createGraphicsPipeline(
                vertex, fragment, false, false, false, true,
                true, true, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, false);
            glassStencilPipeline = createGraphicsPipeline(
                vertex, fragment, true, false, false, true,
                true, true, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, false);
            overlayPostPipeline = createGraphicsPipeline(
                vertex, fragment, false, false, false, true,
                false, false, pipelineLayout, 0, true, fxaaRenderPass, false);
        } catch (...) {
            if (fragment != VK_NULL_HANDLE) {
                vkDestroyShaderModule(device, fragment, nullptr);
            }
            vkDestroyShaderModule(device, vertex, nullptr);
            throw;
        }
        vkDestroyShaderModule(device, fragment, nullptr);
        vkDestroyShaderModule(device, vertex, nullptr);

        VkShaderModule fxaaVertex =
            createShaderModule(shaderDir + "/fxaa.vert.spv");
        VkShaderModule fxaaFragment = VK_NULL_HANDLE;
        try {
            fxaaFragment = createShaderModule(shaderDir + "/fxaa.frag.spv");
            fxaaPipeline = createGraphicsPipeline(
                fxaaVertex, fxaaFragment,
                false, false, false, true, false, false,
                fxaaPipelineLayout, 0, false, fxaaRenderPass);
        } catch (...) {
            if (fxaaFragment != VK_NULL_HANDLE) {
                vkDestroyShaderModule(device, fxaaFragment, nullptr);
            }
            vkDestroyShaderModule(device, fxaaVertex, nullptr);
            throw;
        }
        vkDestroyShaderModule(device, fxaaFragment, nullptr);
        vkDestroyShaderModule(device, fxaaVertex, nullptr);

        VkShaderModule taauVertex =
            createShaderModule(shaderDir + "/fullscreen.vert.spv");
        VkShaderModule taauFragment = VK_NULL_HANDLE;
        try {
            taauFragment = createShaderModule(shaderDir + "/taau.frag.spv");
            taauPipeline = createGraphicsPipeline(
                taauVertex, taauFragment,
                false, false, false, true, false, false,
                taauPipelineLayout, 0, false, taauRenderPass, false);
        } catch (...) {
            if (taauFragment != VK_NULL_HANDLE) {
                vkDestroyShaderModule(device, taauFragment, nullptr);
            }
            vkDestroyShaderModule(device, taauVertex, nullptr);
            throw;
        }
        vkDestroyShaderModule(device, taauFragment, nullptr);
        vkDestroyShaderModule(device, taauVertex, nullptr);
    }

    void destroySwapchainResources() {
        for (VkFramebuffer framebuffer : framebuffers) {
            if (framebuffer != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(device, framebuffer, nullptr);
            }
        }
        framebuffers.clear();
        for (VkFramebuffer framebuffer : fxaaFramebuffers) {
            if (framebuffer != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(device, framebuffer, nullptr);
            }
        }
        fxaaFramebuffers.clear();
        for (VkFramebuffer& framebuffer : taauFramebuffers) {
            if (framebuffer != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(device, framebuffer, nullptr);
                framebuffer = VK_NULL_HANDLE;
            }
        }
        if (roomPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, roomPipeline, nullptr);
            roomPipeline = VK_NULL_HANDLE;
        }
        if (translucentPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, translucentPipeline, nullptr);
            translucentPipeline = VK_NULL_HANDLE;
        }
        if (translucentPortalPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, translucentPortalPipeline, nullptr);
            translucentPortalPipeline = VK_NULL_HANDLE;
        }
        if (portalMaskPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, portalMaskPipeline, nullptr);
            portalMaskPipeline = VK_NULL_HANDLE;
        }
        if (portalScenePipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, portalScenePipeline, nullptr);
            portalScenePipeline = VK_NULL_HANDLE;
        }
        if (glassPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, glassPipeline, nullptr);
            glassPipeline = VK_NULL_HANDLE;
        }
        if (glassStencilPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, glassStencilPipeline, nullptr);
            glassStencilPipeline = VK_NULL_HANDLE;
        }
        if (overlayPostPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, overlayPostPipeline, nullptr);
            overlayPostPipeline = VK_NULL_HANDLE;
        }
        if (fxaaPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, fxaaPipeline, nullptr);
            fxaaPipeline = VK_NULL_HANDLE;
        }
        if (taauPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, taauPipeline, nullptr);
            taauPipeline = VK_NULL_HANDLE;
        }
        if (fxaaDescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device, fxaaDescriptorPool, nullptr);
            fxaaDescriptorPool = VK_NULL_HANDLE;
        }
        fxaaDescriptorSets.clear();
        if (taauDescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device, taauDescriptorPool, nullptr);
            taauDescriptorPool = VK_NULL_HANDLE;
        }
        taauDescriptorSets.clear();
        if (renderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, renderPass, nullptr);
            renderPass = VK_NULL_HANDLE;
        }
        if (fxaaRenderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, fxaaRenderPass, nullptr);
            fxaaRenderPass = VK_NULL_HANDLE;
        }
        if (taauRenderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, taauRenderPass, nullptr);
            taauRenderPass = VK_NULL_HANDLE;
        }
        for (DepthTarget& target : depthTargets) {
            if (target.sampledView != VK_NULL_HANDLE) {
                vkDestroyImageView(device, target.sampledView, nullptr);
            }
            if (target.view != VK_NULL_HANDLE) {
                vkDestroyImageView(device, target.view, nullptr);
            }
            if (target.image != VK_NULL_HANDLE) {
                vkDestroyImage(device, target.image, nullptr);
            }
            if (target.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device, target.memory, nullptr);
            }
            target = {};
        }
        depthTargets.clear();
        const auto destroyColorTarget = [&](ColorTarget& target) {
            if (target.view != VK_NULL_HANDLE) {
                vkDestroyImageView(device, target.view, nullptr);
            }
            if (target.image != VK_NULL_HANDLE) {
                vkDestroyImage(device, target.image, nullptr);
            }
            if (target.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device, target.memory, nullptr);
            }
            target = {};
        };
        for (ColorTarget& target : sceneColorTargets) {
            destroyColorTarget(target);
        }
        sceneColorTargets.clear();
        for (ColorTarget& target : sceneVelocityTargets) {
            destroyColorTarget(target);
        }
        sceneVelocityTargets.clear();
        for (ColorTarget& target : taauHistory) {
            destroyColorTarget(target);
        }
        for (VkImageView view : swapchainImageViews) {
            if (view != VK_NULL_HANDLE) {
                vkDestroyImageView(device, view, nullptr);
            }
        }
        swapchainImageViews.clear();
        swapchainImages.clear();
        if (swapchain != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device, swapchain, nullptr);
            swapchain = VK_NULL_HANDLE;
        }
    }

    void createFrameSync() {
        VkSemaphoreCreateInfo semaphoreInfo = {};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkFenceCreateInfo fenceInfo = {};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

        std::array<VkCommandBuffer, MAX_FRAMES_IN_FLIGHT> commandBuffers = {};
        VkCommandBufferAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocation.commandPool = commandPool;
        allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocation.commandBufferCount =
            static_cast<std::uint32_t>(commandBuffers.size());
        checkVk(
            vkAllocateCommandBuffers(device, &allocation, commandBuffers.data()),
            "vkAllocateCommandBuffers");

        for (std::size_t i = 0; i < frames.size(); ++i) {
            frames[i].commandBuffer = commandBuffers[i];
            checkVk(
                vkCreateSemaphore(device, &semaphoreInfo, nullptr, &frames[i].imageAvailable),
                "vkCreateSemaphore(image available)");
            checkVk(
                vkCreateSemaphore(device, &semaphoreInfo, nullptr, &frames[i].renderFinished),
                "vkCreateSemaphore(render finished)");
            checkVk(
                vkCreateFence(device, &fenceInfo, nullptr, &frames[i].inFlight),
                "vkCreateFence");
        }
    }

    void pushConstants(
        VkCommandBuffer commandBuffer,
        const Mat4& mvp,
        const Vec3& clipNormal,
        double clipDistance,
        bool clipEnabled,
        const Vec3& cameraPosition = Vec3(),
        std::uint32_t passIndex = 0) const {
        PushConstants constants = {};
        std::memcpy(constants.mvp, mvp.values, sizeof(constants.mvp));
        constants.clipPlane[0] = static_cast<float>(clipNormal.x);
        constants.clipPlane[1] = static_cast<float>(clipNormal.y);
        constants.clipPlane[2] = static_cast<float>(clipNormal.z);
        constants.clipPlane[3] = static_cast<float>(clipDistance);
        constants.clipEnabled = clipEnabled ? 1u : 0u;
        constants.debugMode = activeDebugMode;
        constants.depthParams[0] = CAMERA_NEAR_PLANE;
        constants.depthParams[1] = CAMERA_FAR_PLANE;
        constants.cameraPosition[0] =
            static_cast<float>(cameraPosition.x);
        constants.cameraPosition[1] =
            static_cast<float>(cameraPosition.y);
        constants.cameraPosition[2] =
            static_cast<float>(cameraPosition.z);
        constants.cameraPosition[3] = 1.0f;
        constants.passIndex = passIndex;
        vkCmdPushConstants(
            commandBuffer,
            pipelineLayout,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0,
            sizeof(constants),
            &constants);
    }

    void uploadPrevMvps(
        std::size_t frameIndex,
        const std::array<Mat4, MAX_PREV_MVP_PASSES>& prevMvps) {
        const Clock::time_point uploadStart = Clock::now();
        void* mapped = nullptr;
        constexpr VkDeviceSize offset = offsetof(GpuLightingData, prevMvps);
        constexpr VkDeviceSize size = sizeof(GpuLightingData::prevMvps);
        checkVk(
            vkMapMemory(
                device, lightingBuffers[frameIndex].memory,
                offset, size, 0, &mapped),
            "vkMapMemory(prevMvps)");
        for (std::size_t i = 0; i < MAX_PREV_MVP_PASSES; ++i) {
            std::memcpy(
                static_cast<char*>(mapped) + i * sizeof(float) * 16,
                prevMvps[i].values,
                sizeof(float) * 16);
        }
        vkUnmapMemory(device, lightingBuffers[frameIndex].memory);
        uploadCpuMilliseconds += elapsedMilliseconds(uploadStart);
    }

    void bindBuffer(VkCommandBuffer commandBuffer, const Buffer& buffer) const {
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(commandBuffer, 0, 1, &buffer.handle, &offset);
    }

    std::optional<VkRect2D> portalDepthRect(
        const Portal& portal,
        const Mat4& viewProjection) const {
        const Vec3 corners[] = {
            portalPoint(portal, -portal.halfWidth, -portal.halfHeight, 0.0),
            portalPoint(portal, portal.halfWidth, -portal.halfHeight, 0.0),
            portalPoint(portal, portal.halfWidth, portal.halfHeight, 0.0),
            portalPoint(portal, -portal.halfWidth, portal.halfHeight, 0.0)
        };
        float minX = 1.0f;
        float minY = 1.0f;
        float maxX = -1.0f;
        float maxY = -1.0f;
        bool intersectsCameraPlane = false;
        bool allBehindCamera = true;
        for (const Vec3& corner : corners) {
            const float x = static_cast<float>(corner.x);
            const float y = static_cast<float>(corner.y);
            const float z = static_cast<float>(corner.z);
            const float clipX =
                viewProjection.values[0] * x +
                viewProjection.values[4] * y +
                viewProjection.values[8] * z +
                viewProjection.values[12];
            const float clipY =
                viewProjection.values[1] * x +
                viewProjection.values[5] * y +
                viewProjection.values[9] * z +
                viewProjection.values[13];
            const float clipW =
                viewProjection.values[3] * x +
                viewProjection.values[7] * y +
                viewProjection.values[11] * z +
                viewProjection.values[15];
            if (clipW <= 0.001f) {
                intersectsCameraPlane = true;
                continue;
            }
            allBehindCamera = false;

            const float ndcX = clipX / clipW;
            const float ndcY = clipY / clipW;
            minX = std::min(minX, ndcX);
            minY = std::min(minY, ndcY);
            maxX = std::max(maxX, ndcX);
            maxY = std::max(maxY, ndcY);
        }
        if (allBehindCamera) return std::nullopt;
        if (intersectsCameraPlane) return VkRect2D{{0, 0}, renderExtent};

        const float left = std::max(
            0.0f, (minX + 1.0f) * 0.5f * renderExtent.width - 2.0f);
        const float top = std::max(
            0.0f, (minY + 1.0f) * 0.5f * renderExtent.height - 2.0f);
        const float right = std::min(
            static_cast<float>(renderExtent.width),
            (maxX + 1.0f) * 0.5f * renderExtent.width + 2.0f);
        const float bottom = std::min(
            static_cast<float>(renderExtent.height),
            (maxY + 1.0f) * 0.5f * renderExtent.height + 2.0f);
        if (right <= left || bottom <= top) return std::nullopt;

        const std::int32_t x = static_cast<std::int32_t>(std::floor(left));
        const std::int32_t y = static_cast<std::int32_t>(std::floor(top));
        const std::uint32_t rightPixel = static_cast<std::uint32_t>(std::ceil(right));
        const std::uint32_t bottomPixel = static_cast<std::uint32_t>(std::ceil(bottom));
        return VkRect2D{
            {x, y},
            {rightPixel - static_cast<std::uint32_t>(x),
             bottomPixel - static_cast<std::uint32_t>(y)}
        };
    }

    void clearPortalDepth(
        VkCommandBuffer commandBuffer,
        const Portal& portal,
        const Mat4& viewProjection) const {
        const std::optional<VkRect2D> rect =
            portalDepthRect(portal, viewProjection);
        if (!rect) return;

        VkClearAttachment attachment = {};
        attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        attachment.clearValue.depthStencil = {1.0f, 0};
        VkClearRect clearRect = {};
        clearRect.rect = *rect;
        clearRect.baseArrayLayer = 0;
        clearRect.layerCount = 1;
        vkCmdClearAttachments(commandBuffer, 1, &attachment, 1, &clearRect);
    }

    void prepareTaauHistory(VkCommandBuffer commandBuffer) const {
        if (taauHistoryInitialized) return;

        VkImageMemoryBarrier barriers[2] = {};
        for (std::size_t i = 0; i < taauHistory.size(); ++i) {
            barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barriers[i].srcAccessMask = 0;
            barriers[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            barriers[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barriers[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].image = taauHistory[i].image;
            barriers[i].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barriers[i].subresourceRange.baseMipLevel = 0;
            barriers[i].subresourceRange.levelCount = 1;
            barriers[i].subresourceRange.baseArrayLayer = 0;
            barriers[i].subresourceRange.layerCount = 1;
        }
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, 0, nullptr,
            static_cast<std::uint32_t>(std::size(barriers)), barriers);
    }

    void recordTaauAccumulatePass(
        VkCommandBuffer commandBuffer,
        std::uint32_t imageIndex,
        std::uint32_t readIndex,
        std::uint32_t writeIndex,
        float jitterX,
        float jitterY,
        float previousJitterX,
        float previousJitterY) {
        VkRenderPassBeginInfo renderBegin = {};
        renderBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        renderBegin.renderPass = taauRenderPass;
        renderBegin.framebuffer = taauFramebuffers[writeIndex];
        renderBegin.renderArea.offset = {0, 0};
        renderBegin.renderArea.extent = taauExtent;
        renderBegin.clearValueCount = 0;
        renderBegin.pClearValues = nullptr;
        vkCmdBeginRenderPass(
            commandBuffer, &renderBegin, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport viewport = {};
        viewport.width = static_cast<float>(taauExtent.width);
        viewport.height = static_cast<float>(taauExtent.height);
        viewport.minDepth = 0.0f;
        viewport.maxDepth = 1.0f;
        VkRect2D scissor = {};
        scissor.extent = taauExtent;
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, taauPipeline);
        const VkDescriptorSet descriptorSet =
            taauDescriptorSets[
                imageIndex * taauHistory.size() + readIndex];
        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            taauPipelineLayout,
            0,
            1,
            &descriptorSet,
            0,
            nullptr);

        TaauPushConstants constants = {};
        constants.jitterLowRes[0] = jitterX;
        constants.jitterLowRes[1] = jitterY;
        constants.previousJitterLowRes[0] = previousJitterX;
        constants.previousJitterLowRes[1] = previousJitterY;
        constants.lowResSize[0] = static_cast<float>(renderExtent.width);
        constants.lowResSize[1] = static_cast<float>(renderExtent.height);
        constants.highResSize[0] = static_cast<float>(taauExtent.width);
        constants.highResSize[1] = static_cast<float>(taauExtent.height);
        constants.historyValid = taauHistoryValid ? 1u : 0u;
        constants.debugMode = taauDebugMode;
        vkCmdPushConstants(
            commandBuffer,
            taauPipelineLayout,
            VK_SHADER_STAGE_FRAGMENT_BIT,
            0,
            sizeof(constants),
            &constants);
        vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        vkCmdEndRenderPass(commandBuffer);
    }

    void recordCommands(
        VkCommandBuffer commandBuffer,
        std::uint32_t imageIndex,
        const Scene& scene) {
        const std::uint32_t readIdx =
            static_cast<std::uint32_t>(taaFrameCounter % taauHistory.size());
        const std::uint32_t writeIdx = 1u - readIdx;
        const std::uint32_t jitterIndex =
            static_cast<std::uint32_t>(taaFrameCounter % 8) + 1u;
        const std::uint32_t previousJitterIndex = taaFrameCounter == 0
            ? jitterIndex
            : static_cast<std::uint32_t>((taaFrameCounter - 1) % 8) + 1u;
        const float jitterX = halton(jitterIndex, 2) - 0.5f;
        const float jitterY = halton(jitterIndex, 3) - 0.5f;
        const float previousJitterX = taauHistoryValid
            ? halton(previousJitterIndex, 2) - 0.5f
            : jitterX;
        const float previousJitterY = taauHistoryValid
            ? halton(previousJitterIndex, 3) - 0.5f
            : jitterY;
        const Vec3 temporalPreviousPosition = hasPreviousCamera
            ? previousCameraPosition
            : scene.cameraPosition();
        const CameraFrame temporalPreviousCamera = hasPreviousCamera
            ? previousCameraFrame
            : scene.cameraFrame();
        const std::array<float, 2> currentCameraCompensation =
            taauHistoryValid && hasPreviousCamera
            ? cameraMotionCompensation(
                scene.cameraPosition(), scene.cameraFrame(),
                temporalPreviousPosition, temporalPreviousCamera,
                renderExtent)
            : std::array<float, 2>{0.0f, 0.0f};
        pendingCameraCompensationX = currentCameraCompensation[0];
        pendingCameraCompensationY = currentCameraCompensation[1];
        activeDebugMode = static_cast<std::uint32_t>(scene.debugView());
        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        checkVk(vkBeginCommandBuffer(commandBuffer, &beginInfo), "vkBeginCommandBuffer");
        const VkQueryPool queryPool = timestampQueryPools[currentFrame];
        if (queryPool != VK_NULL_HANDLE) {
            vkCmdResetQueryPool(
                commandBuffer, queryPool, 0, GPU_TIMESTAMP_COUNT);
            writeTimestamp(commandBuffer, currentFrame, 0);
        }
        prepareTaauHistory(commandBuffer);

        VkClearValue clearValues[3] = {};
        clearValues[0].color = {{0.035f, 0.045f, 0.065f, 1.0f}};
        clearValues[1].color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        clearValues[2].depthStencil = {1.0f, 0};
        VkRenderPassBeginInfo renderBegin = {};
        renderBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        renderBegin.renderPass = renderPass;
        renderBegin.framebuffer = framebuffers[imageIndex];
        renderBegin.renderArea.offset = {0, 0};
        renderBegin.renderArea.extent = renderExtent;
        renderBegin.clearValueCount = 3;
        renderBegin.pClearValues = clearValues;
        beginDebugLabel(
            commandBuffer, "Scene + portals", {0.15f, 0.45f, 0.9f, 1.0f});
        vkCmdBeginRenderPass(commandBuffer, &renderBegin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            pipelineLayout,
            0,
            1,
            &lightingDescriptorSets[currentFrame],
            0,
            nullptr);

        VkViewport viewport = {};
        viewport.x = 0.0f;
        viewport.y = 0.0f;
        viewport.width = static_cast<float>(renderExtent.width);
        viewport.height = static_cast<float>(renderExtent.height);
        viewport.minDepth = 0.0f;
        viewport.maxDepth = 1.0f;
        VkRect2D scissor = {};
        scissor.offset = {0, 0};
        scissor.extent = renderExtent;
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

        const Mat4 mainViewProjection = applyJitter(makeViewProjection(
            scene.cameraPosition(), scene.cameraFrame(),
            renderExtent.width, renderExtent.height),
            jitterX, jitterY, renderExtent,
            currentCameraCompensation[0], currentCameraCompensation[1]);
        const Mat4 previousMainViewProjection = applyJitter(makeViewProjection(
            temporalPreviousPosition, temporalPreviousCamera,
            renderExtent.width, renderExtent.height),
            previousJitterX, previousJitterY, renderExtent,
            previousCameraCompensationX, previousCameraCompensationY);
        std::array<Mat4, MAX_PREV_MVP_PASSES> framePrevMvps = {};
        framePrevMvps[0] = previousMainViewProjection;
        const Buffer& overlayBuffer = overlayBuffers[currentFrame];
        const Portal& mirror = mirrorSurface();
        const auto drawVisibleRoomSections = [&](const Mat4& viewProjection) {
            for (const RenderSection& section :
                 surfaceLighting.renderSections) {
                if (!boundsIntersectFrustum(
                        section.minimum, section.maximum, viewProjection)) {
                    continue;
                }
                const Buffer& buffer =
                    roomBuffers[currentFrame][section.room];
                if (buffer.vertexCount == 0) continue;
                bindBuffer(commandBuffer, buffer);
                const std::uint32_t firstVertex =
                    static_cast<std::uint32_t>(
                        section.offset -
                        surfaceLighting.roomOffsets[section.room]);
                vkCmdDraw(
                    commandBuffer,
                    static_cast<std::uint32_t>(section.vertexCount),
                    1,
                    firstVertex,
                    0);
            }
        };
        const auto drawVisibleDynamicSections = [&](const Mat4& viewProjection) {
            for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
                if (!roomIntersectsFrustum(
                        static_cast<int>(room), viewProjection)) {
                    continue;
                }
                const Buffer& buffer = dynamicBuffers[currentFrame][room];
                if (buffer.vertexCount == 0) continue;
                bindBuffer(commandBuffer, buffer);
                vkCmdDraw(commandBuffer, buffer.vertexCount, 1, 0, 0);
            }
        };
        const auto drawVisibleTranslucentSections =
            [&](const Mat4& viewProjection) {
                for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
                    if (!roomIntersectsFrustum(
                            static_cast<int>(room), viewProjection)) {
                        continue;
                    }
                    const Buffer& buffer =
                        translucentBuffers[currentFrame][room];
                    if (buffer.vertexCount == 0) continue;
                    bindBuffer(commandBuffer, buffer);
                    vkCmdDraw(
                        commandBuffer, buffer.vertexCount, 1, 0, 0);
                }
            };
        const auto setFullScissor = [&]() {
            VkRect2D fullScissor = {};
            fullScissor.offset = {0, 0};
            fullScissor.extent = renderExtent;
            vkCmdSetScissor(commandBuffer, 0, 1, &fullScissor);
        };

        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, roomPipeline);
        pushConstants(
            commandBuffer, mainViewProjection, Vec3(), 0.0, false,
            scene.cameraPosition(), 0u);
        drawVisibleRoomSections(mainViewProjection);
        drawVisibleDynamicSections(mainViewProjection);

        vkCmdBindPipeline(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            translucentPipeline);
        pushConstants(
            commandBuffer, mainViewProjection, Vec3(), 0.0, false,
            scene.cameraPosition(), 0u);
        drawVisibleTranslucentSections(mainViewProjection);

        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, glassPipeline);
        bindBuffer(commandBuffer, glassBuffer);
        pushConstants(
            commandBuffer, mainViewProjection, Vec3(), 0.0, false,
            scene.cameraPosition(), 0u);
        vkCmdDraw(commandBuffer, glassBuffer.vertexCount, 1, 0, 0);

        const Vec3 mirrorNormal(
            std::sin(mirror.yaw), 0.0, std::cos(mirror.yaw));
        const CameraFrame camera = scene.cameraFrame();
        const std::optional<VkRect2D> mirrorRect =
            portalDepthRect(mirror, mainViewProjection);
        if (mirrorRect) {
            vkCmdBindPipeline(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                portalMaskPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK, 3);
            bindBuffer(commandBuffer, mirrorBuffer);
            pushConstants(
                commandBuffer, mainViewProjection, Vec3(), 0.0, false,
                scene.cameraPosition(), 0u);
            vkCmdDraw(commandBuffer, mirrorBuffer.vertexCount, 1, 0, 0);
            clearPortalDepth(commandBuffer, mirror, mainViewProjection);

            const Vec3 reflectedPosition =
                reflectPoint(scene.cameraPosition(), mirror.center, mirrorNormal);
            const CameraFrame reflectedCamera = {
                reflectVector(camera.forward, mirrorNormal),
                reflectVector(camera.right, mirrorNormal),
                reflectVector(camera.up, mirrorNormal)
            };
            const Mat4 mirrorViewProjection = applyJitter(
                makeViewProjection(
                    reflectedPosition, reflectedCamera,
                    renderExtent.width, renderExtent.height),
                jitterX, jitterY, renderExtent,
                currentCameraCompensation[0], currentCameraCompensation[1]);
            const Vec3 previousReflectedPosition =
                reflectPoint(temporalPreviousPosition, mirror.center, mirrorNormal);
            const CameraFrame previousReflectedCamera = {
                reflectVector(temporalPreviousCamera.forward, mirrorNormal),
                reflectVector(temporalPreviousCamera.right, mirrorNormal),
                reflectVector(temporalPreviousCamera.up, mirrorNormal)
            };
            const Mat4 previousMirrorViewProjection = applyJitter(
                makeViewProjection(
                    previousReflectedPosition, previousReflectedCamera,
                    renderExtent.width, renderExtent.height),
                previousJitterX, previousJitterY, renderExtent,
                previousCameraCompensationX, previousCameraCompensationY);
            framePrevMvps[1] = previousMirrorViewProjection;
            const double mirrorClipDistance =
                -(mirrorNormal.x * mirror.center.x +
                  mirrorNormal.y * mirror.center.y +
                  mirrorNormal.z * mirror.center.z);
            vkCmdSetScissor(commandBuffer, 0, 1, &*mirrorRect);
            vkCmdBindPipeline(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                portalScenePipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK, 3);
            pushConstants(
                commandBuffer, mirrorViewProjection,
                mirrorNormal, mirrorClipDistance, true,
                reflectedPosition, 1u);
            drawVisibleRoomSections(mirrorViewProjection);
            drawVisibleDynamicSections(mirrorViewProjection);
            vkCmdBindPipeline(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                translucentPortalPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK, 3);
            pushConstants(
                commandBuffer, mirrorViewProjection,
                mirrorNormal, mirrorClipDistance, true,
                reflectedPosition, 1u);
            drawVisibleTranslucentSections(mirrorViewProjection);
            vkCmdBindPipeline(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                glassStencilPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK, 3);
            bindBuffer(commandBuffer, glassBuffer);
            pushConstants(
                commandBuffer, mirrorViewProjection,
                mirrorNormal, mirrorClipDistance, true,
                reflectedPosition, 1u);
            vkCmdDraw(commandBuffer, glassBuffer.vertexCount, 1, 0, 0);
            setFullScissor();
        }

        for (std::size_t i = 0; i < 2; ++i) {
            const Portal& entry = scene.portals.portal(i);
            const Portal& exit = scene.portals.portal(i ^ 1u);
            const std::optional<VkRect2D> portalRect =
                portalDepthRect(entry, mainViewProjection);
            if (!portalRect) continue;

            vkCmdBindPipeline(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, portalMaskPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK,
                static_cast<std::uint32_t>(i + 1));
            bindBuffer(commandBuffer, portalBuffer);
            pushConstants(
                commandBuffer, mainViewProjection, Vec3(), 0.0, false,
                scene.cameraPosition(), 0u);
            vkCmdDraw(
                commandBuffer, 6, 1,
                static_cast<std::uint32_t>(i * 6), 0);
            clearPortalDepth(commandBuffer, entry, mainViewProjection);

            const Vec3 remotePosition =
                scene.portals.mapPosition(scene.cameraPosition(), i);
            const CameraFrame remoteCamera = {
                scene.portals.mapDirection(camera.forward, i),
                scene.portals.mapDirection(camera.right, i),
                scene.portals.mapDirection(camera.up, i)
            };
            const Mat4 remoteViewProjection = applyJitter(makeViewProjection(
                remotePosition, remoteCamera,
                renderExtent.width, renderExtent.height),
                jitterX, jitterY, renderExtent,
                currentCameraCompensation[0], currentCameraCompensation[1]);
            const Vec3 previousRemotePosition =
                scene.portals.mapPosition(temporalPreviousPosition, i);
            const CameraFrame previousRemoteCamera = {
                scene.portals.mapDirection(temporalPreviousCamera.forward, i),
                scene.portals.mapDirection(temporalPreviousCamera.right, i),
                scene.portals.mapDirection(temporalPreviousCamera.up, i)
            };
            const Mat4 previousRemoteViewProjection = applyJitter(
                makeViewProjection(
                    previousRemotePosition, previousRemoteCamera,
                    renderExtent.width, renderExtent.height),
                previousJitterX, previousJitterY, renderExtent,
                previousCameraCompensationX, previousCameraCompensationY);
            const std::uint32_t portalPassIndex =
                static_cast<std::uint32_t>(2 + i);
            framePrevMvps[portalPassIndex] = previousRemoteViewProjection;
            const Vec3 clipNormal(
                std::sin(exit.yaw), 0.0, std::cos(exit.yaw));
            const double clipDistance =
                -(clipNormal.x * exit.center.x +
                  clipNormal.y * exit.center.y +
                  clipNormal.z * exit.center.z);

            vkCmdSetScissor(commandBuffer, 0, 1, &*portalRect);
            vkCmdBindPipeline(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, portalScenePipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK,
                static_cast<std::uint32_t>(i + 1));
            pushConstants(
                commandBuffer,
                remoteViewProjection,
                clipNormal,
                clipDistance,
                true,
                remotePosition,
                portalPassIndex);
            drawVisibleRoomSections(remoteViewProjection);
            drawVisibleDynamicSections(remoteViewProjection);
            vkCmdBindPipeline(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                translucentPortalPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK,
                static_cast<std::uint32_t>(i + 1));
            pushConstants(
                commandBuffer,
                remoteViewProjection,
                clipNormal,
                clipDistance,
                true,
                remotePosition,
                portalPassIndex);
            drawVisibleTranslucentSections(remoteViewProjection);
            vkCmdBindPipeline(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                glassStencilPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK,
                static_cast<std::uint32_t>(i + 1));
            bindBuffer(commandBuffer, glassBuffer);
            pushConstants(
                commandBuffer,
                remoteViewProjection,
                clipNormal,
                clipDistance,
                true,
                remotePosition,
                portalPassIndex);
            vkCmdDraw(commandBuffer, glassBuffer.vertexCount, 1, 0, 0);
            setFullScissor();
        }

        vkCmdEndRenderPass(commandBuffer);
        endDebugLabel(commandBuffer);
        writeTimestamp(commandBuffer, currentFrame, 1);

        // Paso A: Acumulación TAAU (ping-pong a 2568x1448)
        // Lee sceneColorTargets[imageIndex], sceneVelocityTargets[imageIndex] y taauHistory[readIdx]
        // Escribe en taauHistory[writeIdx] (donde readIdx = frameCounter % 2, writeIdx = (frameCounter + 1) % 2)
        recordTaauAccumulatePass(
            commandBuffer, imageIndex, readIdx, writeIdx,
            jitterX, jitterY, previousJitterX, previousJitterY);

        writeTimestamp(commandBuffer, currentFrame, 2);

        // Paso B: Presentación (recorte de 4px de margen en 2568x1448 -> swapchain 2560x1440) + HUD
        renderBegin.renderPass = fxaaRenderPass;
        renderBegin.framebuffer = fxaaFramebuffers[imageIndex];
        renderBegin.renderArea.extent = extent;
        renderBegin.clearValueCount = 0;
        renderBegin.pClearValues = nullptr;
        beginDebugLabel(
            commandBuffer, "Tone map + FXAA + HUD", {0.8f, 0.4f, 0.1f, 1.0f});
        vkCmdBeginRenderPass(commandBuffer, &renderBegin, VK_SUBPASS_CONTENTS_INLINE);
        viewport.width = static_cast<float>(extent.width);
        viewport.height = static_cast<float>(extent.height);
        scissor.extent = extent;
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, fxaaPipeline);
        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            fxaaPipelineLayout,
            0,
            1,
            &fxaaDescriptorSets[writeIdx],
            0,
            nullptr);
        const PostProcessPushConstants postProcessConstants = {
            static_cast<float>(scene.exposure()),
            taauDebugMode,
            fxaaEnabled ? 1u : 0u
        };
        vkCmdPushConstants(
            commandBuffer,
            fxaaPipelineLayout,
            VK_SHADER_STAGE_FRAGMENT_BIT,
            0,
            sizeof(postProcessConstants),
            &postProcessConstants);
        vkCmdDraw(commandBuffer, 3, 1, 0, 0);
        Mat4 overlayProjection;
        overlayProjection.values[0] = 1.0f;
        overlayProjection.values[5] = 1.0f;
        overlayProjection.values[10] = 1.0f;
        overlayProjection.values[15] = 1.0f;
        bindBuffer(commandBuffer, overlayBuffer);
        vkCmdBindPipeline(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            overlayPostPipeline);
        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            pipelineLayout,
            0,
            1,
            &lightingDescriptorSets[currentFrame],
            0,
            nullptr);
        activeDebugMode = 0;
        framePrevMvps[4] = overlayProjection;
        pushConstants(
            commandBuffer, overlayProjection, Vec3(), 0.0, false, Vec3(), 4u);
        if (overlayBuffer.vertexCount > 0) {
            vkCmdDraw(commandBuffer, overlayBuffer.vertexCount, 1, 0, 0);
        }
        vkCmdEndRenderPass(commandBuffer);
        endDebugLabel(commandBuffer);
        writeTimestamp(commandBuffer, currentFrame, 3);
        uploadPrevMvps(currentFrame, framePrevMvps);
        checkVk(vkEndCommandBuffer(commandBuffer), "vkEndCommandBuffer");
    }

    void recreateSwapchain() {
        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        while (width == 0 || height == 0) {
            glfwWaitEvents();
            glfwGetFramebufferSize(window, &width, &height);
        }

        checkVk(vkDeviceWaitIdle(device), "vkDeviceWaitIdle(swapchain resize)");
        destroySwapchainResources();
        createSwapchainResources();
    }

    void draw(
        const Scene& scene,
        int framebufferWidth,
        int framebufferHeight,
        int fps) {
        if (!initialized || framebufferWidth <= 0 || framebufferHeight <= 0) return;

        const bool resolutionKeyDown =
            glfwGetKey(window, GLFW_KEY_R) == GLFW_PRESS;
        const bool taauDebugKeyDown =
            glfwGetKey(window, GLFW_KEY_F7) == GLFW_PRESS;
        if (taauDebugKeyDown && !taauDebugKeyWasDown) {
            taauDebugMode = (taauDebugMode + 1u) % 3u;
            taauHistoryValid = false;
        }
        taauDebugKeyWasDown = taauDebugKeyDown;

        const bool fxaaToggleKeyDown =
            glfwGetKey(window, GLFW_KEY_F8) == GLFW_PRESS;
        if (fxaaToggleKeyDown && !fxaaToggleKeyWasDown) {
            fxaaEnabled = !fxaaEnabled;
        }
        fxaaToggleKeyWasDown = fxaaToggleKeyDown;

        if (resolutionKeyDown && !resolutionKeyWasDown) {
            internalRenderScaleIndex =
                (internalRenderScaleIndex + 1) %
                INTERNAL_RENDER_SCALES.size();
            resolutionKeyWasDown = true;
            recreateSwapchain();
            return;
        }
        resolutionKeyWasDown = resolutionKeyDown;

        if (static_cast<std::uint32_t>(framebufferWidth) != extent.width ||
            static_cast<std::uint32_t>(framebufferHeight) != extent.height) {
            recreateSwapchain();
        }

        FrameSync& frame = frames[currentFrame];
        checkVk(
            vkWaitForFences(device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX),
            "vkWaitForFences");
        collectGpuTimings(currentFrame);

        std::uint32_t imageIndex = 0;
        const VkResult acquire = vkAcquireNextImageKHR(
            device,
            swapchain,
            UINT64_MAX,
            frame.imageAvailable,
            VK_NULL_HANDLE,
            &imageIndex);
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
            recreateSwapchain();
            return;
        }
        if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
            checkVk(acquire, "vkAcquireNextImageKHR");
        }

        if (imagesInFlight[imageIndex] != VK_NULL_HANDLE) {
            checkVk(
                vkWaitForFences(
                    device, 1, &imagesInFlight[imageIndex], VK_TRUE, UINT64_MAX),
                "vkWaitForFences(swapchain image)");
        }
        imagesInFlight[imageIndex] = frame.inFlight;

        checkVk(
            vkResetCommandBuffer(frame.commandBuffer, 0),
            "vkResetCommandBuffer");
        uploadCpuMilliseconds = 0.0;
        const Clock::time_point preparationStart = Clock::now();
        updateSceneLighting(scene, currentFrame);
        refreshEnvironment(scene);
        updateLightingBuffer(scene, currentFrame);
        updateOverlay(scene, fps, currentFrame);
        recordCommands(frame.commandBuffer, imageIndex, scene);
        framePreparationMilliseconds =
            elapsedMilliseconds(preparationStart);
        checkVk(vkResetFences(device, 1, &frame.inFlight), "vkResetFences");

        const VkPipelineStageFlags waitStage =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit = {};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &frame.imageAvailable;
        submit.pWaitDstStageMask = &waitStage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &frame.commandBuffer;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &frame.renderFinished;
        checkVk(
            vkQueueSubmit(graphicsQueue, 1, &submit, frame.inFlight),
            "vkQueueSubmit");
        timestampQueriesSubmitted[currentFrame] =
            timestampQueryPools[currentFrame] != VK_NULL_HANDLE;
        ++taaFrameCounter;
        taauHistoryInitialized = true;
        taauHistoryValid = taauDebugMode == 0u;
        previousCameraPosition = scene.cameraPosition();
        previousCameraFrame = scene.cameraFrame();
        previousCameraCompensationX = pendingCameraCompensationX;
        previousCameraCompensationY = pendingCameraCompensationY;
        hasPreviousCamera = true;

        VkPresentInfoKHR present = {};
        present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &frame.renderFinished;
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain;
        present.pImageIndices = &imageIndex;
        const VkResult result = vkQueuePresentKHR(presentQueue, &present);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR ||
            acquire == VK_SUBOPTIMAL_KHR) {
            recreateSwapchain();
        } else if (result != VK_SUCCESS) {
            checkVk(result, "vkQueuePresentKHR");
        }

        currentFrame = (currentFrame + 1) % frames.size();
        reportPerformance();
    }
};

VulkanRenderer::VulkanRenderer() : impl_(std::make_unique<Impl>()) {}

VulkanRenderer::~VulkanRenderer() = default;

void VulkanRenderer::initialize(GLFWwindow* window) {
    impl_->initialize(window);
}

void VulkanRenderer::draw(
    const Scene& scene,
    int framebufferWidth,
    int framebufferHeight,
    int fps) {
    impl_->draw(scene, framebufferWidth, framebufferHeight, fps);
}
