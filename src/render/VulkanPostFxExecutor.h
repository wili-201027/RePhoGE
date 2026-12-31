#pragma once

#include <vulkan/vulkan.h>

#include "render/VulkanResourceCatalog.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class VulkanPostFxExecutor {
public:
    struct Config {
        VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkRenderPass renderPass = VK_NULL_HANDLE;
        VkFormat colorFormat = VK_FORMAT_UNDEFINED;
        VkExtent2D extent = {};
        VkExtent2D taauHistoryExtent = {};
        VkExtent2D depthExtent = {};
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSetLayout fxaaDescriptorSetLayout = VK_NULL_HANDLE;
        std::size_t swapchainImageCount = 0;
        std::size_t frameCount = 0;
        std::array<VkImageView, 2> taauHistoryViews = {};
        std::vector<VkImageView> depthViews;
        rpge::render::VulkanResourceCatalog* resourceCatalog = nullptr;
        std::uint64_t retireAfterSerial = 0;
    };

    explicit VulkanPostFxExecutor(Config config);
    ~VulkanPostFxExecutor();

    VulkanPostFxExecutor(const VulkanPostFxExecutor&) = delete;
    VulkanPostFxExecutor& operator=(const VulkanPostFxExecutor&) = delete;

    void record(
        VkCommandBuffer commandBuffer,
        std::uint32_t imageIndex,
        std::uint32_t frameIndex,
        std::uint32_t historyIndex,
        std::uint32_t frameCounter,
        float exposure,
        VkQueryPool timestampPool,
        std::uint32_t timestampBase,
        std::uint64_t frameSerial = 0) const;

    // Orders the final postColor read before the renderer's FXAA/presentation pass.
    void recordFinalCompositeBarrier(VkCommandBuffer commandBuffer) const;

    VkDescriptorSet fxaaDescriptorSet(
        std::size_t imageIndex,
        std::size_t frameIndex,
        std::size_t sourceIndex,
        std::uint64_t frameSerial = 0) const;
    void setRetireAfterSerial(std::uint64_t completedSerial) noexcept;
    std::size_t passCount() const;
    std::size_t logicalTargetCount() const;
    std::size_t physicalTargetCount() const;
    const std::string& passName(std::size_t index) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
