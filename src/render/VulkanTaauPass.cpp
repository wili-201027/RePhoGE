#include "render/VulkanTaauPass.h"

#include <array>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace VulkanRendererInternal {
namespace {

void checkVk(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(
            std::string(operation) + " failed with VkResult " +
            std::to_string(static_cast<int>(result)));
    }
}

std::vector<char> readSpirv(const std::string& path) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file) {
        throw std::runtime_error("Could not open TAAU shader: " + path);
    }
    const std::streamsize size = file.tellg();
    if (size <= 0 || size % 4 != 0) {
        throw std::runtime_error("Invalid TAAU SPIR-V size: " + path);
    }
    std::vector<char> code(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(code.data(), size)) {
        throw std::runtime_error("Could not read TAAU shader: " + path);
    }
    return code;
}

}  // namespace

VulkanTaauPass::~VulkanTaauPass() {
    destroy();
}

std::uint32_t VulkanTaauPass::findMemoryType(
    std::uint32_t typeFilter,
    VkMemoryPropertyFlags properties) const {
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    vkGetPhysicalDeviceMemoryProperties(config_.physicalDevice, &memoryProperties);
    for (std::uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
        if ((typeFilter & (1u << i)) != 0 &&
            (memoryProperties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    throw std::runtime_error("No compatible device-local memory for TAAU history");
}

VkShaderModule VulkanTaauPass::createShaderModule(const std::string& path) const {
    const std::vector<char> code = readSpirv(path);
    VkShaderModuleCreateInfo createInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    createInfo.codeSize = code.size();
    createInfo.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
    VkShaderModule shader = VK_NULL_HANDLE;
    checkVk(
        vkCreateShaderModule(config_.device, &createInfo, nullptr, &shader),
        "vkCreateShaderModule(TAAU)");
    return shader;
}

void VulkanTaauPass::initialize(Config config) {
    destroy();
    config_ = std::move(config);
    if (config_.physicalDevice == VK_NULL_HANDLE ||
        config_.device == VK_NULL_HANDLE ||
        config_.colorFormat == VK_FORMAT_UNDEFINED ||
        config_.outputExtent.width == 0 ||
        config_.outputExtent.height == 0 ||
        config_.renderExtent.width == 0 ||
        config_.renderExtent.height == 0 ||
        config_.sceneColorViews.empty() ||
        config_.sceneColorViews.size() != config_.depthViews.size() ||
        config_.sceneColorViews.size() != config_.velocityViews.size() ||
        config_.shaderDirectory.empty()) {
        destroy();
        throw std::invalid_argument("Invalid Vulkan TAAU pass configuration");
    }

    try {
        createHistoryImages();
        createRenderPass();
        createDescriptors();
        createFramebuffers();
        createPipeline();
    } catch (...) {
        destroy();
        throw;
    }
}

void VulkanTaauPass::createHistoryImages() {
    for (ColorTarget& target : history_) {
        VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent = {
            config_.outputExtent.width, config_.outputExtent.height, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.format = config_.colorFormat;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage =
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateImage(config_.device, &imageInfo, nullptr, &target.image),
            "vkCreateImage(TAAU history)");

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(config_.device, target.image, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(
            vkAllocateMemory(config_.device, &allocation, nullptr, &target.memory),
            "vkAllocateMemory(TAAU history)");
        checkVk(
            vkBindImageMemory(config_.device, target.image, target.memory, 0),
            "vkBindImageMemory(TAAU history)");

        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = target.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = config_.colorFormat;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.layerCount = 1;
        checkVk(
            vkCreateImageView(config_.device, &viewInfo, nullptr, &target.view),
            "vkCreateImageView(TAAU history)");
    }
}

void VulkanTaauPass::createRenderPass() {
    VkAttachmentDescription colorAttachment{};
    colorAttachment.format = config_.colorFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentReference colorReference{};
    colorReference.attachment = 0;
    colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;

    std::array<VkSubpassDependency, 2> dependencies{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo createInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    createInfo.attachmentCount = 1;
    createInfo.pAttachments = &colorAttachment;
    createInfo.subpassCount = 1;
    createInfo.pSubpasses = &subpass;
    createInfo.dependencyCount = static_cast<std::uint32_t>(dependencies.size());
    createInfo.pDependencies = dependencies.data();
    checkVk(
        vkCreateRenderPass(config_.device, &createInfo, nullptr, &renderPass_),
        "vkCreateRenderPass(TAAU)");
}

void VulkanTaauPass::createDescriptors() {
    std::array<VkDescriptorSetLayoutBinding, 4> bindings{};
    for (std::uint32_t i = 0; i < bindings.size(); ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo layoutInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
    layoutInfo.pBindings = bindings.data();
    checkVk(
        vkCreateDescriptorSetLayout(
            config_.device, &layoutInfo, nullptr, &descriptorSetLayout_),
        "vkCreateDescriptorSetLayout(TAAU)");

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.size = sizeof(PushConstants);
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &descriptorSetLayout_;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    checkVk(
        vkCreatePipelineLayout(
            config_.device, &pipelineLayoutInfo, nullptr, &pipelineLayout_),
        "vkCreatePipelineLayout(TAAU)");

    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.maxLod = 0.0f;
    checkVk(
        vkCreateSampler(config_.device, &samplerInfo, nullptr, &sampler_),
        "vkCreateSampler(TAAU)");

    const std::uint32_t setCount = static_cast<std::uint32_t>(
        config_.sceneColorViews.size() * HISTORY_COUNT);
    VkDescriptorPoolSize poolSize{
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, setCount * 4};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = setCount;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    checkVk(
        vkCreateDescriptorPool(config_.device, &poolInfo, nullptr, &descriptorPool_),
        "vkCreateDescriptorPool(TAAU)");

    std::vector<VkDescriptorSetLayout> layouts(setCount, descriptorSetLayout_);
    descriptorSets_.resize(setCount);
    VkDescriptorSetAllocateInfo allocateInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = descriptorPool_;
    allocateInfo.descriptorSetCount = setCount;
    allocateInfo.pSetLayouts = layouts.data();
    checkVk(
        vkAllocateDescriptorSets(
            config_.device, &allocateInfo, descriptorSets_.data()),
        "vkAllocateDescriptorSets(TAAU)");

    for (std::size_t imageIndex = 0;
         imageIndex < config_.sceneColorViews.size(); ++imageIndex) {
        for (std::size_t historyIndex = 0;
             historyIndex < HISTORY_COUNT; ++historyIndex) {
            const std::size_t descriptorIndex =
                imageIndex * HISTORY_COUNT + historyIndex;
            const std::array<VkDescriptorImageInfo, 4> imageInfos{{
                {sampler_, config_.sceneColorViews[imageIndex],
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {sampler_, config_.depthViews[imageIndex],
                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
                {sampler_, history_[historyIndex].view,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {sampler_, config_.velocityViews[imageIndex],
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            }};
            std::array<VkWriteDescriptorSet, 4> writes{};
            for (std::uint32_t binding = 0; binding < writes.size(); ++binding) {
                writes[binding] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                writes[binding].dstSet = descriptorSets_[descriptorIndex];
                writes[binding].dstBinding = binding;
                writes[binding].descriptorCount = 1;
                writes[binding].descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[binding].pImageInfo = &imageInfos[binding];
            }
            vkUpdateDescriptorSets(
                config_.device,
                static_cast<std::uint32_t>(writes.size()), writes.data(),
                0, nullptr);
        }
    }
}

void VulkanTaauPass::createFramebuffers() {
    for (std::size_t i = 0; i < HISTORY_COUNT; ++i) {
        VkFramebufferCreateInfo createInfo{
            VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = renderPass_;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &history_[i].view;
        createInfo.width = config_.outputExtent.width;
        createInfo.height = config_.outputExtent.height;
        createInfo.layers = 1;
        checkVk(
            vkCreateFramebuffer(
                config_.device, &createInfo, nullptr, &framebuffers_[i]),
            "vkCreateFramebuffer(TAAU)");
    }
}

void VulkanTaauPass::createPipeline() {
    VkShaderModule vertex = createShaderModule(
        config_.shaderDirectory + "/fullscreen.vert.spv");
    VkShaderModule fragment = VK_NULL_HANDLE;
    try {
        fragment = createShaderModule(config_.shaderDirectory + "/taau.frag.spv");
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment;
        stages[1].pName = "main";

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
        depth.depthTestEnable = VK_FALSE;
        depth.depthWriteEnable = VK_FALSE;
        depth.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState colorAttachment{};
        colorAttachment.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo colorBlend{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        colorBlend.attachmentCount = 1;
        colorBlend.pAttachments = &colorAttachment;
        const std::array<VkDynamicState, 2> dynamicStates{{
            VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}};
        VkPipelineDynamicStateCreateInfo dynamic{
            VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = static_cast<std::uint32_t>(dynamicStates.size());
        dynamic.pDynamicStates = dynamicStates.data();

        VkGraphicsPipelineCreateInfo createInfo{
            VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        createInfo.stageCount = static_cast<std::uint32_t>(stages.size());
        createInfo.pStages = stages.data();
        createInfo.pVertexInputState = &vertexInput;
        createInfo.pInputAssemblyState = &assembly;
        createInfo.pViewportState = &viewport;
        createInfo.pRasterizationState = &rasterization;
        createInfo.pMultisampleState = &multisample;
        createInfo.pDepthStencilState = &depth;
        createInfo.pColorBlendState = &colorBlend;
        createInfo.pDynamicState = &dynamic;
        createInfo.layout = pipelineLayout_;
        createInfo.renderPass = renderPass_;
        createInfo.subpass = 0;
        checkVk(
            vkCreateGraphicsPipelines(
                config_.device, VK_NULL_HANDLE, 1, &createInfo, nullptr, &pipeline_),
            "vkCreateGraphicsPipelines(TAAU)");
    } catch (...) {
        if (fragment != VK_NULL_HANDLE) {
            vkDestroyShaderModule(config_.device, fragment, nullptr);
        }
        vkDestroyShaderModule(config_.device, vertex, nullptr);
        throw;
    }
    vkDestroyShaderModule(config_.device, fragment, nullptr);
    vkDestroyShaderModule(config_.device, vertex, nullptr);
}

VkImageView VulkanTaauPass::historyView(std::size_t index) const {
    if (index >= HISTORY_COUNT) {
        throw std::out_of_range("TAAU history index is out of range");
    }
    return history_[index].view;
}

void VulkanTaauPass::recordPrepareHistory(VkCommandBuffer commandBuffer) const {
    if (historyInitialized_) return;
    std::array<VkImageMemoryBarrier, HISTORY_COUNT> barriers{};
    for (std::size_t i = 0; i < HISTORY_COUNT; ++i) {
        VkImageMemoryBarrier& barrier = barriers[i];
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = history_[i].image;
        barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.layerCount = 1;
    }
    vkCmdPipelineBarrier(
        commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
        0, nullptr, 0, nullptr,
        static_cast<std::uint32_t>(barriers.size()), barriers.data());
}

void VulkanTaauPass::record(
    VkCommandBuffer commandBuffer,
    std::uint32_t imageIndex,
    std::uint32_t readIndex,
    std::uint32_t writeIndex,
    float jitterX,
    float jitterY,
    float previousJitterX,
    float previousJitterY,
    bool historyValid,
    std::uint32_t debugMode) const {
    if (imageIndex >= config_.sceneColorViews.size() ||
        readIndex >= HISTORY_COUNT || writeIndex >= HISTORY_COUNT ||
        readIndex == writeIndex || pipeline_ == VK_NULL_HANDLE) {
        throw std::out_of_range("Invalid TAAU frame or history index");
    }

    VkRenderPassBeginInfo renderBegin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderBegin.renderPass = renderPass_;
    renderBegin.framebuffer = framebuffers_[writeIndex];
    renderBegin.renderArea.extent = config_.outputExtent;
    vkCmdBeginRenderPass(commandBuffer, &renderBegin, VK_SUBPASS_CONTENTS_INLINE);

    const VkViewport viewport{
        0.0f, 0.0f,
        static_cast<float>(config_.outputExtent.width),
        static_cast<float>(config_.outputExtent.height),
        0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, config_.outputExtent};
    vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    const VkDescriptorSet descriptorSet =
        descriptorSets_[imageIndex * HISTORY_COUNT + readIndex];
    vkCmdBindDescriptorSets(
        commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
        0, 1, &descriptorSet, 0, nullptr);

    PushConstants constants{};
    constants.jitterLowRes[0] = jitterX;
    constants.jitterLowRes[1] = jitterY;
    constants.previousJitterLowRes[0] = previousJitterX;
    constants.previousJitterLowRes[1] = previousJitterY;
    constants.lowResSize[0] = static_cast<float>(config_.renderExtent.width);
    constants.lowResSize[1] = static_cast<float>(config_.renderExtent.height);
    constants.highResSize[0] = static_cast<float>(config_.outputExtent.width);
    constants.highResSize[1] = static_cast<float>(config_.outputExtent.height);
    constants.historyValid = historyValid ? 1u : 0u;
    constants.debugMode = debugMode;
    vkCmdPushConstants(
        commandBuffer, pipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT,
        0, sizeof(constants), &constants);
    vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    vkCmdEndRenderPass(commandBuffer);
}

void VulkanTaauPass::destroyTarget(ColorTarget& target) {
    if (config_.device != VK_NULL_HANDLE && target.view != VK_NULL_HANDLE) {
        vkDestroyImageView(config_.device, target.view, nullptr);
    }
    if (config_.device != VK_NULL_HANDLE && target.image != VK_NULL_HANDLE) {
        vkDestroyImage(config_.device, target.image, nullptr);
    }
    if (config_.device != VK_NULL_HANDLE && target.memory != VK_NULL_HANDLE) {
        vkFreeMemory(config_.device, target.memory, nullptr);
    }
    target = {};
}

void VulkanTaauPass::destroy() {
    if (config_.device != VK_NULL_HANDLE) {
        if (pipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(config_.device, pipeline_, nullptr);
            pipeline_ = VK_NULL_HANDLE;
        }
        for (VkFramebuffer& framebuffer : framebuffers_) {
            if (framebuffer != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(config_.device, framebuffer, nullptr);
                framebuffer = VK_NULL_HANDLE;
            }
        }
        if (descriptorPool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(config_.device, descriptorPool_, nullptr);
            descriptorPool_ = VK_NULL_HANDLE;
        }
        descriptorSets_.clear();
        if (pipelineLayout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(config_.device, pipelineLayout_, nullptr);
            pipelineLayout_ = VK_NULL_HANDLE;
        }
        if (descriptorSetLayout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(
                config_.device, descriptorSetLayout_, nullptr);
            descriptorSetLayout_ = VK_NULL_HANDLE;
        }
        if (sampler_ != VK_NULL_HANDLE) {
            vkDestroySampler(config_.device, sampler_, nullptr);
            sampler_ = VK_NULL_HANDLE;
        }
        if (renderPass_ != VK_NULL_HANDLE) {
            vkDestroyRenderPass(config_.device, renderPass_, nullptr);
            renderPass_ = VK_NULL_HANDLE;
        }
        for (ColorTarget& target : history_) {
            destroyTarget(target);
        }
    }
    config_ = {};
    historyInitialized_ = false;
}

}  // namespace VulkanRendererInternal
