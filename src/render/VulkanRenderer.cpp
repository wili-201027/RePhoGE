#define GLFW_INCLUDE_VULKAN
#include "render/GpuInstanceTable.h"
#include "render/GpuInstanceBatcher.h"
#include "render/RenderMeshTemplateCache.h"
#include <GLFW/glfw3.h>
#include <vulkan/vulkan.h>

#include "VulkanRenderer.h"
#include "render/VulkanRendererOverlay.h"
#include "render/VulkanRendererMath.h"
#include "render/VulkanRendererGeometry.h"
#include "render/VulkanParticleExecutor.h"
#include "render/VulkanPostFxExecutor.h"
#include "render/VulkanTaauPass.h"
#include "render/VulkanSkinningExecutor.h"
#include "render/VulkanRendererTypes.h"
#include "render/RenderExecutionPolicy.h"
#include "render/VulkanResourceCatalog.h"
#include "render/AdaptiveRenderQuality.h"
#include "core/WorkerPool.h"
#include "scenes/Scene.h"
#include "render/ShadowVisibility.h"
#include "render/RenderSnapshot.h"
#include "render/VirtualGeometry.h"
#include "render/DynamicVirtualGeometry.h"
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
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
using rpge::render::DynamicMeshSelection;
using rpge::render::DynamicMeshSource;
using rpge::render::DynamicVirtualGeometry;

constexpr std::size_t MAX_FRAMES_IN_FLIGHT = 2;
constexpr std::size_t MAX_RENDER_ROOMS = 10;
constexpr std::size_t TERRAIN_ROOM = 8;
constexpr std::size_t TERRAIN_TRIANGLE_BUDGET = 24000;
// Vértices reservados en el buffer dinámico de la sala para physicsx.
constexpr std::size_t PHYSICS_SHOWCASE_VERTEX_BUDGET = 12288;
constexpr float PI = 3.14159265358979323846f;
constexpr float TFF_INDIRECT_INTENSITY = 3.0f;
constexpr double RENDER_CHUNK_SIZE = 4.0;
constexpr std::size_t MAX_LIGHTING_LIGHTS = 32;
constexpr std::size_t MAX_PREV_MVP_PASSES = 8;
constexpr std::uint32_t GPU_TIMESTAMP_BASE_COUNT = 5;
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

using VulkanRendererInternal::Vertex;
using VulkanRendererInternal::VulkanParticleExecutor;
using VulkanRendererInternal::VulkanTaauPass;
using VulkanRendererInternal::VulkanSkinningExecutor;
using VulkanRendererInternal::MeshData;
using VulkanRendererInternal::MeshBuilder;
using VulkanRendererInternal::buildWorldSceneMesh;
using VulkanRendererInternal::cubeRoughness;
using VulkanRendererInternal::hashUnit;
using VulkanRendererInternal::portalPoint;
using VulkanRendererInternal::reflectPoint;
using VulkanRendererInternal::reflectVector;
using VulkanRendererInternal::Mat4;
using VulkanRendererInternal::applyJitter;
using VulkanRendererInternal::cameraMotionCompensation;
using VulkanRendererInternal::halton;
using VulkanRendererInternal::makeProjection;
using VulkanRendererInternal::makeView;
using VulkanRendererInternal::makeViewProjection;
using VulkanRendererInternal::multiply;
using VulkanRendererInternal::CAMERA_FAR_PLANE;
using VulkanRendererInternal::CAMERA_NEAR_PLANE;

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

struct PostProcessPushConstants {
    float exposure;
    std::uint32_t diagnosticMode;
    std::uint32_t fxaaEnabled;
    std::uint32_t editorMode;
    float viewportRect[4];
};
static_assert(
    sizeof(PostProcessPushConstants) == 32,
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
    GpuPortalData portals[2];
    // Three vec4 per room (see lighting::FogGpuData). counts[2] = sky room mask.
    float fogParams[MAX_RENDER_ROOMS * 3][4];
};
struct IblPushConstants {
    float meta[4] = {};
    float sampleData[4] = {};
    float sunDirectionDisc[4] = {};
    float sunColorAngular[4] = {};
    float zenithShow[4] = {};
    float horizonSharpness[4] = {};
    float groundMie[4] = {};
    float misc[4] = {};
};
static_assert(sizeof(IblPushConstants) == 128, "Unexpected IBL push constant size");

void checkVk(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(
            std::string(operation) + " failed with VkResult " +
            std::to_string(static_cast<int>(result)));
    }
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

TextureUploadData makePrefilteredCube_CPUFallback() {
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

TextureUploadData makeIrradianceCube_CPUFallback() {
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

TextureUploadData makeBrdfLut_CPUFallback() {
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

struct RenderRoomBounds {
    Vec3 minimum{
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::max()};
    Vec3 maximum{
        -std::numeric_limits<double>::max(),
        -std::numeric_limits<double>::max(),
        -std::numeric_limits<double>::max()};
    bool valid = false;
};

std::array<RenderRoomBounds, MAX_RENDER_ROOMS> buildSnapshotRoomBounds(
    const rpge::render::RenderSnapshot& snapshot) {
    std::array<RenderRoomBounds, MAX_RENDER_ROOMS> bounds{};
    const auto include = [&](int room, const Vec3& center, const Vec3& extent) {
        if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS)) return;
        RenderRoomBounds& target = bounds[static_cast<std::size_t>(room)];
        target.minimum.x = std::min(target.minimum.x, center.x - extent.x);
        target.minimum.y = std::min(target.minimum.y, center.y - extent.y);
        target.minimum.z = std::min(target.minimum.z, center.z - extent.z);
        target.maximum.x = std::max(target.maximum.x, center.x + extent.x);
        target.maximum.y = std::max(target.maximum.y, center.y + extent.y);
        target.maximum.z = std::max(target.maximum.z, center.z + extent.z);
        target.valid = true;
    };

    for (const rpge::render::RenderPropSnapshot& prop : snapshot.props) {
        const double radius = std::max(
            0.5, 0.5 * std::sqrt(
                prop.size.x * prop.size.x +
                prop.size.y * prop.size.y +
                prop.size.z * prop.size.z));
        const double motion = std::max(0.0, prop.motionAmplitude);
        const Vec3 extent(radius + motion, radius + motion, radius + motion);
        include(prop.room, prop.center, extent);
    }
    for (const rpge::render::RenderMovingLightSnapshot& light :
         snapshot.movingLightData) {
        const double motion = std::max(0.0, light.motionAmplitude);
        const Vec3 extent(1.0 + motion, 1.0 + motion, 1.0 + motion);
        include(light.room, light.position, extent);
    }
    for (const lighting::LightRenderData& light :
         snapshot.activeEnvironment.lights) {
        if (light.type == lighting::LightType::Sun) continue;
        const double radius = std::max(1.0, light.cutoffRadius);
        include(light.room, light.position, Vec3(radius, radius, radius));
    }
    if (snapshot.physicsShowcaseRoom >= 0 &&
        snapshot.physicsShowcaseRoom < static_cast<int>(MAX_RENDER_ROOMS)) {
        for (const physicsx::RenderVertex& vertex : snapshot.physicsShowcaseMesh) {
            include(snapshot.physicsShowcaseRoom,
                Vec3(vertex.position[0], vertex.position[1], vertex.position[2]),
                Vec3(0.01, 0.01, 0.01));
        }
    }
    return bounds;
}

bool roomIntersectsSnapshotFrustum(
    int room,
    const Mat4& viewProjection,
    const rpge::render::RenderSnapshot& snapshot,
    const std::array<RenderRoomBounds, MAX_RENDER_ROOMS>& dynamicBounds) {
    if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS)) return false;
    if (snapshot.mapId != static_cast<std::uint32_t>(TestMap::EditorWorld))
        return roomIntersectsFrustum(room, viewProjection);
    const RenderRoomBounds& bounds = dynamicBounds[static_cast<std::size_t>(room)];
    return bounds.valid && boundsIntersectFrustum(
        bounds.minimum, bounds.maximum, viewProjection);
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

std::uint64_t dynamicSelectionFingerprint(
    const std::vector<std::uint32_t>& selectedIndices) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    const auto add = [&hash](std::uint32_t value) {
        for (unsigned byte = 0; byte < 4; ++byte) {
            hash ^= static_cast<std::uint8_t>(value >> (byte * 8));
            hash *= 1099511628211ull;
        }
    };
    add(static_cast<std::uint32_t>(selectedIndices.size()));
    for (const std::uint32_t index : selectedIndices) add(index);
    return hash == 0 ? 1 : hash;
}

struct DynamicGpuMeshKey {
    std::uintptr_t geometryIdentity = 0;
    std::uint64_t geometryRevision = 0;
    std::uint64_t detailRevision = 0;

    friend bool operator==(const DynamicGpuMeshKey& a,
                           const DynamicGpuMeshKey& b) noexcept {
        return a.geometryIdentity == b.geometryIdentity &&
               a.geometryRevision == b.geometryRevision &&
               a.detailRevision == b.detailRevision;
    }
};

struct DynamicGpuMeshKeyHash {
    std::size_t operator()(const DynamicGpuMeshKey& key) const noexcept {
        std::uint64_t hash = 0xD1A6C0DE9B137A51ull;
        const auto mix = [&hash](std::uint64_t value) {
            value ^= value >> 30;
            value *= 0xBF58476D1CE4E5B9ull;
            value ^= value >> 27;
            value *= 0x94D049BB133111EBull;
            value ^= value >> 31;
            hash ^= value + 0x9E3779B97F4A7C15ull +
                (hash << 6) + (hash >> 2);
        };
        mix(static_cast<std::uint64_t>(key.geometryIdentity));
        mix(key.geometryRevision);
        mix(key.detailRevision);
        return static_cast<std::size_t>(hash);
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
        const int taggedRoom = static_cast<int>(a.roomId);
        const int room = taggedRoom >= 0
            ? taggedRoom
            : roomForPosition(center);
        if (static_cast<int>(b.roomId) != taggedRoom ||
            static_cast<int>(c.roomId) != taggedRoom) {
            throw std::runtime_error(
                "A static triangle has inconsistent world room ids");
        }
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
        static_cast<const rpge::render::RenderEnvironmentSnapshot*>(context);
    lighting::LightRenderData data;
    data.type = static_cast<lighting::LightType>(light.type);
    data.position = light.position;
    data.direction = light.direction;
    data.room = light.targetRoom;
    return environment->fogLightTransmittance(data, surface);
}

std::vector<TFFSELDirectLight> buildLightingSources(
    const SurfaceLightingState& lighting,
    const rpge::render::RenderSnapshot& snapshot) {
    const bool editorWorld =
        snapshot.mapId == static_cast<std::uint32_t>(TestMap::EditorWorld);
    std::vector<TFFSELDirectLight> lights;
    if (!editorWorld) {
        lights = lighting.staticLights;
        lights.insert(
            lights.end(), lighting.virtualLights.begin(), lighting.virtualLights.end());
        if (lights.size() >= 2 && lighting.context.portals) {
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
        }
    }
    for (const lighting::LightRenderData& source :
         snapshot.environmentLights) {
        lights.push_back(toDirectLight(source));
    }
    for (const rpge::render::RenderMovingLightSnapshot& source : snapshot.movingLightData) {
        lights.push_back({
            source.position, source.color, source.energy, source.room, -1
        });
        // Portal bounce lights belong to the built-in demo. Authored editor
        // worlds must respect the room assigned to each light in the asset.
        if (!editorWorld && source.room == 3) {
            lights.push_back({
                source.position, source.color, source.energy * 0.75, 4, -4
            });
        } else if (!editorWorld && source.room == 5) {
            lights.push_back({
                source.position, source.color, source.energy * 0.75, 4, -5
            });
        }
    }
    return lights;
}

void updateLightingContext(
    SurfaceLightingState& lighting,
    const rpge::render::RenderSnapshot& snapshot,
    bool rebuildDynamicTriangles) {
    lighting.context.occluders.clear();
    if (snapshot.mapId != static_cast<std::uint32_t>(TestMap::EditorWorld))
        lighting.context.occluders = lighting.staticOccluders;
    std::vector<LightingTriangle> dynamicTriangles;
    if (rebuildDynamicTriangles) {
        dynamicTriangles.reserve(snapshot.props.size() * 12);
    }
    for (const rpge::render::RenderPropSnapshot& prop : snapshot.props) {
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

// Posiciones del fotograma RENDERIZADO anterior de los objetos dinámicos. Se
// guardan en el renderer (no en la simulación) para que el motion vector sea
// correcto aunque la simulación corra a otra frecuencia que el render.
struct ObjectMotionHistory {
    // Stable entity/prop IDs keep temporal data correct after insertion, removal and sorting.
    std::unordered_map<std::uint64_t, Vec3> propCenters;
    std::unordered_map<std::uint64_t, Vec3> lightPositions;
    bool valid = false;
};

void setPositionDelta(
    std::vector<Vertex>& vertices,
    std::size_t first,
    std::size_t last,
    const Vec3& current,
    const Vec3& previous) {
    const float dx = static_cast<float>(current.x - previous.x);
    const float dy = static_cast<float>(current.y - previous.y);
    const float dz = static_cast<float>(current.z - previous.z);
    if (dx == 0.0f && dy == 0.0f && dz == 0.0f) return;
    last = std::min(last, vertices.size());
    for (std::size_t i = first; i < last; ++i) {
        vertices[i].positionDelta[0] = dx;
        vertices[i].positionDelta[1] = dy;
        vertices[i].positionDelta[2] = dz;
    }
}

struct DynamicSceneBuckets {
    std::array<std::vector<const rpge::render::RenderPropSnapshot*>, MAX_RENDER_ROOMS>
        opaqueProps;
    std::array<std::vector<const rpge::render::RenderPropSnapshot*>, MAX_RENDER_ROOMS>
        translucentProps;
    std::array<std::vector<const rpge::render::RenderMovingLightSnapshot*>, MAX_RENDER_ROOMS>
        movingLights;
    std::array<std::vector<const lighting::LightRenderData*>, MAX_RENDER_ROOMS>
        emissiveEnvironmentLights;
    std::array<std::vector<const TFFSELDirectLight*>, MAX_RENDER_ROOMS>
        emissiveStaticLights;

    void clear() noexcept {
        for (auto& room : opaqueProps) room.clear();
        for (auto& room : translucentProps) room.clear();
        for (auto& room : movingLights) room.clear();
        for (auto& room : emissiveEnvironmentLights) room.clear();
        for (auto& room : emissiveStaticLights) room.clear();
    }
};

void buildDynamicSceneBuckets(
    const rpge::render::RenderSnapshot& snapshot,
    const SurfaceLightingState& lighting,
    DynamicSceneBuckets& buckets) {
    for (auto& room : buckets.opaqueProps) room.clear();
    for (auto& room : buckets.translucentProps) room.clear();
    for (auto& room : buckets.movingLights) room.clear();
    for (auto& room : buckets.emissiveEnvironmentLights) room.clear();
    for (auto& room : buckets.emissiveStaticLights) room.clear();
    for (const auto& prop : snapshot.props) {
        if (prop.room < 0 ||
            prop.room >= static_cast<int>(MAX_RENDER_ROOMS)) continue;
        const bool translucent = prop.surfaceMaterial.opacity < 0.999f ||
            prop.surfaceMaterial.transmission > 0.0f;
        (translucent ? buckets.translucentProps[prop.room]
                     : buckets.opaqueProps[prop.room]).push_back(&prop);
    }

    for (const auto& light : snapshot.movingLightData) {
        if (light.room < 0 ||
            light.room >= static_cast<int>(MAX_RENDER_ROOMS)) continue;
        buckets.movingLights[light.room].push_back(&light);
    }

    for (const auto& light : snapshot.environmentLights) {
        if (light.type == lighting::LightType::Sun) continue;
        const int room = light.room;
        if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS)) continue;
        buckets.emissiveEnvironmentLights[room].push_back(&light);
    }

    if (snapshot.mapId != static_cast<std::uint32_t>(TestMap::EditorWorld)) {
        for (const auto& light : lighting.staticLights) {
            if (light.portalIndex != -1) continue;
            const int room = light.targetRoom;
            if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS)) continue;
            buckets.emissiveStaticLights[room].push_back(&light);
        }
    }
}

std::vector<Vertex> buildDynamicSceneMesh(
    const DynamicSceneBuckets& buckets,
    const SurfaceLightingState& lighting,
    int room,
    bool translucent,
    const ObjectMotionHistory& motion,
    DynamicVirtualGeometry& dynamicGeometry,
    rpge::render::RenderMeshTemplateCache& meshTemplateCache,
    const vgeo::View& dynamicView,
    std::uint32_t dynamicTriangleBudget,
    const std::unordered_set<std::uint64_t>& instancedDynamicMeshIds) {
    std::vector<Vertex> vertices;
    MeshBuilder builder;
    if (room < 0 || room >= static_cast<int>(MAX_RENDER_ROOMS))
        return vertices;
    if (!translucent) {
        for (const lighting::LightRenderData* light :
             buckets.emissiveEnvironmentLights[room]) {
            const std::array<float, 3> color = {
                static_cast<float>(light->color.x),
                static_cast<float>(light->color.y),
                static_cast<float>(light->color.z)
            };
            builder.box(
                vertices, light->position, Vec3(0.18, 0.18, 0.18), color, 1.0f);
        }
        for (const TFFSELDirectLight* light :
             buckets.emissiveStaticLights[room]) {
            const std::array<float, 3> color = {
                static_cast<float>(light->color.x),
                static_cast<float>(light->color.y),
                static_cast<float>(light->color.z)
            };
            builder.box(
                vertices, light->position, Vec3(0.18, 0.18, 0.18), color, 1.0f);
        }
    }
    const auto& movingProps = translucent
        ? buckets.translucentProps[room]
        : buckets.opaqueProps[room];
    for (const rpge::render::RenderPropSnapshot* propPointer : movingProps) {
        const rpge::render::RenderPropSnapshot& prop = *propPointer;
        // Opaque built-in primitives are emitted by the indexed instancing path.
        // Keep translucent primitives here to preserve the existing sorted blend path.
        if (!translucent && prop.primitive <=
                static_cast<std::uint8_t>(DynamicPrimitive::Cone)) {
            continue;
        }
        if (!translucent &&
            prop.primitive == static_cast<std::uint8_t>(DynamicPrimitive::Mesh) &&
            instancedDynamicMeshIds.find(prop.stableId) !=
                instancedDynamicMeshIds.end()) {
            continue;
        }
        const std::size_t firstVertex = vertices.size();
        const DynamicPrimitive primitive =
            static_cast<DynamicPrimitive>(prop.primitive);
        const auto appendLocalTemplate = [&](const rpge::render::RenderMeshTemplateKey& key,
                                              const Vec3& effectiveScale,
                                              bool rotate) {
            const std::shared_ptr<const rpge::render::RenderMeshTemplateCache::VertexArray>
                meshTemplate = meshTemplateCache.getOrCreate(key,
                    [&](std::vector<Vertex>& localVertices) {
                        const std::array<float, 3> white{1.0f, 1.0f, 1.0f};
                        switch (primitive) {
                        case DynamicPrimitive::Box:
                            builder.orientedBox(
                                localVertices, Vec3(), Vec3(1.0, 1.0, 1.0),
                                Quat::identity(), white);
                            break;
                        case DynamicPrimitive::Sphere:
                            builder.sphere(localVertices, Vec3(), 0.5, white, 20, 12);
                            break;
                        case DynamicPrimitive::Cylinder:
                            builder.cylinder(localVertices, Vec3(), 0.5, 1.0, white, 20);
                            break;
                        case DynamicPrimitive::Cone:
                            builder.cone(localVertices, Vec3(), 0.5, 1.0, white, 20);
                            break;
                        case DynamicPrimitive::Triangle:
                            if (prop.meshVertices().size() >= 3) {
                                builder.triangle(localVertices,
                                    prop.meshVertices()[0],
                                    prop.meshVertices()[1],
                                    prop.meshVertices()[2], white);
                            } else {
                                builder.triangle(localVertices,
                                    Vec3(-0.5, -0.5, 0.0),
                                    Vec3( 0.5, -0.5, 0.0),
                                    Vec3( 0.0,  0.5, 0.0), white);
                            }
                            break;
                        case DynamicPrimitive::Polygon:
                            builder.polygon(
                                localVertices, prop.meshVertices(), white);
                            break;
                        default:
                            break;
                        }
                    }, prop.geometry);

            const Quat rotation = rotate
                ? prop.orientation.normalized()
                : Quat::identity();
            const auto normalizeVector = [](const Vec3& v) {
                const double lengthSquared =
                    v.x * v.x + v.y * v.y + v.z * v.z;
                if (lengthSquared <= 1e-20) return Vec3(0.0, 1.0, 0.0);
                const double invLength = 1.0 / std::sqrt(lengthSquared);
                return Vec3(v.x * invLength, v.y * invLength, v.z * invLength);
            };

            for (const Vertex& source : *meshTemplate) {
                Vertex target = source;
                const Vec3 localPosition(
                    source.position[0] * effectiveScale.x,
                    source.position[1] * effectiveScale.y,
                    source.position[2] * effectiveScale.z);
                const Vec3 worldOffset = rotation.rotate(localPosition);
                target.position[0] = static_cast<float>(prop.center.x + worldOffset.x);
                target.position[1] = static_cast<float>(prop.center.y + worldOffset.y);
                target.position[2] = static_cast<float>(prop.center.z + worldOffset.z);

                // Inverse-transpose normal transform for non-uniform scale.
                const Vec3 localNormal(
                    std::abs(effectiveScale.x) > 1e-12
                        ? source.normal[0] / effectiveScale.x : 0.0,
                    std::abs(effectiveScale.y) > 1e-12
                        ? source.normal[1] / effectiveScale.y : 0.0,
                    std::abs(effectiveScale.z) > 1e-12
                        ? source.normal[2] / effectiveScale.z : 0.0);
                const Vec3 worldNormal = normalizeVector(rotation.rotate(localNormal));
                target.normal[0] = static_cast<float>(worldNormal.x);
                target.normal[1] = static_cast<float>(worldNormal.y);
                target.normal[2] = static_cast<float>(worldNormal.z);

                target.color[0] *= prop.color[0];
                target.color[1] *= prop.color[1];
                target.color[2] *= prop.color[2];

                const Vec3 localTextureOrigin(
                    source.textureOrigin[0] * effectiveScale.x,
                    source.textureOrigin[1] * effectiveScale.y,
                    source.textureOrigin[2] * effectiveScale.z);
                const Vec3 worldTextureOffset = rotation.rotate(localTextureOrigin);
                target.textureOrigin[0] = static_cast<float>(
                    prop.center.x + worldTextureOffset.x);
                target.textureOrigin[1] = static_cast<float>(
                    prop.center.y + worldTextureOffset.y);
                target.textureOrigin[2] = static_cast<float>(
                    prop.center.z + worldTextureOffset.z);
                vertices.push_back(target);
            }
        };

        switch (primitive) {
        case DynamicPrimitive::Box:
        case DynamicPrimitive::Sphere:
        case DynamicPrimitive::Cylinder:
        case DynamicPrimitive::Cone:
        case DynamicPrimitive::Triangle:
        case DynamicPrimitive::Polygon: {
            rpge::render::RenderMeshTemplateKey key;
            key.primitive = prop.primitive;
            Vec3 effectiveScale = prop.size;
            bool rotate = true;

            if (primitive == DynamicPrimitive::Sphere) {
                // Keep the existing uniform sphere radius and orientation behavior.
                const double diameter = std::max({
                    std::abs(prop.size.x), std::abs(prop.size.y),
                    std::abs(prop.size.z)});
                effectiveScale = Vec3(diameter, diameter, diameter);
                rotate = false;
            } else if (primitive == DynamicPrimitive::Cylinder ||
                       primitive == DynamicPrimitive::Cone) {
                const double radial = std::max(
                    std::abs(prop.size.x), std::abs(prop.size.z));
                effectiveScale = Vec3(radial, std::abs(prop.size.y), radial);
                rotate = false;
            } else if ((primitive == DynamicPrimitive::Triangle ||
                        primitive == DynamicPrimitive::Polygon) &&
                       (prop.geometry || !prop.meshVertices().empty())) {
                key.geometryRevision = prop.geometryRevision;
                key.geometryIdentity = reinterpret_cast<std::uintptr_t>(
                    prop.geometry.get());
                if (!prop.geometry) key.stableId = prop.stableId;
            }
            appendLocalTemplate(key, effectiveScale, rotate);
            break;
        }
        case DynamicPrimitive::Mesh: {
            bool usedVirtualGeometry = false;
            if (prop.stableId != 0 && prop.geometry &&
                prop.meshVertices().size() >= 3 &&
                prop.meshIndices().size() >= 3 &&
                prop.meshIndices().size() % 3 == 0) {
                DynamicMeshSource source;
                source.stableId = prop.stableId;
                source.geometryRevision = prop.geometryRevision;
                source.position = prop.center;
                source.scale = prop.size;
                source.orientation = prop.orientation;
                source.geometry = prop.geometry;
                dynamicGeometry.buildOrUpdate(source);
                DynamicMeshSelection selection;
                std::vector<Vec3> worldPositions;
                std::vector<std::uint32_t> selectedIndices;
                if (dynamicGeometry.select(
                        source, dynamicView, dynamicTriangleBudget, selection) &&
                    dynamicGeometry.expandWorld(
                        source, selection, worldPositions, selectedIndices)) {
                    // VirtualMesh may introduce simplified vertices that do
                    // not exist in the source snapshot. Keep its selected LOD
                    // expansion path authoritative rather than remapping those
                    // indices into the original mesh template.
                    for (std::size_t i = 0; i + 2 < selectedIndices.size(); i += 3) {
                        builder.triangle(
                            vertices,
                            worldPositions[selectedIndices[i]],
                            worldPositions[selectedIndices[i + 1]],
                            worldPositions[selectedIndices[i + 2]],
                            prop.color);
                    }
                    usedVirtualGeometry = !selectedIndices.empty();
                }
            }

            if (!usedVirtualGeometry) {
                rpge::render::RenderMeshTemplateKey key;
                key.primitive = prop.primitive;
                key.geometryRevision = prop.geometryRevision;
                key.geometryIdentity = reinterpret_cast<std::uintptr_t>(
                    prop.geometry.get());
                if (!prop.geometry) key.stableId = prop.stableId;
                const auto localTemplate = meshTemplateCache.getOrCreate(
                    key, [&](std::vector<Vertex>& localVertices) {
                        const std::array<float, 3> white{1.0f, 1.0f, 1.0f};
                        builder.indexedMesh(
                            localVertices, prop.meshVertices(),
                            prop.meshIndices(), white);
                    }, prop.geometry);
                const Quat rotation = prop.orientation.normalized();
                const auto normalizeVector = [](const Vec3& v) {
                    const double lengthSquared =
                        v.x * v.x + v.y * v.y + v.z * v.z;
                    if (lengthSquared <= 1e-20) return Vec3(0.0, 1.0, 0.0);
                    const double invLength = 1.0 / std::sqrt(lengthSquared);
                    return Vec3(v.x * invLength, v.y * invLength, v.z * invLength);
                };
                for (const Vertex& sourceVertex : *localTemplate) {
                    Vertex target = sourceVertex;
                    const Vec3 localPosition(
                        sourceVertex.position[0] * prop.size.x,
                        sourceVertex.position[1] * prop.size.y,
                        sourceVertex.position[2] * prop.size.z);
                    const Vec3 worldOffset = rotation.rotate(localPosition);
                    target.position[0] = static_cast<float>(prop.center.x + worldOffset.x);
                    target.position[1] = static_cast<float>(prop.center.y + worldOffset.y);
                    target.position[2] = static_cast<float>(prop.center.z + worldOffset.z);
                    const Vec3 localNormal(
                        std::abs(prop.size.x) > 1e-12
                            ? sourceVertex.normal[0] / prop.size.x : 0.0,
                        std::abs(prop.size.y) > 1e-12
                            ? sourceVertex.normal[1] / prop.size.y : 0.0,
                        std::abs(prop.size.z) > 1e-12
                            ? sourceVertex.normal[2] / prop.size.z : 0.0);
                    const Vec3 worldNormal = normalizeVector(rotation.rotate(localNormal));
                    target.normal[0] = static_cast<float>(worldNormal.x);
                    target.normal[1] = static_cast<float>(worldNormal.y);
                    target.normal[2] = static_cast<float>(worldNormal.z);
                    target.color[0] *= prop.color[0];
                    target.color[1] *= prop.color[1];
                    target.color[2] *= prop.color[2];
                    vertices.push_back(target);
                }
            }
            break;
        }
        }
        if (motion.valid && prop.stableId != 0) {
            const auto previous = motion.propCenters.find(prop.stableId);
            if (previous != motion.propCenters.end()) {
                setPositionDelta(vertices, firstVertex, vertices.size(), prop.center, previous->second);
            }
        }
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
        for (const rpge::render::RenderMovingLightSnapshot* lightPointer :
             buckets.movingLights[room]) {
            const rpge::render::RenderMovingLightSnapshot& light = *lightPointer;
            const std::array<float, 3> color = {
                static_cast<float>(light.color.x),
                static_cast<float>(light.color.y),
                static_cast<float>(light.color.z)
            };
            const std::size_t firstVertex = vertices.size();
            builder.box(
                vertices, light.position, Vec3(0.28, 0.28, 0.28), color, 1.0f);
            if (motion.valid && light.stableId != 0) {
                const auto previous = motion.lightPositions.find(light.stableId);
                if (previous != motion.lightPositions.end())
                    setPositionDelta(vertices, firstVertex, vertices.size(), light.position, previous->second);
            }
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
        VkDeviceSize allocationSize = 0;
        std::uint32_t vertexCount = 0;
        void* mapped = nullptr;
        rpge::render::ResourceHandle catalogResource;
    };

    struct alignas(16) GpuCullSection {
        float minimum[4];
        float maximum[4];
        std::uint32_t vertexCount;
        std::uint32_t firstVertex;
        std::uint32_t room;
        std::uint32_t reserved;
    };
    static_assert(sizeof(GpuCullSection) == 48,
                  "Unexpected GPU culling input layout");

    struct GpuCullRoomRange {
        std::uint32_t firstCommand = 0;
        std::uint32_t commandCount = 0;
    };

    struct GpuCullFrame {
        Buffer commands;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    };

    struct GpuCullPushConstants {
        float viewProjection[16];
        std::uint32_t sectionCount;
    };
    static_assert(sizeof(GpuCullPushConstants) == 68,
                  "Unexpected GPU culling push constant layout");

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
        rpge::render::ResourceHandle catalogResource;
    };
    struct WidgetTexture {
        VkImage image=VK_NULL_HANDLE; VkDeviceMemory imageMemory=VK_NULL_HANDLE;
        VkImageView view=VK_NULL_HANDLE; VkBuffer staging=VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory=VK_NULL_HANDLE; VkDeviceSize stagingSize=0;
        bool initialized=false; std::uint64_t uploadedRevision=0;
    };

    struct IblTexture {
        SampledImage sampled;
        std::vector<VkImageView> storageViews;
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        std::vector<VkBufferImageCopy> uploadRegions;
        bool uploadPending = false;
        bool computePending = false;
    };

    struct IblGeneration {
        IblTexture irradiance;
        IblTexture prefiltered;
        Buffer skyPixels;
        VkDescriptorPool computeDescriptorPool = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> computeDescriptorSets;
        IblPushConstants constants;
        std::uint64_t revision = 0;
        bool gpuCompute = false;
        bool retired = false;
    };

    struct DeferredStaging {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };

    struct FrameSync {
        VkSemaphore imageAvailable = VK_NULL_HANDLE;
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
    bool editorRenderScaleLocked = false;
    bool editorFogEnabled = true;
    bool showFps = true;
    rpge::render::AdaptiveRenderQualityController adaptiveRenderQuality;
    bool resolutionKeyWasDown = false;
    bool taauDebugKeyWasDown = false;
    bool fxaaToggleKeyWasDown = false;
    std::uint32_t taauDebugMode = 0;
    bool fxaaEnabled = false;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    std::vector<VkImage> swapchainImages;
    // A present-wait semaphore belongs to the swapchain image, not the
    // CPU frame slot: a frame fence does not prove that presentation consumed it.
    std::vector<VkSemaphore> presentReadySemaphores;
    std::vector<VkImageView> swapchainImageViews;
    std::vector<DepthTarget> depthTargets;
    std::vector<ColorTarget> sceneColorTargets;
    std::vector<ColorTarget> sceneVelocityTargets;
    rpge::render::VulkanResourceCatalog resourceCatalog;
    std::unique_ptr<VulkanPostFxExecutor> postFxExecutor;
    VulkanTaauPass taauPass;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkFramebuffer> fxaaFramebuffers;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkRenderPass fxaaRenderPass = VK_NULL_HANDLE;
    VkDescriptorSetLayout lightingDescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool lightingDescriptorPool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> lightingDescriptorSets = {};
    std::array<Buffer, MAX_FRAMES_IN_FLIGHT> renderInstanceBuffers = {};
    std::array<std::uint32_t, MAX_FRAMES_IN_FLIGHT> renderInstanceCapacity = {};
    std::array<std::uint64_t, MAX_FRAMES_IN_FLIGHT> renderInstanceUploadedRevision = {};
    std::array<std::size_t, MAX_FRAMES_IN_FLIGHT> renderInstanceUploadedCount = {};
    std::array<std::vector<std::uint64_t>, MAX_FRAMES_IN_FLIGHT>
        renderInstanceUploadedStableIds;
    std::array<std::vector<std::uint64_t>, MAX_FRAMES_IN_FLIGHT>
        renderInstanceUploadedSourceRevisions;
    std::array<rpge::render::GpuInstanceBatcher::Frame, MAX_FRAMES_IN_FLIGHT>
        gpuInstanceFrames;
    rpge::render::GpuInstanceBatcher gpuInstanceBatcher;
    rpge::render::InstanceTransformHistory gpuInstancedTransformHistory;
    rpge::render::GpuInstanceBatchStats gpuInstanceBatchStats{};
    std::uint64_t gpuInstanceUploadBytes = 0;
    std::array<Buffer, 4> builtinInstancedVertexBuffers{};
    std::array<Buffer, 4> builtinInstancedIndexBuffers{};
    std::array<std::uint32_t, 4> builtinInstancedIndexCounts{};

    struct DynamicGpuMeshEntry {
        Buffer vertices;
        Buffer indices;
        std::uint32_t indexCount = 0;
        std::size_t residentBytes = 0;
        std::uint64_t lastUsedSerial = 0;
        std::uint64_t preparedFrame = 0;
        std::shared_ptr<const rpge::render::RenderGeometrySnapshot> geometryLease;
        std::vector<std::uint32_t> selectedClusters;
    };
    std::unordered_map<DynamicGpuMeshKey, DynamicGpuMeshEntry,
                       DynamicGpuMeshKeyHash> dynamicGpuMeshCache;
    std::unordered_map<std::uint64_t, std::uint64_t>
        preparedDynamicMeshSelectionRevisions;
    std::unordered_set<std::uint64_t> gpuInstancedDynamicMeshIds;
    std::size_t dynamicGpuMeshCacheBytes = 0;
    std::size_t dynamicGpuMeshCacheBudgetBytes = 256u * 1024u * 1024u;
    std::uint64_t dynamicGpuMeshCacheHits = 0;
    std::uint64_t dynamicGpuMeshCacheMisses = 0;
    std::uint64_t dynamicGpuMeshCacheEvictions = 0;
    std::uint64_t nextDynamicGpuMeshAllocationId = 1;

    SampledImage wallNormalMap;
    SampledImage wallAoMap;
    SampledImage cubeAlphaMask;
    IblTexture brdfLookup;
    std::unique_ptr<IblGeneration> activeIbl;
    std::vector<std::unique_ptr<IblGeneration>> retiredIbl;
    std::array<IblGeneration*, MAX_FRAMES_IN_FLIGHT> frameIbl = {};
    std::array<std::vector<DeferredStaging>, MAX_FRAMES_IN_FLIGHT>
        deferredStaging;
    VkDescriptorSetLayout iblComputeDescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool iblBrdfDescriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet iblBrdfDescriptorSet = VK_NULL_HANDLE;
    VkPipelineLayout iblComputePipelineLayout = VK_NULL_HANDLE;
    VkPipeline irradianceComputePipeline = VK_NULL_HANDLE;
    VkPipeline prefilterComputePipeline = VK_NULL_HANDLE;
    VkPipeline brdfComputePipeline = VK_NULL_HANDLE;
    Buffer iblDummyBuffer;
    bool iblComputeSupported = false;
    bool iblExtendedStorageFormatsEnabled = false;
    bool independentBlendEnabled = false;
    bool brdfComputePending = false;
    bool environmentBaked = false;
    std::uint64_t environmentSkyRevision = 0;
    std::uint64_t nextIblResourceGeneration = 1;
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
    VkSampler surfaceMapSampler = VK_NULL_HANDLE;
    VkSampler environmentMapSampler = VK_NULL_HANDLE;
    VkSampler brdfLutSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout fxaaDescriptorSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout fxaaPipelineLayout = VK_NULL_HANDLE;
    VkSampler fxaaSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout widgetDescriptorSetLayout=VK_NULL_HANDLE;
    VkPipelineLayout widgetPipelineLayout=VK_NULL_HANDLE;
    VkDescriptorPool widgetDescriptorPool=VK_NULL_HANDLE;
    std::array<VkDescriptorSet,MAX_FRAMES_IN_FLIGHT> widgetDescriptorSets={};
    VkSampler widgetSampler=VK_NULL_HANDLE;
    VkPipeline widgetPipeline=VK_NULL_HANDLE;
    std::array<WidgetTexture,MAX_FRAMES_IN_FLIGHT> widgetTextures={};
    VkExtent2D widgetExtent={};
    std::vector<std::uint8_t> pendingWidgetPixels;
    std::uint32_t pendingWidgetWidth=0,pendingWidgetHeight=0;
    std::uint64_t pendingWidgetRevision=0;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline roomPipeline = VK_NULL_HANDLE;
    VkPipeline instancedPipeline = VK_NULL_HANDLE;
    VkPipeline instancedPortalPipeline = VK_NULL_HANDLE;
    VkPipeline translucentPipeline = VK_NULL_HANDLE;
    VkPipeline translucentPortalPipeline = VK_NULL_HANDLE;
    VkPipeline portalMaskPipeline = VK_NULL_HANDLE;
    VkPipeline portalScenePipeline = VK_NULL_HANDLE;
    VkPipeline glassPipeline = VK_NULL_HANDLE;
    VkPipeline glassStencilPipeline = VK_NULL_HANDLE;
    VkPipeline overlayPostPipeline = VK_NULL_HANDLE;
    VkPipeline fxaaPipeline = VK_NULL_HANDLE;
    VulkanParticleExecutor particleExecutor;
    VulkanSkinningExecutor skinningExecutor;
    particles::GpuEmitParams pendingParticleEmit = {};
    particles::GpuUpdateParams pendingParticleUpdate = {};
    bool hasPendingParticleInput = false;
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
    std::array<Buffer, MAX_FRAMES_IN_FLIGHT> lightingOccluderBuffers;
    std::array<std::uint32_t, MAX_FRAMES_IN_FLIGHT> lightingOccluderCapacity{};
    std::uint32_t maxLightingOccluderCapacity = 0;
    std::size_t uploadedLightingOccluderCount = 0;
    Buffer portalBuffer;
    Buffer mirrorBuffer;
    Buffer glassBuffer;
    VkDescriptorSetLayout gpuCullDescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool gpuCullDescriptorPool = VK_NULL_HANDLE;
    VkPipelineLayout gpuCullPipelineLayout = VK_NULL_HANDLE;
    VkPipeline gpuCullPipeline = VK_NULL_HANDLE;
    Buffer gpuCullInput;
    std::array<GpuCullFrame, MAX_FRAMES_IN_FLIGHT> gpuCullFrames{};
    std::array<GpuCullRoomRange, MAX_RENDER_ROOMS> gpuCullRoomRanges{};
    std::uint32_t gpuCullSectionCount = 0;
    bool gpuCullEnabled = false;
    bool multiDrawIndirectEnabled = false;
    MeshData sceneMesh;
    SurfaceLightingState surfaceLighting;
    PortalSystem portalLayout;
    std::array<FrameSync, MAX_FRAMES_IN_FLIGHT> frames = {};
    std::array<std::uint64_t, MAX_FRAMES_IN_FLIGHT> frameSubmittedSerials = {};
    std::vector<VkFence> imagesInFlight;
    std::size_t currentFrame = 0;
    std::uint64_t nextGpuSubmissionSerial = 1;
    std::uint64_t lastSubmittedGpuSerial = 0;
    std::uint64_t completedGpuSerial = 0;
    std::uint64_t taaFrameCounter = 0;
    bool taauHistoryValid = false;
    Vec3 previousCameraPosition;
    CameraFrame previousCameraFrame;
    bool hasPreviousCamera = false;
    ObjectMotionHistory objectMotion;   // posiciones del fotograma anterior
    DynamicVirtualGeometry dynamicGeometry;
    rpge::render::RenderMeshTemplateCache meshTemplateCache{
        32u * 1024u * 1024u};
    DynamicSceneBuckets dynamicSceneBuckets;
    PortalSystem previousPortals;       // pose de los portales en el fotograma anterior
    bool hasPreviousPortals = false;
    float previousCameraCompensationX = 0.0f;
    float previousCameraCompensationY = 0.0f;
    float pendingCameraCompensationX = 0.0f;
    float pendingCameraCompensationY = 0.0f;
    std::array<VkQueryPool, MAX_FRAMES_IN_FLIGHT> timestampQueryPools = {};
    std::array<bool, MAX_FRAMES_IN_FLIGHT> timestampQueriesSubmitted = {};
    std::uint32_t gpuTimestampCount = GPU_TIMESTAMP_BASE_COUNT;
    std::vector<double> postFxGpuMilliseconds;
    VkDebugUtilsMessengerEXT debugMessenger = VK_NULL_HANDLE;
    PFN_vkDestroyDebugUtilsMessengerEXT destroyDebugMessenger = nullptr;
    PFN_vkCmdBeginDebugUtilsLabelEXT cmdBeginDebugLabel = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT cmdEndDebugLabel = nullptr;
    std::uint32_t timestampValidBits = 0;
    double timestampPeriodNanoseconds = 0.0;
    bool debugUtilsEnabled = false;
    double tffselCpuMilliseconds = 0.0;
    double uploadCpuMilliseconds = 0.0;
    double framePreparationMilliseconds = 0.0;
    double sceneGpuMilliseconds = 0.0;
    double iblGpuMilliseconds = 0.0;
    double taauGpuMilliseconds = 0.0;
    double postGpuMilliseconds = 0.0;
    double frameGpuMilliseconds = 0.0;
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
    bool captureSupported = false;
    bool captureRequested = false;
    VkBuffer captureBuffer = VK_NULL_HANDLE;
    VkDeviceMemory captureMemory = VK_NULL_HANDLE;
    VkDeviceSize captureBufferSize = 0;
    std::vector<std::uint8_t> capturedFrameBytes;
    int capturedFrameWidth = 0;
    int capturedFrameHeight = 0;
    rephoge::render::ExecutionPlan executionPlan;

    ~Impl() {
        cleanup();
    }

    void initialize(GLFWwindow* targetWindow, const Scene& scene) {
        window = targetWindow;
        createInstance();
        checkVk(
            glfwCreateWindowSurface(instance, window, nullptr, &surface),
            "glfwCreateWindowSurface");
        selectPhysicalDevice();
        if (!engine::WorkerPool::instance().configure(executionPlan.cpuWorkerCount)) {
            std::cerr << "[CPU workers] Pool already initialized; keeping its existing worker count.\n";
        }
        createDevice();
        resourceCatalog.initialize(physicalDevice, device);
        createCommandPool();
        createIblComputeResources();
        particleExecutor.initialize(
            physicalDevice, device, graphicsFamily,
            PARTICLE_SHADER_DIR, 4096, &resourceCatalog);
        skinningExecutor.initialize(
            physicalDevice, device, graphicsFamily, SKINNING_SHADER_DIR,
            &resourceCatalog);
        createMaterialTextures();
        createLightingDescriptorSetLayout();
        createPipelineLayout();
        createFxaaResources();
        createGeometryBuffers(scene);
        createGpuCullResources();
        createLightingResources();
        createSwapchainResources();
        createPerformanceResources();
        createFrameSync();
        if (particleExecutor.supported()) {
            std::cout << "[Particles] GPU compute + indirect billboards + "
                         "soft depth fade ready; Scene emitter connected."
                      << std::endl;
        } else {
            std::cout << "[Particles] GPU path unavailable: "
                      << particleExecutor.fallbackReason()
                      << ". CPU ParticleSystem simulation remains available."
                      << std::endl;
        }
        if (skinningExecutor.initialized() && skinningExecutor.renderSupported()) {
            std::cout << "[Skinning] "
                      << (skinningExecutor.computeSupported()
                              ? "GPU compute"
                              : "CPU fallback")
                      << " ready for the animated demo mesh."
                      << std::endl;
        } else {
            std::cout << "[Skinning] Renderer unavailable: "
                      << (skinningExecutor.fallbackReason().empty()
                              ? "render resources are unavailable"
                              : skinningExecutor.fallbackReason())
                      << std::endl;
        }
        initialized = true;
    }

    void cleanup() {
        if (device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device);
            completedGpuSerial = std::max(
                completedGpuSerial, lastSubmittedGpuSerial);
            for (auto& item : dynamicGpuMeshCache) {
                destroyBuffer(item.second.vertices);
                destroyBuffer(item.second.indices);
            }
            dynamicGpuMeshCache.clear();
            dynamicGpuMeshCacheBytes = 0;
            preparedDynamicMeshSelectionRevisions.clear();
            gpuInstancedDynamicMeshIds.clear();
            for (FrameSync& frame : frames) {
                if (frame.imageAvailable != VK_NULL_HANDLE) {
                    vkDestroySemaphore(device, frame.imageAvailable, nullptr);
                }
                if (frame.inFlight != VK_NULL_HANDLE) {
                    vkDestroyFence(device, frame.inFlight, nullptr);
                }
            }

            destroySwapchainResources();
            resourceCatalog.collect(std::numeric_limits<std::uint64_t>::max());
            particleExecutor.destroy();
            skinningExecutor.destroy();
            destroyGpuCullResources();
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
            if(widgetSampler){vkDestroySampler(device,widgetSampler,nullptr);widgetSampler=VK_NULL_HANDLE;}
            if(widgetPipelineLayout){vkDestroyPipelineLayout(device,widgetPipelineLayout,nullptr);widgetPipelineLayout=VK_NULL_HANDLE;}
            if(widgetDescriptorSetLayout){vkDestroyDescriptorSetLayout(device,widgetDescriptorSetLayout,nullptr);widgetDescriptorSetLayout=VK_NULL_HANDLE;}
            if (fxaaPipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(device, fxaaPipelineLayout, nullptr);
                fxaaPipelineLayout = VK_NULL_HANDLE;
            }
            if (fxaaDescriptorSetLayout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(
                    device, fxaaDescriptorSetLayout, nullptr);
                fxaaDescriptorSetLayout = VK_NULL_HANDLE;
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
            for (Buffer& buffer : builtinInstancedVertexBuffers)
                destroyBuffer(buffer);
            for (Buffer& buffer : builtinInstancedIndexBuffers)
                destroyBuffer(buffer);
            if (lightingDescriptorPool != VK_NULL_HANDLE) {
                vkDestroyDescriptorPool(device, lightingDescriptorPool, nullptr);
                lightingDescriptorPool = VK_NULL_HANDLE;
            }
            // Destroy IBL storage views and their descriptor pools before the
            // catalog releases parent images adopted by the IBL textures.
            for (auto& generation : retiredIbl) {
                destroyIblGeneration(*generation);
            }
            retiredIbl.clear();
            if (activeIbl) {
                destroyIblGeneration(*activeIbl);
                activeIbl.reset();
            }
            destroyIblTexture(brdfLookup);
            // Lighting descriptor sets and all IBL storage views are gone.
            // Device idle was established at cleanup entry.
            resourceCatalog.shutdown();
            destroySampledImage(wallNormalMap);
            destroySampledImage(wallAoMap);
            destroySampledImage(cubeAlphaMask);
            for (auto& frameResources : deferredStaging) {
                for (const DeferredStaging& staging : frameResources) {
                    if (staging.buffer != VK_NULL_HANDLE) {
                        vkDestroyBuffer(device, staging.buffer, nullptr);
                    }
                    if (staging.memory != VK_NULL_HANDLE) {
                        vkFreeMemory(device, staging.memory, nullptr);
                    }
                }
                frameResources.clear();
            }
            if (iblBrdfDescriptorPool != VK_NULL_HANDLE) {
                vkDestroyDescriptorPool(
                    device, iblBrdfDescriptorPool, nullptr);
                iblBrdfDescriptorPool = VK_NULL_HANDLE;
                iblBrdfDescriptorSet = VK_NULL_HANDLE;
            }
            if (irradianceComputePipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(device, irradianceComputePipeline, nullptr);
                irradianceComputePipeline = VK_NULL_HANDLE;
            }
            if (prefilterComputePipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(device, prefilterComputePipeline, nullptr);
                prefilterComputePipeline = VK_NULL_HANDLE;
            }
            if (brdfComputePipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(device, brdfComputePipeline, nullptr);
                brdfComputePipeline = VK_NULL_HANDLE;
            }
            if (iblComputePipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(
                    device, iblComputePipelineLayout, nullptr);
                iblComputePipelineLayout = VK_NULL_HANDLE;
            }
            if (iblComputeDescriptorSetLayout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(
                    device, iblComputeDescriptorSetLayout, nullptr);
                iblComputeDescriptorSetLayout = VK_NULL_HANDLE;
            }
            destroyBuffer(iblDummyBuffer);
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
            for (Buffer& buffer : lightingOccluderBuffers) destroyBuffer(buffer);
            for (Buffer& buffer : renderInstanceBuffers) destroyBuffer(buffer);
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
        if (debugMessenger != VK_NULL_HANDLE &&
            destroyDebugMessenger != nullptr) {
            destroyDebugMessenger(instance, debugMessenger, nullptr);
            debugMessenger = VK_NULL_HANDLE;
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
#ifdef REPHOGE_ENABLE_VULKAN_VALIDATION
        std::vector<const char*> enabledLayers;
        std::uint32_t layerCount = 0;
        checkVk(
            vkEnumerateInstanceLayerProperties(&layerCount, nullptr),
            "vkEnumerateInstanceLayerProperties");
        std::vector<VkLayerProperties> availableLayers(layerCount);
        checkVk(
            vkEnumerateInstanceLayerProperties(
                &layerCount, availableLayers.data()),
            "vkEnumerateInstanceLayerProperties");
        const char* validationLayer = "VK_LAYER_KHRONOS_validation";
        const bool validationAvailable = std::any_of(
            availableLayers.begin(),
            availableLayers.end(),
            [validationLayer](const VkLayerProperties& layer) {
                return std::strcmp(layer.layerName, validationLayer) == 0;
            });
        if (!validationAvailable) {
            throw std::runtime_error(
                "Vulkan validation was enabled, but "
                "VK_LAYER_KHRONOS_validation is unavailable");
        }
        if (!debugUtilsEnabled) {
            throw std::runtime_error(
                "Vulkan validation requires VK_EXT_debug_utils");
        }
        enabledLayers.push_back(validationLayer);
#endif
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

        VkDebugUtilsMessengerCreateInfoEXT debugCreateInfo = {};
        debugCreateInfo.sType =
            VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        debugCreateInfo.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        debugCreateInfo.messageType =
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        debugCreateInfo.pfnUserCallback = debugCallback;

        VkInstanceCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        createInfo.pApplicationInfo = &application;
        createInfo.enabledExtensionCount =
            static_cast<std::uint32_t>(enabledExtensions.size());
        createInfo.ppEnabledExtensionNames = enabledExtensions.data();
#ifdef REPHOGE_ENABLE_VULKAN_VALIDATION
        createInfo.enabledLayerCount =
            static_cast<std::uint32_t>(enabledLayers.size());
        createInfo.ppEnabledLayerNames = enabledLayers.data();
#endif
        createInfo.pNext = debugUtilsEnabled ? &debugCreateInfo : nullptr;
        checkVk(vkCreateInstance(&createInfo, nullptr, &instance), "vkCreateInstance");
        if (debugUtilsEnabled) {
            const auto createDebugMessenger =
                reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                    vkGetInstanceProcAddr(
                        instance, "vkCreateDebugUtilsMessengerEXT"));
            destroyDebugMessenger =
                reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                    vkGetInstanceProcAddr(
                        instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (createDebugMessenger != nullptr &&
                destroyDebugMessenger != nullptr) {
                checkVk(
                    createDebugMessenger(
                        instance, &debugCreateInfo, nullptr, &debugMessenger),
                    "vkCreateDebugUtilsMessengerEXT");
            }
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
#ifdef REPHOGE_ENABLE_VULKAN_VALIDATION
        if (debugMessenger == VK_NULL_HANDLE) {
            throw std::runtime_error(
                "Failed to create the Vulkan validation debug messenger");
        }
#endif
    }

    static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
        void*) {
        const char* level =
            (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0
                ? "error"
                : "warning";
        std::cerr << "[Vulkan validation " << level << "] "
                  << (callbackData != nullptr && callbackData->pMessage != nullptr
                          ? callbackData->pMessage
                          : "Unknown validation message")
                  << std::endl;
        return VK_FALSE;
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
                bool dedicatedComputeQueue = false;
                for (const VkQueueFamilyProperties& queue : queueProperties) {
                    dedicatedComputeQueue = dedicatedComputeQueue ||
                        ((queue.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 &&
                         (queue.queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0);
                }
                VkPhysicalDeviceFeatures candidateFeatures{};
                vkGetPhysicalDeviceFeatures(candidate, &candidateFeatures);
                rephoge::render::DeviceCapabilities caps;
                caps.graphicsQueue = true;
                caps.computeQueue =
                    (queueProperties[graphicsFamily].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
                caps.dedicatedComputeQueue = dedicatedComputeQueue;
                caps.discreteGpu = deviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
                caps.storageBuffers = deviceProperties.limits.maxStorageBufferRange >= 4096;
                caps.multiDrawIndirect = candidateFeatures.multiDrawIndirect == VK_TRUE;
                caps.deviceLocalBytes = static_cast<std::uint64_t>(localMemoryBytes);
                caps.maxComputeInvocations = deviceProperties.limits.maxComputeWorkGroupInvocations;
                caps.maxStorageBufferRange = deviceProperties.limits.maxStorageBufferRange;
                caps.maxDrawIndirectCount = deviceProperties.limits.maxDrawIndirectCount;
                caps.maxDescriptorSampledImages = deviceProperties.limits.maxPerStageDescriptorSampledImages;
                caps.logicalCpuCores = std::thread::hardware_concurrency();
                executionPlan = rephoge::render::makeExecutionPlan(caps);
            }
        }
        if (physicalDevice != VK_NULL_HANDLE) {
            std::cout << "[RePhoGE execution] TFF+SEL and geometry preparation use the CPU reference path; GPU compute acceleration "
                      << (executionPlan.computeAvailable ? "available" : "disabled")
                      << ". No quality-reduction preset is applied." << std::endl;
            return;
        }
        throw std::runtime_error(
            "No Vulkan GPU supports swapchains and a depth/stencil attachment");
    }

    void createPerformanceResources() {
        if (timestampValidBits == 0 || timestampPeriodNanoseconds <= 0.0) {
            return;
        }

        const std::size_t postFxPassCount =
            postFxExecutor ? postFxExecutor->passCount() : 0;
        gpuTimestampCount = GPU_TIMESTAMP_BASE_COUNT +
            static_cast<std::uint32_t>(postFxPassCount * 2);
        postFxGpuMilliseconds.assign(postFxPassCount, 0.0);
        VkQueryPoolCreateInfo queryPoolInfo = {};
        queryPoolInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        queryPoolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queryPoolInfo.queryCount = gpuTimestampCount;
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

    bool collectGpuTimings(std::size_t frameIndex) {
        const VkQueryPool queryPool = timestampQueryPools[frameIndex];
        if (queryPool == VK_NULL_HANDLE ||
            !timestampQueriesSubmitted[frameIndex]) {
            return false;
        }

        std::vector<std::uint64_t> timestamps(gpuTimestampCount);
        checkVk(
            vkGetQueryPoolResults(
                device,
                queryPool,
                0,
                gpuTimestampCount,
                timestamps.size() * sizeof(timestamps[0]),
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
        iblGpuMilliseconds = toMilliseconds(timestamps[0], timestamps[1]);
        sceneGpuMilliseconds = toMilliseconds(timestamps[1], timestamps[2]);
        taauGpuMilliseconds = toMilliseconds(timestamps[2], timestamps[3]);
        postGpuMilliseconds = toMilliseconds(timestamps[3], timestamps[4]);
        frameGpuMilliseconds = toMilliseconds(timestamps[0], timestamps[4]);
        for (std::size_t i = 0; i < postFxGpuMilliseconds.size(); ++i) {
            const std::uint32_t firstQuery =
                GPU_TIMESTAMP_BASE_COUNT + static_cast<std::uint32_t>(i * 2);
            postFxGpuMilliseconds[i] =
                toMilliseconds(timestamps[firstQuery], timestamps[firstQuery + 1]);
        }
        timestampQueriesSubmitted[frameIndex] = false;
        return std::isfinite(frameGpuMilliseconds) && frameGpuMilliseconds > 0.0;
    }

    void reportPerformance() {
        const double now = glfwGetTime();
        if (now - lastPerformanceReport < 1.0) return;
        lastPerformanceReport = now;

        std::cout << std::fixed << std::setprecision(3)
                  << "[Perf] anchors="
                  << surfaceLighting.system.surfaceAnchors().size()
                  << " postFX targets="
                  << (postFxExecutor
                          ? postFxExecutor->logicalTargetCount()
                          : 0)
                  << "/"
                  << (postFxExecutor
                          ? postFxExecutor->physicalTargetCount()
                          : 0)
                  << " TFFSEL CPU=" << tffselCpuMilliseconds
                  << " ms host-upload CPU=" << uploadCpuMilliseconds
                  << " ms prep CPU=" << framePreparationMilliseconds
                  << " ms";
        if (timestampQueryPools[0] != VK_NULL_HANDLE) {
            std::cout << " IBL GPU=" << iblGpuMilliseconds
                      << " ms scene GPU=" << sceneGpuMilliseconds
                      << " ms TAAU GPU=" << taauGpuMilliseconds
                      << " ms post GPU=" << postGpuMilliseconds << " ms";
            for (std::size_t i = 0;
                 i < postFxGpuMilliseconds.size() && postFxExecutor &&
                 i < postFxExecutor->passCount();
                 ++i) {
                std::cout << " " << postFxExecutor->passName(i)
                          << " GPU=" << postFxGpuMilliseconds[i] << " ms";
            }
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

        VkPhysicalDeviceFeatures availableFeatures = {};
        vkGetPhysicalDeviceFeatures(physicalDevice, &availableFeatures);
        VkPhysicalDeviceFeatures features = {};
        features.shaderStorageImageExtendedFormats =
            availableFeatures.shaderStorageImageExtendedFormats;
        features.independentBlend = availableFeatures.independentBlend;
        features.multiDrawIndirect = availableFeatures.multiDrawIndirect;
        multiDrawIndirectEnabled = features.multiDrawIndirect == VK_TRUE;
        iblExtendedStorageFormatsEnabled =
            features.shaderStorageImageExtendedFormats == VK_TRUE;
        independentBlendEnabled = features.independentBlend == VK_TRUE;
        if (!independentBlendEnabled) {
            std::cerr << "[Vulkan] independentBlend is unavailable; using the "
                         "single-state MRT fallback. Motion-vector blending may "
                         "be less accurate on this device."
                      << std::endl;
        }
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

    Buffer createIblStorageBuffer(
        const float* values,
        std::size_t valueCount) {
        Buffer buffer;
        buffer.size = static_cast<VkDeviceSize>(
            std::max<std::size_t>(valueCount, 1) * sizeof(float));
        VkBufferCreateInfo bufferInfo = {};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = buffer.size;
        bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateBuffer(device, &bufferInfo, nullptr, &buffer.handle),
            "vkCreateBuffer(IBL source)");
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
            vkAllocateMemory(
                device, &allocation, nullptr, &buffer.memory),
            "vkAllocateMemory(IBL source)");
        checkVk(
            vkBindBufferMemory(
                device, buffer.handle, buffer.memory, 0),
            "vkBindBufferMemory(IBL source)");
        void* mapped = nullptr;
        checkVk(
            vkMapMemory(device, buffer.memory, 0, buffer.size, 0, &mapped),
            "vkMapMemory(IBL source)");
        std::memset(mapped, 0, static_cast<std::size_t>(buffer.size));
        if (values && valueCount > 0) {
            std::memcpy(
                mapped, values, valueCount * sizeof(float));
        }
        vkUnmapMemory(device, buffer.memory);
        return buffer;
    }

    VkPipeline createComputePipeline(const std::string& path) {
        VkShaderModule shader = createShaderModule(path);
        VkPipelineShaderStageCreateInfo stage = {};
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = shader;
        stage.pName = "main";
        VkComputePipelineCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        createInfo.stage = stage;
        createInfo.layout = iblComputePipelineLayout;
        VkPipeline pipeline = VK_NULL_HANDLE;
        try {
            checkVk(
                vkCreateComputePipelines(
                    device, VK_NULL_HANDLE, 1, &createInfo, nullptr, &pipeline),
                "vkCreateComputePipelines(IBL)");
        } catch (...) {
            vkDestroyShaderModule(device, shader, nullptr);
            throw;
        }
        vkDestroyShaderModule(device, shader, nullptr);
        return pipeline;
    }

    void createIblComputeResources() {
        std::uint32_t queueCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(
            physicalDevice, &queueCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(queueCount);
        vkGetPhysicalDeviceQueueFamilyProperties(
            physicalDevice, &queueCount, families.data());
        const bool graphicsQueueSupportsCompute =
            graphicsFamily < families.size() &&
            (families[graphicsFamily].queueFlags &
             VK_QUEUE_COMPUTE_BIT) != 0;

        VkFormatProperties cubeProperties = {};
        VkFormatProperties lutProperties = {};
        vkGetPhysicalDeviceFormatProperties(
            physicalDevice, VK_FORMAT_R16G16B16A16_SFLOAT,
            &cubeProperties);
        vkGetPhysicalDeviceFormatProperties(
            physicalDevice, VK_FORMAT_R8G8_UNORM, &lutProperties);
        const VkFormatFeatureFlags cubeRequired =
            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        const VkFormatFeatureFlags lutRequired =
            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        iblComputeSupported = graphicsQueueSupportsCompute &&
            iblExtendedStorageFormatsEnabled &&
            (cubeProperties.optimalTilingFeatures & cubeRequired) ==
                cubeRequired &&
            (lutProperties.optimalTilingFeatures & lutRequired) ==
                lutRequired;
        if (!iblComputeSupported) return;

        std::array<VkDescriptorSetLayoutBinding, 2> bindings = {};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo layoutInfo = {};
        layoutInfo.sType =
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount =
            static_cast<std::uint32_t>(bindings.size());
        layoutInfo.pBindings = bindings.data();
        checkVk(
            vkCreateDescriptorSetLayout(
                device, &layoutInfo, nullptr,
                &iblComputeDescriptorSetLayout),
            "vkCreateDescriptorSetLayout(IBL compute)");

        VkPushConstantRange pushRange = {};
        pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pushRange.offset = 0;
        pushRange.size = sizeof(IblPushConstants);
        VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
        pipelineLayoutInfo.sType =
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &iblComputeDescriptorSetLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &pushRange;
        checkVk(
            vkCreatePipelineLayout(
                device, &pipelineLayoutInfo, nullptr,
                &iblComputePipelineLayout),
            "vkCreatePipelineLayout(IBL compute)");

        iblDummyBuffer = createIblStorageBuffer(nullptr, 1);
        const std::string shaderDir = TFFSEL_SHADER_DIR;
        irradianceComputePipeline =
            createComputePipeline(shaderDir + "/irradiance_cube.comp.spv");
        prefilterComputePipeline =
            createComputePipeline(shaderDir + "/prefilter_env.comp.spv");
        brdfComputePipeline =
            createComputePipeline(shaderDir + "/brdf_lut.comp.spv");
    }

    void createLightingDescriptorSetLayout() {
        std::array<VkDescriptorSetLayoutBinding, 9> bindings = {};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        for (std::uint32_t i = 1; i <= 6; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType =
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        bindings[7].binding = 7;
        bindings[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[7].descriptorCount = 1;
        bindings[7].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        bindings[8].binding = 8;
        bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[8].descriptorCount = 1;
        bindings[8].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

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

        VkDescriptorSetLayoutBinding wb={};
        wb.binding=0; wb.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wb.descriptorCount=1; wb.stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo wli={};
        wli.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        wli.bindingCount=1; wli.pBindings=&wb;
        checkVk(vkCreateDescriptorSetLayout(device,&wli,nullptr,&widgetDescriptorSetLayout),
                "vkCreateDescriptorSetLayout(widget)");
        VkPipelineLayoutCreateInfo wpi={};
        wpi.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        wpi.setLayoutCount=1; wpi.pSetLayouts=&widgetDescriptorSetLayout;
        checkVk(vkCreatePipelineLayout(device,&wpi,nullptr,&widgetPipelineLayout),
                "vkCreatePipelineLayout(widget)");
        VkSamplerCreateInfo wsi={};
        wsi.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        wsi.magFilter=VK_FILTER_LINEAR; wsi.minFilter=VK_FILTER_LINEAR;
        wsi.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
        wsi.addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        wsi.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        wsi.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        wsi.maxAnisotropy=1.0f; wsi.maxLod=0.0f;
        checkVk(vkCreateSampler(device,&wsi,nullptr,&widgetSampler),
                "vkCreateSampler(widget)");
    }

    void createWidgetSurfaceResources() {
        widgetExtent={std::min(extent.width,1920u),std::min(extent.height,1080u)};
        if(!widgetExtent.width||!widgetExtent.height)return;
        VkDescriptorPoolSize ps={VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT)};
        VkDescriptorPoolCreateInfo pi={};
        pi.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pi.maxSets=static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT);
        pi.poolSizeCount=1;pi.pPoolSizes=&ps;
        checkVk(vkCreateDescriptorPool(device,&pi,nullptr,&widgetDescriptorPool),
                "vkCreateDescriptorPool(widget)");
        std::array<VkDescriptorSetLayout,MAX_FRAMES_IN_FLIGHT> layouts={};
        layouts.fill(widgetDescriptorSetLayout);
        VkDescriptorSetAllocateInfo ai={};
        ai.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool=widgetDescriptorPool;
        ai.descriptorSetCount=static_cast<std::uint32_t>(layouts.size());
        ai.pSetLayouts=layouts.data();
        checkVk(vkAllocateDescriptorSets(device,&ai,widgetDescriptorSets.data()),
                "vkAllocateDescriptorSets(widget)");
        const VkDeviceSize bytes=static_cast<VkDeviceSize>(widgetExtent.width)*widgetExtent.height*4u;
        for(std::size_t n=0;n<widgetTextures.size();++n){
            WidgetTexture& t=widgetTextures[n];
            VkImageCreateInfo ii={};
            ii.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;ii.imageType=VK_IMAGE_TYPE_2D;
            ii.extent={widgetExtent.width,widgetExtent.height,1};ii.mipLevels=1;ii.arrayLayers=1;
            ii.format=VK_FORMAT_R8G8B8A8_UNORM;ii.tiling=VK_IMAGE_TILING_OPTIMAL;
            ii.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
            ii.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
            ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
            checkVk(vkCreateImage(device,&ii,nullptr,&t.image),"vkCreateImage(widget)");
            VkMemoryRequirements mr={};vkGetImageMemoryRequirements(device,t.image,&mr);
            VkMemoryAllocateInfo ma={};ma.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            ma.allocationSize=mr.size;
            ma.memoryTypeIndex=findMemoryType(mr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            checkVk(vkAllocateMemory(device,&ma,nullptr,&t.imageMemory),"vkAllocateMemory(widget)");
            checkVk(vkBindImageMemory(device,t.image,t.imageMemory,0),"vkBindImageMemory(widget)");
            VkImageViewCreateInfo vi={};vi.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            vi.image=t.image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=VK_FORMAT_R8G8B8A8_UNORM;
            vi.subresourceRange.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
            vi.subresourceRange.levelCount=1;vi.subresourceRange.layerCount=1;
            checkVk(vkCreateImageView(device,&vi,nullptr,&t.view),"vkCreateImageView(widget)");
            VkBufferCreateInfo bi={};bi.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
            checkVk(vkCreateBuffer(device,&bi,nullptr,&t.staging),"vkCreateBuffer(widget staging)");
            vkGetBufferMemoryRequirements(device,t.staging,&mr);
            VkMemoryAllocateInfo ba={};ba.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            ba.allocationSize=mr.size;
            ba.memoryTypeIndex=findMemoryType(mr.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            checkVk(vkAllocateMemory(device,&ba,nullptr,&t.stagingMemory),"vkAllocateMemory(widget staging)");
            checkVk(vkBindBufferMemory(device,t.staging,t.stagingMemory,0),"vkBindBufferMemory(widget staging)");
            t.stagingSize=bytes;
            VkDescriptorImageInfo di={widgetSampler,t.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet dw={};dw.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            dw.dstSet=widgetDescriptorSets[n];dw.dstBinding=0;dw.descriptorCount=1;
            dw.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;dw.pImageInfo=&di;
            vkUpdateDescriptorSets(device,1,&dw,0,nullptr);
        }
    }

    void destroyWidgetSurfaceResources() noexcept {
        if(device==VK_NULL_HANDLE)return;
        for(auto& t:widgetTextures){
            if(t.staging)vkDestroyBuffer(device,t.staging,nullptr);
            if(t.stagingMemory)vkFreeMemory(device,t.stagingMemory,nullptr);
            if(t.view)vkDestroyImageView(device,t.view,nullptr);
            if(t.image)vkDestroyImage(device,t.image,nullptr);
            if(t.imageMemory)vkFreeMemory(device,t.imageMemory,nullptr);
            t={};
        }
        if(widgetDescriptorPool){vkDestroyDescriptorPool(device,widgetDescriptorPool,nullptr);widgetDescriptorPool=VK_NULL_HANDLE;}
        widgetDescriptorSets.fill(VK_NULL_HANDLE);widgetExtent={};
    }

    void uploadWidgetSurface(VkCommandBuffer cmd) {
        auto& t=widgetTextures[currentFrame];
        if(!pendingWidgetRevision||pendingWidgetRevision<=t.uploadedRevision||
           pendingWidgetPixels.empty()||pendingWidgetWidth!=widgetExtent.width||
           pendingWidgetHeight!=widgetExtent.height||!t.staging)return;
        const VkDeviceSize bytes=static_cast<VkDeviceSize>(pendingWidgetWidth)*pendingWidgetHeight*4u;
        if(bytes!=t.stagingSize||pendingWidgetPixels.size()!=static_cast<std::size_t>(bytes))return;
        void* mapped=nullptr;
        checkVk(vkMapMemory(device,t.stagingMemory,0,bytes,0,&mapped),"vkMapMemory(widget staging)");
        std::memcpy(mapped,pendingWidgetPixels.data(),static_cast<std::size_t>(bytes));
        vkUnmapMemory(device,t.stagingMemory);
        VkBufferMemoryBarrier hb={};hb.sType=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        hb.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;hb.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        hb.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;hb.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        hb.buffer=t.staging;hb.size=bytes;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
            0,0,nullptr,1,&hb,0,nullptr);
        VkImageMemoryBarrier toTransfer={};toTransfer.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.srcAccessMask=t.initialized?VK_ACCESS_SHADER_READ_BIT:0;
        toTransfer.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout=t.initialized?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;toTransfer.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image=t.image;toTransfer.subresourceRange.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.levelCount=1;toTransfer.subresourceRange.layerCount=1;
        vkCmdPipelineBarrier(cmd,t.initialized?VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT:VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&toTransfer);
        VkBufferImageCopy copy={};copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount=1;copy.imageExtent={widgetExtent.width,widgetExtent.height,1};
        vkCmdCopyBufferToImage(cmd,t.staging,t.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
        VkImageMemoryBarrier toShader={};toShader.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toShader.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;toShader.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        toShader.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;toShader.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toShader.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;toShader.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        toShader.image=t.image;toShader.subresourceRange=toTransfer.subresourceRange;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0,0,nullptr,0,nullptr,1,&toShader);
        t.initialized=true;t.uploadedRevision=pendingWidgetRevision;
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

    SampledImage createSampledImage(
        const TextureUploadData& texture,
        const std::string& catalogKey = {}) {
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
        VkFenceCreateInfo uploadFenceInfo = {};
        uploadFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence uploadFence = VK_NULL_HANDLE;
        checkVk(
            vkCreateFence(device, &uploadFenceInfo, nullptr, &uploadFence),
            "vkCreateFence(material texture)");
        const VkResult submitResult =
            vkQueueSubmit(graphicsQueue, 1, &submit, uploadFence);
        if (submitResult != VK_SUCCESS) {
            vkDestroyFence(device, uploadFence, nullptr);
            checkVk(submitResult, "vkQueueSubmit(material texture)");
        }
        const VkResult uploadWaitResult = vkWaitForFences(
            device, 1, &uploadFence, VK_TRUE, UINT64_MAX);
        vkDestroyFence(device, uploadFence, nullptr);
        checkVk(uploadWaitResult, "vkWaitForFences(material texture)");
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

        // Upload and transition are complete before ownership is transferred.
        // On budget/catalog failure the renderer keeps the legacy local owner.
        if (!catalogKey.empty()) {
            image.catalogResource = resourceCatalog.adoptImage(
                catalogKey,
                image.image,
                image.view,
                image.memory,
                static_cast<std::uint64_t>(imageRequirements.size));
        }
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

    std::unique_ptr<IblGeneration> createEmptyIblGeneration() {
        auto generation = std::make_unique<IblGeneration>();
        generation->gpuCompute = iblComputeSupported;
        const std::string resourcePrefix =
            "ibl/" + std::to_string(nextIblResourceGeneration++);
        generation->irradiance = createIblTextureImage(
            IRRADIANCE_MAP_SIZE, IRRADIANCE_MAP_SIZE, 1, 6,
            VK_FORMAT_R16G16B16A16_SFLOAT, true, iblComputeSupported,
            resourcePrefix + "/irradiance");
        generation->prefiltered = createIblTextureImage(
            ENVIRONMENT_MAP_SIZE, ENVIRONMENT_MAP_SIZE,
            PREFILTER_MIP_LEVELS, 6,
            VK_FORMAT_R16G16B16A16_SFLOAT, true, iblComputeSupported,
            resourcePrefix + "/prefiltered");
        return generation;
    }

    std::unique_ptr<IblGeneration> createIblGeneration(
        const lighting::SkyLight* sky,
        std::uint64_t revision) {
        const auto* dome = dynamic_cast<const lighting::SkyDomeLight*>(sky);
        const auto* cube =
            dynamic_cast<const lighting::CubemapSkyLight*>(sky);
        bool computeSkySupported = !sky || dome || cube;
        if (cube && cube->faceSize() > 0) {
            const std::uint64_t sourceBytes =
                std::uint64_t(cube->faceSize()) * cube->faceSize() *
                6u * 3u * sizeof(float);
            VkPhysicalDeviceProperties properties = {};
            vkGetPhysicalDeviceProperties(physicalDevice, &properties);
            computeSkySupported = computeSkySupported &&
                sourceBytes <= properties.limits.maxStorageBufferRange;
        }

        auto generation = std::make_unique<IblGeneration>();
        generation->revision = revision;
        generation->gpuCompute = iblComputeSupported && computeSkySupported;
        const std::string resourcePrefix =
            "ibl/" + std::to_string(nextIblResourceGeneration++);
        if (!generation->gpuCompute) {
            const lighting::SkyLight* previousBakeSky = gBakeSky;
            struct BakeSkyRestore {
                const lighting::SkyLight* previous;
                ~BakeSkyRestore() { gBakeSky = previous; }
            } restore{previousBakeSky};
            gBakeSky = sky;
            generation->irradiance = createIblTextureFromCpu(
                makeIrradianceCube_CPUFallback(),
                resourcePrefix + "/irradiance");
            generation->prefiltered = createIblTextureFromCpu(
                makePrefilteredCube_CPUFallback(),
                resourcePrefix + "/prefiltered");
            return generation;
        }

        generation->irradiance = createIblTextureImage(
            IRRADIANCE_MAP_SIZE, IRRADIANCE_MAP_SIZE, 1, 6,
            VK_FORMAT_R16G16B16A16_SFLOAT, true, true,
            resourcePrefix + "/irradiance");
        generation->prefiltered = createIblTextureImage(
            ENVIRONMENT_MAP_SIZE, ENVIRONMENT_MAP_SIZE,
            PREFILTER_MIP_LEVELS, 6,
            VK_FORMAT_R16G16B16A16_SFLOAT, true, true,
            resourcePrefix + "/prefiltered");
        generation->irradiance.computePending = true;
        generation->prefiltered.computePending = true;
        generation->constants.meta[1] = cube ? 2.0f : dome ? 1.0f : 0.0f;
        generation->constants.meta[3] =
            cube ? static_cast<float>(cube->faceSize()) : 0.0f;

        std::vector<float> sourcePixels;
        if (cube && cube->faceSize() > 0) {
            const std::size_t faceValueCount =
                static_cast<std::size_t>(cube->faceSize()) *
                cube->faceSize() * 3;
            sourcePixels.assign(faceValueCount * 6, 0.0f);
            const auto& faces = cube->faces();
            for (std::size_t face = 0; face < faces.size(); ++face) {
                const std::size_t copyCount = std::min(
                    faceValueCount, faces[face].size());
                std::copy_n(
                    faces[face].begin(), copyCount,
                    sourcePixels.begin() + face * faceValueCount);
            }
            const Quat& rotation = cube->rotation;
            generation->constants.sunDirectionDisc[0] =
                static_cast<float>(rotation.w);
            generation->constants.sunDirectionDisc[1] =
                static_cast<float>(rotation.x);
            generation->constants.sunDirectionDisc[2] =
                static_cast<float>(rotation.y);
            generation->constants.sunDirectionDisc[3] =
                static_cast<float>(rotation.z);
            generation->constants.misc[0] =
                static_cast<float>(cube->intensity);
        } else if (dome) {
            generation->constants.sunDirectionDisc[0] =
                static_cast<float>(dome->sunDirection.x);
            generation->constants.sunDirectionDisc[1] =
                static_cast<float>(dome->sunDirection.y);
            generation->constants.sunDirectionDisc[2] =
                static_cast<float>(dome->sunDirection.z);
            generation->constants.sunDirectionDisc[3] =
                static_cast<float>(dome->sunDiscIntensity);
            generation->constants.sunColorAngular[0] =
                static_cast<float>(dome->sunColor.x);
            generation->constants.sunColorAngular[1] =
                static_cast<float>(dome->sunColor.y);
            generation->constants.sunColorAngular[2] =
                static_cast<float>(dome->sunColor.z);
            generation->constants.sunColorAngular[3] =
                static_cast<float>(dome->sunAngularDiameterDeg);
            generation->constants.zenithShow[0] =
                static_cast<float>(dome->zenithColor.x);
            generation->constants.zenithShow[1] =
                static_cast<float>(dome->zenithColor.y);
            generation->constants.zenithShow[2] =
                static_cast<float>(dome->zenithColor.z);
            generation->constants.zenithShow[3] =
                dome->showSunDisc ? 1.0f : 0.0f;
            generation->constants.horizonSharpness[0] =
                static_cast<float>(dome->horizonColor.x);
            generation->constants.horizonSharpness[1] =
                static_cast<float>(dome->horizonColor.y);
            generation->constants.horizonSharpness[2] =
                static_cast<float>(dome->horizonColor.z);
            generation->constants.horizonSharpness[3] =
                static_cast<float>(dome->horizonSharpness);
            generation->constants.groundMie[0] =
                static_cast<float>(dome->groundColor.x);
            generation->constants.groundMie[1] =
                static_cast<float>(dome->groundColor.y);
            generation->constants.groundMie[2] =
                static_cast<float>(dome->groundColor.z);
            generation->constants.groundMie[3] =
                static_cast<float>(dome->mieStrength);
            generation->constants.misc[0] =
                static_cast<float>(dome->intensity);
            generation->constants.misc[1] =
                dome->autoFromSun ? 1.0f : 0.0f;
        }
        generation->skyPixels = createIblStorageBuffer(
            sourcePixels.empty() ? nullptr : sourcePixels.data(),
            sourcePixels.size());

        const std::uint32_t setCount =
            1u + static_cast<std::uint32_t>(PREFILTER_MIP_LEVELS);
        VkDescriptorPoolSize poolSizes[2] = {};
        poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        poolSizes[0].descriptorCount = setCount;
        poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSizes[1].descriptorCount = setCount;
        VkDescriptorPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = setCount;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = poolSizes;
        checkVk(
            vkCreateDescriptorPool(
                device, &poolInfo, nullptr,
                &generation->computeDescriptorPool),
            "vkCreateDescriptorPool(IBL generation)");
        std::vector<VkDescriptorSetLayout> layouts(
            setCount, iblComputeDescriptorSetLayout);
        VkDescriptorSetAllocateInfo setAllocation = {};
        setAllocation.sType =
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        setAllocation.descriptorPool = generation->computeDescriptorPool;
        setAllocation.descriptorSetCount = setCount;
        setAllocation.pSetLayouts = layouts.data();
        generation->computeDescriptorSets.resize(setCount);
        checkVk(
            vkAllocateDescriptorSets(
                device, &setAllocation,
                generation->computeDescriptorSets.data()),
            "vkAllocateDescriptorSets(IBL generation)");

        VkDescriptorBufferInfo sourceInfo = {};
        sourceInfo.buffer = generation->skyPixels.handle;
        sourceInfo.offset = 0;
        sourceInfo.range = generation->skyPixels.size;
        for (std::uint32_t setIndex = 0; setIndex < setCount; ++setIndex) {
            const VkImageView storageView = setIndex == 0
                ? generation->irradiance.storageViews[0]
                : generation->prefiltered.storageViews[setIndex - 1];
            VkDescriptorImageInfo imageInfo = {};
            imageInfo.imageView = storageView;
            imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            VkWriteDescriptorSet writes[2] = {};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet =
                generation->computeDescriptorSets[setIndex];
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[0].pImageInfo = &imageInfo;
            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet =
                generation->computeDescriptorSets[setIndex];
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[1].pBufferInfo = &sourceInfo;
            vkUpdateDescriptorSets(
                device, 2, writes, 0, nullptr);
        }
        return generation;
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
        wallNormalMap = createSampledImage(normal, "material/wall-normal");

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
        wallAoMap = createSampledImage(ao, "material/wall-ao");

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
        cubeAlphaMask = createSampledImage(mask, "material/cube-alpha-mask");

        activeIbl = createEmptyIblGeneration();
        if (iblComputeSupported) {
            brdfLookup = createIblTextureImage(
                BRDF_LUT_SIZE, BRDF_LUT_SIZE, 1, 1,
                VK_FORMAT_R8G8_UNORM, false, true,
                "ibl/brdf-lut");
            brdfComputePending = true;
            VkDescriptorPoolSize poolSizes[2] = {};
            poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            poolSizes[0].descriptorCount = 1;
            poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            poolSizes[1].descriptorCount = 1;
            VkDescriptorPoolCreateInfo poolInfo = {};
            poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            poolInfo.maxSets = 1;
            poolInfo.poolSizeCount = 2;
            poolInfo.pPoolSizes = poolSizes;
            checkVk(
                vkCreateDescriptorPool(
                    device, &poolInfo, nullptr, &iblBrdfDescriptorPool),
                "vkCreateDescriptorPool(IBL BRDF)");
            VkDescriptorSetAllocateInfo setAllocation = {};
            setAllocation.sType =
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            setAllocation.descriptorPool = iblBrdfDescriptorPool;
            setAllocation.descriptorSetCount = 1;
            setAllocation.pSetLayouts = &iblComputeDescriptorSetLayout;
            checkVk(
                vkAllocateDescriptorSets(
                    device, &setAllocation, &iblBrdfDescriptorSet),
                "vkAllocateDescriptorSets(IBL BRDF)");
            VkDescriptorImageInfo imageInfo = {};
            imageInfo.imageView = brdfLookup.storageViews[0];
            imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            VkDescriptorBufferInfo bufferInfo = {};
            bufferInfo.buffer = iblDummyBuffer.handle;
            bufferInfo.range = iblDummyBuffer.size;
            VkWriteDescriptorSet writes[2] = {};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = iblBrdfDescriptorSet;
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[0].pImageInfo = &imageInfo;
            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet = iblBrdfDescriptorSet;
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[1].pBufferInfo = &bufferInfo;
            vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        } else {
            brdfLookup.sampled = createSampledImage(
                makeBrdfLut_CPUFallback());
        }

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
        if (image.catalogResource) {
            // VulkanResourceCatalog owns the image/view/allocation and has
            // already waited for device idle during renderer shutdown.
            image = {};
            return;
        }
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

    IblTexture createIblTextureImage(
        std::uint32_t width,
        std::uint32_t height,
        std::uint32_t mipLevels,
        std::uint32_t layers,
        VkFormat format,
        bool cube,
        bool storage,
        const std::string& catalogKey = {}) {
        IblTexture result;
        VkImageCreateInfo imageInfo = {};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent = {width, height, 1};
        imageInfo.mipLevels = mipLevels;
        imageInfo.arrayLayers = layers;
        imageInfo.format = format;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT |
            (storage
                ? VK_IMAGE_USAGE_STORAGE_BIT
                : VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateImage(
                device, &imageInfo, nullptr, &result.sampled.image),
            "vkCreateImage(IBL)");
        VkMemoryRequirements requirements = {};
        vkGetImageMemoryRequirements(
            device, result.sampled.image, &requirements);
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(
            vkAllocateMemory(
                device, &allocation, nullptr, &result.sampled.memory),
            "vkAllocateMemory(IBL)");
        checkVk(
            vkBindImageMemory(
                device, result.sampled.image, result.sampled.memory, 0),
            "vkBindImageMemory(IBL)");

        VkImageViewCreateInfo viewInfo = {};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = result.sampled.image;
        viewInfo.viewType = cube
            ? VK_IMAGE_VIEW_TYPE_CUBE
            : VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = mipLevels;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = layers;
        checkVk(
            vkCreateImageView(
                device, &viewInfo, nullptr, &result.sampled.view),
            "vkCreateImageView(IBL sampled)");

        if (storage) {
            result.storageViews.reserve(mipLevels);
            for (std::uint32_t mip = 0; mip < mipLevels; ++mip) {
                VkImageViewCreateInfo storageViewInfo = {};
                storageViewInfo.sType =
                    VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                storageViewInfo.image = result.sampled.image;
                storageViewInfo.viewType = cube
                    ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                    : VK_IMAGE_VIEW_TYPE_2D;
                storageViewInfo.format = format;
                storageViewInfo.subresourceRange.aspectMask =
                    VK_IMAGE_ASPECT_COLOR_BIT;
                storageViewInfo.subresourceRange.baseMipLevel = mip;
                storageViewInfo.subresourceRange.levelCount = 1;
                storageViewInfo.subresourceRange.baseArrayLayer = 0;
                storageViewInfo.subresourceRange.layerCount = layers;
                VkImageView storageView = VK_NULL_HANDLE;
                checkVk(
                    vkCreateImageView(
                        device, &storageViewInfo, nullptr, &storageView),
                    "vkCreateImageView(IBL storage)");
                result.storageViews.push_back(storageView);
            }
        }
        if (!catalogKey.empty()) {
            result.sampled.catalogResource = resourceCatalog.adoptImage(
                catalogKey,
                result.sampled.image,
                result.sampled.view,
                result.sampled.memory,
                static_cast<std::uint64_t>(requirements.size));
        }
        return result;
    }

    IblTexture createIblTextureFromCpu(
        const TextureUploadData& texture,
        const std::string& catalogKey) {
        IblTexture result = createIblTextureImage(
            texture.width, texture.height, texture.mipLevels,
            texture.layers, texture.format, texture.cube, false, catalogKey);
        VkBufferCreateInfo stagingInfo = {};
        stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = static_cast<VkDeviceSize>(texture.pixels.size());
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateBuffer(
                device, &stagingInfo, nullptr, &result.stagingBuffer),
            "vkCreateBuffer(IBL staging)");
        VkMemoryRequirements requirements = {};
        vkGetBufferMemoryRequirements(
            device, result.stagingBuffer, &requirements);
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        checkVk(
            vkAllocateMemory(
                device, &allocation, nullptr, &result.stagingMemory),
            "vkAllocateMemory(IBL staging)");
        checkVk(
            vkBindBufferMemory(
                device, result.stagingBuffer, result.stagingMemory, 0),
            "vkBindBufferMemory(IBL staging)");
        void* mapped = nullptr;
        checkVk(
            vkMapMemory(
                device, result.stagingMemory, 0,
                static_cast<VkDeviceSize>(texture.pixels.size()),
                0, &mapped),
            "vkMapMemory(IBL staging)");
        std::memcpy(mapped, texture.pixels.data(), texture.pixels.size());
        vkUnmapMemory(device, result.stagingMemory);
        result.uploadRegions = texture.regions;
        result.uploadPending = true;
        return result;
    }

    void destroyIblTexture(IblTexture& texture) {
        for (VkImageView& view : texture.storageViews) {
            if (view != VK_NULL_HANDLE) {
                vkDestroyImageView(device, view, nullptr);
                view = VK_NULL_HANDLE;
            }
        }
        texture.storageViews.clear();
        if (texture.sampled.catalogResource) {
            // The caller only destroys a generation after all frame descriptor
            // sets have been rebound and their fences completed. Storage views
            // are gone before the catalog destroys their parent VkImage.
            resourceCatalog.retireResource(
                texture.sampled.catalogResource, completedGpuSerial);
            resourceCatalog.collect(completedGpuSerial);
            texture.sampled = {};
        } else {
            destroySampledImage(texture.sampled);
        }
        if (texture.stagingBuffer != VK_NULL_HANDLE) {
            vkDestroyBuffer(device, texture.stagingBuffer, nullptr);
            texture.stagingBuffer = VK_NULL_HANDLE;
        }
        if (texture.stagingMemory != VK_NULL_HANDLE) {
            vkFreeMemory(device, texture.stagingMemory, nullptr);
            texture.stagingMemory = VK_NULL_HANDLE;
        }
        texture.uploadRegions.clear();
        texture.uploadPending = false;
        texture.computePending = false;
    }

    void destroyIblGeneration(IblGeneration& generation) {
        if (generation.computeDescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(
                device, generation.computeDescriptorPool, nullptr);
            generation.computeDescriptorPool = VK_NULL_HANDLE;
        }
        destroyIblTexture(generation.irradiance);
        destroyIblTexture(generation.prefiltered);
        destroyBuffer(generation.skyPixels);
    }

    void recordIblUpload(
        VkCommandBuffer commandBuffer,
        IblTexture& texture) {
        VkImageMemoryBarrier toTransfer = {};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.srcAccessMask = 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = texture.sampled.image;
        toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.baseMipLevel = 0;
        toTransfer.subresourceRange.levelCount =
            static_cast<std::uint32_t>(texture.uploadRegions.empty() ? 1 :
                texture.storageViews.size());
        if (texture.uploadRegions.size() > 0) {
            std::uint32_t maxMip = 0;
            std::uint32_t maxLayer = 0;
            for (const VkBufferImageCopy& region : texture.uploadRegions) {
                maxMip = std::max(
                    maxMip, region.imageSubresource.mipLevel);
                maxLayer = std::max(
                    maxLayer,
                    region.imageSubresource.baseArrayLayer +
                        region.imageSubresource.layerCount - 1);
            }
            toTransfer.subresourceRange.levelCount = maxMip + 1;
            toTransfer.subresourceRange.baseArrayLayer = 0;
            toTransfer.subresourceRange.layerCount = maxLayer + 1;
        } else {
            toTransfer.subresourceRange.baseArrayLayer = 0;
            toTransfer.subresourceRange.layerCount = 1;
        }
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toTransfer);
        vkCmdCopyBufferToImage(
            commandBuffer,
            texture.stagingBuffer,
            texture.sampled.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            static_cast<std::uint32_t>(texture.uploadRegions.size()),
            texture.uploadRegions.data());
        VkImageMemoryBarrier toShader = toTransfer;
        toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toShader);

        deferredStaging[currentFrame].push_back(
            {texture.stagingBuffer, texture.stagingMemory});
        texture.stagingBuffer = VK_NULL_HANDLE;
        texture.stagingMemory = VK_NULL_HANDLE;
        texture.uploadPending = false;
    }

    Buffer createVertexBuffer(
        const std::vector<Vertex>& vertices,
        const std::string& catalogKey = {}) {
        if (vertices.empty()) return {};
        if (vertices.size() > std::numeric_limits<std::uint32_t>::max())
            throw std::length_error("Vertex buffer exceeds Vulkan draw limits");

        Buffer buffer;
        buffer.size = static_cast<VkDeviceSize>(
            vertices.size() * sizeof(Vertex));
        buffer.vertexCount = static_cast<std::uint32_t>(vertices.size());

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = buffer.size;
        bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateBuffer(device, &bufferInfo, nullptr, &buffer.handle),
                "vkCreateBuffer(vertex buffer)");

        void* mapped = nullptr;
        try {
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
            buffer.allocationSize = requirements.size;

            VkMemoryAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = findMemoryType(
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            checkVk(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory),
                    "vkAllocateMemory(vertex buffer)");
            checkVk(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0),
                    "vkBindBufferMemory(vertex buffer)");
            checkVk(vkMapMemory(
                        device, buffer.memory, 0, buffer.size, 0, &mapped),
                    "vkMapMemory(vertex buffer)");
            std::memcpy(
                mapped, vertices.data(), static_cast<std::size_t>(buffer.size));
            vkUnmapMemory(device, buffer.memory);
            mapped = nullptr;

            if (!catalogKey.empty()) {
                buffer.catalogResource = resourceCatalog.adoptBuffer(
                    catalogKey, buffer.handle, buffer.memory,
                    static_cast<std::uint64_t>(requirements.size));
            }
        } catch (...) {
            if (mapped != nullptr && buffer.memory != VK_NULL_HANDLE)
                vkUnmapMemory(device, buffer.memory);
            if (buffer.memory != VK_NULL_HANDLE)
                vkFreeMemory(device, buffer.memory, nullptr);
            if (buffer.handle != VK_NULL_HANDLE)
                vkDestroyBuffer(device, buffer.handle, nullptr);
            throw;
        }
        return buffer;
    }

    Buffer createIndexBuffer(
        const std::vector<std::uint32_t>& indices,
        const std::string& catalogKey = {}) {
        if (indices.empty()) return {};
        if (indices.size() > std::numeric_limits<std::uint32_t>::max())
            throw std::length_error("Index buffer exceeds Vulkan draw limits");

        Buffer buffer;
        buffer.size = static_cast<VkDeviceSize>(
            indices.size() * sizeof(std::uint32_t));
        buffer.vertexCount = static_cast<std::uint32_t>(indices.size());

        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = buffer.size;
        info.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateBuffer(device, &info, nullptr, &buffer.handle),
                "vkCreateBuffer(index buffer)");

        void* mapped = nullptr;
        try {
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
            buffer.allocationSize = requirements.size;

            VkMemoryAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = findMemoryType(
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            checkVk(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory),
                    "vkAllocateMemory(index buffer)");
            checkVk(vkBindBufferMemory(
                        device, buffer.handle, buffer.memory, 0),
                    "vkBindBufferMemory(index buffer)");
            checkVk(vkMapMemory(
                        device, buffer.memory, 0, buffer.size, 0, &mapped),
                    "vkMapMemory(index buffer)");
            std::memcpy(
                mapped, indices.data(), static_cast<std::size_t>(buffer.size));
            vkUnmapMemory(device, buffer.memory);
            mapped = nullptr;

            if (!catalogKey.empty()) {
                buffer.catalogResource = resourceCatalog.adoptBuffer(
                    catalogKey, buffer.handle, buffer.memory,
                    static_cast<std::uint64_t>(requirements.size));
            }
        } catch (...) {
            if (mapped != nullptr && buffer.memory != VK_NULL_HANDLE)
                vkUnmapMemory(device, buffer.memory);
            if (buffer.memory != VK_NULL_HANDLE)
                vkFreeMemory(device, buffer.memory, nullptr);
            if (buffer.handle != VK_NULL_HANDLE)
                vkDestroyBuffer(device, buffer.handle, nullptr);
            throw;
        }
        return buffer;
    }

    Buffer createRenderInstanceStorageBuffer(VkDeviceSize size) {
        Buffer buffer;
        buffer.size = std::max<VkDeviceSize>(size, sizeof(VulkanRendererInternal::GpuRenderInstanceData));
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = buffer.size;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateBuffer(device, &info, nullptr, &buffer.handle),
                "vkCreateBuffer(render instances)");
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            checkVk(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory),
                    "vkAllocateMemory(render instances)");
            checkVk(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0),
                    "vkBindBufferMemory(render instances)");
            checkVk(vkMapMemory(device, buffer.memory, 0, buffer.size, 0,
                                &buffer.mapped),
                    "vkMapMemory(render instances)");
        } catch (...) {
            if (buffer.memory != VK_NULL_HANDLE)
                vkFreeMemory(device, buffer.memory, nullptr);
            if (buffer.handle != VK_NULL_HANDLE)
                vkDestroyBuffer(device, buffer.handle, nullptr);
            throw;
        }
        return buffer;
    }

    void uploadRenderInstances(std::size_t frameIndex,
                               const rpge::render::RenderSnapshot& snapshot) {
        gpuInstanceUploadBytes = 0;
        if (frameIndex >= renderInstanceBuffers.size())
            throw std::out_of_range("Invalid render instance frame slot");

        // The current frame fence has been waited in draw(), so its mapped
        // SSBO can be safely updated. Translucent/custom props stay on the
        // existing path; only opaque box/sphere/cylinder/cone instances enter.
        auto& frame = gpuInstanceFrames[frameIndex];
        gpuInstanceBatcher.build(
            snapshot,
            gpuInstancedTransformHistory,
            frame,
            &surfaceLighting.roomIndirectRadiance,
            false,
            0x4Fu,
            &preparedDynamicMeshSelectionRevisions);
        gpuInstanceBatchStats = frame.stats;

        const std::size_t required = frame.instances.size();
        if (required > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("Instanced draw count exceeds 32-bit Vulkan limits");

        const VkDeviceSize requiredBytes =
            static_cast<VkDeviceSize>(required) *
            sizeof(VulkanRendererInternal::GpuRenderInstanceData);
        VkPhysicalDeviceProperties deviceProperties{};
        vkGetPhysicalDeviceProperties(physicalDevice, &deviceProperties);
        if (requiredBytes > deviceProperties.limits.maxStorageBufferRange)
            throw std::runtime_error(
                "Instanced SSBO exceeds maxStorageBufferRange on this device");

        if (required > renderInstanceCapacity[frameIndex]) {
            std::uint32_t capacity = std::max<std::uint32_t>(
                256u, renderInstanceCapacity[frameIndex]);
            while (capacity < required) {
                if (capacity > std::numeric_limits<std::uint32_t>::max() / 2u) {
                    capacity = static_cast<std::uint32_t>(required);
                    break;
                }
                capacity *= 2u;
            }
            const VkDeviceSize capacityBytes =
                static_cast<VkDeviceSize>(capacity) *
                sizeof(VulkanRendererInternal::GpuRenderInstanceData);
            if (capacityBytes > deviceProperties.limits.maxStorageBufferRange)
                capacity = static_cast<std::uint32_t>(required);

            Buffer replacement = createRenderInstanceStorageBuffer(
                static_cast<VkDeviceSize>(capacity) *
                sizeof(VulkanRendererInternal::GpuRenderInstanceData));
            Buffer old = renderInstanceBuffers[frameIndex];
            renderInstanceBuffers[frameIndex] = replacement;
            renderInstanceCapacity[frameIndex] = capacity;
            writeRenderInstanceDescriptor(frameIndex);
            destroyBuffer(old);
            renderInstanceUploadedCount[frameIndex] = 0;
        }

        Buffer& buffer = renderInstanceBuffers[frameIndex];
        if (required != 0 && buffer.mapped == nullptr)
            throw std::runtime_error("Render instance buffer is not persistently mapped");

        // Compare small revision metadata instead of 208 bytes for every
        // stationary instance. Only current dynamic history (64 B) and room
        // indirect radiance (12 B) need a narrow comparison on this fast path.
        const auto* source = frame.instances.data();
        auto* destination =
            static_cast<VulkanRendererInternal::GpuRenderInstanceData*>(buffer.mapped);
        auto& uploadedIds = renderInstanceUploadedStableIds[frameIndex];
        auto& uploadedRevisions = renderInstanceUploadedSourceRevisions[frameIndex];
        uploadedIds.resize(required, 0);
        uploadedRevisions.resize(required, 0);
        for (std::size_t index = 0; index < required; ++index) {
            const bool sameIdentity =
                index < renderInstanceUploadedCount[frameIndex] &&
                uploadedIds[index] == frame.instanceStableIds[index] &&
                uploadedRevisions[index] == frame.instanceRevisions[index];
            if (!sameIdentity) {
                std::memcpy(
                    &destination[index], &source[index],
                    sizeof(VulkanRendererInternal::GpuRenderInstanceData));
                gpuInstanceUploadBytes +=
                    sizeof(VulkanRendererInternal::GpuRenderInstanceData);
            } else {
                if (std::memcmp(
                        destination[index].previousWorldFromLocal,
                        source[index].previousWorldFromLocal,
                        sizeof(destination[index].previousWorldFromLocal)) != 0) {
                    std::memcpy(
                        destination[index].previousWorldFromLocal,
                        source[index].previousWorldFromLocal,
                        sizeof(destination[index].previousWorldFromLocal));
                    gpuInstanceUploadBytes += sizeof(destination[index].previousWorldFromLocal);
                }
                if (std::memcmp(
                        destination[index].indirectRoom,
                        source[index].indirectRoom,
                        sizeof(float) * 3u) != 0) {
                    std::memcpy(
                        destination[index].indirectRoom,
                        source[index].indirectRoom,
                        sizeof(float) * 3u);
                    gpuInstanceUploadBytes += sizeof(float) * 3u;
                }
            }
            uploadedIds[index] = frame.instanceStableIds[index];
            uploadedRevisions[index] = frame.instanceRevisions[index];
        }
        renderInstanceUploadedCount[frameIndex] = required;
    }

    Buffer createLightingOccluderStorageBuffer(VkDeviceSize size) {
        Buffer buffer;
        buffer.size = std::max<VkDeviceSize>(size, sizeof(GpuOccluderData));
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = buffer.size;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateBuffer(device, &info, nullptr, &buffer.handle),
                "vkCreateBuffer(TFFSEL occluders)");

        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            checkVk(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory),
                    "vkAllocateMemory(TFFSEL occluders)");
            buffer.allocationSize = requirements.size;
            checkVk(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0),
                    "vkBindBufferMemory(TFFSEL occluders)");
            checkVk(vkMapMemory(device, buffer.memory, 0, buffer.size, 0,
                                &buffer.mapped),
                    "vkMapMemory(TFFSEL occluders)");
        } catch (...) {
            if (buffer.mapped != nullptr && buffer.memory != VK_NULL_HANDLE)
                vkUnmapMemory(device, buffer.memory);
            if (buffer.memory != VK_NULL_HANDLE)
                vkFreeMemory(device, buffer.memory, nullptr);
            if (buffer.handle != VK_NULL_HANDLE)
                vkDestroyBuffer(device, buffer.handle, nullptr);
            throw;
        }
        return buffer;
    }

    void writeRenderInstanceDescriptor(std::size_t frameIndex) {
        VkDescriptorBufferInfo info{};
        info.buffer = renderInstanceBuffers[frameIndex].handle;
        info.offset = 0;
        info.range = renderInstanceBuffers[frameIndex].size;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = lightingDescriptorSets[frameIndex];
        write.dstBinding = 7;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    void writeLightingOccluderDescriptor(std::size_t frameIndex) {
        VkDescriptorBufferInfo info{};
        info.buffer = lightingOccluderBuffers[frameIndex].handle;
        info.offset = 0;
        info.range = lightingOccluderBuffers[frameIndex].size;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = lightingDescriptorSets[frameIndex];
        write.dstBinding = 8;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    void uploadLightingOccluders(
        const std::vector<LightingOccluder>& occluders,
        std::size_t frameIndex) {
        if (frameIndex >= lightingOccluderBuffers.size())
            throw std::out_of_range("Invalid TFFSEL occluder frame slot");
        if (occluders.size() > maxLightingOccluderCapacity)
            throw std::runtime_error(
                "TFFSEL occluder count exceeds this device's maxStorageBufferRange");

        const std::uint32_t required = static_cast<std::uint32_t>(occluders.size());
        if (required > lightingOccluderCapacity[frameIndex]) {
            std::uint32_t capacity = std::max<std::uint32_t>(
                lightingOccluderCapacity[frameIndex], 1u);
            while (capacity < required) {
                if (capacity > maxLightingOccluderCapacity / 2u) {
                    capacity = maxLightingOccluderCapacity;
                    break;
                }
                capacity *= 2u;
            }
            if (capacity < required)
                throw std::runtime_error(
                    "Unable to grow TFFSEL occluder storage buffer within Vulkan limits");

            Buffer replacement = createLightingOccluderStorageBuffer(
                static_cast<VkDeviceSize>(capacity) * sizeof(GpuOccluderData));
            Buffer old = lightingOccluderBuffers[frameIndex];
            lightingOccluderBuffers[frameIndex] = replacement;
            lightingOccluderCapacity[frameIndex] = capacity;
            writeLightingOccluderDescriptor(frameIndex);
            // draw() waits for this frame slot's fence before CPU-side updates.
            // Other frame slots own distinct buffers and descriptors.
            destroyBuffer(old);
        }

        Buffer& buffer = lightingOccluderBuffers[frameIndex];
        if (!occluders.empty() && buffer.mapped == nullptr)
            throw std::runtime_error("TFFSEL occluder buffer is not persistently mapped");

        const Clock::time_point uploadStart = Clock::now();
        auto* destination = static_cast<GpuOccluderData*>(buffer.mapped);
        for (std::size_t i = 0; i < occluders.size(); ++i) {
            const LightingOccluder& source = occluders[i];
            GpuOccluderData& target = destination[i];
            target.minimum[0] = static_cast<float>(source.minimum.x);
            target.minimum[1] = static_cast<float>(source.minimum.y);
            target.minimum[2] = static_cast<float>(source.minimum.z);
            target.minimum[3] = 0.0f;
            target.maximum[0] = static_cast<float>(source.maximum.x);
            target.maximum[1] = static_cast<float>(source.maximum.y);
            target.maximum[2] = static_cast<float>(source.maximum.z);
            target.maximum[3] = 0.0f;
            target.metadata[0] = source.room;
            target.metadata[1] = 0;
            target.metadata[2] = 0;
            target.metadata[3] = 0;
        }
        uploadedLightingOccluderCount = occluders.size();
        uploadCpuMilliseconds += elapsedMilliseconds(uploadStart);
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

        VkPhysicalDeviceProperties instanceBufferProperties{};
        vkGetPhysicalDeviceProperties(physicalDevice, &instanceBufferProperties);
        const std::uint32_t maxInstanceRecords = static_cast<std::uint32_t>(
            instanceBufferProperties.limits.maxStorageBufferRange /
            sizeof(VulkanRendererInternal::GpuRenderInstanceData));
        if (maxInstanceRecords == 0) {
            throw std::runtime_error(
                "Device maxStorageBufferRange cannot hold one render instance");
        }
        const std::uint32_t initialInstanceCapacity =
            std::min<std::uint32_t>(256u, maxInstanceRecords);
        maxLightingOccluderCapacity = static_cast<std::uint32_t>(
            instanceBufferProperties.limits.maxStorageBufferRange /
            sizeof(GpuOccluderData));
        if (maxLightingOccluderCapacity == 0)
            throw std::runtime_error(
                "Device maxStorageBufferRange cannot hold one TFFSEL occluder");
        const std::uint32_t initialOccluderCapacity =
            std::min<std::uint32_t>(64u, maxLightingOccluderCapacity);
        for (std::size_t i = 0; i < renderInstanceBuffers.size(); ++i) {
            renderInstanceCapacity[i] = initialInstanceCapacity;
            renderInstanceBuffers[i] = createRenderInstanceStorageBuffer(
                static_cast<VkDeviceSize>(renderInstanceCapacity[i]) *
                sizeof(VulkanRendererInternal::GpuRenderInstanceData));
            lightingOccluderCapacity[i] = initialOccluderCapacity;
            lightingOccluderBuffers[i] = createLightingOccluderStorageBuffer(
                static_cast<VkDeviceSize>(initialOccluderCapacity) *
                sizeof(GpuOccluderData));
        }

        std::array<VkDescriptorPoolSize, 3> poolSizes = {};
        poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        poolSizes[0].descriptorCount =
            static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT);
        poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSizes[1].descriptorCount =
            static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT * 6);
        poolSizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSizes[2].descriptorCount =
            static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT * 2);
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
                {environmentMapSampler, activeIbl->irradiance.sampled.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {environmentMapSampler, activeIbl->prefiltered.sampled.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {brdfLutSampler, brdfLookup.sampled.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {surfaceMapSampler, cubeAlphaMask.view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
            };
            VkDescriptorBufferInfo instanceBufferInfo{};
            instanceBufferInfo.buffer = renderInstanceBuffers[i].handle;
            instanceBufferInfo.offset = 0;
            instanceBufferInfo.range = renderInstanceBuffers[i].size;
            VkDescriptorBufferInfo occluderBufferInfo{};
            occluderBufferInfo.buffer = lightingOccluderBuffers[i].handle;
            occluderBufferInfo.offset = 0;
            occluderBufferInfo.range = lightingOccluderBuffers[i].size;
            std::array<VkWriteDescriptorSet, 9> writes = {};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = lightingDescriptorSets[i];
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[0].pBufferInfo = &bufferInfo;
            for (std::size_t binding = 1; binding <= 6; ++binding) {
                VkWriteDescriptorSet& write = writes[binding];
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = lightingDescriptorSets[i];
                write.dstBinding = static_cast<std::uint32_t>(binding);
                write.descriptorCount = 1;
                write.descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &imageInfos[binding - 1];
            }
            writes[7].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[7].dstSet = lightingDescriptorSets[i];
            writes[7].dstBinding = 7;
            writes[7].descriptorCount = 1;
            writes[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[7].pBufferInfo = &instanceBufferInfo;
            writes[8].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[8].dstSet = lightingDescriptorSets[i];
            writes[8].dstBinding = 8;
            writes[8].descriptorCount = 1;
            writes[8].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[8].pBufferInfo = &occluderBufferInfo;
            vkUpdateDescriptorSets(
                device, static_cast<std::uint32_t>(writes.size()),
                writes.data(), 0, nullptr);
            frameIbl[i] = activeIbl.get();
        }
    }

    void updateLightingBuffer(
        const rpge::render::RenderSnapshot& snapshot, std::size_t frameIndex) {
        const std::vector<TFFSELDirectLight>& lights =
            surfaceLighting.currentLights;
        const std::vector<LightingOccluder>& occluders =
            surfaceLighting.context.occluders;
        if (lights.size() > MAX_LIGHTING_LIGHTS) {
            throw std::runtime_error(
                "TFFSEL light count exceeds the fixed Vulkan shader capacity (" +
                std::to_string(lights.size()) + "/" +
                std::to_string(MAX_LIGHTING_LIGHTS) + ")");
        }
        uploadLightingOccluders(occluders, frameIndex);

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
        const rpge::render::RenderEnvironmentSnapshot& environment =
            snapshot.activeEnvironment;
        data.counts[2] = static_cast<std::int32_t>(environment.skyRoomMask);
        for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
            const lighting::FogVolume* fog =
                environment.fogForRoom(static_cast<int>(room));
            const lighting::FogGpuData gpu =
                fog && editorFogEnabled ? fog->toGpu() : lighting::FogGpuData();
            std::memcpy(data.fogParams[room * 3 + 0], gpu.params0, sizeof(float) * 4);
            std::memcpy(data.fogParams[room * 3 + 1], gpu.params1, sizeof(float) * 4);
            std::memcpy(data.fogParams[room * 3 + 2], gpu.albedo, sizeof(float) * 4);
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
    void bindIblGenerationForFrame(std::size_t frameIndex) {
        if (frameIbl[frameIndex] == activeIbl.get()) return;
        const VkDescriptorImageInfo imageInfos[2] = {
            {environmentMapSampler,
             activeIbl->irradiance.sampled.view,
             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {environmentMapSampler,
             activeIbl->prefiltered.sampled.view,
             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
        };
        VkWriteDescriptorSet writes[2] = {};
        for (std::size_t i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = lightingDescriptorSets[frameIndex];
            writes[i].dstBinding = static_cast<std::uint32_t>(3 + i);
            writes[i].descriptorCount = 1;
            writes[i].descriptorType =
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &imageInfos[i];
        }
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        frameIbl[frameIndex] = activeIbl.get();
    }

    void collectRetiredIbl() {
        auto generation = retiredIbl.begin();
        while (generation != retiredIbl.end()) {
            const bool referenced = std::any_of(
                frameIbl.begin(), frameIbl.end(),
                [&generation](const IblGeneration* frameGeneration) {
                    return frameGeneration == generation->get();
                });
            if (referenced) {
                ++generation;
                continue;
            }
            destroyIblGeneration(**generation);
            generation = retiredIbl.erase(generation);
        }
    }

    void refreshEnvironment(const rpge::render::RenderSnapshot& snapshot) {
        const rpge::render::RenderEnvironmentSnapshot& environment =
            snapshot.openLightingEnvironment;
        const std::uint64_t revision = environment.skyRevision;
        if (!environmentBaked || environmentSkyRevision != revision) {
            const lighting::SkyLight* sky = environment.sky.get();
            std::unique_ptr<IblGeneration> generation =
                createIblGeneration(sky, revision);
            if (activeIbl) {
                activeIbl->retired = true;
                retiredIbl.push_back(std::move(activeIbl));
            }
            activeIbl = std::move(generation);
            environmentBaked = true;
            environmentSkyRevision = revision;
        }
        bindIblGenerationForFrame(currentFrame);
        collectRetiredIbl();
    }

    void recordIblCompute(
        VkCommandBuffer commandBuffer,
        IblGeneration& generation) {
        VkImageMemoryBarrier toCompute[2] = {};
        const IblTexture* textures[2] = {
            &generation.irradiance, &generation.prefiltered
        };
        for (std::size_t i = 0; i < 2; ++i) {
            VkImageMemoryBarrier& barrier = toCompute[i];
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = 0;
            barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = textures[i]->sampled.image;
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barrier.subresourceRange.baseMipLevel = 0;
            barrier.subresourceRange.levelCount = i == 0
                ? 1u
                : static_cast<std::uint32_t>(PREFILTER_MIP_LEVELS);
            barrier.subresourceRange.baseArrayLayer = 0;
            barrier.subresourceRange.layerCount = 6;
        }
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 2, toCompute);

        vkCmdBindPipeline(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_COMPUTE,
            irradianceComputePipeline);
        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_COMPUTE,
            iblComputePipelineLayout,
            0, 1, &generation.computeDescriptorSets[0], 0, nullptr);
        IblPushConstants constants = generation.constants;
        constants.meta[0] = 0.0f;
        constants.meta[2] = static_cast<float>(IRRADIANCE_MAP_SIZE);
        constants.sampleData[2] = 32.0f;
        vkCmdPushConstants(
            commandBuffer,
            iblComputePipelineLayout,
            VK_SHADER_STAGE_COMPUTE_BIT,
            0, sizeof(constants), &constants);
        vkCmdDispatch(
            commandBuffer,
            (IRRADIANCE_MAP_SIZE + 7u) / 8u,
            (IRRADIANCE_MAP_SIZE + 7u) / 8u,
            6);

        vkCmdBindPipeline(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_COMPUTE,
            prefilterComputePipeline);
        for (std::uint32_t mip = 0; mip < PREFILTER_MIP_LEVELS; ++mip) {
            const std::uint32_t size =
                std::max(1u, ENVIRONMENT_MAP_SIZE >> mip);
            constants = generation.constants;
            constants.meta[0] = 1.0f;
            constants.meta[2] = static_cast<float>(size);
            constants.sampleData[0] = static_cast<float>(mip);
            constants.sampleData[1] = static_cast<float>(mip) /
                static_cast<float>(PREFILTER_MIP_LEVELS - 1);
            constants.sampleData[2] = 24.0f;
            const VkDescriptorSet set =
                generation.computeDescriptorSets[mip + 1];
            vkCmdBindDescriptorSets(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_COMPUTE,
                iblComputePipelineLayout,
                0, 1, &set, 0, nullptr);
            vkCmdPushConstants(
                commandBuffer,
                iblComputePipelineLayout,
                VK_SHADER_STAGE_COMPUTE_BIT,
                0, sizeof(constants), &constants);
            vkCmdDispatch(
                commandBuffer, (size + 7u) / 8u,
                (size + 7u) / 8u, 6);
        }

        VkImageMemoryBarrier toFragment[2] = {};
        for (std::size_t i = 0; i < 2; ++i) {
            toFragment[i] = toCompute[i];
            toFragment[i].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            toFragment[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toFragment[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            toFragment[i].newLayout =
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 2, toFragment);
        generation.irradiance.computePending = false;
        generation.prefiltered.computePending = false;
    }

    void recordBrdfCompute(VkCommandBuffer commandBuffer) {
        VkImageMemoryBarrier toCompute = {};
        toCompute.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toCompute.srcAccessMask = 0;
        toCompute.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        toCompute.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toCompute.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        toCompute.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toCompute.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toCompute.image = brdfLookup.sampled.image;
        toCompute.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        toCompute.subresourceRange.levelCount = 1;
        toCompute.subresourceRange.layerCount = 1;
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toCompute);

        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            brdfComputePipeline);
        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_COMPUTE,
            iblComputePipelineLayout,
            0, 1, &iblBrdfDescriptorSet, 0, nullptr);
        IblPushConstants constants = {};
        constants.meta[0] = 2.0f;
        constants.meta[2] = static_cast<float>(BRDF_LUT_SIZE);
        vkCmdPushConstants(
            commandBuffer,
            iblComputePipelineLayout,
            VK_SHADER_STAGE_COMPUTE_BIT,
            0, sizeof(constants), &constants);
        vkCmdDispatch(
            commandBuffer,
            (BRDF_LUT_SIZE + 7u) / 8u,
            (BRDF_LUT_SIZE + 7u) / 8u,
            1);

        VkImageMemoryBarrier toFragment = toCompute;
        toFragment.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        toFragment.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toFragment.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        toFragment.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &toFragment);
        brdfComputePending = false;
    }

    void recordPendingIblWork(VkCommandBuffer commandBuffer) {
        if (brdfComputePending) {
            recordBrdfCompute(commandBuffer);
        } else if (brdfLookup.uploadPending) {
            recordIblUpload(commandBuffer, brdfLookup);
        }

        if (!activeIbl) return;
        if (activeIbl->gpuCompute &&
            activeIbl->irradiance.computePending) {
            recordIblCompute(commandBuffer, *activeIbl);
        } else {
            if (activeIbl->irradiance.uploadPending) {
                recordIblUpload(commandBuffer, activeIbl->irradiance);
            }
            if (activeIbl->prefiltered.uploadPending) {
                recordIblUpload(commandBuffer, activeIbl->prefiltered);
            }
        }
    }

    void releaseDeferredStaging(std::size_t frameIndex) {
        for (const DeferredStaging& staging :
             deferredStaging[frameIndex]) {
            if (staging.buffer != VK_NULL_HANDLE) {
                vkDestroyBuffer(device, staging.buffer, nullptr);
            }
            if (staging.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device, staging.memory, nullptr);
            }
        }
        deferredStaging[frameIndex].clear();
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

    VkExtent2D cameraProjectionExtent() const {
        return renderExtent;
    }

    // Selects the clusters whose projected error fits the pixel threshold and
    // expands them into the room-8 dynamic vertex stream.
    void updateVirtualTerrain(const rpge::render::RenderSnapshot& snapshot) {
        if (static_cast<TestMap>(snapshot.mapId) != TestMap::OpenLighting ||
            terrainMesh.clusters().empty()) {
            terrainVertices.clear();
            terrainCameraPosition = Vec3(1e9, 0.0, 0.0);
            return;
        }
        const Vec3 position(
            snapshot.cameraPosition[0], snapshot.cameraPosition[1], snapshot.cameraPosition[2]);
        const Quat& rotation = snapshot.cameraRotation;
        const VkExtent2D projection = cameraProjectionExtent();
        const double moved = qmath::length(
            qmath::sub(position, terrainCameraPosition));
        const double turned = Quat::angleBetween(rotation, terrainCameraRotation);
        if (!terrainVertices.empty() && moved < 0.05 && turned < 0.008 &&
            terrainExtentWidth == projection.width &&
            terrainExtentHeight == projection.height) {
            return;
        }
        terrainCameraPosition = position;
        terrainCameraRotation = rotation;
        terrainExtentWidth = projection.width;
        terrainExtentHeight = projection.height;

        vgeo::View view;
        view.cameraPosition = {static_cast<float>(position.x),
                               static_cast<float>(position.y),
                               static_cast<float>(position.z)};
        const Mat4 viewProjection = makeViewProjection(
            position, cameraFrameFromRotation(rotation), projection.width, projection.height);
        view.frustum = vgeo::extractFrustumPlanes(viewProjection.values);
        view.focalPixels = 0.5f * static_cast<float>(projection.height) /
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

    Buffer createDynamicVertexBuffer(
        std::size_t capacity,
        const std::string& catalogKey = {}) {
        std::vector<Vertex> initialData(capacity);
        Buffer buffer = createVertexBuffer(initialData, catalogKey);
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

    void createGeometryBuffers(const Scene& scene) {
        portalLayout = scene.portals;
        sceneMesh = scene.map() == TestMap::EditorWorld
            ? MeshData{}
            : buildWorldSceneMesh(
                portalLayout, scene.portalWorld(), scene.lightingWorld());
        initializeSurfaceLighting(sceneMesh, portalLayout, surfaceLighting);
        portalBuffer = createVertexBuffer(
            sceneMesh.portals, "geometry/static/portals");
        mirrorBuffer = createVertexBuffer(
            sceneMesh.mirrors, "geometry/static/mirrors");
        glassBuffer = createVertexBuffer(
            sceneMesh.glass, "geometry/static/glass");

        // One local-space vertex/index pair per built-in primitive is shared by
        // every object and every frame. Object transforms live only in the SSBO.
        MeshBuilder instancedBuilder;
        const std::array<float, 3> white{1.0f, 1.0f, 1.0f};
        for (std::size_t primitive = 0; primitive < builtinInstancedVertexBuffers.size(); ++primitive) {
            std::vector<Vertex> vertices;
            switch (primitive) {
            case 0:
                instancedBuilder.orientedBox(
                    vertices, Vec3(), Vec3(1.0, 1.0, 1.0),
                    Quat::identity(), white);
                break;
            case 1:
                instancedBuilder.sphere(vertices, Vec3(), 0.5, white, 20, 12);
                break;
            case 2:
                instancedBuilder.cylinder(vertices, Vec3(), 0.5, 1.0, white, 20);
                break;
            case 3:
                instancedBuilder.cone(vertices, Vec3(), 0.5, 1.0, white, 20);
                break;
            default:
                break;
            }
            if (vertices.empty()) continue;
            std::vector<std::uint32_t> indices(vertices.size());
            std::iota(indices.begin(), indices.end(), 0u);
            builtinInstancedVertexBuffers[primitive] = createVertexBuffer(
                vertices, "geometry/instanced/primitive/" +
                    std::to_string(primitive) + "/vertices");
            builtinInstancedIndexBuffers[primitive] = createIndexBuffer(
                indices, "geometry/instanced/primitive/" +
                    std::to_string(primitive) + "/indices");
            builtinInstancedIndexCounts[primitive] =
                static_cast<std::uint32_t>(indices.size());
        }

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
                            begin + static_cast<std::ptrdiff_t>(count)),
                        "geometry/static/room/" + std::to_string(room) +
                            "/frame/" + std::to_string(i));
                }
                dynamicBuffers[i][room] = createDynamicVertexBuffer(
                    room == TERRAIN_ROOM
                        ? 4096 + TERRAIN_TRIANGLE_BUDGET * 3 +
                        PHYSICS_SHOWCASE_VERTEX_BUDGET
                        : 4096,
                    "geometry/dynamic/room/" + std::to_string(room) +
                        "/frame/" + std::to_string(i));
                translucentBuffers[i][room] =
                    createDynamicVertexBuffer(
                        4096,
                        "geometry/translucent/room/" +
                            std::to_string(room) + "/frame/" +
                            std::to_string(i));
            }
            overlayBuffers[i] = createDynamicVertexBuffer(
                30000,
                "geometry/overlay/frame/" + std::to_string(i));
        }
    }

    void createGpuCullResources() {
        gpuCullEnabled = false;
        if (!executionPlan.gpuDrivenCullingAvailable ||
            surfaceLighting.renderSections.empty()) return;

        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physicalDevice, &properties);
        if (properties.limits.maxStorageBufferRange < sizeof(GpuCullSection) ||
            properties.limits.maxDrawIndirectCount == 0 ||
            properties.limits.maxComputeWorkGroupSize[0] < 64 ||
            properties.limits.maxComputeWorkGroupInvocations < 64) {
            std::cout << "[GPU culling] Device limits/features unavailable; CPU fallback active.\n";
            return;
        }

        std::vector<GpuCullSection> sections;
        sections.reserve(surfaceLighting.renderSections.size());
        for (const RenderSection& section : surfaceLighting.renderSections) {
            if (section.room < 0 ||
                section.room >= static_cast<int>(MAX_RENDER_ROOMS) ||
                section.vertexCount > std::numeric_limits<std::uint32_t>::max()) {
                return;
            }
            GpuCullSection input{};
            input.minimum[0] = static_cast<float>(section.minimum.x);
            input.minimum[1] = static_cast<float>(section.minimum.y);
            input.minimum[2] = static_cast<float>(section.minimum.z);
            input.maximum[0] = static_cast<float>(section.maximum.x);
            input.maximum[1] = static_cast<float>(section.maximum.y);
            input.maximum[2] = static_cast<float>(section.maximum.z);
            const std::size_t roomBegin =
                surfaceLighting.roomOffsets[section.room];
            const std::size_t roomVertexCount =
                surfaceLighting.roomVertexCounts[section.room];
            if (section.offset < roomBegin ||
                section.offset - roomBegin > roomVertexCount ||
                section.vertexCount > roomVertexCount - (section.offset - roomBegin)) {
                std::cerr << "[GPU culling] Invalid static section range; CPU fallback active.\n";
                gpuCullRoomRanges = {};
                return;
            }
            if (sections.size() >= std::numeric_limits<std::uint32_t>::max()) {
                std::cerr << "[GPU culling] Static section count exceeds 32-bit command indexing; CPU fallback active.\n";
                gpuCullRoomRanges = {};
                return;
            }
            input.vertexCount = static_cast<std::uint32_t>(section.vertexCount);
            input.firstVertex = static_cast<std::uint32_t>(
                section.offset - roomBegin);
            input.room = static_cast<std::uint32_t>(section.room);
            GpuCullRoomRange& range = gpuCullRoomRanges[section.room];
            if (range.commandCount == 0)
                range.firstCommand = static_cast<std::uint32_t>(sections.size());
            ++range.commandCount;
            sections.push_back(input);
        }
        if (sections.empty()) return;

        const VkDeviceSize inputBytes =
            static_cast<VkDeviceSize>(sections.size() * sizeof(GpuCullSection));
        const VkDeviceSize outputBytes =
            static_cast<VkDeviceSize>(sections.size() * sizeof(VkDrawIndirectCommand));
        if (inputBytes > properties.limits.maxStorageBufferRange ||
            outputBytes > properties.limits.maxStorageBufferRange ||
            (sections.size() + 63u) / 64u >
                properties.limits.maxComputeWorkGroupCount[0]) {
            std::cout << "[GPU culling] Section count exceeds limits; CPU fallback active.\n";
            return;
        }
        // Include all per-frame indirect buffers and leave a safety margin for
        // Vulkan allocation padding/driver bookkeeping. Never let this optional
        // feature consume the memory reserved for the rest of the renderer.
        constexpr VkDeviceSize CULLING_ALLOCATION_MARGIN = 16ull << 20;
        const VkDeviceSize cullingPayload =
            inputBytes + outputBytes * MAX_FRAMES_IN_FLIGHT;
        if (executionPlan.gpuWorkBudgetBytes <= CULLING_ALLOCATION_MARGIN ||
            cullingPayload >
                executionPlan.gpuWorkBudgetBytes - CULLING_ALLOCATION_MARGIN) {
            std::cout << "[GPU culling] Memory budget is insufficient; CPU fallback active.\n";
            return;
        }
        for (const GpuCullRoomRange& range : gpuCullRoomRanges) {
            if (multiDrawIndirectEnabled &&
                range.commandCount > properties.limits.maxDrawIndirectCount) {
                std::cout << "[GPU culling] Indirect draw count exceeds device limit; CPU fallback active.\n";
                return;
            }
        }

        const auto createBuffer = [&](VkDeviceSize size,
                                      VkBufferUsageFlags usage,
                                      VkMemoryPropertyFlags memoryFlags,
                                      Buffer& output,
                                      const std::string& catalogKey) {
            VkBufferCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            info.size = size;
            info.usage = usage;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            checkVk(vkCreateBuffer(device, &info, nullptr, &output.handle),
                    "vkCreateBuffer(GPU culling)");
            output.size = size;
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, output.handle, &requirements);
            VkMemoryAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = findMemoryType(
                requirements.memoryTypeBits, memoryFlags);
            try {
                checkVk(vkAllocateMemory(device, &allocation, nullptr, &output.memory),
                        "vkAllocateMemory(GPU culling)");
                checkVk(vkBindBufferMemory(device, output.handle, output.memory, 0),
                        "vkBindBufferMemory(GPU culling)");
                if (!catalogKey.empty()) {
                    output.catalogResource = resourceCatalog.adoptBuffer(
                        catalogKey,
                        output.handle,
                        output.memory,
                        static_cast<std::uint64_t>(requirements.size));
                }
            } catch (...) {
                if (output.memory) vkFreeMemory(device, output.memory, nullptr);
                vkDestroyBuffer(device, output.handle, nullptr);
                output = {};
                throw;
            }
        };

        try {
            createBuffer(
                inputBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                gpuCullInput, "gpu-culling/sections");
            void* mapped = nullptr;
            checkVk(vkMapMemory(device, gpuCullInput.memory, 0, inputBytes, 0, &mapped),
                    "vkMapMemory(GPU culling inputs)");
            std::memcpy(mapped, sections.data(), static_cast<std::size_t>(inputBytes));
            vkUnmapMemory(device, gpuCullInput.memory);

            for (GpuCullFrame& frame : gpuCullFrames) {
                createBuffer(
                    outputBytes,
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                    frame.commands,
                    "gpu-culling/commands/frame/" +
                        std::to_string(&frame - gpuCullFrames.data()));
            }

            std::array<VkDescriptorSetLayoutBinding, 2> bindings{};
            for (std::uint32_t i = 0; i < bindings.size(); ++i) {
                bindings[i].binding = i;
                bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                bindings[i].descriptorCount = 1;
                bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            }
            VkDescriptorSetLayoutCreateInfo layoutInfo{};
            layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
            layoutInfo.pBindings = bindings.data();
            checkVk(vkCreateDescriptorSetLayout(
                device, &layoutInfo, nullptr, &gpuCullDescriptorSetLayout),
                "vkCreateDescriptorSetLayout(GPU culling)");

            VkDescriptorPoolSize poolSize{
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT * 2)};
            VkDescriptorPoolCreateInfo poolInfo{};
            poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            poolInfo.maxSets = static_cast<std::uint32_t>(MAX_FRAMES_IN_FLIGHT);
            poolInfo.poolSizeCount = 1;
            poolInfo.pPoolSizes = &poolSize;
            checkVk(vkCreateDescriptorPool(
                device, &poolInfo, nullptr, &gpuCullDescriptorPool),
                "vkCreateDescriptorPool(GPU culling)");

            std::array<VkDescriptorSetLayout, MAX_FRAMES_IN_FLIGHT> layouts{};
            layouts.fill(gpuCullDescriptorSetLayout);
            VkDescriptorSetAllocateInfo setAllocation{};
            setAllocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            setAllocation.descriptorPool = gpuCullDescriptorPool;
            setAllocation.descriptorSetCount =
                static_cast<std::uint32_t>(layouts.size());
            setAllocation.pSetLayouts = layouts.data();
            std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> sets{};
            checkVk(vkAllocateDescriptorSets(
                device, &setAllocation, sets.data()),
                "vkAllocateDescriptorSets(GPU culling)");

            for (std::size_t i = 0; i < gpuCullFrames.size(); ++i) {
                gpuCullFrames[i].descriptorSet = sets[i];
                VkDescriptorBufferInfo inputInfo{
                    gpuCullInput.handle, 0, gpuCullInput.size};
                VkDescriptorBufferInfo outputInfo{
                    gpuCullFrames[i].commands.handle, 0,
                    gpuCullFrames[i].commands.size};
                std::array<VkWriteDescriptorSet, 2> writes{};
                for (std::uint32_t binding = 0; binding < 2; ++binding) {
                    writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    writes[binding].dstSet = sets[i];
                    writes[binding].dstBinding = binding;
                    writes[binding].descriptorCount = 1;
                    writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                }
                writes[0].pBufferInfo = &inputInfo;
                writes[1].pBufferInfo = &outputInfo;
                vkUpdateDescriptorSets(
                    device, static_cast<std::uint32_t>(writes.size()),
                    writes.data(), 0, nullptr);
            }

            VkPushConstantRange pushRange{};
            pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            pushRange.offset = 0;
            pushRange.size = sizeof(GpuCullPushConstants);
            VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
            pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            pipelineLayoutInfo.setLayoutCount = 1;
            pipelineLayoutInfo.pSetLayouts = &gpuCullDescriptorSetLayout;
            pipelineLayoutInfo.pushConstantRangeCount = 1;
            pipelineLayoutInfo.pPushConstantRanges = &pushRange;
            checkVk(vkCreatePipelineLayout(
                device, &pipelineLayoutInfo, nullptr, &gpuCullPipelineLayout),
                "vkCreatePipelineLayout(GPU culling)");

            VkShaderModule shader = createShaderModule(
                std::string(TFFSEL_SHADER_DIR) + "/gpu_cull.comp.spv");
            VkPipelineShaderStageCreateInfo stage{};
            stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            stage.module = shader;
            stage.pName = "main";
            VkComputePipelineCreateInfo pipelineInfo{};
            pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            pipelineInfo.stage = stage;
            pipelineInfo.layout = gpuCullPipelineLayout;
            const VkResult pipelineResult = vkCreateComputePipelines(
                device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &gpuCullPipeline);
            vkDestroyShaderModule(device, shader, nullptr);
            checkVk(pipelineResult, "vkCreateComputePipelines(GPU culling)");

            gpuCullSectionCount = static_cast<std::uint32_t>(sections.size());
            gpuCullEnabled = true;
            std::cout << "[GPU culling] Compute visibility + indirect commands ready for "
                      << gpuCullSectionCount << " static sections.\n";
        } catch (const std::exception& error) {
            std::cerr << "[GPU culling] Initialization failed; CPU fallback: "
                      << error.what() << std::endl;
            destroyGpuCullResources();
            gpuCullEnabled = false;
        }
    }

    void destroyGpuCullResources() noexcept {
        if (device == VK_NULL_HANDLE) return;
        // Descriptor sets must be released before the buffers they reference.
        if (gpuCullDescriptorPool) {
            vkDestroyDescriptorPool(device, gpuCullDescriptorPool, nullptr);
            gpuCullDescriptorPool = VK_NULL_HANDLE;
        }
        for (GpuCullFrame& frame : gpuCullFrames) {
            frame.descriptorSet = VK_NULL_HANDLE;
            destroyBuffer(frame.commands);
        }
        destroyBuffer(gpuCullInput);
        // Reclaim retired catalog allocations only after descriptor references
        // have been removed and the relevant frame fences have completed.
        resourceCatalog.collect(completedGpuSerial);
        if (gpuCullPipeline) {
            vkDestroyPipeline(device, gpuCullPipeline, nullptr);
            gpuCullPipeline = VK_NULL_HANDLE;
        }
        if (gpuCullPipelineLayout) {
            vkDestroyPipelineLayout(device, gpuCullPipelineLayout, nullptr);
            gpuCullPipelineLayout = VK_NULL_HANDLE;
        }
        if (gpuCullDescriptorSetLayout) {
            vkDestroyDescriptorSetLayout(device, gpuCullDescriptorSetLayout, nullptr);
            gpuCullDescriptorSetLayout = VK_NULL_HANDLE;
        }
        gpuCullRoomRanges = {};
        gpuCullSectionCount = 0;
        gpuCullEnabled = false;
    }

    void recordGpuCull(
        VkCommandBuffer commandBuffer,
        const rpge::render::RenderSnapshot& snapshot) {
        if (!gpuCullEnabled || gpuCullPipeline == VK_NULL_HANDLE ||
            currentFrame >= gpuCullFrames.size()) return;
        const Vec3 position(
            snapshot.cameraPosition[0], snapshot.cameraPosition[1], snapshot.cameraPosition[2]);
        const CameraFrame frame = cameraFrameFromRotation(snapshot.cameraRotation);
        const VkExtent2D projection = cameraProjectionExtent();
        const Mat4 viewProjection = makeViewProjection(
            position, frame, projection.width, projection.height);
        GpuCullPushConstants constants{};
        std::memcpy(constants.viewProjection, viewProjection.values,
                    sizeof(constants.viewProjection));
        constants.sectionCount = gpuCullSectionCount;
        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, gpuCullPipeline);
        const VkDescriptorSet descriptorSet =
            gpuCullFrames[currentFrame].descriptorSet;
        vkCmdBindDescriptorSets(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            gpuCullPipelineLayout, 0, 1, &descriptorSet, 0, nullptr);
        vkCmdPushConstants(
            commandBuffer, gpuCullPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
            0, sizeof(constants), &constants);
        vkCmdDispatch(commandBuffer, (gpuCullSectionCount + 63u) / 64u, 1, 1);

        VkBufferMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = gpuCullFrames[currentFrame].commands.handle;
        barrier.offset = 0;
        barrier.size = gpuCullFrames[currentFrame].commands.size;
        vkCmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0,
            0, nullptr, 1, &barrier, 0, nullptr);
    }

    void drawGpuCulledRoomSections(
        VkCommandBuffer commandBuffer, std::size_t frameIndex) const {
        if (!gpuCullEnabled || frameIndex >= gpuCullFrames.size()) return;
        const VkBuffer indirect = gpuCullFrames[frameIndex].commands.handle;
        for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
            const GpuCullRoomRange range = gpuCullRoomRanges[room];
            const Buffer& vertices = roomBuffers[frameIndex][room];
            if (range.commandCount == 0 || vertices.vertexCount == 0) continue;
            bindBuffer(commandBuffer, vertices);
            const VkDeviceSize offset =
                static_cast<VkDeviceSize>(range.firstCommand) *
                sizeof(VkDrawIndirectCommand);
            if (multiDrawIndirectEnabled && range.commandCount > 1) {
                vkCmdDrawIndirect(
                    commandBuffer, indirect, offset, range.commandCount,
                    sizeof(VkDrawIndirectCommand));
            } else {
                for (std::uint32_t command = 0;
                     command < range.commandCount; ++command) {
                    vkCmdDrawIndirect(
                        commandBuffer, indirect,
                        offset + static_cast<VkDeviceSize>(command) *
                            sizeof(VkDrawIndirectCommand),
                        1, sizeof(VkDrawIndirectCommand));
                }
            }
        }
    }

    std::vector<int> visibleLightingRooms(
        const rpge::render::RenderSnapshot& snapshot) const {
        const TestMap map = static_cast<TestMap>(snapshot.mapId);
        const Vec3 cameraPosition(
            snapshot.cameraPosition[0], snapshot.cameraPosition[1], snapshot.cameraPosition[2]);
        const CameraFrame camera = cameraFrameFromRotation(snapshot.cameraRotation);
        if (map == TestMap::OpenLighting) return {8, 9};
        if (map == TestMap::EditorWorld) {
            std::vector<int> allRooms;
            allRooms.reserve(MAX_RENDER_ROOMS);
            for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room)
                allRooms.push_back(static_cast<int>(room));
            return allRooms;
        }
        std::array<bool, MAX_RENDER_ROOMS> visible = {};
        const VkExtent2D projection = cameraProjectionExtent();
        const Mat4 mainViewProjection =
            makeViewProjection(cameraPosition, camera,
                               projection.width, projection.height);
        const auto markFrustumRooms = [&](const Mat4& viewProjection) {
            for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
                if (roomIntersectsFrustum(
                        static_cast<int>(room), viewProjection)) {
                    visible[room] = true;
                }
            }
        };
        markFrustumRooms(mainViewProjection);

        const Portal mirror = snapshot.mirrorSurface;
        const Vec3 mirrorNormal(
            std::sin(mirror.yaw), 0.0, std::cos(mirror.yaw));
        if (portalDepthRect(mirror, mainViewProjection)) {
            const Vec3 reflectedPosition =
                reflectPoint(cameraPosition, mirror.center, mirrorNormal);
            const CameraFrame reflectedCamera = {
                reflectVector(camera.forward, mirrorNormal),
                reflectVector(camera.right, mirrorNormal),
                reflectVector(camera.up, mirrorNormal)
            };
            markFrustumRooms(makeViewProjection(
                reflectedPosition, reflectedCamera,
                projection.width, projection.height));
        }

        for (std::size_t i = 0; i < 2; ++i) {
            const Portal& entry = snapshot.portalSystem.portal(i);
            if (!portalDepthRect(entry, mainViewProjection)) continue;
            const Vec3 remotePosition =
                snapshot.portalSystem.mapPosition(cameraPosition, i);
            const CameraFrame remoteCamera = {
                snapshot.portalSystem.mapDirection(camera.forward, i),
                snapshot.portalSystem.mapDirection(camera.right, i),
                snapshot.portalSystem.mapDirection(camera.up, i)
            };
            markFrustumRooms(makeViewProjection(
                remotePosition, remoteCamera,
                projection.width, projection.height));
        }

        const int currentRoom = roomForPosition(cameraPosition);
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

    void prepareDynamicGpuMeshes(
        const rpge::render::RenderSnapshot& snapshot,
        const vgeo::View& view,
        std::uint32_t triangleBudget) {
        preparedDynamicMeshSelectionRevisions.clear();
        gpuInstancedDynamicMeshIds.clear();

        const std::uint64_t frameSerial = pendingGpuSubmissionSerial();
        MeshBuilder builder;
        const std::array<float, 3> white{1.0f, 1.0f, 1.0f};

        for (const rpge::render::RenderPropSnapshot& prop : snapshot.props) {
            if (prop.stableId == 0 ||
                prop.primitive != static_cast<std::uint8_t>(DynamicPrimitive::Mesh) ||
                prop.room < 0 || prop.room >= static_cast<int>(MAX_RENDER_ROOMS) ||
                prop.surfaceMaterial.opacity < 0.999f ||
                prop.surfaceMaterial.transmission > 0.0f ||
                !prop.geometry ||
                prop.geometry->revision != prop.geometryRevision ||
                prop.geometry->vertices.size() < 3 ||
                prop.geometry->indices.size() < 3 ||
                prop.geometry->indices.size() % 3 != 0 ||
                prop.size.x <= 0.0 || prop.size.y <= 0.0 || prop.size.z <= 0.0) {
                continue;
            }

            DynamicMeshSource source;
            source.stableId = prop.stableId;
            source.geometryRevision = prop.geometryRevision;
            source.position = prop.center;
            source.scale = prop.size;
            source.orientation = prop.orientation;
            source.geometry = prop.geometry;
            dynamicGeometry.buildOrUpdate(source);

            DynamicMeshSelection selection;
            if (!dynamicGeometry.select(
                    source, view, triangleBudget, selection, false)) {
                continue;
            }

            // Cluster IDs form the stable LOD identity. Triangle indices are
            // expanded only on cache misses, not once per instance and frame.
            const std::uint64_t detailRevision =
                dynamicSelectionFingerprint(selection.selectedClusters);
            DynamicGpuMeshKey key;
            key.geometryIdentity = reinterpret_cast<std::uintptr_t>(
                prop.geometry.get());
            key.geometryRevision = prop.geometryRevision;
            key.detailRevision = detailRevision;

            auto found = dynamicGpuMeshCache.find(key);
            bool cacheHit = found != dynamicGpuMeshCache.end();
            if (!cacheHit) {
                std::vector<Vec3> localPositions;
                std::vector<std::uint32_t> localIndices;
                if (!dynamicGeometry.extractSelectedLocalGeometry(
                        source, selection, localPositions, localIndices) ||
                    localIndices.size() < 3 ||
                    localIndices.size() % 3 != 0) {
                    continue;
                }

                std::vector<Vertex> localVertices;
                builder.indexedMesh(
                    localVertices, localPositions, localIndices, white);
                if (localVertices.empty() ||
                    localVertices.size() > std::numeric_limits<std::uint32_t>::max()) {
                    continue;
                }

                std::vector<std::uint32_t> gpuIndices(localVertices.size());
                std::iota(gpuIndices.begin(), gpuIndices.end(), 0u);
                const std::size_t requiredBytes =
                    localVertices.size() * sizeof(Vertex) +
                    gpuIndices.size() * sizeof(std::uint32_t);
                if (requiredBytes == 0 ||
                    requiredBytes > dynamicGpuMeshCacheBudgetBytes) {
                    continue;
                }

                // Evict only entries whose last GPU use is known complete and
                // which are not needed by this snapshot. A cache miss never
                // removes a buffer referenced by an in-flight command buffer.
                while (dynamicGpuMeshCacheBytes >
                       dynamicGpuMeshCacheBudgetBytes - requiredBytes) {
                    auto victim = dynamicGpuMeshCache.end();
                    for (auto it = dynamicGpuMeshCache.begin();
                         it != dynamicGpuMeshCache.end(); ++it) {
                        if (it->second.preparedFrame == snapshot.frameId ||
                            it->second.lastUsedSerial > completedGpuSerial) {
                            continue;
                        }
                        if (victim == dynamicGpuMeshCache.end() ||
                            it->second.lastUsedSerial <
                                victim->second.lastUsedSerial) {
                            victim = it;
                        }
                    }
                    if (victim == dynamicGpuMeshCache.end()) break;

                    dynamicGpuMeshCacheBytes -= victim->second.residentBytes;
                    destroyBuffer(victim->second.vertices);
                    destroyBuffer(victim->second.indices);
                    dynamicGpuMeshCache.erase(victim);
                    ++dynamicGpuMeshCacheEvictions;
                }

                if (dynamicGpuMeshCacheBytes >
                    dynamicGpuMeshCacheBudgetBytes - requiredBytes) {
                    continue;
                }

                if (nextDynamicGpuMeshAllocationId == 0 ||
                    nextDynamicGpuMeshAllocationId ==
                        std::numeric_limits<std::uint64_t>::max()) {
                    throw std::overflow_error(
                        "Dynamic geometry GPU allocation identity exhausted");
                }
                const std::uint64_t allocationId =
                    nextDynamicGpuMeshAllocationId++;
                const std::string resourcePrefix =
                    "geometry/instanced/dynamic/" + std::to_string(allocationId);
                DynamicGpuMeshEntry entry;
                try {
                    entry.vertices = createVertexBuffer(
                        localVertices, resourcePrefix + "/vertices");
                    entry.indices = createIndexBuffer(
                        gpuIndices, resourcePrefix + "/indices");
                    if (entry.vertices.handle == VK_NULL_HANDLE ||
                        entry.indices.handle == VK_NULL_HANDLE ||
                        !entry.vertices.catalogResource ||
                        !entry.indices.catalogResource) {
                        destroyBuffer(entry.vertices);
                        destroyBuffer(entry.indices);
                        continue;
                    }
                } catch (...) {
                    destroyBuffer(entry.vertices);
                    destroyBuffer(entry.indices);
                    continue;
                }

                entry.indexCount = static_cast<std::uint32_t>(gpuIndices.size());
                const VkDeviceSize residentAllocationBytes =
                    entry.vertices.allocationSize + entry.indices.allocationSize;
                if (residentAllocationBytes > dynamicGpuMeshCacheBudgetBytes ||
                    residentAllocationBytes >
                        dynamicGpuMeshCacheBudgetBytes - dynamicGpuMeshCacheBytes) {
                    destroyBuffer(entry.vertices);
                    destroyBuffer(entry.indices);
                    continue;
                }
                entry.residentBytes =
                    static_cast<std::size_t>(residentAllocationBytes);
                entry.geometryLease = prop.geometry;
                entry.selectedClusters = selection.selectedClusters;
                entry.preparedFrame = snapshot.frameId;
                entry.lastUsedSerial = frameSerial;

                auto inserted = dynamicGpuMeshCache.try_emplace(
                    key, std::move(entry));
                if (!inserted.second) {
                    // try_emplace leaves the candidate unmoved when the key
                    // already exists; retire only the redundant candidate.
                    destroyBuffer(entry.vertices);
                    destroyBuffer(entry.indices);
                    found = inserted.first;
                    cacheHit = true;
                } else {
                    dynamicGpuMeshCacheBytes += inserted.first->second.residentBytes;
                    found = inserted.first;
                    ++dynamicGpuMeshCacheMisses;
                }
            }

            DynamicGpuMeshEntry& entry = found->second;
            // Do not trust the compact 64-bit LOD hash by itself. Compare the
            // exact selected index stream before sharing a resident buffer.
            if (!entry.geometryLease ||
                entry.geometryLease.get() != prop.geometry.get() ||
                entry.selectedClusters != selection.selectedClusters ||
                entry.indexCount == 0) {
                continue;
            }

            // Mark both resources independently: if one handle is stale, the
            // other may already have accepted this serial and must not be
            // considered evictable before the pending submission completes.
            const bool vertexMarked = resourceCatalog.markResourceUsed(
                entry.vertices.catalogResource, frameSerial);
            const bool indexMarked = resourceCatalog.markResourceUsed(
                entry.indices.catalogResource, frameSerial);
            entry.lastUsedSerial = std::max(entry.lastUsedSerial, frameSerial);
            if (!vertexMarked || !indexMarked) continue;

            entry.preparedFrame = snapshot.frameId;
            if (cacheHit &&
                dynamicGpuMeshCacheHits <
                    std::numeric_limits<std::uint64_t>::max()) {
                ++dynamicGpuMeshCacheHits;
            }
            preparedDynamicMeshSelectionRevisions[prop.stableId] = detailRevision;
            gpuInstancedDynamicMeshIds.insert(prop.stableId);
        }
    }

    void updateSceneLighting(
        const rpge::render::RenderSnapshot& snapshot,
        std::size_t frameIndex) {
        const double now = glfwGetTime();
        constexpr double updateInterval = 0.10;
        const bool updateTransport = !lightingInitialized ||
            now - lastLightingUpdate >= updateInterval;
        updateLightingContext(surfaceLighting, snapshot, updateTransport);
        surfaceLighting.currentLights = buildLightingSources(
            surfaceLighting, snapshot);
        surfaceLighting.system.mediumTransmittance =
            environmentMediumTransmittance;
        surfaceLighting.system.mediumContext =
            const_cast<rpge::render::RenderEnvironmentSnapshot*>(&snapshot.activeEnvironment);
        updateVirtualTerrain(snapshot);
        if (updateTransport) {
            const double deltaTime = lightingInitialized
                ? std::min(now - lastLightingUpdate, 0.5)
                : 0.15;
            const std::vector<int> activeRooms =
                visibleLightingRooms(snapshot);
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

        vgeo::View dynamicView;
        const VkExtent2D dynamicProjection = cameraProjectionExtent();
        const Vec3 snapshotCameraPosition(
            snapshot.cameraPosition[0], snapshot.cameraPosition[1], snapshot.cameraPosition[2]);
        const CameraFrame snapshotCamera = cameraFrameFromRotation(snapshot.cameraRotation);
        const Mat4 dynamicViewProjection = makeViewProjection(
            snapshotCameraPosition, snapshotCamera,
            dynamicProjection.width, dynamicProjection.height);
        dynamicView.cameraPosition = {
            static_cast<float>(snapshotCameraPosition.x),
            static_cast<float>(snapshotCameraPosition.y),
            static_cast<float>(snapshotCameraPosition.z)};
        dynamicView.frustum = vgeo::extractFrustumPlanes(dynamicViewProjection.values);
        dynamicView.useFrustum = true;
        dynamicView.focalPixels = 0.5f * static_cast<float>(dynamicProjection.height) /
            std::tan(PI / 6.0f);
        dynamicView.pixelErrorThreshold = 1.0f;
        dynamicView.nearPlane = CAMERA_NEAR_PLANE;
        constexpr std::uint32_t DynamicTriangleBudget = 750000;
        // Partition scene props and lights once, instead of scanning every
        // object for every room and for both opaque/translucent passes.
        meshTemplateCache.resetFrameCounters();
        buildDynamicSceneBuckets(
            snapshot, surfaceLighting, dynamicSceneBuckets);
        dynamicGpuMeshCacheHits = 0;
        dynamicGpuMeshCacheMisses = 0;
        prepareDynamicGpuMeshes(snapshot, dynamicView, DynamicTriangleBudget);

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
                    dynamicSceneBuckets, surfaceLighting, static_cast<int>(room), false,
                    objectMotion, dynamicGeometry, meshTemplateCache,
                    dynamicView, DynamicTriangleBudget,
                    gpuInstancedDynamicMeshIds);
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
            if (static_cast<TestMap>(snapshot.mapId) == TestMap::OpenLighting &&
                static_cast<int>(room) == snapshot.physicsShowcaseRoom) {
                static_assert(
                    sizeof(physicsx::RenderVertex) == sizeof(Vertex),
                    "physicsx::RenderVertex must match the renderer Vertex");
                const std::vector<physicsx::RenderVertex>& physicsMesh =
                    snapshot.physicsShowcaseMesh;
                const std::size_t count = std::min(
                    physicsMesh.size() - physicsMesh.size() % 3,
                    PHYSICS_SHOWCASE_VERTEX_BUDGET);
                const std::size_t first = dynamicMesh.size();
                dynamicMesh.resize(first + count);
                std::memcpy(
                    dynamicMesh.data() + first, physicsMesh.data(),
                    count * sizeof(Vertex));
                const Vec3& bounce = surfaceLighting.roomIndirectRadiance[room];
                for (std::size_t i = first; i < dynamicMesh.size(); ++i) {
                    Vertex& v = dynamicMesh[i];
                    v.indirectColor[0] = TFF_INDIRECT_INTENSITY * v.color[0] *
                        static_cast<float>(bounce.x);
                    v.indirectColor[1] = TFF_INDIRECT_INTENSITY * v.color[1] *
                        static_cast<float>(bounce.y);
                    v.indirectColor[2] = TFF_INDIRECT_INTENSITY * v.color[2] *
                        static_cast<float>(bounce.z);
                }
            }
            updateVertexBuffer(
                dynamicBuffers[frameIndex][room], dynamicMesh);
            const std::vector<Vertex> translucentMesh =
                buildDynamicSceneMesh(
                    dynamicSceneBuckets, surfaceLighting, static_cast<int>(room), true,
                    objectMotion, dynamicGeometry, meshTemplateCache,
                    dynamicView, DynamicTriangleBudget,
                    gpuInstancedDynamicMeshIds);
            updateVertexBuffer(
                translucentBuffers[frameIndex][room], translucentMesh);
        }
        // Keep vector capacities for the next frame, but discard pointers into
        // this snapshot before its shared ownership can be released.
        dynamicSceneBuckets.clear();
    }

    void updateOverlay(
        const rpge::render::RenderSnapshot& snapshot,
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
        extra += " | FXAA ";
        extra += fxaaEnabled ? "ON" : "OFF";
        extra += editorRenderScaleLocked ? " | SCALE MANUAL" : " | SCALE ADAPTIVE";
        extra += editorFogEnabled ? " | FOG ON" : " | FOG OFF";
        const auto geometryCacheStats = meshTemplateCache.stats();
        extra += " | GEO H " + std::to_string(geometryCacheStats.hits) +
            " M " + std::to_string(geometryCacheStats.misses) +
            " K " + std::to_string(geometryCacheStats.residentBytes / 1024u);
        extra += " | INST " + std::to_string(gpuInstanceBatchStats.instances) +
            " B " + std::to_string(gpuInstanceBatchStats.batches) +
            " UP " + std::to_string(gpuInstanceUploadBytes / 1024u) + " KB";
        extra += " | XFM H " +
            std::to_string(gpuInstanceBatchStats.transformCacheHits) +
            " R " + std::to_string(gpuInstanceBatchStats.transformRebuilds);
        extra += " | SORT H " +
            std::to_string(gpuInstanceBatchStats.sortCacheHits) +
            " R " + std::to_string(gpuInstanceBatchStats.sortRebuilds);
        extra += " | VGM H " + std::to_string(dynamicGpuMeshCacheHits) +
            " M " + std::to_string(dynamicGpuMeshCacheMisses) +
            " E " + std::to_string(dynamicGpuMeshCacheEvictions) +
            " MB " + std::to_string(dynamicGpuMeshCacheBytes / (1024u * 1024u));
        if (static_cast<TestMap>(snapshot.mapId) == TestMap::OpenLighting) {
            std::string fog = lighting::fogTypeName(
                static_cast<lighting::FogDensityType>(snapshot.chamberFogType));
            for (char& c : fog) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            extra += " | FOG " + fog + " | VG " +
                std::to_string(terrainStats.triangles) + "/" +
                std::to_string(terrainStats.totalTriangles) + " TRIS";
        }
        extra += " | TAAU " + std::to_string(taauGpuMilliseconds) + " MS";
        const std::vector<Vertex> overlay = VulkanRendererInternal::buildOverlayMesh(
            snapshot, fps, extent.width, extent.height, extra, nullptr, showFps);
        updateVertexBuffer(overlayBuffers[frameIndex], overlay);
    }

    void destroyBuffer(Buffer& buffer) {
        if (buffer.catalogResource) {
            // The renderer waits for device idle before final resource teardown.
            // Retire through the catalog so accounting and generation checks
            // remain consistent; catalog shutdown owns the actual destruction.
            resourceCatalog.retireResource(
                buffer.catalogResource, completedGpuSerial);
            buffer.catalogResource = {};
            buffer.handle = VK_NULL_HANDLE;
            buffer.memory = VK_NULL_HANDLE;
            buffer.size = 0;
            buffer.allocationSize = 0;
            buffer.vertexCount = 0;
            return;
        }
        if (buffer.mapped != nullptr && buffer.memory != VK_NULL_HANDLE) {
            vkUnmapMemory(device, buffer.memory);
            buffer.mapped = nullptr;
        }
        if (buffer.handle != VK_NULL_HANDLE) {
            vkDestroyBuffer(device, buffer.handle, nullptr);
            buffer.handle = VK_NULL_HANDLE;
        }
        if (buffer.memory != VK_NULL_HANDLE) {
            vkFreeMemory(device, buffer.memory, nullptr);
            buffer.memory = VK_NULL_HANDLE;
        }
        buffer.size = 0;
        buffer.allocationSize = 0;
        buffer.vertexCount = 0;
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
        // TAAU's output is the native swapchain resolution. The low-resolution
        // source keeps its 2-pixel guard band; upsampling happens exactly once.
        taauExtent = extent;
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
        captureSupported =
            (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0 &&
            (surfaceFormat.format == VK_FORMAT_B8G8R8A8_UNORM ||
             surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB ||
             surfaceFormat.format == VK_FORMAT_R8G8B8A8_UNORM ||
             surfaceFormat.format == VK_FORMAT_R8G8B8A8_SRGB);
        createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            (captureSupported ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VkImageUsageFlags(0));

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
        createPresentReadySemaphores();
        createImageViews();
        createSceneColorTargets();
        createSceneVelocityTargets();
        createRenderPass();
        skinningExecutor.createRenderResources(
            renderPass, SKINNING_SHADER_DIR);
        createFxaaRenderPass();
        createDepthTargets();
        createTaauPass();
        createFramebuffers();
        createWidgetSurfaceResources();
        std::vector<VkImageView> particleDepthViews;
        particleDepthViews.reserve(depthTargets.size());
        for (const DepthTarget& target : depthTargets) {
            particleDepthViews.push_back(target.sampledView);
        }
        particleExecutor.createRenderResources(
            renderPass, particleDepthViews, renderExtent,
            PARTICLE_SHADER_DIR);
        createPostFxExecutor();
        createPipelines();
        imagesInFlight.assign(swapchainImages.size(), VK_NULL_HANDLE);
        taaFrameCounter = 0;
        taauHistoryValid = false;
        hasPreviousCamera = false;
        objectMotion.valid = false;
        hasPreviousPortals = false;
        previousCameraCompensationX = 0.0f;
        previousCameraCompensationY = 0.0f;
        pendingCameraCompensationX = 0.0f;
        pendingCameraCompensationY = 0.0f;
    }

    void createPresentReadySemaphores() {
        VkSemaphoreCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        presentReadySemaphores.assign(swapchainImages.size(), VK_NULL_HANDLE);
        for (VkSemaphore& semaphore : presentReadySemaphores) {
            checkVk(
                vkCreateSemaphore(device, &createInfo, nullptr, &semaphore),
                "vkCreateSemaphore(present ready)");
        }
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

    void createPostFxExecutor() {
        VulkanPostFxExecutor::Config config;
        config.physicalDevice = physicalDevice;
        config.device = device;
        config.renderPass = taauPass.renderPass();
        config.colorFormat = sceneColorFormat;
        config.extent = extent;
        config.taauHistoryExtent = taauPass.outputExtent();
        config.depthExtent = renderExtent;
        config.sampler = fxaaSampler;
        config.fxaaDescriptorSetLayout = fxaaDescriptorSetLayout;
        config.swapchainImageCount = swapchainImages.size();
        config.frameCount = MAX_FRAMES_IN_FLIGHT;
        config.resourceCatalog = &resourceCatalog;
        for (std::size_t i = 0; i < VulkanTaauPass::HISTORY_COUNT; ++i) {
            config.taauHistoryViews[i] = taauPass.historyView(i);
        }
        for (const DepthTarget& target : depthTargets) {
            config.depthViews.push_back(target.sampledView);
        }
        config.retireAfterSerial = completedGpuSerial;
        try {
            // Prefer catalog-owned targets/material descriptors. Keep the
            // pre-catalog path as a real fallback for tight VRAM budgets.
            postFxExecutor = std::make_unique<VulkanPostFxExecutor>(config);
        } catch (const std::exception& error) {
            std::cerr << "[Vulkan resources] PostFX catalog allocation failed: "
                      << error.what()
                      << ". Retrying with renderer-local allocations.\n";
            config.resourceCatalog = nullptr;
            postFxExecutor = std::make_unique<VulkanPostFxExecutor>(
                std::move(config));
        }
    }

    void createTaauPass() {
        VulkanTaauPass::Config config;
        config.physicalDevice = physicalDevice;
        config.device = device;
        config.colorFormat = sceneColorFormat;
        config.renderExtent = renderExtent;
        config.outputExtent = taauExtent;
        config.shaderDirectory = TFFSEL_SHADER_DIR;
        config.sceneColorViews.reserve(sceneColorTargets.size());
        config.depthViews.reserve(depthTargets.size());
        config.velocityViews.reserve(sceneVelocityTargets.size());
        for (const ColorTarget& target : sceneColorTargets) {
            config.sceneColorViews.push_back(target.view);
        }
        for (const DepthTarget& target : depthTargets) {
            config.depthViews.push_back(target.sampledView);
        }
        for (const ColorTarget& target : sceneVelocityTargets) {
            config.velocityViews.push_back(target.view);
        }
        taauPass.initialize(std::move(config));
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

        VkSubpassDescription subpasses[2] = {};
        subpasses[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[0].colorAttachmentCount = 2;
        subpasses[0].pColorAttachments = colorReferences;
        subpasses[0].pDepthStencilAttachment = &depthReference;

        VkAttachmentReference particleColorReference = {};
        particleColorReference.attachment = 0;
        particleColorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkAttachmentReference particleDepthReference = {};
        particleDepthReference.attachment = 2;
        particleDepthReference.layout =
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        const std::uint32_t preservedAttachments[] = {1};
        subpasses[1].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[1].colorAttachmentCount = 1;
        subpasses[1].pColorAttachments = &particleColorReference;
        subpasses[1].inputAttachmentCount = 1;
        subpasses[1].pInputAttachments = &particleDepthReference;
        subpasses[1].preserveAttachmentCount = 1;
        subpasses[1].pPreserveAttachments = preservedAttachments;

        VkSubpassDependency dependencies[3] = {};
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
        dependencies[1].dstSubpass = 1;
        dependencies[1].srcStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        dependencies[1].dstStageMask =
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependencies[1].srcAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dependencies[1].dstAccessMask =
            VK_ACCESS_INPUT_ATTACHMENT_READ_BIT |
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dependencies[2].srcSubpass = 1;
        dependencies[2].dstSubpass = VK_SUBPASS_EXTERNAL;
        dependencies[2].srcStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies[2].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies[2].srcAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        dependencies[2].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        VkRenderPassCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        createInfo.attachmentCount = 3;
        createInfo.pAttachments = attachments;
        createInfo.subpassCount = 2;
        createInfo.pSubpasses = subpasses;
        createInfo.dependencyCount = 3;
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
                VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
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
        std::array<VkVertexInputAttributeDescription, 11> attributes = {};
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
        attributes[10] = {
            10, 0, VK_FORMAT_R32G32B32_SFLOAT,
            offsetof(Vertex, positionDelta)};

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
        if (!independentBlendEnabled) {
            // Vulkan requires identical attachment states without the feature.
            colorBlendAttachments[1] = colorBlendAttachments[0];
        }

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
        VkShaderModule instancedVertex = VK_NULL_HANDLE;
        VkShaderModule overlayFragment = VK_NULL_HANDLE;
        try {
            instancedVertex = createShaderModule(shaderDir + "/render_instanced.vert.spv");
            fragment = createShaderModule(shaderDir + "/render.frag.spv");
            overlayFragment = createShaderModule(shaderDir + "/render_single.frag.spv");
            roomPipeline = createGraphicsPipeline(
                vertex, fragment, false, false, true, true,
                true, false, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, true);
            instancedPipeline = createGraphicsPipeline(
                instancedVertex, fragment, false, false, true, true,
                true, false, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, true);
            instancedPortalPipeline = createGraphicsPipeline(
                instancedVertex, fragment, true, false, true, true,
                true, false, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, true);
            translucentPipeline = createGraphicsPipeline(
                vertex, fragment, false, false, false, true,
                true, true, VK_NULL_HANDLE, 0, true, VK_NULL_HANDLE, true);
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
                vertex, overlayFragment, false, false, false, true,
                false, false, pipelineLayout, 0, true, fxaaRenderPass, false);
        } catch (...) {
            if (overlayFragment != VK_NULL_HANDLE) {
                vkDestroyShaderModule(device, overlayFragment, nullptr);
            }
            if (instancedVertex != VK_NULL_HANDLE) {
                vkDestroyShaderModule(device, instancedVertex, nullptr);
            }
            if (fragment != VK_NULL_HANDLE) {
                vkDestroyShaderModule(device, fragment, nullptr);
            }
            vkDestroyShaderModule(device, vertex, nullptr);
            throw;
        }
        vkDestroyShaderModule(device, overlayFragment, nullptr);
        vkDestroyShaderModule(device, instancedVertex, nullptr);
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
        VkShaderModule widgetVertex=createShaderModule(shaderDir+"/widget.vert.spv");
        VkShaderModule widgetFragment=VK_NULL_HANDLE;
        try{
            widgetFragment=createShaderModule(shaderDir+"/widget.frag.spv");
            widgetPipeline=createGraphicsPipeline(widgetVertex,widgetFragment,
                false,false,false,true,false,true,widgetPipelineLayout,0,false,fxaaRenderPass,false);
        }catch(...){
            if(widgetFragment)vkDestroyShaderModule(device,widgetFragment,nullptr);
            vkDestroyShaderModule(device,widgetVertex,nullptr);throw;
        }
        vkDestroyShaderModule(device,widgetFragment,nullptr);
        vkDestroyShaderModule(device,widgetVertex,nullptr);
    }

    void destroyCaptureBuffer() {
        if (captureBuffer != VK_NULL_HANDLE) { vkDestroyBuffer(device,captureBuffer,nullptr); captureBuffer=VK_NULL_HANDLE; }
        if (captureMemory != VK_NULL_HANDLE) { vkFreeMemory(device,captureMemory,nullptr); captureMemory=VK_NULL_HANDLE; }
        captureBufferSize=0;
    }
    void ensureCaptureBuffer() {
        const VkDeviceSize required=static_cast<VkDeviceSize>(extent.width)*extent.height*4u;
        if(captureBuffer!=VK_NULL_HANDLE&&captureBufferSize==required)return;
        destroyCaptureBuffer();
        VkBufferCreateInfo info={};info.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;info.size=required;
        info.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;info.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateBuffer(device,&info,nullptr,&captureBuffer),"vkCreateBuffer(frame capture)");
        VkMemoryRequirements requirements={};vkGetBufferMemoryRequirements(device,captureBuffer,&requirements);
        VkMemoryAllocateInfo allocation={};allocation.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize=requirements.size;
        allocation.memoryTypeIndex=findMemoryType(requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            checkVk(vkAllocateMemory(device,&allocation,nullptr,&captureMemory),"vkAllocateMemory(frame capture)");
            checkVk(vkBindBufferMemory(device,captureBuffer,captureMemory,0),"vkBindBufferMemory(frame capture)");
        } catch(...) {destroyCaptureBuffer();throw;}
        captureBufferSize=required;
    }
    void publishCapturedFrame() {
        void* mapped=nullptr;
        checkVk(vkMapMemory(device,captureMemory,0,captureBufferSize,0,&mapped),"vkMapMemory(frame capture)");
        capturedFrameBytes.resize(static_cast<std::size_t>(captureBufferSize));
        std::memcpy(capturedFrameBytes.data(),mapped,static_cast<std::size_t>(captureBufferSize));
        vkUnmapMemory(device,captureMemory);
        const bool bgra=swapchainFormat==VK_FORMAT_B8G8R8A8_UNORM||swapchainFormat==VK_FORMAT_B8G8R8A8_SRGB;
        if(bgra)for(std::size_t i=0;i+3<capturedFrameBytes.size();i+=4)std::swap(capturedFrameBytes[i],capturedFrameBytes[i+2]);
        capturedFrameWidth=static_cast<int>(extent.width);capturedFrameHeight=static_cast<int>(extent.height);
        captureRequested=false;
    }

    void destroySwapchainResources() {
        for (VkSemaphore& semaphore : presentReadySemaphores) {
            if (semaphore != VK_NULL_HANDLE) {
                vkDestroySemaphore(device, semaphore, nullptr);
                semaphore = VK_NULL_HANDLE;
            }
        }
        presentReadySemaphores.clear();
        destroyWidgetSurfaceResources();
        destroyCaptureBuffer(); capturedFrameBytes.clear(); capturedFrameWidth=capturedFrameHeight=0; captureRequested=false;
        if (postFxExecutor) {
            postFxExecutor->setRetireAfterSerial(completedGpuSerial);
        }
        postFxExecutor.reset();
        resourceCatalog.collect(completedGpuSerial);
        taauPass.destroy();
        particleExecutor.destroyRenderResources();
        skinningExecutor.destroyRenderResources();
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
        if (instancedPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, instancedPipeline, nullptr);
            instancedPipeline = VK_NULL_HANDLE;
        }
        if (instancedPortalPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, instancedPortalPipeline, nullptr);
            instancedPortalPipeline = VK_NULL_HANDLE;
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
        if (widgetPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device,widgetPipeline,nullptr);widgetPipeline=VK_NULL_HANDLE;
        }
        if (fxaaPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, fxaaPipeline, nullptr);
            fxaaPipeline = VK_NULL_HANDLE;
        }
        if (renderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, renderPass, nullptr);
            renderPass = VK_NULL_HANDLE;
        }
        if (fxaaRenderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, fxaaRenderPass, nullptr);
            fxaaRenderPass = VK_NULL_HANDLE;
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

    void recordCommands(
        VkCommandBuffer commandBuffer,
        std::uint32_t imageIndex,
        const rpge::render::RenderSnapshot& snapshot,
        std::uint64_t frameSerial) {
        const Vec3 cameraPosition(
            snapshot.cameraPosition[0], snapshot.cameraPosition[1], snapshot.cameraPosition[2]);
        const CameraFrame camera = cameraFrameFromRotation(snapshot.cameraRotation);
        const auto snapshotRoomBounds = buildSnapshotRoomBounds(snapshot);
        const VkExtent2D projection = cameraProjectionExtent();
        const std::uint32_t readIdx = static_cast<std::uint32_t>(
            taaFrameCounter % VulkanTaauPass::HISTORY_COUNT);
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
            ? previousCameraPosition : cameraPosition;
        const CameraFrame temporalPreviousCamera = hasPreviousCamera
            ? previousCameraFrame : camera;
        const std::array<float, 2> currentCameraCompensation =
            taauHistoryValid && hasPreviousCamera
            ? cameraMotionCompensation(
                cameraPosition, camera,
                temporalPreviousPosition, temporalPreviousCamera,
                renderExtent, projection)
            : std::array<float, 2>{0.0f, 0.0f};
        pendingCameraCompensationX = currentCameraCompensation[0];
        pendingCameraCompensationY = currentCameraCompensation[1];
        activeDebugMode = snapshot.debugViewId;
        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        checkVk(vkBeginCommandBuffer(commandBuffer, &beginInfo), "vkBeginCommandBuffer");
        uploadWidgetSurface(commandBuffer);
        const VkQueryPool queryPool = timestampQueryPools[currentFrame];
        if (queryPool != VK_NULL_HANDLE) {
            vkCmdResetQueryPool(
                commandBuffer, queryPool, 0, gpuTimestampCount);
            writeTimestamp(commandBuffer, currentFrame, 0);
        }
        recordPendingIblWork(commandBuffer);
        recordGpuCull(commandBuffer, snapshot);
        particles::GpuEmitParams particleEmit = pendingParticleEmit;
        particles::GpuUpdateParams particleUpdate = pendingParticleUpdate;
        if (!hasPendingParticleInput) {
            particleEmit = {};
            particleUpdate = {};
        }
        particleUpdate.maxParticles = particleExecutor.capacity();
        particleExecutor.recordCompute(
            commandBuffer, particleEmit, particleUpdate, frameSerial);
        skinningExecutor.recordCompute(
            commandBuffer, currentFrame,
            snapshot.skinningVertices, snapshot.skinningPalette,
            snapshot.previousSkinningPalette, frameSerial);
        if (queryPool != VK_NULL_HANDLE) {
            writeTimestamp(commandBuffer, currentFrame, 1);
        }
        taauPass.recordPrepareHistory(commandBuffer);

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
            cameraPosition, camera,
            projection.width, projection.height),
            jitterX, jitterY, renderExtent,
            currentCameraCompensation[0], currentCameraCompensation[1]);
        const Mat4 previousMainViewProjection = applyJitter(makeViewProjection(
            temporalPreviousPosition, temporalPreviousCamera,
            projection.width, projection.height),
            previousJitterX, previousJitterY, renderExtent,
            previousCameraCompensationX, previousCameraCompensationY);
        std::array<Mat4, MAX_PREV_MVP_PASSES> framePrevMvps = {};
        framePrevMvps[0] = previousMainViewProjection;
        const Buffer& overlayBuffer = overlayBuffers[currentFrame];
        const Portal mirror = snapshot.mirrorSurface;
        const auto drawVisibleRoomSections = [&](const Mat4& viewProjection) {
            const std::size_t sectionCount =
                surfaceLighting.renderSections.size();
            std::vector<std::uint8_t> visible(sectionCount, 0u);
            // Visibility tests are read-only and independent. Workers never call
            // Vulkan or mutate Scene; the render thread records commands in order.
            engine::parallelFor(sectionCount, 64, [&](std::size_t index) {
                const RenderSection& section =
                    surfaceLighting.renderSections[index];
                visible[index] = boundsIntersectFrustum(
                    section.minimum, section.maximum, viewProjection) ? 1u : 0u;
            });
            for (std::size_t index = 0; index < sectionCount; ++index) {
                if (visible[index] == 0u) continue;
                const RenderSection& section =
                    surfaceLighting.renderSections[index];
                if (section.room < 0 ||
                    section.room >= static_cast<int>(MAX_RENDER_ROOMS) ||
                    section.offset < surfaceLighting.roomOffsets[section.room]) {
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
                if (!roomIntersectsSnapshotFrustum(
                        static_cast<int>(room), viewProjection,
                        snapshot, snapshotRoomBounds)) {
                    continue;
                }
                const Buffer& buffer = dynamicBuffers[currentFrame][room];
                if (buffer.vertexCount == 0) continue;
                bindBuffer(commandBuffer, buffer);
                vkCmdDraw(commandBuffer, buffer.vertexCount, 1, 0, 0);
            }
        };
        const auto drawVisibleInstancedPrimitives = [&](
            const Mat4& viewProjection,
            VkPipeline pipeline,
            const Vec3& clipNormal,
            double clipDistance,
            bool clipEnabled,
            const Vec3& viewCameraPosition,
            std::uint32_t passIndex) {
            const auto& frameInstances = gpuInstanceFrames[currentFrame];
            if (frameInstances.instances.empty() || frameInstances.batches.empty())
                return;

            vkCmdBindPipeline(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            pushConstants(
                commandBuffer, viewProjection, clipNormal, clipDistance,
                clipEnabled, viewCameraPosition, passIndex);

            std::uint32_t boundPrimitive = std::numeric_limits<std::uint32_t>::max();
            VkBuffer boundVertexBuffer = VK_NULL_HANDLE;
            VkBuffer boundIndexBuffer = VK_NULL_HANDLE;
            for (const auto& batch : frameInstances.batches) {
                if (batch.instanceCount == 0 || batch.key.translucent) continue;
                const std::size_t room = static_cast<std::size_t>(batch.key.room);
                if (room >= MAX_RENDER_ROOMS ||
                    !roomIntersectsSnapshotFrustum(
                        batch.key.room, viewProjection, snapshot,
                        snapshotRoomBounds)) {
                    continue;
                }

                const Buffer* vertexBuffer = nullptr;
                const Buffer* indexBuffer = nullptr;
                std::uint32_t indexCount = 0;
                if (batch.key.primitive <
                    builtinInstancedVertexBuffers.size()) {
                    const std::uint32_t primitive = batch.key.primitive;
                    vertexBuffer = &builtinInstancedVertexBuffers[primitive];
                    indexBuffer = &builtinInstancedIndexBuffers[primitive];
                    indexCount = builtinInstancedIndexCounts[primitive];
                } else if (batch.key.primitive ==
                           static_cast<std::uint8_t>(DynamicPrimitive::Mesh)) {
                    const DynamicGpuMeshKey key{
                        batch.key.geometryIdentity,
                        batch.key.geometryRevision,
                        batch.key.detailRevision};
                    const auto found = dynamicGpuMeshCache.find(key);
                    if (found == dynamicGpuMeshCache.end() ||
                        found->second.preparedFrame !=
                            gpuInstanceFrames[currentFrame].frameId) {
                        continue;
                    }
                    vertexBuffer = &found->second.vertices;
                    indexBuffer = &found->second.indices;
                    indexCount = found->second.indexCount;
                } else {
                    continue;
                }

                if (!vertexBuffer || !indexBuffer ||
                    vertexBuffer->handle == VK_NULL_HANDLE ||
                    indexBuffer->handle == VK_NULL_HANDLE || indexCount == 0) {
                    continue;
                }

                if (boundPrimitive != batch.key.primitive ||
                    boundVertexBuffer != vertexBuffer->handle ||
                    boundIndexBuffer != indexBuffer->handle) {
                    bindBuffer(commandBuffer, *vertexBuffer);
                    vkCmdBindIndexBuffer(
                        commandBuffer, indexBuffer->handle, 0, VK_INDEX_TYPE_UINT32);
                    boundPrimitive = batch.key.primitive;
                    boundVertexBuffer = vertexBuffer->handle;
                    boundIndexBuffer = indexBuffer->handle;
                }
                vkCmdDrawIndexed(
                    commandBuffer,
                    indexCount,
                    batch.instanceCount,
                    0,
                    0,
                    batch.firstInstance);
            }
        };
        const auto drawVisibleTranslucentSections =
            [&](const Mat4& viewProjection) {
                for (std::size_t room = 0; room < MAX_RENDER_ROOMS; ++room) {
                    if (!roomIntersectsSnapshotFrustum(
                            static_cast<int>(room), viewProjection,
                            snapshot, snapshotRoomBounds)) {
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
            cameraPosition, 0u);
        const bool editorWorld =
            snapshot.mapId == static_cast<std::uint32_t>(TestMap::EditorWorld);
        if (!editorWorld && gpuCullEnabled) {
            drawGpuCulledRoomSections(commandBuffer, currentFrame);
        } else if (!editorWorld) {
            drawVisibleRoomSections(mainViewProjection);
        }
        drawVisibleDynamicSections(mainViewProjection);
        drawVisibleInstancedPrimitives(
            mainViewProjection, instancedPipeline, Vec3(), 0.0, false,
            cameraPosition, 0u);

        vkCmdBindPipeline(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            translucentPipeline);
        pushConstants(
            commandBuffer, mainViewProjection, Vec3(), 0.0, false,
            cameraPosition, 0u);
        drawVisibleTranslucentSections(mainViewProjection);

        if (!editorWorld && glassBuffer.vertexCount > 0) {
            vkCmdBindPipeline(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, glassPipeline);
            bindBuffer(commandBuffer, glassBuffer);
            pushConstants(
                commandBuffer, mainViewProjection, Vec3(), 0.0, false,
                cameraPosition, 0u);
            vkCmdDraw(commandBuffer, glassBuffer.vertexCount, 1, 0, 0);
        }

        const Vec3 mirrorNormal(
            std::sin(mirror.yaw), 0.0, std::cos(mirror.yaw));
        const std::optional<VkRect2D> mirrorRect =
            portalDepthRect(mirror, mainViewProjection);
        if (mirrorBuffer.vertexCount > 0 && mirrorRect) {
            vkCmdBindPipeline(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                portalMaskPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK, 3);
            bindBuffer(commandBuffer, mirrorBuffer);
            pushConstants(
                commandBuffer, mainViewProjection, Vec3(), 0.0, false,
                cameraPosition, 0u);
            vkCmdDraw(commandBuffer, mirrorBuffer.vertexCount, 1, 0, 0);
            clearPortalDepth(commandBuffer, mirror, mainViewProjection);

            const Vec3 reflectedPosition =
                reflectPoint(cameraPosition, mirror.center, mirrorNormal);
            const CameraFrame reflectedCamera = {
                reflectVector(camera.forward, mirrorNormal),
                reflectVector(camera.right, mirrorNormal),
                reflectVector(camera.up, mirrorNormal)
            };
            const Mat4 mirrorViewProjection = applyJitter(
                makeViewProjection(
                    reflectedPosition, reflectedCamera,
                    projection.width, projection.height),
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
                    projection.width, projection.height),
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
            drawVisibleInstancedPrimitives(
                mirrorViewProjection, instancedPortalPipeline,
                mirrorNormal, mirrorClipDistance, true,
                reflectedPosition, 1u);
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
            if (glassBuffer.vertexCount > 0) {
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
            }
            setFullScissor();
        }

        for (std::size_t i = 0; i < 2; ++i) {
            const Portal& entry = snapshot.portalSystem.portal(i);
            const Portal& exit = snapshot.portalSystem.portal(i ^ 1u);
            const std::optional<VkRect2D> portalRect =
                portalDepthRect(entry, mainViewProjection);
            // Each portal owns six vertices in the optional static portal mesh.
            if (portalBuffer.vertexCount < (i + 1) * 6 || !portalRect) continue;

            vkCmdBindPipeline(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, portalMaskPipeline);
            vkCmdSetStencilReference(
                commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK,
                static_cast<std::uint32_t>(i + 1));
            bindBuffer(commandBuffer, portalBuffer);
            pushConstants(
                commandBuffer, mainViewProjection, Vec3(), 0.0, false,
                cameraPosition, 0u);
            vkCmdDraw(
                commandBuffer, 6, 1,
                static_cast<std::uint32_t>(i * 6), 0);
            clearPortalDepth(commandBuffer, entry, mainViewProjection);

            const Vec3 remotePosition =
                snapshot.portalSystem.mapPosition(cameraPosition, i);
            const CameraFrame remoteCamera = {
                snapshot.portalSystem.mapDirection(camera.forward, i),
                snapshot.portalSystem.mapDirection(camera.right, i),
                snapshot.portalSystem.mapDirection(camera.up, i)
            };
            const Mat4 remoteViewProjection = applyJitter(makeViewProjection(
                remotePosition, remoteCamera,
                projection.width, projection.height),
                jitterX, jitterY, renderExtent,
                currentCameraCompensation[0], currentCameraCompensation[1]);
            // Cámara virtual del portal en el fotograma anterior: usa la pose
            // ANTERIOR de los portales (si se han movido, la velocidad
            // aparente de lo visto a través de ellos sigue siendo correcta).
            const PortalSystem& previousPortalPose =
                hasPreviousPortals ? previousPortals : snapshot.portalSystem;
            const Vec3 previousRemotePosition =
                previousPortalPose.mapPosition(temporalPreviousPosition, i);
            const CameraFrame previousRemoteCamera = {
                previousPortalPose.mapDirection(temporalPreviousCamera.forward, i),
                previousPortalPose.mapDirection(temporalPreviousCamera.right, i),
                previousPortalPose.mapDirection(temporalPreviousCamera.up, i)
            };
            const Mat4 previousRemoteViewProjection = applyJitter(
                makeViewProjection(
                    previousRemotePosition, previousRemoteCamera,
                    projection.width, projection.height),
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
            drawVisibleInstancedPrimitives(
                remoteViewProjection, instancedPortalPipeline,
                clipNormal, clipDistance, true,
                remotePosition, portalPassIndex);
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
            if (glassBuffer.vertexCount > 0) {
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
            }
            setFullScissor();
        }

        skinningExecutor.recordDraw(
            commandBuffer, currentFrame, renderExtent,
            mainViewProjection.values, framePrevMvps[0].values);
        vkCmdNextSubpass(commandBuffer, VK_SUBPASS_CONTENTS_INLINE);
        const CameraFrame particleCamera = camera;
        const float particleRight[3] = {
            static_cast<float>(particleCamera.right.x),
            static_cast<float>(particleCamera.right.y),
            static_cast<float>(particleCamera.right.z)
        };
        const float particleUp[3] = {
            static_cast<float>(particleCamera.up.x),
            static_cast<float>(particleCamera.up.y),
            static_cast<float>(particleCamera.up.z)
        };
        particleExecutor.recordDraw(
            commandBuffer, imageIndex, renderExtent,
            mainViewProjection.values, particleRight, particleUp);
        vkCmdEndRenderPass(commandBuffer);
        endDebugLabel(commandBuffer);
        writeTimestamp(commandBuffer, currentFrame, 2);

        taauPass.record(
            commandBuffer, imageIndex, readIdx, writeIdx,
            jitterX, jitterY, previousJitterX, previousJitterY,
            taauHistoryValid, taauDebugMode);

        writeTimestamp(commandBuffer, currentFrame, 3);
        const bool usePostFx =
            taauDebugMode == 0u && postFxExecutor &&
            postFxExecutor->passCount() > 0;
        if (usePostFx) {
            postFxExecutor->record(
                commandBuffer, imageIndex,
                static_cast<std::uint32_t>(currentFrame), writeIdx,
                static_cast<std::uint32_t>(taaFrameCounter),
                static_cast<float>(snapshot.exposure),
                timestampQueryPools[currentFrame], GPU_TIMESTAMP_BASE_COUNT,
                frameSerial);
        } else {
            const std::size_t passCount =
                postFxExecutor ? postFxExecutor->passCount() : 0;
            for (std::size_t i = 0; i < passCount; ++i) {
                const std::uint32_t firstQuery =
                    GPU_TIMESTAMP_BASE_COUNT +
                    static_cast<std::uint32_t>(i * 2);
                writeTimestamp(commandBuffer, currentFrame, firstQuery);
                writeTimestamp(commandBuffer, currentFrame, firstQuery + 1);
            }
        }

        // The graph tracks postColor's attachment write -> FXAA sampled read.
        // This memory dependency is distinct from the render pass layout change.
        if (usePostFx) {
            postFxExecutor->recordFinalCompositeBarrier(commandBuffer);
        }

        // Presentación y HUD; los diagnósticos TAAU mantienen el camino directo.
        renderBegin.renderPass = fxaaRenderPass;
        renderBegin.framebuffer = fxaaFramebuffers[imageIndex];
        renderBegin.renderArea.extent = extent;
        renderBegin.clearValueCount = 0;
        renderBegin.pClearValues = nullptr;
        beginDebugLabel(
            commandBuffer, "Postprocess + FXAA + HUD", {0.8f, 0.4f, 0.1f, 1.0f});
        vkCmdBeginRenderPass(commandBuffer, &renderBegin, VK_SUBPASS_CONTENTS_INLINE);
        viewport.width = static_cast<float>(extent.width);
        viewport.height = static_cast<float>(extent.height);
        scissor.extent = extent;
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, fxaaPipeline);
        const VkDescriptorSet fxaaDescriptorSet =
            postFxExecutor->fxaaDescriptorSet(
                imageIndex, currentFrame, usePostFx ? 0u : writeIdx + 1u,
                frameSerial);
        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            fxaaPipelineLayout,
            0,
            1,
            &fxaaDescriptorSet,
            0,
            nullptr);
        const PostProcessPushConstants postProcessConstants = {
            static_cast<float>(snapshot.exposure),
            taauDebugMode,
            fxaaEnabled ? 1u : 0u,
            usePostFx ? 2u : 0u,
            {0.0f, 0.0f, 1.0f, 1.0f}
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
        const WidgetTexture& uiTexture=widgetTextures[currentFrame];
        if(uiTexture.initialized&&widgetPipeline!=VK_NULL_HANDLE){
            vkCmdBindPipeline(commandBuffer,VK_PIPELINE_BIND_POINT_GRAPHICS,widgetPipeline);
            vkCmdBindDescriptorSets(commandBuffer,VK_PIPELINE_BIND_POINT_GRAPHICS,
                widgetPipelineLayout,0,1,&widgetDescriptorSets[currentFrame],0,nullptr);
            vkCmdDraw(commandBuffer,3,1,0,0);
        }
        vkCmdEndRenderPass(commandBuffer);
        endDebugLabel(commandBuffer);
        writeTimestamp(commandBuffer, currentFrame, 4);
        uploadPrevMvps(currentFrame, framePrevMvps);
        if(captureRequested&&captureSupported&&captureBuffer!=VK_NULL_HANDLE){
            VkImageMemoryBarrier toTransfer={};toTransfer.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toTransfer.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;toTransfer.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
            toTransfer.oldLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;toTransfer.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            toTransfer.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;toTransfer.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            toTransfer.image=swapchainImages[imageIndex];toTransfer.subresourceRange.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
            toTransfer.subresourceRange.levelCount=1;toTransfer.subresourceRange.layerCount=1;
            vkCmdPipelineBarrier(commandBuffer,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,0,nullptr,0,nullptr,1,&toTransfer);
            VkBufferImageCopy copy={};copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
            copy.imageSubresource.layerCount=1;copy.imageExtent={extent.width,extent.height,1};
            vkCmdCopyImageToBuffer(commandBuffer,swapchainImages[imageIndex],VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,captureBuffer,1,&copy);
            VkBufferMemoryBarrier toHost={};toHost.sType=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            toHost.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;toHost.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
            toHost.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;toHost.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            toHost.buffer=captureBuffer;toHost.size=captureBufferSize;
            vkCmdPipelineBarrier(commandBuffer,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                0,0,nullptr,1,&toHost,0,nullptr);
            VkImageMemoryBarrier toPresent={};toPresent.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toPresent.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;toPresent.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            toPresent.newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;toPresent.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            toPresent.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;toPresent.image=swapchainImages[imageIndex];
            toPresent.subresourceRange=toTransfer.subresourceRange;
            vkCmdPipelineBarrier(commandBuffer,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                0,0,nullptr,0,nullptr,1,&toPresent);
        }
        checkVk(vkEndCommandBuffer(commandBuffer), "vkEndCommandBuffer");
    }

    void markFenceCompleted(VkFence fence) noexcept {
        if (fence == VK_NULL_HANDLE) return;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            if (frames[i].inFlight == fence) {
                completedGpuSerial = std::max(
                    completedGpuSerial, frameSubmittedSerials[i]);
                return;
            }
        }
    }

    std::uint64_t pendingGpuSubmissionSerial() const {
        if (nextGpuSubmissionSerial == 0 ||
            nextGpuSubmissionSerial == std::numeric_limits<std::uint64_t>::max()) {
            throw std::overflow_error("Vulkan GPU submission serial exhausted");
        }
        return nextGpuSubmissionSerial;
    }

    void commitGpuSubmissionSerial(std::uint64_t serial) {
        if (serial != nextGpuSubmissionSerial) {
            throw std::logic_error("Vulkan GPU submission serial was committed out of order");
        }
        lastSubmittedGpuSerial = serial;
        ++nextGpuSubmissionSerial;
    }

    void recreateSwapchain() {
        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        while (width == 0 || height == 0) {
            glfwWaitEvents();
            glfwGetFramebufferSize(window, &width, &height);
        }

        for (const FrameSync& frame : frames) {
            if (frame.inFlight != VK_NULL_HANDLE) {
                checkVk(
                    vkWaitForFences(
                        device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX),
                    "vkWaitForFences(swapchain resize)");
                markFenceCompleted(frame.inFlight);
            }
        }
        checkVk(
            vkQueueWaitIdle(presentQueue),
            "vkQueueWaitIdle(swapchain presentation)");
        completedGpuSerial = std::max(
            completedGpuSerial, lastSubmittedGpuSerial);
        resourceCatalog.collect(completedGpuSerial);
        destroySwapchainResources();
        createSwapchainResources();
    }

    void setEditorRenderScale(std::uint32_t scaleIndex) {
        const std::size_t clamped = std::min<std::size_t>(
            scaleIndex, INTERNAL_RENDER_SCALES.size() - 1);
        editorRenderScaleLocked = true;
        if (clamped == internalRenderScaleIndex) return;
        internalRenderScaleIndex = clamped;
        taauHistoryValid = false;
        if (initialized) recreateSwapchain();
    }

    void setEditorFxaaEnabled(bool enabled) noexcept {
        fxaaEnabled = enabled;
    }

    void setEditorFpsVisible(bool visible) noexcept {
        showFps = visible;
    }

    void setEditorFogEnabled(bool enabled) noexcept {
        editorFogEnabled = enabled;
        lightingInitialized = false;
    }

    void setEditorTaauDebugMode(std::uint32_t mode) noexcept {
        const std::uint32_t clamped = std::min<std::uint32_t>(mode, 2u);
        if (taauDebugMode == clamped) return;
        taauDebugMode = clamped;
        taauHistoryValid = false;
    }

    void draw(
        const rpge::render::RenderSnapshot& snapshot,
        int framebufferWidth,
        int framebufferHeight,
        int fps) {
        if (!initialized || framebufferWidth <= 0 || framebufferHeight <= 0) return;

        // Debug and quality switches are driven by editor IPC, not game-window hotkeys.
        const bool resolutionKeyDown = false;
        const bool taauDebugKeyDown = false;
        if (taauDebugKeyDown && !taauDebugKeyWasDown) {
            taauDebugMode = (taauDebugMode + 1u) % 3u;
            taauHistoryValid = false;
        }
        taauDebugKeyWasDown = taauDebugKeyDown;

        const bool fxaaToggleKeyDown = false;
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
        markFenceCompleted(frame.inFlight);
        resourceCatalog.collect(completedGpuSerial);
        releaseDeferredStaging(currentFrame);
        if (collectGpuTimings(currentFrame) && !editorRenderScaleLocked) {
            const auto quality = adaptiveRenderQuality.observe(frameGpuMilliseconds);
            const std::size_t nextScaleIndex = std::min<std::size_t>(
                quality.level, INTERNAL_RENDER_SCALES.size() - 1);
            if (quality.changed && nextScaleIndex != internalRenderScaleIndex) {
                internalRenderScaleIndex = nextScaleIndex;
                // The old temporal history has a different render extent.
                // Never reproject it across a resolution change.
                taauHistoryValid = false;
                recreateSwapchain();
                return;
            }
        }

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
            markFenceCompleted(imagesInFlight[imageIndex]);
            resourceCatalog.collect(completedGpuSerial);
        }
        imagesInFlight[imageIndex] = frame.inFlight;

        checkVk(
            vkResetCommandBuffer(frame.commandBuffer, 0),
            "vkResetCommandBuffer");
        uploadCpuMilliseconds = 0.0;
        const Clock::time_point preparationStart = Clock::now();
        updateSceneLighting(snapshot, currentFrame);
        refreshEnvironment(snapshot);
        updateLightingBuffer(snapshot, currentFrame);
        uploadRenderInstances(currentFrame, snapshot);
        updateOverlay(snapshot, fps, currentFrame);
        if (snapshot.hasParticleInput) {
            pendingParticleEmit = snapshot.particleEmit;
            pendingParticleUpdate = snapshot.particleUpdate;
            hasPendingParticleInput = true;
        }
        if(captureRequested&&captureSupported)ensureCaptureBuffer();
        const std::uint64_t frameSerial = pendingGpuSubmissionSerial();
        recordCommands(frame.commandBuffer, imageIndex, snapshot, frameSerial);
        hasPendingParticleInput = false;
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
        if (imageIndex >= presentReadySemaphores.size() ||
            presentReadySemaphores[imageIndex] == VK_NULL_HANDLE) {
            throw std::runtime_error("No present-ready semaphore for the acquired swapchain image.");
        }
        const VkSemaphore presentReady = presentReadySemaphores[imageIndex];
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &presentReady;
        checkVk(
            vkQueueSubmit(graphicsQueue, 1, &submit, frame.inFlight),
            "vkQueueSubmit");
        rpge::render::GpuInstanceBatcher::commitSubmittedFrame(
            gpuInstancedTransformHistory);
        commitGpuSubmissionSerial(frameSerial);
        frameSubmittedSerials[currentFrame] = frameSerial;
        if(captureRequested&&captureSupported){
            checkVk(vkWaitForFences(device,1,&frame.inFlight,VK_TRUE,UINT64_MAX),
                    "vkWaitForFences(frame capture)");
            markFenceCompleted(frame.inFlight);
            resourceCatalog.collect(completedGpuSerial);
            publishCapturedFrame();
        }
        timestampQueriesSubmitted[currentFrame] =
            timestampQueryPools[currentFrame] != VK_NULL_HANDLE;
        ++taaFrameCounter;
        taauPass.markHistoryInitialized();
        taauHistoryValid = taauDebugMode == 0u;
        previousCameraPosition = Vec3(
            snapshot.cameraPosition[0], snapshot.cameraPosition[1],
            snapshot.cameraPosition[2]);
        previousCameraFrame = CameraFrame{
            Vec3(snapshot.cameraForward[0], snapshot.cameraForward[1], snapshot.cameraForward[2]),
            Vec3(snapshot.cameraRight[0], snapshot.cameraRight[1], snapshot.cameraRight[2]),
            Vec3(snapshot.cameraUp[0], snapshot.cameraUp[1], snapshot.cameraUp[2])};
        previousCameraCompensationX = pendingCameraCompensationX;
        previousCameraCompensationY = pendingCameraCompensationY;
        hasPreviousCamera = true;
        // Historial de objetos dinámicos y portales para los motion vectors.
        objectMotion.propCenters.clear();
        objectMotion.propCenters.reserve(snapshot.movingObjects.size());
        for (const auto& object : snapshot.movingObjects) {
            objectMotion.propCenters.emplace(object.stableId, Vec3(
                object.position[0], object.position[1], object.position[2]));
        }
        objectMotion.lightPositions.clear();
        objectMotion.lightPositions.reserve(snapshot.movingLights.size());
        for (const auto& light : snapshot.movingLights) {
            objectMotion.lightPositions.emplace(light.stableId, Vec3(
                light.position[0], light.position[1], light.position[2]));
        }
        objectMotion.valid = true;
        previousPortals = snapshot.portalSystem;
        hasPreviousPortals = true;

        VkPresentInfoKHR present = {};
        present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &presentReady;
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

void VulkanRenderer::initialize(GLFWwindow* window, const Scene& scene) {
    impl_->initialize(window, scene);
}

void VulkanRenderer::draw(
    const rpge::render::RenderSnapshot& snapshot,
    int framebufferWidth,
    int framebufferHeight,
    int fps) {
    impl_->draw(snapshot, framebufferWidth, framebufferHeight, fps);
}

void VulkanRenderer::setEditorRenderScale(std::uint32_t scaleIndex) {
    impl_->setEditorRenderScale(scaleIndex);
}

void VulkanRenderer::setEditorFxaaEnabled(bool enabled) {
    impl_->setEditorFxaaEnabled(enabled);
}

void VulkanRenderer::setEditorFpsVisible(bool visible) {
    impl_->setEditorFpsVisible(visible);
}

void VulkanRenderer::setEditorFogEnabled(bool enabled) {
    impl_->setEditorFogEnabled(enabled);
}

void VulkanRenderer::setEditorTaauDebugMode(std::uint32_t mode) {
    impl_->setEditorTaauDebugMode(mode);
}

void VulkanRenderer::setWidgetFrame(const std::vector<std::uint8_t>& rgba8,
                                    std::uint32_t width,std::uint32_t height,
                                    std::uint64_t revision){
    if(!width||!height||width>1920||height>1080||
       static_cast<std::uint64_t>(width)*height*4u!=rgba8.size()||
       revision<=impl_->pendingWidgetRevision)return;
    impl_->pendingWidgetPixels=rgba8;
    impl_->pendingWidgetWidth=width;impl_->pendingWidgetHeight=height;
    impl_->pendingWidgetRevision=revision;
}

void VulkanRenderer::setGpuParticleFrameInput(
    const particles::GpuEmitParams& emit,
    const particles::GpuUpdateParams& update) {
    impl_->pendingParticleEmit = emit;
    impl_->pendingParticleUpdate = update;
    impl_->hasPendingParticleInput = true;
}

bool VulkanRenderer::requestFrameCapture(){if(!impl_->initialized||!impl_->captureSupported)return false;impl_->captureRequested=true;return true;}
bool VulkanRenderer::captureFrame(std::vector<std::uint8_t>& rgba8,int& width,int& height) const{if(impl_->capturedFrameBytes.empty())return false;rgba8=impl_->capturedFrameBytes;width=impl_->capturedFrameWidth;height=impl_->capturedFrameHeight;return true;}
bool VulkanRenderer::supportsFrameCapture() const{return impl_->captureSupported;}
bool VulkanRenderer::supportsGpuParticleRendering() const {
    return impl_->particleExecutor.supported();
}

std::string VulkanRenderer::gpuParticleFallbackReason() const {
    if (impl_->particleExecutor.supported()) return {};
    if (impl_->particleExecutor.fallbackReason().empty()) {
        return "GPU particle resources are not initialized";
    }
    return impl_->particleExecutor.fallbackReason();
}
