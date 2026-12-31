#pragma once

#include "render/RenderGraph.h"

#include <vulkan/vulkan.h>

#include <cstddef>
#include <string>

namespace rpge::render {

// A single-queue Vulkan 1.0 memory dependency compiled from RenderGraph.
// Image layout transitions remain owned by the render pass that declares the
// attachment layouts; this batch orders accesses before the destination pass.
struct VulkanGraphBarrierBatch {
    VkPipelineStageFlags sourceStages = 0;
    VkPipelineStageFlags destinationStages = 0;
    VkMemoryBarrier memoryBarrier{};
    std::size_t barrierCount = 0;
    std::size_t aliasTransitionCount = 0;

    bool empty() const noexcept { return barrierCount == 0; }
};

inline VkPipelineStageFlags graphUsagePipelineStages(GraphUsage usage) noexcept {
    switch (usage) {
    case GraphUsage::Undefined:
        return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    case GraphUsage::ColorAttachment:
        return VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    case GraphUsage::DepthAttachment:
        return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
               VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    case GraphUsage::Sampled:
        // The current Vulkan postprocess executor samples only from fragment shaders.
        return VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    case GraphUsage::Storage:
        // Conservative stage selection also works on graphics queues without compute.
        return VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    case GraphUsage::TransferSource:
    case GraphUsage::TransferDestination:
        return VK_PIPELINE_STAGE_TRANSFER_BIT;
    case GraphUsage::VertexBuffer:
    case GraphUsage::IndexBuffer:
        return VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    case GraphUsage::IndirectBuffer:
        return VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
    case GraphUsage::UniformBuffer:
        return VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    case GraphUsage::Present:
        return VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    case GraphUsage::HostRead:
    case GraphUsage::HostWrite:
        return VK_PIPELINE_STAGE_HOST_BIT;
    }
    return VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
}

inline VkAccessFlags graphUsageAccessMask(GraphUsage usage) noexcept {
    switch (usage) {
    case GraphUsage::Undefined:
    case GraphUsage::Present:
        return 0;
    case GraphUsage::ColorAttachment:
        return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    case GraphUsage::DepthAttachment:
        return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    case GraphUsage::Sampled:
        return VK_ACCESS_SHADER_READ_BIT;
    case GraphUsage::Storage:
        return VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    case GraphUsage::TransferSource:
        return VK_ACCESS_TRANSFER_READ_BIT;
    case GraphUsage::TransferDestination:
        return VK_ACCESS_TRANSFER_WRITE_BIT;
    case GraphUsage::VertexBuffer:
        return VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    case GraphUsage::IndexBuffer:
        return VK_ACCESS_INDEX_READ_BIT;
    case GraphUsage::IndirectBuffer:
        return VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    case GraphUsage::UniformBuffer:
        return VK_ACCESS_UNIFORM_READ_BIT;
    case GraphUsage::HostRead:
        return VK_ACCESS_HOST_READ_BIT;
    case GraphUsage::HostWrite:
        return VK_ACCESS_HOST_WRITE_BIT;
    }
    return VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
}

// Builds the memory dependency required immediately before destinationPass.
// Cross-queue barriers are rejected rather than being incorrectly represented
// by a pipeline barrier: they require semaphore ordering and (for exclusive
// resources) matching release/acquire ownership transfers.
inline bool buildVulkanGraphBarrierBatch(
    const CompiledRenderGraph& graph,
    GraphPassId destinationPass,
    VulkanGraphBarrierBatch& output,
    std::string* error = nullptr) {
    output = {};
    if (!graph.valid) {
        if (error) *error = "Cannot translate an invalid RenderGraph";
        return false;
    }
    if (destinationPass >= graph.passOrder.size()) {
        if (error) *error = "RenderGraph destination pass is out of range";
        return false;
    }

    output.memoryBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    for (const GraphBarrier& barrier : graph.barriers) {
        if (barrier.destinationPass != destinationPass) continue;
        if (barrier.crossQueueDependency || barrier.queueOwnershipTransfer ||
            barrier.sourceQueue != barrier.destinationQueue) {
            if (error) {
                *error =
                    "Cross-queue RenderGraph dependency requires semaphore "
                    "and queue-family ownership synchronization";
            }
            output = {};
            return false;
        }

        if (barrier.aliasTransition) {
            // Different VkImage objects in one transient alias slot share
            // overlapping VkDeviceMemory. Order all prior memory writes before
            // the first access to the next logical image, independent of the
            // previous/next image's declared usage class.
            output.sourceStages |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            output.destinationStages |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            output.memoryBarrier.srcAccessMask |= VK_ACCESS_MEMORY_WRITE_BIT;
            output.memoryBarrier.dstAccessMask |=
                VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            ++output.aliasTransitionCount;
        } else {
            output.sourceStages |= graphUsagePipelineStages(barrier.before);
            output.destinationStages |= graphUsagePipelineStages(barrier.after);
            output.memoryBarrier.srcAccessMask |=
                graphUsageAccessMask(barrier.before);
            output.memoryBarrier.dstAccessMask |=
                graphUsageAccessMask(barrier.after);
        }
        ++output.barrierCount;
    }

    if (output.barrierCount == 0) return true;
    if (output.sourceStages == 0)
        output.sourceStages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    if (output.destinationStages == 0)
        output.destinationStages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    return true;
}

inline void recordVulkanGraphBarrierBatch(
    VkCommandBuffer commandBuffer,
    const VulkanGraphBarrierBatch& batch) noexcept {
    if (commandBuffer == VK_NULL_HANDLE || batch.empty()) return;
    vkCmdPipelineBarrier(
        commandBuffer,
        batch.sourceStages,
        batch.destinationStages,
        0,
        1,
        &batch.memoryBarrier,
        0,
        nullptr,
        0,
        nullptr);
}

} // namespace rpge::render
