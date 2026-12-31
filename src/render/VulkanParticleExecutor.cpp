#include "render/VulkanParticleExecutor.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace VulkanRendererInternal {
namespace {

constexpr std::uint32_t PARTICLE_LOCAL_SIZE = 64;

void checkVk(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(
            std::string(operation) + " failed with VkResult " +
            std::to_string(static_cast<int>(result)));
    }
}

}  // namespace

VulkanParticleExecutor::~VulkanParticleExecutor() {
    destroy();
}

void VulkanParticleExecutor::initialize(
    VkPhysicalDevice physicalDevice,
    VkDevice device,
    std::uint32_t graphicsQueueFamily,
    const std::string& shaderDirectory,
    std::uint32_t maxParticles,
    rpge::render::VulkanResourceCatalog* resourceCatalog) {
    destroy();
    resourceCatalog_ = resourceCatalog;
    physicalDevice_ = physicalDevice;
    device_ = device;
    maxParticles_ = maxParticles;
    fallbackReason_.clear();

    if (physicalDevice_ == VK_NULL_HANDLE || device_ == VK_NULL_HANDLE ||
        maxParticles_ == 0) {
        fallbackReason_ = "GPU particle executor received invalid Vulkan resources or capacity";
        return;
    }

    try {
        VkPhysicalDeviceProperties properties = {};
        vkGetPhysicalDeviceProperties(physicalDevice_, &properties);
        const VkDeviceSize freeListBytes = sizeof(particles::GpuFreeListHeader) +
            static_cast<VkDeviceSize>(maxParticles_) * sizeof(std::uint32_t);
        const VkDeviceSize particleBytes =
            static_cast<VkDeviceSize>(maxParticles_) *
            sizeof(particles::GpuParticle);
        if (properties.limits.maxPushConstantsSize <
                sizeof(particles::GpuEmitParams) ||
            properties.limits.maxStorageBufferRange < particleBytes ||
            properties.limits.maxStorageBufferRange < freeListBytes ||
            properties.limits.maxComputeWorkGroupInvocations <
                PARTICLE_LOCAL_SIZE ||
            properties.limits.maxComputeWorkGroupSize[0] <
                PARTICLE_LOCAL_SIZE) {
            fallbackReason_ =
                "GPU limits do not support the particle buffer, push constants, or 64-thread compute groups";
            return;
        }

        std::uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(
            physicalDevice_, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(
            physicalDevice_, &familyCount, families.data());
        if (graphicsQueueFamily >= families.size() ||
            families[graphicsQueueFamily].queueCount == 0 ||
            (families[graphicsQueueFamily].queueFlags &
             VK_QUEUE_COMPUTE_BIT) == 0) {
            fallbackReason_ =
                "The renderer graphics queue does not support compute dispatch";
            return;
        }

        createComputeResources(shaderDirectory);
        computeSupported_ = true;
    } catch (const std::exception& error) {
        destroy();
        physicalDevice_ = physicalDevice;
        device_ = device;
        maxParticles_ = maxParticles;
        fallbackReason_ = std::string("GPU particle compute setup failed: ") +
            error.what();
    } catch (...) {
        destroy();
        physicalDevice_ = physicalDevice;
        device_ = device;
        maxParticles_ = maxParticles;
        fallbackReason_ = "GPU particle compute setup failed with an unknown error";
    }
}

void VulkanParticleExecutor::createComputeResources(
    const std::string& shaderDirectory) {
    particles_ = createHostBuffer(
        static_cast<VkDeviceSize>(maxParticles_) *
            sizeof(particles::GpuParticle),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, "particles/storage");
    freeList_ = createHostBuffer(
        sizeof(particles::GpuFreeListHeader) +
            static_cast<VkDeviceSize>(maxParticles_) * sizeof(std::uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, "particles/free-list");
    indirect_ = createHostBuffer(
        sizeof(VkDrawIndirectCommand),
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, "particles/indirect-command");

    void* mapped = nullptr;
    checkVk(
        vkMapMemory(device_, particles_.memory, 0, particles_.size, 0, &mapped),
        "vkMapMemory(particle storage)");
    std::memset(mapped, 0, static_cast<std::size_t>(particles_.size));
    vkUnmapMemory(device_, particles_.memory);

    checkVk(
        vkMapMemory(device_, freeList_.memory, 0, freeList_.size, 0, &mapped),
        "vkMapMemory(particle free list)");
    std::memset(mapped, 0, static_cast<std::size_t>(freeList_.size));
    auto* header = static_cast<particles::GpuFreeListHeader*>(mapped);
    header->count = static_cast<std::int32_t>(maxParticles_);
    auto* indices = reinterpret_cast<std::uint32_t*>(header + 1);
    for (std::uint32_t i = 0; i < maxParticles_; ++i) indices[i] = i;
    vkUnmapMemory(device_, freeList_.memory);

    checkVk(
        vkMapMemory(device_, indirect_.memory, 0, indirect_.size, 0, &mapped),
        "vkMapMemory(particle indirect command)");
    const VkDrawIndirectCommand drawCommand = {
        6, maxParticles_, 0, 0
    };
    std::memcpy(mapped, &drawCommand, sizeof(drawCommand));
    vkUnmapMemory(device_, indirect_.memory);

    std::array<VkDescriptorSetLayoutBinding, 2> bindings = {};
    for (std::uint32_t i = 0; i < bindings.size(); ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo layoutInfo = {};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
    layoutInfo.pBindings = bindings.data();
    checkVk(
        vkCreateDescriptorSetLayout(
            device_, &layoutInfo, nullptr, &computeSetLayout_),
        "vkCreateDescriptorSetLayout(particles compute)");

    VkDescriptorPoolSize poolSize = {};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = 2;
    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    checkVk(
        vkCreateDescriptorPool(
            device_, &poolInfo, nullptr, &computeDescriptorPool_),
        "vkCreateDescriptorPool(particles compute)");

    VkDescriptorSetAllocateInfo setAllocation = {};
    setAllocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    setAllocation.descriptorPool = computeDescriptorPool_;
    setAllocation.descriptorSetCount = 1;
    setAllocation.pSetLayouts = &computeSetLayout_;
    checkVk(
        vkAllocateDescriptorSets(device_, &setAllocation, &computeSet_),
        "vkAllocateDescriptorSets(particles compute)");

    VkDescriptorBufferInfo bufferInfos[2] = {};
    bufferInfos[0] = {particles_.handle, 0, particles_.size};
    bufferInfos[1] = {freeList_.handle, 0, freeList_.size};
    VkWriteDescriptorSet writes[2] = {};
    for (std::uint32_t i = 0; i < std::size(writes); ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = computeSet_;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &bufferInfos[i];
    }
    vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);

    VkPushConstantRange pushRange = {};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.size = sizeof(particles::GpuEmitParams);
    VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
    pipelineLayoutInfo.sType =
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &computeSetLayout_;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    checkVk(
        vkCreatePipelineLayout(
            device_, &pipelineLayoutInfo, nullptr, &computePipelineLayout_),
        "vkCreatePipelineLayout(particles compute)");

    emitPipeline_ = createComputePipeline(
        shaderDirectory + "/particles_emit.comp.spv",
        computePipelineLayout_);
    updatePipeline_ = createComputePipeline(
        shaderDirectory + "/particles_update.comp.spv",
        computePipelineLayout_);
}

void VulkanParticleExecutor::createRenderResources(
    VkRenderPass renderPass,
    const std::vector<VkImageView>& depthViews,
    VkExtent2D extent,
    const std::string& shaderDirectory) {
    destroyRenderResources();
    if (!computeSupported_ || device_ == VK_NULL_HANDLE ||
        renderPass == VK_NULL_HANDLE || depthViews.empty() ||
        extent.width == 0 || extent.height == 0) {
        renderSupported_ = false;
        if (fallbackReason_.empty()) {
            fallbackReason_ =
                "GPU particle render pass or sampled depth views are unavailable";
        }
        return;
    }

    try {
        std::array<VkDescriptorSetLayoutBinding, 2> bindings = {};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo layoutInfo = {};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
        layoutInfo.pBindings = bindings.data();
        checkVk(
            vkCreateDescriptorSetLayout(
                device_, &layoutInfo, nullptr, &drawSetLayout_),
            "vkCreateDescriptorSetLayout(particles draw)");

        VkDescriptorPoolSize poolSizes[2] = {};
        poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSizes[0].descriptorCount =
            static_cast<std::uint32_t>(depthViews.size());
        poolSizes[1].type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        poolSizes[1].descriptorCount =
            static_cast<std::uint32_t>(depthViews.size());
        VkDescriptorPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = static_cast<std::uint32_t>(depthViews.size());
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = poolSizes;
        checkVk(
            vkCreateDescriptorPool(
                device_, &poolInfo, nullptr, &drawDescriptorPool_),
            "vkCreateDescriptorPool(particles draw)");

        std::vector<VkDescriptorSetLayout> layouts(
            depthViews.size(), drawSetLayout_);
        drawDescriptorSets_.resize(depthViews.size());
        VkDescriptorSetAllocateInfo setAllocation = {};
        setAllocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        setAllocation.descriptorPool = drawDescriptorPool_;
        setAllocation.descriptorSetCount =
            static_cast<std::uint32_t>(layouts.size());
        setAllocation.pSetLayouts = layouts.data();
        checkVk(
            vkAllocateDescriptorSets(
                device_, &setAllocation, drawDescriptorSets_.data()),
            "vkAllocateDescriptorSets(particles draw)");

        VkDescriptorBufferInfo particlesInfo = {
            particles_.handle, 0, particles_.size
        };
        std::vector<VkWriteDescriptorSet> writes(depthViews.size() * 2);
        std::vector<VkDescriptorImageInfo> imageInfos(depthViews.size());
        for (std::size_t i = 0; i < depthViews.size(); ++i) {
            imageInfos[i].imageView = depthViews[i];
            imageInfos[i].imageLayout =
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

            writes[i * 2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i * 2].dstSet = drawDescriptorSets_[i];
            writes[i * 2].dstBinding = 0;
            writes[i * 2].descriptorCount = 1;
            writes[i * 2].descriptorType =
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i * 2].pBufferInfo = &particlesInfo;

            writes[i * 2 + 1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i * 2 + 1].dstSet = drawDescriptorSets_[i];
            writes[i * 2 + 1].dstBinding = 1;
            writes[i * 2 + 1].descriptorCount = 1;
            writes[i * 2 + 1].descriptorType =
                VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
            writes[i * 2 + 1].pImageInfo = &imageInfos[i];
        }
        vkUpdateDescriptorSets(
            device_, static_cast<std::uint32_t>(writes.size()),
            writes.data(), 0, nullptr);

        VkPushConstantRange pushRange = {};
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        pushRange.size = sizeof(DrawPushConstants);
        VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
        pipelineLayoutInfo.sType =
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &drawSetLayout_;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &pushRange;
        checkVk(
            vkCreatePipelineLayout(
                device_, &pipelineLayoutInfo, nullptr, &drawPipelineLayout_),
            "vkCreatePipelineLayout(particles draw)");

        createDrawPipeline(renderPass, shaderDirectory);
        drawExtent_ = extent;
        renderSupported_ = true;
    } catch (const std::exception& error) {
        destroyRenderResources();
        renderSupported_ = false;
        fallbackReason_ = std::string("GPU particle render setup failed: ") +
            error.what();
    } catch (...) {
        destroyRenderResources();
        renderSupported_ = false;
        fallbackReason_ =
            "GPU particle render setup failed with an unknown error";
    }
}

void VulkanParticleExecutor::createDrawPipeline(
    VkRenderPass renderPass,
    const std::string& shaderDirectory) {
    const VkShaderModule vertex = createShaderModule(
        shaderDirectory + "/particles_draw.vert.spv");
    VkShaderModule fragment = VK_NULL_HANDLE;
    try {
        fragment = createShaderModule(
            shaderDirectory + "/particles_draw.frag.spv");

        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0].sType =
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex;
        stages[0].pName = "main";
        stages[1].sType =
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vertexInput = {};
        vertexInput.sType =
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo assembly = {};
        assembly.sType =
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport = {};
        viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster = {};
        raster.sType =
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample = {};
        multisample.sType =
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depthStencil = {};
        depthStencil.sType =
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depthStencil.depthTestEnable = VK_FALSE;
        depthStencil.depthWriteEnable = VK_FALSE;

        VkPipelineColorBlendAttachmentState blendAttachment = {};
        blendAttachment.blendEnable = VK_TRUE;
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstColorBlendFactor =
            VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor =
            VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend = {};
        blend.sType =
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        blend.attachmentCount = 1;
        blend.pAttachments = &blendAttachment;

        const VkDynamicState dynamicStates[] = {
            VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR
        };
        VkPipelineDynamicStateCreateInfo dynamic = {};
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = 2;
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
        createInfo.pColorBlendState = &blend;
        createInfo.pDynamicState = &dynamic;
        createInfo.layout = drawPipelineLayout_;
        createInfo.renderPass = renderPass;
        createInfo.subpass = 1;
        checkVk(
            vkCreateGraphicsPipelines(
                device_, VK_NULL_HANDLE, 1, &createInfo, nullptr,
                &drawPipeline_),
            "vkCreateGraphicsPipelines(particles)");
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

void VulkanParticleExecutor::recordCompute(
    VkCommandBuffer commandBuffer,
    const particles::GpuEmitParams& emit,
    const particles::GpuUpdateParams& update,
    std::uint64_t frameSerial) const {
    if (resourceCatalog_) {
        resourceCatalog_->markResourceUsed(particles_.catalogResource, frameSerial);
        resourceCatalog_->markResourceUsed(freeList_.catalogResource, frameSerial);
        resourceCatalog_->markResourceUsed(indirect_.catalogResource, frameSerial);
    }
    lastUseSerial_ = std::max(lastUseSerial_, frameSerial);
    if (!computeSupported_ || commandBuffer == VK_NULL_HANDLE) return;

    VkMemoryBarrier reuseBarrier = {};
    reuseBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    reuseBarrier.srcAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    reuseBarrier.dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(
        commandBuffer,
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &reuseBarrier, 0, nullptr, 0, nullptr);

    vkCmdBindPipeline(
        commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, updatePipeline_);
    vkCmdBindDescriptorSets(
        commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
        computePipelineLayout_, 0, 1, &computeSet_, 0, nullptr);
    particles::GpuUpdateParams updateParams = update;
    updateParams.maxParticles = maxParticles_;
    vkCmdPushConstants(
        commandBuffer, computePipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT,
        0, sizeof(updateParams), &updateParams);
    vkCmdDispatch(
        commandBuffer, (maxParticles_ + PARTICLE_LOCAL_SIZE - 1) /
            PARTICLE_LOCAL_SIZE, 1, 1);

    if (emit.count > 0) {
        VkMemoryBarrier updateToEmit = {};
        updateToEmit.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        updateToEmit.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        updateToEmit.dstAccessMask =
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 1, &updateToEmit, 0, nullptr, 0, nullptr);

        vkCmdBindPipeline(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, emitPipeline_);
        vkCmdBindDescriptorSets(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            computePipelineLayout_, 0, 1, &computeSet_, 0, nullptr);
        particles::GpuEmitParams emitParams = emit;
        emitParams.count = std::min(emitParams.count, maxParticles_);
        vkCmdPushConstants(
            commandBuffer, computePipelineLayout_,
            VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(emitParams), &emitParams);
        vkCmdDispatch(
            commandBuffer, (emitParams.count + PARTICLE_LOCAL_SIZE - 1) /
                PARTICLE_LOCAL_SIZE, 1, 1);
    }

    VkMemoryBarrier drawBarrier = {};
    drawBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    drawBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    drawBarrier.dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(
        commandBuffer,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
        0, 1, &drawBarrier, 0, nullptr, 0, nullptr);
}

void VulkanParticleExecutor::recordDraw(
    VkCommandBuffer commandBuffer,
    std::uint32_t imageIndex,
    VkExtent2D extent,
    const float viewProjection[16],
    const float cameraRight[3],
    const float cameraUp[3]) const {
    if (!supported() || commandBuffer == VK_NULL_HANDLE ||
        imageIndex >= drawDescriptorSets_.size() ||
        extent.width == 0 || extent.height == 0) {
        return;
    }
    vkCmdBindPipeline(
        commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipeline_);
    vkCmdBindDescriptorSets(
        commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
        drawPipelineLayout_, 0, 1, &drawDescriptorSets_[imageIndex],
        0, nullptr);
    DrawPushConstants constants = {};
    std::memcpy(constants.viewProjection, viewProjection,
        sizeof(constants.viewProjection));
    std::copy(cameraRight, cameraRight + 3, constants.cameraRight);
    std::copy(cameraUp, cameraUp + 3, constants.cameraUp);
    constants.cameraRight[3] = 160.0f;
    vkCmdPushConstants(
        commandBuffer, drawPipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT,
        0, sizeof(constants), &constants);

    VkViewport viewport = {};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    VkRect2D scissor = {};
    scissor.extent = extent;
    vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vkCmdDrawIndirect(commandBuffer, indirect_.handle, 0, 1,
        sizeof(VkDrawIndirectCommand));
}

void VulkanParticleExecutor::destroyRenderResources() {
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
    drawDescriptorSets_.clear();
    if (drawSetLayout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, drawSetLayout_, nullptr);
        drawSetLayout_ = VK_NULL_HANDLE;
    }
    drawExtent_ = {};
    renderSupported_ = false;
}

void VulkanParticleExecutor::destroy() {
    destroyRenderResources();
    if (device_ != VK_NULL_HANDLE) {
        if (emitPipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(device_, emitPipeline_, nullptr);
            emitPipeline_ = VK_NULL_HANDLE;
        }
        if (updatePipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(device_, updatePipeline_, nullptr);
            updatePipeline_ = VK_NULL_HANDLE;
        }
        if (computePipelineLayout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device_, computePipelineLayout_, nullptr);
            computePipelineLayout_ = VK_NULL_HANDLE;
        }
        if (computeDescriptorPool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device_, computeDescriptorPool_, nullptr);
            computeDescriptorPool_ = VK_NULL_HANDLE;
        }
        computeSet_ = VK_NULL_HANDLE;
        if (computeSetLayout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(
                device_, computeSetLayout_, nullptr);
            computeSetLayout_ = VK_NULL_HANDLE;
        }
        destroyBuffer(particles_);
        destroyBuffer(freeList_);
        destroyBuffer(indirect_);
    }
    physicalDevice_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    maxParticles_ = 0;
    resourceCatalog_ = nullptr;
    lastUseSerial_ = 0;
    computeSupported_ = false;
    renderSupported_ = false;
}

std::uint32_t VulkanParticleExecutor::findMemoryType(
    std::uint32_t typeFilter,
    VkMemoryPropertyFlags properties) const {
    VkPhysicalDeviceMemoryProperties memoryProperties = {};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memoryProperties);
    for (std::uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
        if ((typeFilter & (1u << i)) != 0 &&
            (memoryProperties.memoryTypes[i].propertyFlags & properties) ==
                properties) {
            return i;
        }
    }
    throw std::runtime_error("No host-coherent Vulkan memory type for particles");
}

VulkanParticleExecutor::Buffer VulkanParticleExecutor::createHostBuffer(
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    const char* catalogKey) {
    Buffer buffer;
    buffer.size = size;
    VkBufferCreateInfo bufferInfo = {};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    checkVk(
        vkCreateBuffer(device_, &bufferInfo, nullptr, &buffer.handle),
        "vkCreateBuffer(particles)");
    try {
        VkMemoryRequirements requirements = {};
        vkGetBufferMemoryRequirements(device_, buffer.handle, &requirements);
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        checkVk(
            vkAllocateMemory(
                device_, &allocation, nullptr, &buffer.memory),
            "vkAllocateMemory(particles)");
        checkVk(
            vkBindBufferMemory(
                device_, buffer.handle, buffer.memory, 0),
            "vkBindBufferMemory(particles)");
        if (resourceCatalog_ && catalogKey && *catalogKey) {
            buffer.catalogResource = resourceCatalog_->adoptBuffer(
                catalogKey, buffer.handle, buffer.memory,
                static_cast<std::uint64_t>(requirements.size));
        }
    } catch (...) {
        destroyBuffer(buffer);
        throw;
    }
    return buffer;
}

VkShaderModule VulkanParticleExecutor::createShaderModule(
    const std::string& path) const {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file) throw std::runtime_error("Could not open shader: " + path);
    const std::streamsize size = file.tellg();
    if (size <= 0 || size % 4 != 0) {
        throw std::runtime_error("Invalid SPIR-V size: " + path);
    }
    std::vector<std::uint32_t> code(
        static_cast<std::size_t>(size) / sizeof(std::uint32_t));
    file.seekg(0);
    if (!file.read(
            reinterpret_cast<char*>(code.data()), size)) {
        throw std::runtime_error("Could not read shader: " + path);
    }
    VkShaderModuleCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = static_cast<std::size_t>(size);
    createInfo.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    checkVk(
        vkCreateShaderModule(device_, &createInfo, nullptr, &module),
        "vkCreateShaderModule(particles)");
    return module;
}

VkPipeline VulkanParticleExecutor::createComputePipeline(
    const std::string& path,
    VkPipelineLayout layout) const {
    const VkShaderModule shader = createShaderModule(path);
    VkPipelineShaderStageCreateInfo stage = {};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = shader;
    stage.pName = "main";
    VkComputePipelineCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    createInfo.stage = stage;
    createInfo.layout = layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateComputePipelines(
        device_, VK_NULL_HANDLE, 1, &createInfo, nullptr, &pipeline);
    vkDestroyShaderModule(device_, shader, nullptr);
    checkVk(result, "vkCreateComputePipelines(particles)");
    return pipeline;
}

void VulkanParticleExecutor::destroyBuffer(Buffer& buffer) {
    if (device_ == VK_NULL_HANDLE) return;
    if (buffer.catalogResource && resourceCatalog_) {
        resourceCatalog_->retireResource(
            buffer.catalogResource, lastUseSerial_);
        buffer.catalogResource = {};
        buffer.handle = VK_NULL_HANDLE;
        buffer.memory = VK_NULL_HANDLE;
        buffer.size = 0;
        return;
    }
    if (buffer.handle != VK_NULL_HANDLE) {
        vkDestroyBuffer(device_, buffer.handle, nullptr);
        buffer.handle = VK_NULL_HANDLE;
    }
    if (buffer.memory != VK_NULL_HANDLE) {
        vkFreeMemory(device_, buffer.memory, nullptr);
        buffer.memory = VK_NULL_HANDLE;
    }
    buffer.size = 0;
}

}  // namespace VulkanRendererInternal
