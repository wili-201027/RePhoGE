#pragma once

#include "modules/particles/ParticleGpuLayout.h"
#include "render/VulkanResourceCatalog.h"

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace VulkanRendererInternal {

class VulkanParticleExecutor {
public:
    VulkanParticleExecutor() = default;
    ~VulkanParticleExecutor();

    VulkanParticleExecutor(const VulkanParticleExecutor&) = delete;
    VulkanParticleExecutor& operator=(const VulkanParticleExecutor&) = delete;

    void initialize(
        VkPhysicalDevice physicalDevice,
        VkDevice device,
        std::uint32_t graphicsQueueFamily,
        const std::string& shaderDirectory,
        std::uint32_t maxParticles,
        rpge::render::VulkanResourceCatalog* resourceCatalog = nullptr);
    void createRenderResources(
        VkRenderPass renderPass,
        const std::vector<VkImageView>& depthViews,
        VkExtent2D extent,
        const std::string& shaderDirectory);
    void destroyRenderResources();
    void destroy();

    bool supported() const { return computeSupported_ && renderSupported_; }
    bool computeSupported() const { return computeSupported_; }
    const std::string& fallbackReason() const { return fallbackReason_; }
    std::uint32_t capacity() const { return maxParticles_; }

    void recordCompute(
        VkCommandBuffer commandBuffer,
        const particles::GpuEmitParams& emit,
        const particles::GpuUpdateParams& update,
        std::uint64_t frameSerial) const;
    void recordDraw(
        VkCommandBuffer commandBuffer,
        std::uint32_t imageIndex,
        VkExtent2D extent,
        const float viewProjection[16],
        const float cameraRight[3],
        const float cameraUp[3]) const;

private:
    struct Buffer {
        VkBuffer handle = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        rpge::render::ResourceHandle catalogResource;
    };

    struct DrawPushConstants {
        float viewProjection[16];
        float cameraRight[4];
        float cameraUp[4];
    };
    static_assert(sizeof(DrawPushConstants) == 96, "Unexpected particle push constants");

    rpge::render::VulkanResourceCatalog* resourceCatalog_ = nullptr;
    std::uint64_t lastUseSerial_ = 0;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    std::uint32_t maxParticles_ = 0;
    bool computeSupported_ = false;
    bool renderSupported_ = false;
    std::string fallbackReason_;

    Buffer particles_;
    Buffer freeList_;
    Buffer indirect_;
    VkDescriptorSetLayout computeSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool computeDescriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet computeSet_ = VK_NULL_HANDLE;
    VkPipelineLayout computePipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline emitPipeline_ = VK_NULL_HANDLE;
    VkPipeline updatePipeline_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout drawSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool drawDescriptorPool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> drawDescriptorSets_;
    VkPipelineLayout drawPipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline drawPipeline_ = VK_NULL_HANDLE;
    VkExtent2D drawExtent_ = {};

    std::uint32_t findMemoryType(
        std::uint32_t typeFilter,
        VkMemoryPropertyFlags properties) const;
    Buffer createHostBuffer(
        VkDeviceSize size,
        VkBufferUsageFlags usage,
        const char* catalogKey);
    VkShaderModule createShaderModule(const std::string& path) const;
    VkPipeline createComputePipeline(
        const std::string& path,
        VkPipelineLayout layout) const;
    void createComputeResources(const std::string& shaderDirectory);
    void createDrawPipeline(
        VkRenderPass renderPass,
        const std::string& shaderDirectory);
    void destroyBuffer(Buffer& buffer);
};

}  // namespace VulkanRendererInternal
