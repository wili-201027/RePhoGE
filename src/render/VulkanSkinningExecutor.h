#pragma once

#include "modules/animation/Skinning.h"
#include "render/VulkanResourceCatalog.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace VulkanRendererInternal {

class VulkanSkinningExecutor {
public:
    static constexpr std::size_t FRAME_COUNT = 2;

    VulkanSkinningExecutor() = default;
    ~VulkanSkinningExecutor();
    VulkanSkinningExecutor(const VulkanSkinningExecutor&) = delete;
    VulkanSkinningExecutor& operator=(const VulkanSkinningExecutor&) = delete;

    void initialize(
        VkPhysicalDevice physicalDevice,
        VkDevice device,
        std::uint32_t graphicsQueueFamily,
        const std::string& shaderDirectory,
        rpge::render::VulkanResourceCatalog* resourceCatalog = nullptr);
    void createRenderResources(
        VkRenderPass renderPass,
        const std::string& shaderDirectory);
    void destroyRenderResources();
    void destroy();

    bool initialized() const { return initialized_; }
    bool computeSupported() const { return computeSupported_; }
    bool renderSupported() const { return renderSupported_; }
    const std::string& fallbackReason() const { return fallbackReason_; }

    void recordCompute(
        VkCommandBuffer commandBuffer,
        std::size_t frameIndex,
        const std::vector<anim::SkinVertex>& vertices,
        const std::vector<anim::SkinMatrix>& currentPalette,
        const std::vector<anim::SkinMatrix>& previousPalette,
        std::uint64_t frameSerial);
    void recordDraw(
        VkCommandBuffer commandBuffer,
        std::size_t frameIndex,
        VkExtent2D extent,
        const float currentMvp[16],
        const float previousMvp[16]);

private:
    static constexpr std::uint32_t MAX_VERTICES = 4096;
    static constexpr std::uint32_t MAX_JOINTS = 128;
    static constexpr std::uint32_t LOCAL_SIZE = 64;

    struct Buffer {
        VkBuffer handle = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        rpge::render::ResourceHandle catalogResource;
    };

    struct alignas(16) DrawUniform {
        std::array<float, 16> currentMvp{};
        std::array<float, 16> previousMvp{};
        std::array<float, 4> color{};
    };
    static_assert(sizeof(DrawUniform) == 144, "Unexpected skinning draw uniform layout");

    struct Frame {
        Buffer input;
        Buffer currentPalette;
        Buffer previousPalette;
        Buffer output;
        Buffer drawUniform;
        VkDescriptorSet computeSet = VK_NULL_HANDLE;
        VkDescriptorSet drawSet = VK_NULL_HANDLE;
        std::uint32_t vertexCount = 0;
    };

    rpge::render::VulkanResourceCatalog* resourceCatalog_ = nullptr;
    std::uint64_t lastUseSerial_ = 0;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    std::array<Frame, FRAME_COUNT> frames_{};
    bool initialized_ = false;
    bool computeSupported_ = false;
    bool renderSupported_ = false;
    std::string fallbackReason_;
    VkDescriptorSetLayout computeSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool computeDescriptorPool_ = VK_NULL_HANDLE;
    VkPipelineLayout computePipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline computePipeline_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout drawSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool drawDescriptorPool_ = VK_NULL_HANDLE;
    VkPipelineLayout drawPipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline drawPipeline_ = VK_NULL_HANDLE;

    std::uint32_t findMemoryType(
        std::uint32_t typeFilter,
        VkMemoryPropertyFlags properties) const;
    Buffer createHostBuffer(
        VkDeviceSize size,
        VkBufferUsageFlags usage,
        const char* catalogKey);
    VkShaderModule createShaderModule(const std::string& path) const;
    VkPipeline createComputePipeline(const std::string& path) const;
    void createComputeResources(const std::string& shaderDirectory);
    void createDrawResources();
    void createDrawPipeline(VkRenderPass renderPass, const std::string& shaderDirectory);
    void destroyComputeResources();
    void destroyBuffer(Buffer& buffer);
};

}  // namespace VulkanRendererInternal
