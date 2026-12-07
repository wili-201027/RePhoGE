#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace VulkanRendererInternal {

class VulkanTaauPass {
public:
    static constexpr std::size_t HISTORY_COUNT = 2;

    struct Config {
        VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkFormat colorFormat = VK_FORMAT_UNDEFINED;
        VkExtent2D renderExtent{};
        VkExtent2D outputExtent{};
        std::vector<VkImageView> sceneColorViews;
        std::vector<VkImageView> depthViews;
        std::vector<VkImageView> velocityViews;
        std::string shaderDirectory;
    };

    VulkanTaauPass() = default;
    ~VulkanTaauPass();
    VulkanTaauPass(const VulkanTaauPass&) = delete;
    VulkanTaauPass& operator=(const VulkanTaauPass&) = delete;

    void initialize(Config config);
    void destroy();

    VkRenderPass renderPass() const { return renderPass_; }
    VkImageView historyView(std::size_t index) const;
    VkExtent2D outputExtent() const { return config_.outputExtent; }
    bool historyInitialized() const { return historyInitialized_; }
    void markHistoryInitialized() { historyInitialized_ = true; }

    void recordPrepareHistory(VkCommandBuffer commandBuffer) const;
    void record(
        VkCommandBuffer commandBuffer,
        std::uint32_t imageIndex,
        std::uint32_t readIndex,
        std::uint32_t writeIndex,
        float jitterX,
        float jitterY,
        float previousJitterX,
        float previousJitterY,
        bool historyValid,
        std::uint32_t debugMode) const;

private:
    struct ColorTarget {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    struct PushConstants {
        float jitterLowRes[2];
        float previousJitterLowRes[2];
        float lowResSize[2];
        float highResSize[2];
        std::uint32_t historyValid;
        std::uint32_t debugMode;
    };
    static_assert(sizeof(PushConstants) == 40, "Unexpected TAAU push constant size");

    Config config_{};
    std::array<ColorTarget, HISTORY_COUNT> history_{};
    std::array<VkFramebuffer, HISTORY_COUNT> framebuffers_{};
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> descriptorSets_;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    bool historyInitialized_ = false;

    std::uint32_t findMemoryType(
        std::uint32_t typeFilter,
        VkMemoryPropertyFlags properties) const;
    VkShaderModule createShaderModule(const std::string& path) const;
    void createHistoryImages();
    void createRenderPass();
    void createDescriptors();
    void createFramebuffers();
    void createPipeline();
    void destroyTarget(ColorTarget& target);
};

}  // namespace VulkanRendererInternal
