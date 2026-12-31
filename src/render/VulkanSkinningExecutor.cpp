#include "VulkanSkinningExecutor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace VulkanRendererInternal {
namespace {

struct ComputePushConstants {
    std::uint32_t vertexCount = 0;
    std::uint32_t padding[3]{};
};

std::vector<char> readSpirv(const std::string& path) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file) {
        throw std::runtime_error("Unable to open skinning shader: " + path);
    }
    const std::streamsize size = file.tellg();
    if (size <= 0 || size % 4 != 0) {
        throw std::runtime_error("Invalid skinning SPIR-V size: " + path);
    }
    std::vector<char> code(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(code.data(), size)) {
        throw std::runtime_error("Unable to read skinning shader: " + path);
    }
    return code;
}

void writeHostBuffer(
    VkDevice device,
    VkDeviceMemory memory,
    VkDeviceSize capacity,
    const void* data,
    VkDeviceSize size) {
    if (size > capacity) {
        throw std::runtime_error("Skinning data exceeds the allocated buffer");
    }
    void* mapped = nullptr;
    if (vkMapMemory(device, memory, 0, size, 0, &mapped) != VK_SUCCESS) {
        throw std::runtime_error("Unable to map skinning buffer memory");
    }
    std::memcpy(mapped, data, static_cast<std::size_t>(size));
    vkUnmapMemory(device, memory);
}

}  // namespace

VulkanSkinningExecutor::~VulkanSkinningExecutor() {
    destroy();
}

std::uint32_t VulkanSkinningExecutor::findMemoryType(
    std::uint32_t typeFilter,
    VkMemoryPropertyFlags properties) const {
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memoryProperties);
    for (std::uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
        if ((typeFilter & (1u << i)) != 0 &&
            (memoryProperties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    throw std::runtime_error("No compatible host-visible memory for skinning buffers");
}

VulkanSkinningExecutor::Buffer VulkanSkinningExecutor::createHostBuffer(
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    const char* catalogKey) {
    Buffer result{};
    result.size = size;
    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &bufferInfo, nullptr, &result.handle) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning buffer");
    }

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, result.handle, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = findMemoryType(
        requirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(device_, &allocation, nullptr, &result.memory) != VK_SUCCESS) {
        vkDestroyBuffer(device_, result.handle, nullptr);
        result.handle = VK_NULL_HANDLE;
        throw std::runtime_error("Unable to allocate skinning buffer memory");
    }
    if (vkBindBufferMemory(device_, result.handle, result.memory, 0) != VK_SUCCESS) {
        vkFreeMemory(device_, result.memory, nullptr);
        vkDestroyBuffer(device_, result.handle, nullptr);
        result.memory = VK_NULL_HANDLE;
        result.handle = VK_NULL_HANDLE;
        throw std::runtime_error("Unable to bind skinning buffer memory");
    }
    if (resourceCatalog_ && catalogKey && *catalogKey) {
        result.catalogResource = resourceCatalog_->adoptBuffer(
            catalogKey, result.handle, result.memory,
            static_cast<std::uint64_t>(requirements.size));
    }
    return result;
}

VkShaderModule VulkanSkinningExecutor::createShaderModule(const std::string& path) const {
    const std::vector<char> code = readSpirv(path);
    VkShaderModuleCreateInfo createInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    createInfo.codeSize = code.size();
    createInfo.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_, &createInfo, nullptr, &module) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning shader module: " + path);
    }
    return module;
}

VkPipeline VulkanSkinningExecutor::createComputePipeline(const std::string& path) const {
    VkShaderModule shader = createShaderModule(path);
    VkPipeline pipeline = VK_NULL_HANDLE;
    try {
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = shader;
        stage.pName = "main";

        VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pipelineInfo.stage = stage;
        pipelineInfo.layout = computePipelineLayout_;
        const VkResult result = vkCreateComputePipelines(
            device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline);
        vkDestroyShaderModule(device_, shader, nullptr);
        if (result != VK_SUCCESS) {
            throw std::runtime_error("Unable to create GPU skinning compute pipeline");
        }
        return pipeline;
    } catch (...) {
        vkDestroyShaderModule(device_, shader, nullptr);
        throw;
    }
}

void VulkanSkinningExecutor::createComputeResources(const std::string& shaderDirectory) {
    const std::array<VkDescriptorSetLayoutBinding, 4> bindings{{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo layoutInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
    layoutInfo.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(
            device_, &layoutInfo, nullptr, &computeSetLayout_) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning compute descriptor layout");
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(ComputePushConstants);
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &computeSetLayout_;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(
            device_, &pipelineLayoutInfo, nullptr, &computePipelineLayout_) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning compute pipeline layout");
    }

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                  static_cast<std::uint32_t>(FRAME_COUNT * 4)};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = static_cast<std::uint32_t>(FRAME_COUNT);
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(
            device_, &poolInfo, nullptr, &computeDescriptorPool_) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning compute descriptor pool");
    }

    std::array<VkDescriptorSetLayout, FRAME_COUNT> layouts{};
    layouts.fill(computeSetLayout_);
    std::array<VkDescriptorSet, FRAME_COUNT> sets{};
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = computeDescriptorPool_;
    allocateInfo.descriptorSetCount = static_cast<std::uint32_t>(FRAME_COUNT);
    allocateInfo.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(device_, &allocateInfo, sets.data()) != VK_SUCCESS) {
        throw std::runtime_error("Unable to allocate skinning compute descriptor sets");
    }
    for (std::size_t i = 0; i < FRAME_COUNT; ++i) {
        frames_[i].computeSet = sets[i];
        const std::array<VkDescriptorBufferInfo, 4> bufferInfos{{
            {frames_[i].input.handle, 0, frames_[i].input.size},
            {frames_[i].currentPalette.handle, 0, frames_[i].currentPalette.size},
            {frames_[i].previousPalette.handle, 0, frames_[i].previousPalette.size},
            {frames_[i].output.handle, 0, frames_[i].output.size},
        }};
        std::array<VkWriteDescriptorSet, 4> writes{};
        for (std::uint32_t binding = 0; binding < writes.size(); ++binding) {
            writes[binding] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[binding].dstSet = sets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[binding].pBufferInfo = &bufferInfos[binding];
        }
        vkUpdateDescriptorSets(
            device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }

    computePipeline_ = createComputePipeline(shaderDirectory + "/skinning.comp.spv");
    computeSupported_ = true;
}

void VulkanSkinningExecutor::initialize(
    VkPhysicalDevice physicalDevice,
    VkDevice device,
    std::uint32_t graphicsQueueFamily,
    const std::string& shaderDirectory,
    rpge::render::VulkanResourceCatalog* resourceCatalog) {
    destroy();
    resourceCatalog_ = resourceCatalog;
    fallbackReason_.clear();
    physicalDevice_ = physicalDevice;
    device_ = device;
    if (physicalDevice_ == VK_NULL_HANDLE || device_ == VK_NULL_HANDLE) {
        fallbackReason_ = "Vulkan device is unavailable";
        return;
    }

    try {
        const VkDeviceSize inputSize = sizeof(anim::SkinVertex) * MAX_VERTICES;
        const VkDeviceSize paletteSize = sizeof(anim::SkinMatrix) * MAX_JOINTS;
        const VkDeviceSize outputSize = sizeof(anim::GpuSkinnedVertex) * MAX_VERTICES;
        for (Frame& frame : frames_) {
            frame.input = createHostBuffer(
                inputSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                ("skinning/input/frame/" + std::to_string(&frame - frames_.data())).c_str());
            frame.currentPalette = createHostBuffer(
                paletteSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                ("skinning/current-palette/frame/" + std::to_string(&frame - frames_.data())).c_str());
            frame.previousPalette = createHostBuffer(
                paletteSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                ("skinning/previous-palette/frame/" + std::to_string(&frame - frames_.data())).c_str());
            frame.output = createHostBuffer(
                outputSize,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                ("skinning/output/frame/" + std::to_string(&frame - frames_.data())).c_str());
            frame.drawUniform = createHostBuffer(
                sizeof(DrawUniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                ("skinning/draw-uniform/frame/" + std::to_string(&frame - frames_.data())).c_str());
        }
        initialized_ = true;

        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physicalDevice_, &properties);
        if (inputSize > properties.limits.maxStorageBufferRange ||
            paletteSize > properties.limits.maxStorageBufferRange ||
            outputSize > properties.limits.maxStorageBufferRange) {
            fallbackReason_ = "Device storage-buffer range is too small; using CPU skinning";
            return;
        }

        std::uint32_t queueCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &queueCount, nullptr);
        std::vector<VkQueueFamilyProperties> queueProperties(queueCount);
        if (graphicsQueueFamily < queueCount) {
            vkGetPhysicalDeviceQueueFamilyProperties(
                physicalDevice_, &queueCount, queueProperties.data());
            if ((queueProperties[graphicsQueueFamily].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0) {
                try {
                    createComputeResources(shaderDirectory);
                } catch (const std::exception& error) {
                    destroyComputeResources();
                    fallbackReason_ = std::string("GPU skinning unavailable: ") + error.what();
                }
            } else {
                fallbackReason_ = "Graphics queue lacks compute support; using CPU skinning";
            }
        } else {
            fallbackReason_ = "Invalid graphics queue family; using CPU skinning";
        }
    } catch (const std::exception& error) {
        destroy();
        fallbackReason_ = std::string("Skinning renderer unavailable: ") + error.what();
    }
}

void VulkanSkinningExecutor::createDrawResources() {
    const std::array<VkDescriptorSetLayoutBinding, 2> bindings{{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo layoutInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
    layoutInfo.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(
            device_, &layoutInfo, nullptr, &drawSetLayout_) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning draw descriptor layout");
    }

    const std::array<VkDescriptorPoolSize, 2> poolSizes{{
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, static_cast<std::uint32_t>(FRAME_COUNT)},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, static_cast<std::uint32_t>(FRAME_COUNT)},
    }};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = static_cast<std::uint32_t>(FRAME_COUNT);
    poolInfo.poolSizeCount = static_cast<std::uint32_t>(poolSizes.size());
    poolInfo.pPoolSizes = poolSizes.data();
    if (vkCreateDescriptorPool(
            device_, &poolInfo, nullptr, &drawDescriptorPool_) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning draw descriptor pool");
    }

    std::array<VkDescriptorSetLayout, FRAME_COUNT> layouts{};
    layouts.fill(drawSetLayout_);
    std::array<VkDescriptorSet, FRAME_COUNT> sets{};
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = drawDescriptorPool_;
    allocateInfo.descriptorSetCount = static_cast<std::uint32_t>(FRAME_COUNT);
    allocateInfo.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(device_, &allocateInfo, sets.data()) != VK_SUCCESS) {
        throw std::runtime_error("Unable to allocate skinning draw descriptor sets");
    }
    for (std::size_t i = 0; i < FRAME_COUNT; ++i) {
        frames_[i].drawSet = sets[i];
        const VkDescriptorBufferInfo outputInfo{
            frames_[i].output.handle, 0, frames_[i].output.size};
        const VkDescriptorBufferInfo uniformInfo{
            frames_[i].drawUniform.handle, 0, sizeof(DrawUniform)};
        const std::array<VkWriteDescriptorSet, 2> writes{{
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[i], 0, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &outputInfo, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[i], 1, 0, 1,
             VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &uniformInfo, nullptr},
        }};
        vkUpdateDescriptorSets(
            device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &drawSetLayout_;
    if (vkCreatePipelineLayout(
            device_, &pipelineLayoutInfo, nullptr, &drawPipelineLayout_) != VK_SUCCESS) {
        throw std::runtime_error("Unable to create skinning draw pipeline layout");
    }
}

void VulkanSkinningExecutor::createDrawPipeline(
    VkRenderPass renderPass,
    const std::string& shaderDirectory) {
    VkShaderModule vertex = createShaderModule(shaderDirectory + "/skinning_draw.vert.spv");
    VkShaderModule fragment = VK_NULL_HANDLE;
    try {
        fragment = createShaderModule(shaderDirectory + "/skinning_draw.frag.spv");
        const std::array<VkPipelineShaderStageCreateInfo, 2> stages{{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
             VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
             VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr},
        }};
        VkPipelineVertexInputStateCreateInfo vertexInput{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo viewport{
            VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rasterization{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rasterization.polygonMode = VK_POLYGON_MODE_FILL;
        rasterization.cullMode = VK_CULL_MODE_NONE;
        rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rasterization.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo depth{
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = VK_TRUE;
        depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_LESS;

        std::array<VkPipelineColorBlendAttachmentState, 2> blendAttachments{};
        for (auto& attachment : blendAttachments) {
            attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                VK_COLOR_COMPONENT_A_BIT;
        }
        VkPipelineColorBlendStateCreateInfo blend{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = static_cast<std::uint32_t>(blendAttachments.size());
        blend.pAttachments = blendAttachments.data();

        const std::array<VkDynamicState, 2> dynamicStates{{
            VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}};
        VkPipelineDynamicStateCreateInfo dynamic{
            VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = static_cast<std::uint32_t>(dynamicStates.size());
        dynamic.pDynamicStates = dynamicStates.data();

        VkGraphicsPipelineCreateInfo pipelineInfo{
            VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pipelineInfo.stageCount = static_cast<std::uint32_t>(stages.size());
        pipelineInfo.pStages = stages.data();
        pipelineInfo.pVertexInputState = &vertexInput;
        pipelineInfo.pInputAssemblyState = &assembly;
        pipelineInfo.pViewportState = &viewport;
        pipelineInfo.pRasterizationState = &rasterization;
        pipelineInfo.pMultisampleState = &multisample;
        pipelineInfo.pDepthStencilState = &depth;
        pipelineInfo.pColorBlendState = &blend;
        pipelineInfo.pDynamicState = &dynamic;
        pipelineInfo.layout = drawPipelineLayout_;
        pipelineInfo.renderPass = renderPass;
        pipelineInfo.subpass = 0;
        const VkResult result = vkCreateGraphicsPipelines(
            device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &drawPipeline_);
        if (result != VK_SUCCESS) {
            throw std::runtime_error("Unable to create skinning draw pipeline");
        }
    } catch (...) {
        if (fragment != VK_NULL_HANDLE) {
            vkDestroyShaderModule(device_, fragment, nullptr);
        }
        vkDestroyShaderModule(device_, vertex, nullptr);
        throw;
    }
    vkDestroyShaderModule(device_, fragment, nullptr);
    vkDestroyShaderModule(device_, vertex, nullptr);
}

void VulkanSkinningExecutor::createRenderResources(
    VkRenderPass renderPass,
    const std::string& shaderDirectory) {
    destroyRenderResources();
    renderSupported_ = false;
    if (!initialized_ || renderPass == VK_NULL_HANDLE) {
        return;
    }
    try {
        createDrawResources();
        createDrawPipeline(renderPass, shaderDirectory);
        renderSupported_ = true;
    } catch (const std::exception& error) {
        destroyRenderResources();
        fallbackReason_ = std::string("Skinned mesh rendering unavailable: ") + error.what();
    }
}

void VulkanSkinningExecutor::destroyRenderResources() {
    if (device_ == VK_NULL_HANDLE) return;
    if (drawPipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, drawPipeline_, nullptr);
        drawPipeline_ = VK_NULL_HANDLE;
    }
    if (drawPipelineLayout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, drawPipelineLayout_, nullptr);
        drawPipelineLayout_ = VK_NULL_HANDLE;
    }
    if (drawDescriptorPool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device_, drawDescriptorPool_, nullptr);
        drawDescriptorPool_ = VK_NULL_HANDLE;
    }
    if (drawSetLayout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, drawSetLayout_, nullptr);
        drawSetLayout_ = VK_NULL_HANDLE;
    }
    for (Frame& frame : frames_) {
        frame.drawSet = VK_NULL_HANDLE;
    }
    renderSupported_ = false;
}

void VulkanSkinningExecutor::destroyComputeResources() {
    if (device_ == VK_NULL_HANDLE) return;
    if (computePipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, computePipeline_, nullptr);
        computePipeline_ = VK_NULL_HANDLE;
    }
    if (computePipelineLayout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, computePipelineLayout_, nullptr);
        computePipelineLayout_ = VK_NULL_HANDLE;
    }
    if (computeDescriptorPool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device_, computeDescriptorPool_, nullptr);
        computeDescriptorPool_ = VK_NULL_HANDLE;
    }
    if (computeSetLayout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, computeSetLayout_, nullptr);
        computeSetLayout_ = VK_NULL_HANDLE;
    }
    for (Frame& frame : frames_) {
        frame.computeSet = VK_NULL_HANDLE;
    }
    computeSupported_ = false;
}

void VulkanSkinningExecutor::recordCompute(
    VkCommandBuffer commandBuffer,
    std::size_t frameIndex,
    const std::vector<anim::SkinVertex>& vertices,
    const std::vector<anim::SkinMatrix>& currentPalette,
    const std::vector<anim::SkinMatrix>& previousPalette,
    std::uint64_t frameSerial) {
    if (resourceCatalog_ && frameIndex < FRAME_COUNT) {
        Frame& used = frames_[frameIndex];
        resourceCatalog_->markResourceUsed(used.input.catalogResource, frameSerial);
        resourceCatalog_->markResourceUsed(used.currentPalette.catalogResource, frameSerial);
        resourceCatalog_->markResourceUsed(used.previousPalette.catalogResource, frameSerial);
        resourceCatalog_->markResourceUsed(used.output.catalogResource, frameSerial);
        resourceCatalog_->markResourceUsed(used.drawUniform.catalogResource, frameSerial);
    }
    lastUseSerial_ = std::max(lastUseSerial_, frameSerial);
    if (!initialized_ || !renderSupported_ || frameIndex >= FRAME_COUNT) return;
    if (vertices.empty()) {
        frames_[frameIndex].vertexCount = 0;
        return;
    }
    if (vertices.size() > MAX_VERTICES ||
        currentPalette.empty() || currentPalette.size() > MAX_JOINTS ||
        previousPalette.size() != currentPalette.size()) {
        throw std::runtime_error("Scene skinning data exceeds supported limits");
    }

    Frame& frame = frames_[frameIndex];
    frame.vertexCount = static_cast<std::uint32_t>(vertices.size());
    writeHostBuffer(
        device_, frame.input.memory, frame.input.size,
        vertices.data(), sizeof(anim::SkinVertex) * vertices.size());
    writeHostBuffer(
        device_, frame.currentPalette.memory, frame.currentPalette.size,
        currentPalette.data(), sizeof(anim::SkinMatrix) * currentPalette.size());
    writeHostBuffer(
        device_, frame.previousPalette.memory, frame.previousPalette.size,
        previousPalette.data(), sizeof(anim::SkinMatrix) * previousPalette.size());

    if (!computeSupported_) {
        std::vector<anim::SkinnedVertex> current{};
        std::vector<anim::SkinnedVertex> previous{};
        if (!anim::skinVertices(vertices, currentPalette, current) ||
            !anim::skinVertices(vertices, previousPalette, previous)) {
            throw std::runtime_error("Invalid skinning data for CPU fallback");
        }
        std::vector<anim::GpuSkinnedVertex> output(vertices.size());
        for (std::size_t i = 0; i < output.size(); ++i) {
            output[i].position = current[i].position;
            output[i].normal = current[i].normal;
            output[i].previousPosition = previous[i].position;
        }
        writeHostBuffer(
            device_, frame.output.memory, frame.output.size,
            output.data(), sizeof(anim::GpuSkinnedVertex) * output.size());
        return;
    }

    const std::array<VkBufferMemoryBarrier, 3> hostBarriers{{
        {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_HOST_WRITE_BIT,
         VK_ACCESS_SHADER_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
         frame.input.handle, 0, frame.input.size},
        {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_HOST_WRITE_BIT,
         VK_ACCESS_SHADER_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
         frame.currentPalette.handle, 0, frame.currentPalette.size},
        {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_HOST_WRITE_BIT,
         VK_ACCESS_SHADER_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
         frame.previousPalette.handle, 0, frame.previousPalette.size},
    }};
    vkCmdPipelineBarrier(
        commandBuffer, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 0, nullptr, static_cast<std::uint32_t>(hostBarriers.size()),
        hostBarriers.data(), 0, nullptr);

    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, computePipeline_);
    vkCmdBindDescriptorSets(
        commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, computePipelineLayout_,
        0, 1, &frame.computeSet, 0, nullptr);
    const ComputePushConstants push{frame.vertexCount};
    vkCmdPushConstants(
        commandBuffer, computePipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT,
        0, sizeof(push), &push);
    vkCmdDispatch(
        commandBuffer, (frame.vertexCount + LOCAL_SIZE - 1) / LOCAL_SIZE, 1, 1);

    VkBufferMemoryBarrier outputBarrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    outputBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    outputBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    outputBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    outputBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    outputBarrier.buffer = frame.output.handle;
    outputBarrier.offset = 0;
    outputBarrier.size = frame.output.size;
    vkCmdPipelineBarrier(
        commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0,
        0, nullptr, 1, &outputBarrier, 0, nullptr);
}

void VulkanSkinningExecutor::recordDraw(
    VkCommandBuffer commandBuffer,
    std::size_t frameIndex,
    VkExtent2D extent,
    const float currentMvp[16],
    const float previousMvp[16]) {
    if (!renderSupported_ || frameIndex >= FRAME_COUNT ||
        frames_[frameIndex].vertexCount == 0 || extent.width == 0 || extent.height == 0) {
        return;
    }
    Frame& frame = frames_[frameIndex];
    DrawUniform uniform{};
    std::copy(currentMvp, currentMvp + 16, uniform.currentMvp.begin());
    std::copy(previousMvp, previousMvp + 16, uniform.previousMvp.begin());
    uniform.color = {0.20f, 0.72f, 0.86f, 1.0f};
    writeHostBuffer(device_, frame.drawUniform.memory, frame.drawUniform.size, &uniform, sizeof(uniform));

    const VkViewport viewport{
        0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height),
        0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipeline_);
    vkCmdBindDescriptorSets(
        commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipelineLayout_,
        0, 1, &frame.drawSet, 0, nullptr);
    vkCmdDraw(commandBuffer, frame.vertexCount, 1, 0, 0);
}

void VulkanSkinningExecutor::destroyBuffer(Buffer& buffer) {
    if (buffer.catalogResource && resourceCatalog_) {
        resourceCatalog_->retireResource(buffer.catalogResource, lastUseSerial_);
        buffer = {};
        return;
    }
    if (device_ != VK_NULL_HANDLE && buffer.handle != VK_NULL_HANDLE) {
        vkDestroyBuffer(device_, buffer.handle, nullptr);
    }
    if (device_ != VK_NULL_HANDLE && buffer.memory != VK_NULL_HANDLE) {
        vkFreeMemory(device_, buffer.memory, nullptr);
    }
    buffer = {};
}

void VulkanSkinningExecutor::destroy() {
    destroyRenderResources();
    destroyComputeResources();
    if (device_ != VK_NULL_HANDLE) {
        for (Frame& frame : frames_) {
            destroyBuffer(frame.input);
            destroyBuffer(frame.currentPalette);
            destroyBuffer(frame.previousPalette);
            destroyBuffer(frame.output);
            destroyBuffer(frame.drawUniform);
            frame.vertexCount = 0;
        }
    }
    physicalDevice_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    resourceCatalog_ = nullptr;
    lastUseSerial_ = 0;
    initialized_ = false;
    computeSupported_ = false;
    renderSupported_ = false;
}

}  // namespace VulkanRendererInternal
