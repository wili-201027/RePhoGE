#pragma once

#include "render/MaterialCache.h"
#include "render/RenderResourceManager.h"

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rpge::render {

// Owns Vulkan allocations referenced by generation-checked resource handles.
// All methods that touch VkDevice objects are renderer-thread operations.
// retire()/collect() make the GPU completion serial the lifetime boundary.
struct VulkanImageAliasDesc {
    std::string key;
    VkExtent2D extent = {};
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
};

class VulkanResourceCatalog {
public:
    VulkanResourceCatalog();
    ~VulkanResourceCatalog();

    VulkanResourceCatalog(const VulkanResourceCatalog&) = delete;
    VulkanResourceCatalog& operator=(const VulkanResourceCatalog&) = delete;

    void initialize(
        VkPhysicalDevice physicalDevice,
        VkDevice device,
        std::uint64_t residentBudgetBytes = 512ull << 20);

    ResourceHandle createImage(
        const std::string& key,
        VkExtent2D extent,
        VkFormat format,
        VkImageUsageFlags usage,
        VkImageAspectFlags aspect,
        std::uint64_t completedSerial);

    ResourceHandle createBuffer(
        const std::string& key,
        VkDeviceSize size,
        VkBufferUsageFlags usage,
        VkMemoryPropertyFlags memoryProperties,
        std::uint64_t completedSerial);

    // Creates distinct alias-capable VkImages and binds them to one allocation.
    // The operation is all-or-nothing; an empty result leaves no owned objects.
    std::vector<ResourceHandle> createAliasedImages(
        const std::string& allocationKey,
        const std::vector<VulkanImageAliasDesc>& images,
        std::uint64_t frameSerial);

    // Non-owning image views (TAAU history, depth targets, etc.) can still
    // participate in material identity and generation validation.
    ResourceHandle registerExternalImage(
        const std::string& key,
        VkImageView view,
        std::uint64_t estimatedBytes = 1);

    // Takes ownership of an already-created image, view and allocation.
    // On failure ownership remains with the caller.
    ResourceHandle adoptImage(
        const std::string& key,
        VkImage image,
        VkImageView view,
        VkDeviceMemory memory,
        std::uint64_t allocationBytes);

    // Takes ownership of an already-created buffer and allocation.
    // On failure ownership remains with the caller.
    ResourceHandle adoptBuffer(
        const std::string& key,
        VkBuffer buffer,
        VkDeviceMemory memory,
        std::uint64_t allocationBytes);

    VkImage image(ResourceHandle handle) const noexcept;
    VkImageView imageView(ResourceHandle handle) const noexcept;
    VkBuffer buffer(ResourceHandle handle) const noexcept;
    bool valid(ResourceHandle handle) const noexcept;
    bool markResourceUsed(
        ResourceHandle resource,
        std::uint64_t frameSerial) noexcept;

    bool acquireMaterial(
        MaterialKey key,
        VkDescriptorSetLayout layout,
        VkSampler sampler,
        std::uint64_t frameSerial,
        MaterialHandle& outMaterial,
        VkDescriptorSet& outDescriptorSet,
        std::string* error = nullptr);

    bool markMaterialUsed(
        MaterialHandle material,
        std::uint64_t frameSerial) noexcept;
    bool retireMaterial(
        MaterialHandle material,
        std::uint64_t safeAfterSerial) noexcept;
    bool retireResource(
        ResourceHandle resource,
        std::uint64_t safeAfterSerial) noexcept;

    // Frees descriptor sets before the image views/buffers they reference.
    // completedSerial must be backed by signalled frame fences or device idle.
    void collect(std::uint64_t completedSerial) noexcept;
    void shutdown() noexcept;

    std::uint64_t residentBytes() const noexcept;
    std::uint64_t budgetBytes() const noexcept;
    std::size_t resourceCount() const noexcept;
    std::size_t materialCount() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace rpge::render
