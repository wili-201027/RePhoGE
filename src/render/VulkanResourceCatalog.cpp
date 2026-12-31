#include "render/VulkanResourceCatalog.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace rpge::render {
namespace {

void checkVk(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(
            std::string(operation) + " failed with VkResult " +
            std::to_string(static_cast<int>(result)));
    }
}

template <typename VkHandle>
std::uint64_t vkHandleIdentity(VkHandle handle) noexcept {
    if constexpr (std::is_pointer<VkHandle>::value) {
        return static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(handle));
    } else {
        return static_cast<std::uint64_t>(handle);
    }
}

std::uint64_t handleKey(ResourceHandle handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32) |
        static_cast<std::uint64_t>(handle.index);
}

std::uint64_t handleKey(MaterialHandle handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32) |
        static_cast<std::uint64_t>(handle.index);
}

} // namespace

struct VulkanResourceCatalog::Impl {
    explicit Impl(std::uint64_t budgetBytes)
        : resources(budgetBytes, 2) {}

    struct ResourceRecord {
        ResourceHandle handle;
        ResourceKind kind = ResourceKind::Other;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        bool ownsImage = false;
        bool ownsView = false;
        bool ownsBuffer = false;
        bool ownsMemory = false;
        std::string sharedAllocationKey;
        bool retiring = false;
        std::uint64_t retireAfterSerial = 0;
        std::uint64_t lastUsedSerial = 0;
    };

    struct MaterialRecord {
        MaterialHandle handle;
        MaterialKey key;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        bool retiring = false;
        std::uint64_t retireAfterSerial = 0;
        std::uint64_t lastUsedSerial = 0;
    };

    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    RenderResourceManager resources;
    MaterialCache materials;
    struct SharedImageAllocation {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        ResourceHandle accountingHandle;
        std::size_t references = 0;
    };

    std::unordered_map<std::string, SharedImageAllocation> sharedImageAllocations;
    std::unordered_map<std::uint64_t, ResourceRecord> resourceRecords;
    std::unordered_map<std::uint64_t, MaterialRecord> materialRecords;
    std::unordered_set<std::string> registeredKeys;

    bool initialized() const noexcept {
        return physicalDevice != VK_NULL_HANDLE &&
            device != VK_NULL_HANDLE &&
            descriptorPool != VK_NULL_HANDLE;
    }

    std::uint32_t findMemoryType(
        std::uint32_t typeBits,
        VkMemoryPropertyFlags required) const {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physicalDevice, &properties);
        for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) != 0 &&
                (properties.memoryTypes[i].propertyFlags & required) == required) {
                return i;
            }
        }
        throw std::runtime_error("No Vulkan memory type satisfies the resource requirements");
    }

    bool budgetAllows(std::uint64_t bytes) const noexcept {
        const std::uint64_t resident = resources.residentBytes();
        const std::uint64_t budget = resources.budgetBytes();
        return resident <= budget && bytes <= budget - resident;
    }

    bool addResident(
        const std::string& key,
        ResourceKind kind,
        std::uint64_t bytes,
        std::uint64_t frameSerial,
        ResourceHandle& handle) {
        if (key.empty() || bytes == 0 || !budgetAllows(bytes) ||
            registeredKeys.find(key) != registeredKeys.end()) {
            return false;
        }
        ResourceDesc desc;
        desc.key = key;
        desc.kind = kind;
        desc.expectedBytes = bytes;
        desc.priority = 100;
        // The CPU budget manager must never evict a Vulkan allocation behind
        // the catalog's back. GPU objects leave residency only through retire().
        desc.pinned = true;
        handle = resources.registerResource(desc);
        if (!handle) return false;
        const ResourceBudgetResult committed =
            resources.commitResident(handle, bytes, frameSerial);
        if (!committed.accepted || !committed.evicted.empty()) {
            resources.unregisterResource(handle);
            handle = {};
            return false;
        }
        registeredKeys.insert(key);
        return true;
    }

    void removeKey(ResourceHandle handle) noexcept {
        ResourceInfo info;
        if (resources.get(handle, info)) {
            registeredKeys.erase(info.desc.key);
        }
    }

    bool validResource(ResourceHandle handle) const noexcept {
        const auto found = resourceRecords.find(handleKey(handle));
        return found != resourceRecords.end() &&
            !found->second.retiring &&
            resources.valid(handle);
    }

    bool validImage(ResourceHandle handle) const noexcept {
        const auto found = resourceRecords.find(handleKey(handle));
        return validResource(handle) &&
            found->second.kind == ResourceKind::Texture &&
            found->second.view != VK_NULL_HANDLE;
    }

    void destroyResource(ResourceRecord& record) noexcept {
        if (device != VK_NULL_HANDLE) {
            // Descriptor sets are collected before this function is reached.
            if (record.ownsView && record.view != VK_NULL_HANDLE)
                vkDestroyImageView(device, record.view, nullptr);
            if (record.ownsImage && record.image != VK_NULL_HANDLE)
                vkDestroyImage(device, record.image, nullptr);
            if (record.ownsBuffer && record.buffer != VK_NULL_HANDLE)
                vkDestroyBuffer(device, record.buffer, nullptr);
            if (record.ownsMemory && record.memory != VK_NULL_HANDLE)
                vkFreeMemory(device, record.memory, nullptr);
        }
        if (!record.sharedAllocationKey.empty()) {
            const auto allocation = sharedImageAllocations.find(
                record.sharedAllocationKey);
            if (allocation != sharedImageAllocations.end()) {
                if (allocation->second.references > 0)
                    --allocation->second.references;
                if (allocation->second.references == 0) {
                    if (device != VK_NULL_HANDLE &&
                        allocation->second.memory != VK_NULL_HANDLE) {
                        vkFreeMemory(device, allocation->second.memory, nullptr);
                    }
                    removeKey(allocation->second.accountingHandle);
                    resources.unregisterResource(
                        allocation->second.accountingHandle);
                    sharedImageAllocations.erase(allocation);
                }
            }
        }
        removeKey(record.handle);
        resources.unregisterResource(record.handle);
        record = {};
    }

    void retireMaterialRecord(MaterialRecord& record,
                              std::uint64_t safeAfterSerial) noexcept {
        record.retiring = true;
        record.retireAfterSerial = std::max(
            record.retireAfterSerial,
            std::max(safeAfterSerial, record.lastUsedSerial));
        materials.erase(record.handle);
    }
};

VulkanResourceCatalog::VulkanResourceCatalog() = default;

VulkanResourceCatalog::~VulkanResourceCatalog() {
    shutdown();
}

void VulkanResourceCatalog::initialize(
    VkPhysicalDevice physicalDevice,
    VkDevice device,
    std::uint64_t residentBudgetBytes) {
    if (physicalDevice == VK_NULL_HANDLE || device == VK_NULL_HANDLE)
        throw std::invalid_argument("VulkanResourceCatalog requires a physical device and device");
    if (impl_ && impl_->initialized())
        throw std::logic_error("VulkanResourceCatalog is already initialized");

    auto next = std::make_unique<Impl>(residentBudgetBytes);
    next->physicalDevice = physicalDevice;
    next->device = device;

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = 16384;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets = 4096;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    checkVk(
        vkCreateDescriptorPool(
            device, &poolInfo, nullptr, &next->descriptorPool),
        "vkCreateDescriptorPool(VulkanResourceCatalog)");
    impl_ = std::move(next);
}

ResourceHandle VulkanResourceCatalog::createImage(
    const std::string& key,
    VkExtent2D extent,
    VkFormat format,
    VkImageUsageFlags usage,
    VkImageAspectFlags aspect,
    std::uint64_t frameSerial) {
    if (!impl_ || !impl_->initialized() || key.empty() ||
        extent.width == 0 || extent.height == 0 ||
        format == VK_FORMAT_UNDEFINED || usage == 0 || aspect == 0) {
        return {};
    }

    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    ResourceHandle handle;
    bool registered = false;
    try {
        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent = {extent.width, extent.height, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.format = format;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage = usage;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateImage(impl_->device, &imageInfo, nullptr, &image),
                "vkCreateImage(catalog)");

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(impl_->device, image, &requirements);
        if (!impl_->addResident(
                key, ResourceKind::Texture, requirements.size,
                frameSerial, handle)) {
            vkDestroyImage(impl_->device, image, nullptr);
            return {};
        }
        registered = true;

        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = impl_->findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(vkAllocateMemory(
                    impl_->device, &allocation, nullptr, &memory),
                "vkAllocateMemory(image catalog)");
        checkVk(vkBindImageMemory(impl_->device, image, memory, 0),
                "vkBindImageMemory(catalog)");

        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange.aspectMask = aspect;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;
        checkVk(vkCreateImageView(
                    impl_->device, &viewInfo, nullptr, &view),
                "vkCreateImageView(catalog)");

        Impl::ResourceRecord record;
        record.handle = handle;
        record.kind = ResourceKind::Texture;
        record.image = image;
        record.view = view;
        record.memory = memory;
        record.ownsImage = record.ownsView = record.ownsMemory = true;
        impl_->resourceRecords.emplace(handleKey(handle), record);
        return handle;
    } catch (...) {
        if (view != VK_NULL_HANDLE) vkDestroyImageView(impl_->device, view, nullptr);
        if (image != VK_NULL_HANDLE) vkDestroyImage(impl_->device, image, nullptr);
        if (memory != VK_NULL_HANDLE) vkFreeMemory(impl_->device, memory, nullptr);
        if (registered) {
            impl_->removeKey(handle);
            impl_->resources.unregisterResource(handle);
        }
        return {};
    }
}

std::vector<ResourceHandle> VulkanResourceCatalog::createAliasedImages(
    const std::string& allocationKey,
    const std::vector<VulkanImageAliasDesc>& images,
    std::uint64_t frameSerial) {
    if (!impl_ || !impl_->initialized() || allocationKey.empty() ||
        images.size() < 2 ||
        impl_->sharedImageAllocations.find(allocationKey) !=
            impl_->sharedImageAllocations.end()) {
        return {};
    }

    struct PendingImage {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkMemoryRequirements requirements{};
        ResourceHandle handle;
    };

    const std::string accountingKey =
        "__vulkan_alias_allocation__/" + allocationKey;
    std::vector<PendingImage> pending(images.size());
    std::vector<ResourceHandle> registered;
    std::vector<ResourceHandle> result;
    registered.reserve(images.size());
    result.reserve(images.size());

    VkDeviceMemory memory = VK_NULL_HANDLE;
    ResourceHandle accountingHandle;
    bool sharedAllocationInserted = false;
    std::uint64_t allocationBytes = 0;
    std::uint32_t memoryTypeBits = 0xFFFFFFFFu;

    const auto rollback = [&]() noexcept {
        for (PendingImage& item : pending) {
            if (item.view != VK_NULL_HANDLE) {
                vkDestroyImageView(impl_->device, item.view, nullptr);
                item.view = VK_NULL_HANDLE;
            }
            if (item.image != VK_NULL_HANDLE) {
                vkDestroyImage(impl_->device, item.image, nullptr);
                item.image = VK_NULL_HANDLE;
            }
            if (item.handle) {
                impl_->resourceRecords.erase(handleKey(item.handle));
            }
        }
        if (sharedAllocationInserted) {
            const auto allocation =
                impl_->sharedImageAllocations.find(allocationKey);
            if (allocation != impl_->sharedImageAllocations.end()) {
                if (allocation->second.memory != VK_NULL_HANDLE) {
                    vkFreeMemory(
                        impl_->device, allocation->second.memory, nullptr);
                }
                impl_->sharedImageAllocations.erase(allocation);
            }
        } else if (memory != VK_NULL_HANDLE) {
            vkFreeMemory(impl_->device, memory, nullptr);
        }

        for (ResourceHandle handle : registered) {
            impl_->removeKey(handle);
            impl_->resources.unregisterResource(handle);
        }
        if (accountingHandle) {
            impl_->removeKey(accountingHandle);
            impl_->resources.unregisterResource(accountingHandle);
        }
    };

    try {
        if (impl_->registeredKeys.find(accountingKey) !=
            impl_->registeredKeys.end()) {
            return {};
        }

        for (std::size_t i = 0; i < images.size(); ++i) {
            const VulkanImageAliasDesc& desc = images[i];
            if (desc.key.empty() || desc.key == accountingKey ||
                desc.extent.width == 0 || desc.extent.height == 0 ||
                desc.format == VK_FORMAT_UNDEFINED || desc.usage == 0 ||
                desc.aspect == 0 ||
                impl_->registeredKeys.find(desc.key) !=
                    impl_->registeredKeys.end() ||
                std::find_if(
                    images.begin(), images.begin() + static_cast<std::ptrdiff_t>(i),
                    [&desc](const VulkanImageAliasDesc& prior) {
                        return prior.key == desc.key;
                    }) != images.begin() + static_cast<std::ptrdiff_t>(i)) {
                rollback();
                return {};
            }

            VkImageCreateInfo imageInfo{};
            imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            imageInfo.flags = VK_IMAGE_CREATE_ALIAS_BIT;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.extent = {desc.extent.width, desc.extent.height, 1};
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.format = desc.format;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            imageInfo.usage = desc.usage;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            checkVk(vkCreateImage(
                impl_->device, &imageInfo, nullptr, &pending[i].image),
                "vkCreateImage(aliased catalog)");

            VkImageMemoryRequirementsInfo2 requirementsInfo{};
            requirementsInfo.sType =
                VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
            requirementsInfo.image = pending[i].image;
            VkMemoryDedicatedRequirements dedicatedRequirements{};
            dedicatedRequirements.sType =
                VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
            VkMemoryRequirements2 requirements2{};
            requirements2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
            requirements2.pNext = &dedicatedRequirements;
            vkGetImageMemoryRequirements2(
                impl_->device, &requirementsInfo, &requirements2);
            pending[i].requirements = requirements2.memoryRequirements;
            if (dedicatedRequirements.requiresDedicatedAllocation == VK_TRUE) {
                rollback();
                return {};
            }

            allocationBytes = std::max<std::uint64_t>(
                allocationBytes, pending[i].requirements.size);
            memoryTypeBits &= pending[i].requirements.memoryTypeBits;
        }

        // Every image is bound at offset zero, which satisfies each individual
        // memory alignment requirement. The allocation size is the largest
        // requirement, and the memory type must be supported by all images.
        if (memoryTypeBits == 0 || allocationBytes == 0 ||
            images.size() >
                std::numeric_limits<std::uint64_t>::max() - allocationBytes ||
            !impl_->budgetAllows(
                allocationBytes + static_cast<std::uint64_t>(images.size()))) {
            rollback();
            return {};
        }

        VkMemoryAllocateInfo allocationInfo{};
        allocationInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocationInfo.allocationSize = allocationBytes;
        allocationInfo.memoryTypeIndex = impl_->findMemoryType(
            memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(vkAllocateMemory(
            impl_->device, &allocationInfo, nullptr, &memory),
            "vkAllocateMemory(aliased images)");

        for (std::size_t i = 0; i < images.size(); ++i) {
            checkVk(vkBindImageMemory(
                impl_->device, pending[i].image, memory, 0),
                "vkBindImageMemory(aliased image)");
            VkImageViewCreateInfo viewInfo{};
            viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            viewInfo.image = pending[i].image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = images[i].format;
            viewInfo.subresourceRange.aspectMask = images[i].aspect;
            viewInfo.subresourceRange.baseMipLevel = 0;
            viewInfo.subresourceRange.levelCount = 1;
            viewInfo.subresourceRange.baseArrayLayer = 0;
            viewInfo.subresourceRange.layerCount = 1;
            checkVk(vkCreateImageView(
                impl_->device, &viewInfo, nullptr, &pending[i].view),
                "vkCreateImageView(aliased image)");
        }

        // Account the shared VkDeviceMemory once, plus one byte per logical
        // image handle so RenderResourceManager can still track each generation.
        if (!impl_->addResident(
                accountingKey, ResourceKind::Other,
                allocationBytes, frameSerial, accountingHandle)) {
            rollback();
            return {};
        }
        for (std::size_t i = 0; i < images.size(); ++i) {
            if (!impl_->addResident(
                    images[i].key, ResourceKind::Texture, 1,
                    frameSerial, pending[i].handle)) {
                rollback();
                return {};
            }
            registered.push_back(pending[i].handle);
        }

        Impl::SharedImageAllocation shared;
        shared.memory = memory;
        shared.accountingHandle = accountingHandle;
        shared.references = images.size();
        const auto inserted = impl_->sharedImageAllocations.emplace(
            allocationKey, shared);
        if (!inserted.second) {
            rollback();
            return {};
        }
        sharedAllocationInserted = true;
        memory = VK_NULL_HANDLE;

        for (std::size_t i = 0; i < images.size(); ++i) {
            Impl::ResourceRecord record;
            record.handle = pending[i].handle;
            record.kind = ResourceKind::Texture;
            record.image = pending[i].image;
            record.view = pending[i].view;
            record.memory = shared.memory;
            record.ownsImage = true;
            record.ownsView = true;
            record.sharedAllocationKey = allocationKey;
            const auto resourceInserted = impl_->resourceRecords.emplace(
                handleKey(record.handle), std::move(record));
            if (!resourceInserted.second) {
                rollback();
                return {};
            }
            result.push_back(pending[i].handle);
        }

        for (PendingImage& item : pending) {
            item.image = VK_NULL_HANDLE;
            item.view = VK_NULL_HANDLE;
            item.handle = {};
        }
        return result;
    } catch (...) {
        rollback();
        return {};
    }
}

ResourceHandle VulkanResourceCatalog::createBuffer(
    const std::string& key,
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    VkMemoryPropertyFlags memoryProperties,
    std::uint64_t frameSerial) {
    if (!impl_ || !impl_->initialized() || key.empty() ||
        size == 0 || usage == 0) {
        return {};
    }

    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    ResourceHandle handle;
    bool registered = false;
    try {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = size;
        bufferInfo.usage = usage;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(vkCreateBuffer(
                    impl_->device, &bufferInfo, nullptr, &buffer),
                "vkCreateBuffer(catalog)");

        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(impl_->device, buffer, &requirements);
        if (!impl_->addResident(
                key, ResourceKind::Buffer, requirements.size,
                frameSerial, handle)) {
            vkDestroyBuffer(impl_->device, buffer, nullptr);
            return {};
        }
        registered = true;

        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = impl_->findMemoryType(
            requirements.memoryTypeBits, memoryProperties);
        checkVk(vkAllocateMemory(
                    impl_->device, &allocation, nullptr, &memory),
                "vkAllocateMemory(buffer catalog)");
        checkVk(vkBindBufferMemory(
                    impl_->device, buffer, memory, 0),
                "vkBindBufferMemory(catalog)");

        Impl::ResourceRecord record;
        record.handle = handle;
        record.kind = ResourceKind::Buffer;
        record.buffer = buffer;
        record.memory = memory;
        record.ownsBuffer = record.ownsMemory = true;
        impl_->resourceRecords.emplace(handleKey(handle), record);
        return handle;
    } catch (...) {
        if (buffer != VK_NULL_HANDLE) vkDestroyBuffer(impl_->device, buffer, nullptr);
        if (memory != VK_NULL_HANDLE) vkFreeMemory(impl_->device, memory, nullptr);
        if (registered) {
            impl_->removeKey(handle);
            impl_->resources.unregisterResource(handle);
        }
        return {};
    }
}

ResourceHandle VulkanResourceCatalog::registerExternalImage(
    const std::string& key,
    VkImageView view,
    std::uint64_t estimatedBytes) {
    if (!impl_ || !impl_->initialized() || view == VK_NULL_HANDLE ||
        key.empty() || estimatedBytes == 0) {
        return {};
    }
    ResourceHandle handle;
    if (!impl_->addResident(
            key, ResourceKind::Texture, estimatedBytes, 0, handle)) {
        return {};
    }
    Impl::ResourceRecord record;
    record.handle = handle;
    record.kind = ResourceKind::Texture;
    record.view = view;
    record.ownsView = false;
    impl_->resourceRecords.emplace(handleKey(handle), record);
    return handle;
}

ResourceHandle VulkanResourceCatalog::adoptImage(
    const std::string& key,
    VkImage image,
    VkImageView view,
    VkDeviceMemory memory,
    std::uint64_t allocationBytes) {
    if (!impl_ || !impl_->initialized() || key.empty() ||
        image == VK_NULL_HANDLE || view == VK_NULL_HANDLE ||
        memory == VK_NULL_HANDLE || allocationBytes == 0) {
        return {};
    }
    ResourceHandle handle;
    if (!impl_->addResident(
            key, ResourceKind::Texture, allocationBytes, 0, handle)) {
        return {};
    }
    Impl::ResourceRecord record;
    record.handle = handle;
    record.kind = ResourceKind::Texture;
    record.image = image;
    record.view = view;
    record.memory = memory;
    record.ownsImage = true;
    record.ownsView = true;
    record.ownsMemory = true;
    try {
        const auto inserted = impl_->resourceRecords.emplace(
            handleKey(handle), std::move(record));
        if (!inserted.second) {
            impl_->removeKey(handle);
            impl_->resources.unregisterResource(handle);
            return {};
        }
    } catch (...) {
        impl_->removeKey(handle);
        impl_->resources.unregisterResource(handle);
        throw;
    }
    return handle;
}

ResourceHandle VulkanResourceCatalog::adoptBuffer(
    const std::string& key,
    VkBuffer buffer,
    VkDeviceMemory memory,
    std::uint64_t allocationBytes) {
    if (!impl_ || !impl_->initialized() || key.empty() ||
        buffer == VK_NULL_HANDLE || memory == VK_NULL_HANDLE ||
        allocationBytes == 0) {
        return {};
    }
    ResourceHandle handle;
    if (!impl_->addResident(
            key, ResourceKind::Buffer, allocationBytes, 0, handle)) {
        return {};
    }
    Impl::ResourceRecord record;
    record.handle = handle;
    record.kind = ResourceKind::Buffer;
    record.buffer = buffer;
    record.memory = memory;
    record.ownsBuffer = true;
    record.ownsMemory = true;
    try {
        const auto inserted = impl_->resourceRecords.emplace(
            handleKey(handle), std::move(record));
        if (!inserted.second) {
            impl_->removeKey(handle);
            impl_->resources.unregisterResource(handle);
            return {};
        }
    } catch (...) {
        impl_->removeKey(handle);
        impl_->resources.unregisterResource(handle);
        throw;
    }
    return handle;
}

VkImage VulkanResourceCatalog::image(ResourceHandle handle) const noexcept {
    if (!impl_ || !handle) return VK_NULL_HANDLE;
    const auto found = impl_->resourceRecords.find(handleKey(handle));
    return found == impl_->resourceRecords.end() || found->second.retiring
        ? VK_NULL_HANDLE : found->second.image;
}

VkImageView VulkanResourceCatalog::imageView(ResourceHandle handle) const noexcept {
    if (!impl_ || !handle) return VK_NULL_HANDLE;
    const auto found = impl_->resourceRecords.find(handleKey(handle));
    return found == impl_->resourceRecords.end() || found->second.retiring
        ? VK_NULL_HANDLE : found->second.view;
}

VkBuffer VulkanResourceCatalog::buffer(ResourceHandle handle) const noexcept {
    if (!impl_ || !handle) return VK_NULL_HANDLE;
    const auto found = impl_->resourceRecords.find(handleKey(handle));
    return found == impl_->resourceRecords.end() || found->second.retiring
        ? VK_NULL_HANDLE : found->second.buffer;
}

bool VulkanResourceCatalog::valid(ResourceHandle handle) const noexcept {
    return impl_ && impl_->validResource(handle);
}

bool VulkanResourceCatalog::markResourceUsed(
    ResourceHandle resource,
    std::uint64_t frameSerial) noexcept {
    if (!impl_ || !resource) return false;
    const auto found = impl_->resourceRecords.find(handleKey(resource));
    if (found == impl_->resourceRecords.end() || found->second.retiring ||
        !impl_->resources.valid(resource)) {
        return false;
    }
    found->second.lastUsedSerial = std::max(
        found->second.lastUsedSerial, frameSerial);
    return impl_->resources.markUsed(resource, frameSerial);
}

bool VulkanResourceCatalog::acquireMaterial(
    MaterialKey key,
    VkDescriptorSetLayout layout,
    VkSampler sampler,
    std::uint64_t frameSerial,
    MaterialHandle& outMaterial,
    VkDescriptorSet& outDescriptorSet,
    std::string* error) {
    outMaterial = {};
    outDescriptorSet = VK_NULL_HANDLE;
    const auto fail = [error](const char* message) {
        if (error) *error = message;
        return false;
    };
    if (!impl_ || !impl_->initialized())
        return fail("VulkanResourceCatalog is not initialized");
    if (layout == VK_NULL_HANDLE || sampler == VK_NULL_HANDLE ||
        key.textures.empty())
        return fail("Material requires a descriptor layout, sampler and image textures");

    for (ResourceHandle texture : key.textures) {
        if (!impl_->validImage(texture))
            return fail("Material references a stale, retiring or non-image resource");
    }

    // Descriptor compatibility is part of material identity, not merely a
    // post-cache validation. This permits independent layouts/samplers to
    // coexist without aliasing a MaterialCache key.
    key.descriptorLayoutIdentity = vkHandleIdentity(layout);
    key.samplerIdentity = vkHandleIdentity(sampler);

    const MaterialHandle handle = impl_->materials.intern(key, frameSerial);
    if (!handle) return fail("MaterialCache could not allocate a material handle");
    const std::uint64_t id = handleKey(handle);
    auto existing = impl_->materialRecords.find(id);
    if (existing != impl_->materialRecords.end()) {
        Impl::MaterialRecord& record = existing->second;
        if (record.retiring || record.layout != layout ||
            record.sampler != sampler) {
            return fail("Material key was reused with incompatible Vulkan descriptor state");
        }
        record.lastUsedSerial = std::max(record.lastUsedSerial, frameSerial);
        impl_->materials.touch(handle, frameSerial);
        outMaterial = handle;
        outDescriptorSet = record.descriptorSet;
        return true;
    }

    MaterialInfo info;
    if (!impl_->materials.get(handle, info))
        return fail("MaterialCache returned a handle that cannot be resolved");

    std::vector<VkDescriptorImageInfo> imageInfos(info.key.textures.size());
    std::vector<VkWriteDescriptorSet> writes(info.key.textures.size());
    for (std::size_t i = 0; i < info.key.textures.size(); ++i) {
        const auto found = impl_->resourceRecords.find(handleKey(info.key.textures[i]));
        if (found == impl_->resourceRecords.end() || found->second.retiring ||
            found->second.view == VK_NULL_HANDLE) {
            impl_->materials.erase(handle);
            return fail("Material texture was retired during descriptor creation");
        }
        imageInfos[i].sampler = sampler;
        imageInfos[i].imageView = found->second.view;
        imageInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstBinding = static_cast<std::uint32_t>(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &imageInfos[i];
    }

    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = impl_->descriptorPool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &layout;
    const VkResult allocationResult = vkAllocateDescriptorSets(
        impl_->device, &allocate, &descriptorSet);
    if (allocationResult != VK_SUCCESS) {
        impl_->materials.erase(handle);
        if (error) {
            *error = "vkAllocateDescriptorSets(material) failed with VkResult " +
                std::to_string(static_cast<int>(allocationResult));
        }
        return false;
    }

    for (VkWriteDescriptorSet& write : writes) write.dstSet = descriptorSet;
    vkUpdateDescriptorSets(
        impl_->device, static_cast<std::uint32_t>(writes.size()),
        writes.data(), 0, nullptr);

    Impl::MaterialRecord record;
    record.handle = handle;
    record.key = std::move(info.key);
    record.descriptorSet = descriptorSet;
    record.layout = layout;
    record.sampler = sampler;
    record.lastUsedSerial = frameSerial;
    impl_->materialRecords.emplace(id, std::move(record));
    outMaterial = handle;
    outDescriptorSet = descriptorSet;
    return true;
}

bool VulkanResourceCatalog::markMaterialUsed(
    MaterialHandle material,
    std::uint64_t frameSerial) noexcept {
    if (!impl_ || !material) return false;
    const auto found = impl_->materialRecords.find(handleKey(material));
    if (found == impl_->materialRecords.end() || found->second.retiring)
        return false;
    Impl::MaterialRecord& record = found->second;
    record.lastUsedSerial = std::max(record.lastUsedSerial, frameSerial);
    if (!impl_->materials.touch(material, frameSerial)) return false;
    for (ResourceHandle texture : record.key.textures) {
        const auto resource = impl_->resourceRecords.find(handleKey(texture));
        if (resource == impl_->resourceRecords.end() || resource->second.retiring)
            return false;
        resource->second.lastUsedSerial =
            std::max(resource->second.lastUsedSerial, frameSerial);
        impl_->resources.markUsed(texture, frameSerial);
    }
    return true;
}
bool VulkanResourceCatalog::retireMaterial(
    MaterialHandle material,
    std::uint64_t safeAfterSerial) noexcept {
    if (!impl_ || !material) return false;
    const auto found = impl_->materialRecords.find(handleKey(material));
    if (found == impl_->materialRecords.end()) return false;
    impl_->retireMaterialRecord(found->second, safeAfterSerial);
    return true;
}

bool VulkanResourceCatalog::retireResource(
    ResourceHandle resource,
    std::uint64_t safeAfterSerial) noexcept {
    if (!impl_ || !resource) return false;
    const auto found = impl_->resourceRecords.find(handleKey(resource));
    if (found == impl_->resourceRecords.end() || found->second.retiring)
        return false;

    std::uint64_t retireAfter = std::max(
        safeAfterSerial, found->second.lastUsedSerial);
    for (auto& pair : impl_->materialRecords) {
        Impl::MaterialRecord& material = pair.second;
        if (std::find(
                material.key.textures.begin(),
                material.key.textures.end(), resource) ==
            material.key.textures.end()) {
            continue;
        }
        impl_->retireMaterialRecord(material, safeAfterSerial);
        retireAfter = std::max(retireAfter, material.retireAfterSerial);
    }
    found->second.retiring = true;
    found->second.retireAfterSerial = retireAfter;
    return true;
}

void VulkanResourceCatalog::collect(std::uint64_t completedSerial) noexcept {
    if (!impl_ || !impl_->initialized()) return;

    for (auto it = impl_->materialRecords.begin();
         it != impl_->materialRecords.end();) {
        Impl::MaterialRecord& material = it->second;
        if (!material.retiring ||
            material.retireAfterSerial > completedSerial) {
            ++it;
            continue;
        }
        if (material.descriptorSet != VK_NULL_HANDLE) {
            const VkResult result = vkFreeDescriptorSets(
                impl_->device, impl_->descriptorPool,
                1, &material.descriptorSet);
            if (result != VK_SUCCESS) {
                ++it;
                continue;
            }
        }
        it = impl_->materialRecords.erase(it);
    }

    for (auto it = impl_->resourceRecords.begin();
         it != impl_->resourceRecords.end();) {
        Impl::ResourceRecord& resource = it->second;
        if (!resource.retiring ||
            resource.retireAfterSerial > completedSerial) {
            ++it;
            continue;
        }
        const bool descriptorStillReferencesResource = std::any_of(
            impl_->materialRecords.begin(), impl_->materialRecords.end(),
            [&resource](const auto& pair) {
                const auto& textures = pair.second.key.textures;
                return std::find(
                    textures.begin(), textures.end(), resource.handle) !=
                    textures.end();
            });
        if (descriptorStillReferencesResource) {
            ++it;
            continue;
        }
        impl_->destroyResource(resource);
        it = impl_->resourceRecords.erase(it);
    }
}

void VulkanResourceCatalog::shutdown() noexcept {
    if (!impl_) return;
    if (impl_->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(impl_->device);
        // Device idle is the shutdown completion proof: invalidate and destroy
        // descriptors first, then image views/images/buffers and allocations.
        if (impl_->descriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(
                impl_->device, impl_->descriptorPool, nullptr);
            impl_->descriptorPool = VK_NULL_HANDLE;
        }
        for (auto& pair : impl_->resourceRecords) {
            impl_->destroyResource(pair.second);
        }
    }
    impl_->resourceRecords.clear();
    impl_->materialRecords.clear();
    impl_->registeredKeys.clear();
    impl_->device = VK_NULL_HANDLE;
    impl_->physicalDevice = VK_NULL_HANDLE;
    impl_.reset();
}

std::uint64_t VulkanResourceCatalog::residentBytes() const noexcept {
    return impl_ ? impl_->resources.residentBytes() : 0;
}

std::uint64_t VulkanResourceCatalog::budgetBytes() const noexcept {
    return impl_ ? impl_->resources.budgetBytes() : 0;
}

std::size_t VulkanResourceCatalog::resourceCount() const noexcept {
    return impl_ ? impl_->resources.resourceCount() : 0;
}

std::size_t VulkanResourceCatalog::materialCount() const noexcept {
    return impl_ ? impl_->materials.size() : 0;
}

} // namespace rpge::render
