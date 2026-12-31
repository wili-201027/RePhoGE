#include "render/VulkanPostFxExecutor.h"
#include "modules/postprocess/PostProcess.h"
#include "render/RenderGraph.h"
#include "render/VulkanRenderGraphSync.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace {

constexpr std::uint32_t FRAMES_IN_FLIGHT = 2;

void checkVk(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(
            std::string(operation) + " failed with VkResult " +
            std::to_string(static_cast<int>(result)));
    }
}

std::vector<char> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file) {
        throw std::runtime_error("Could not open Vulkan shader: " + path);
    }
    const std::streamsize size = file.tellg();
    if (size <= 0 || size % 4 != 0) {
        throw std::runtime_error("Invalid SPIR-V shader size: " + path);
    }
    std::vector<char> data(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(data.data(), size)) {
        throw std::runtime_error("Could not read Vulkan shader: " + path);
    }
    return data;
}

}  // namespace

struct VulkanPostFxExecutor::Impl {
    struct ColorTarget {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        rpge::render::ResourceHandle resource;
    };

    struct LogicalTarget {
        VkExtent2D extent = {};
        std::size_t physicalIndex = 0;
        // In catalog mode each logical alias has a distinct VkImage/VkImageView
        // while images in the same graph slot share one VkDeviceMemory.
        std::vector<ColorTarget> frames;
    };

    struct PhysicalTarget {
        VkExtent2D extent = {};
        std::string label;
        std::vector<ColorTarget> frames;
    };

    struct Pass {
        postfx::PassDesc desc;
        std::uint32_t descriptorBindingCount = 0;
        VkDescriptorSetLayout descriptorSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        std::vector<VkFramebuffer> framebuffers;
        std::vector<VkDescriptorSet> descriptorSets;
        std::vector<rpge::render::MaterialHandle> descriptorMaterials;
    };

    explicit Impl(Config input) : config(std::move(input)) {
        try {
            initialize();
        } catch (...) {
            destroy();
            throw;
        }
    }

    ~Impl() {
        destroy();
    }

    Config config;
    std::unordered_map<std::string, LogicalTarget> targets;
    std::vector<PhysicalTarget> physicalTargets;
    std::vector<Pass> passes;
    rpge::render::CompiledRenderGraph compiledGraph;
    std::vector<rpge::render::VulkanGraphBarrierBatch> barriersBeforePass;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorPool fxaaDescriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> fxaaDescriptorSets;

    std::vector<rpge::render::MaterialHandle> fxaaDescriptorMaterials;
    std::array<rpge::render::ResourceHandle, 2> taauResourceHandles{};
    std::vector<rpge::render::ResourceHandle> depthResourceHandles;
    std::vector<rpge::render::MaterialHandle> ownedMaterials;
    std::vector<rpge::render::ResourceHandle> ownedResources;

    void rememberResource(rpge::render::ResourceHandle handle) {
        if (!handle) return;
        if (std::find(ownedResources.begin(), ownedResources.end(), handle) ==
            ownedResources.end()) {
            ownedResources.push_back(handle);
        }
    }

    static std::uint64_t hashString(const std::string& value) noexcept {
        std::uint64_t hash = 1469598103934665603ull;
        for (unsigned char ch : value) {
            hash ^= ch;
            hash *= 1099511628211ull;
        }
        return hash;
    }

    void rememberMaterial(rpge::render::MaterialHandle handle) {
        if (!handle) return;
        if (std::find(ownedMaterials.begin(), ownedMaterials.end(), handle) ==
            ownedMaterials.end()) {
            ownedMaterials.push_back(handle);
        }
    }

    rpge::render::ResourceHandle inputResource(
        const std::string& name,
        std::size_t imageIndex,
        std::size_t frameIndex,
        std::uint32_t historyIndex) const {
        if (name == "taauRaw") {
            if (historyIndex >= taauResourceHandles.size()) return {};
            return taauResourceHandles[historyIndex];
        }
        if (name == "depth") {
            if (imageIndex >= depthResourceHandles.size()) return {};
            return depthResourceHandles[imageIndex];
        }
        const auto target = targets.find(
            name == "sceneColor" ? "postfxInput" : name);
        if (target == targets.end() ||
            target->second.physicalIndex >= physicalTargets.size() ||
            frameIndex >= config.frameCount) {
            return {};
        }
        if (config.resourceCatalog) {
            if (frameIndex >= target->second.frames.size()) return {};
            return target->second.frames[frameIndex].resource;
        }
        return physicalTargets[target->second.physicalIndex]
            .frames.at(frameIndex).resource;
    }

    void registerExternalImages() {
        if (!config.resourceCatalog) return;
        const VkExtent2D taauExtent =
            config.taauHistoryExtent.width > 0 &&
                    config.taauHistoryExtent.height > 0
                ? config.taauHistoryExtent
                : config.extent;
        const VkExtent2D depthExtent =
            config.depthExtent.width > 0 &&
                    config.depthExtent.height > 0
                ? config.depthExtent
                : config.extent;
        const std::uint64_t taauPixels =
            static_cast<std::uint64_t>(taauExtent.width) *
            static_cast<std::uint64_t>(taauExtent.height);
        const std::uint64_t depthPixels =
            static_cast<std::uint64_t>(depthExtent.width) *
            static_cast<std::uint64_t>(depthExtent.height);
        for (std::size_t i = 0; i < config.taauHistoryViews.size(); ++i) {
            taauResourceHandles[i] =
                config.resourceCatalog->registerExternalImage(
                    "postfx/external/taau/" + std::to_string(i),
                    config.taauHistoryViews[i],
                    std::max<std::uint64_t>(1, taauPixels * 8u));
            if (!taauResourceHandles[i]) {
                throw std::runtime_error(
                    "Failed to register external TAAU history image");
            }
            rememberResource(taauResourceHandles[i]);
        }
        depthResourceHandles.resize(config.depthViews.size());
        for (std::size_t i = 0; i < config.depthViews.size(); ++i) {
            depthResourceHandles[i] =
                config.resourceCatalog->registerExternalImage(
                    "postfx/external/depth/" + std::to_string(i),
                    config.depthViews[i],
                    std::max<std::uint64_t>(1, depthPixels * 4u));
            if (!depthResourceHandles[i]) {
                throw std::runtime_error(
                    "Failed to register external depth image");
            }
            rememberResource(depthResourceHandles[i]);
        }
    }

    void initialize() {
        if (config.physicalDevice == VK_NULL_HANDLE ||
            config.device == VK_NULL_HANDLE ||
            config.renderPass == VK_NULL_HANDLE ||
            config.colorFormat == VK_FORMAT_UNDEFINED ||
            config.sampler == VK_NULL_HANDLE ||
            config.fxaaDescriptorSetLayout == VK_NULL_HANDLE ||
            config.swapchainImageCount == 0 ||
            config.frameCount != FRAMES_IN_FLIGHT ||
            config.depthViews.size() != config.swapchainImageCount) {
            throw std::invalid_argument("Invalid Vulkan postprocess configuration");
        }

        Pass cropPass;
        cropPass.desc.name = "crop_taau";
        cropPass.desc.shader = "crop_taau.frag";
        cropPass.desc.inputs = {"taauRaw"};
        cropPass.desc.output = "postfxInput";
        cropPass.desc.resolutionScale = 1.0f;
        passes.push_back(std::move(cropPass));
        for (postfx::PassDesc& desc :
             postfx::PostProcessStack().buildPassList()) {
            Pass pass;
            pass.desc = std::move(desc);
            passes.push_back(std::move(pass));
        }
        if (passes.empty()) {
            throw std::runtime_error("Postprocess pass list is empty");
        }

        registerExternalImages();
        createTargets();
        createPassResources();
        createFxaaDescriptors();
    }

    std::uint32_t findMemoryType(
        std::uint32_t typeFilter,
        VkMemoryPropertyFlags properties) const {
        VkPhysicalDeviceMemoryProperties memoryProperties = {};
        vkGetPhysicalDeviceMemoryProperties(
            config.physicalDevice, &memoryProperties);
        for (std::uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
            if ((typeFilter & (1u << i)) != 0 &&
                (memoryProperties.memoryTypes[i].propertyFlags & properties) ==
                    properties) {
                return i;
            }
        }
        throw std::runtime_error("Failed to find suitable Vulkan memory type");
    }

    void createColorTarget(
        ColorTarget& target,
        VkExtent2D extent,
        const std::string& label) {
        if (config.resourceCatalog) {
            target.resource = config.resourceCatalog->createImage(
                label,
                extent,
                config.colorFormat,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT,
                0);
            if (!target.resource) {
                throw std::runtime_error(
                    "Vulkan resource catalog could not allocate " + label);
            }
            target.image = config.resourceCatalog->image(target.resource);
            target.view = config.resourceCatalog->imageView(target.resource);
            rememberResource(target.resource);
            if (target.image == VK_NULL_HANDLE ||
                target.view == VK_NULL_HANDLE) {
                config.resourceCatalog->retireResource(
                    target.resource,
                    std::numeric_limits<std::uint64_t>::max());
                target = {};
                throw std::runtime_error(
                    "Vulkan resource catalog returned an incomplete image " + label);
            }
            return;
        }

        VkImageCreateInfo imageInfo = {};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent = {extent.width, extent.height, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.format = config.colorFormat;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage =
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        checkVk(
            vkCreateImage(
                config.device, &imageInfo, nullptr, &target.image),
            (std::string("vkCreateImage(") + label + ")").c_str());

        VkMemoryRequirements requirements = {};
        vkGetImageMemoryRequirements(
            config.device, target.image, &requirements);
        VkMemoryAllocateInfo allocation = {};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checkVk(
            vkAllocateMemory(
                config.device, &allocation, nullptr, &target.memory),
            (std::string("vkAllocateMemory(") + label + ")").c_str());
        checkVk(
            vkBindImageMemory(
                config.device, target.image, target.memory, 0),
            (std::string("vkBindImageMemory(") + label + ")").c_str());

        VkImageViewCreateInfo viewInfo = {};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = target.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = config.colorFormat;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;
        checkVk(
            vkCreateImageView(
                config.device, &viewInfo, nullptr, &target.view),
            (std::string("vkCreateImageView(") + label + ")").c_str());
    }

    void createTargets() {
        std::unordered_map<std::string, std::size_t> targetIndices;
        std::vector<VkExtent2D> targetExtents;
        for (std::size_t passIndex = 0; passIndex < passes.size(); ++passIndex) {
            const Pass& pass = passes[passIndex];
            const float scale = pass.desc.resolutionScale;
            if (!std::isfinite(scale) || scale <= 0.0f || scale > 1.0f ||
                pass.desc.output.empty() || pass.desc.inputs.empty() ||
                pass.desc.pushCount < 0 ||
                pass.desc.pushCount > static_cast<int>(pass.desc.push.size())) {
                throw std::runtime_error(
                    "Invalid postprocess pass description: " + pass.desc.name);
            }
            const VkExtent2D targetExtent = {
                std::max(1u, static_cast<std::uint32_t>(
                    std::ceil(static_cast<double>(config.extent.width) * scale))),
                std::max(1u, static_cast<std::uint32_t>(
                    std::ceil(static_cast<double>(config.extent.height) * scale)))
            };
            const auto existing = targetIndices.find(pass.desc.output);
            if (existing == targetIndices.end()) {
                targetIndices.emplace(pass.desc.output, targetExtents.size());
                targetExtents.push_back(targetExtent);
            } else {
                const VkExtent2D previous = targetExtents[existing->second];
                if (previous.width != targetExtent.width ||
                    previous.height != targetExtent.height) {
                    throw std::runtime_error(
                        "Postprocess output has inconsistent resolutions: " +
                        pass.desc.output);
                }
            }
        }

        // Describe every attachment and its actual readers/writers in one graph.
        // TAAU/depth/swapchain are imported resources owned by their respective
        // renderer passes; postfx targets are transient and may be aliased.
        rpge::render::RenderGraph graph;
        std::unordered_map<std::string, rpge::render::GraphResourceId> resourceIds;
        const auto makeImageDesc = [&](VkExtent2D extent, bool transient) {
            rpge::render::GraphResourceDesc desc;
            desc.kind = rpge::render::GraphResourceKind::Image;
            const std::uint64_t bytesPerPixel =
                config.colorFormat == VK_FORMAT_R32G32B32A32_SFLOAT ? 16u : 8u;
            desc.sizeBytes = static_cast<std::uint64_t>(extent.width) *
                static_cast<std::uint64_t>(extent.height) * bytesPerPixel;
            desc.alignment = 256;
            desc.memoryTypeBits = 0xFFFFFFFFu;
            // Color format and exact extent are part of alias compatibility.
            desc.aliasClass =
                (static_cast<std::uint64_t>(config.colorFormat) << 48) ^
                (static_cast<std::uint64_t>(extent.width) << 24) ^
                static_cast<std::uint64_t>(extent.height);
            desc.usageMask = 0x3u; // color attachment + sampled image
            desc.transient = transient;
            desc.aliasable = transient;
            return desc;
        };
        const VkExtent2D fullExtent = config.extent;
        const auto taauId = graph.importResource(
            "taauRaw", makeImageDesc(fullExtent, false));
        const auto depthId = graph.importResource(
            "depth", makeImageDesc(fullExtent, false));
        const auto swapchainId = graph.importResource(
            "swapchain", makeImageDesc(fullExtent, false));
        resourceIds.emplace("taauRaw", taauId);
        resourceIds.emplace("depth", depthId);
        resourceIds.emplace("swapchain", swapchainId);

        std::vector<rpge::render::GraphResourceId> targetResourceIds(
            targetIndices.size(), rpge::render::InvalidGraphId);
        for (const auto& target : targetIndices) {
            const VkExtent2D targetExtent = targetExtents[target.second];
            const auto id = graph.createResource(
                target.first, makeImageDesc(targetExtent, true));
            resourceIds.emplace(target.first, id);
            targetResourceIds[target.second] = id;
        }

        // Inputs produced outside this executor (TAAU scene color and the
        // sampled scene depth) enter the graph as imported, non-aliasable images.
        for (const Pass& pass : passes) {
            for (const std::string& input : pass.desc.inputs) {
                const std::string resolved =
                    input == "sceneColor" ? "postfxInput" : input;
                if (resourceIds.find(resolved) != resourceIds.end()) continue;
                const auto external = graph.importResource(
                    resolved, makeImageDesc(fullExtent, false));
                resourceIds.emplace(resolved, external);
            }
        }

        for (const Pass& pass : passes) {
            rpge::render::GraphPassDesc graphPass;
            graphPass.name = pass.desc.name;
            graphPass.queue = rpge::render::GraphQueue::Graphics;
            for (const std::string& input : pass.desc.inputs) {
                const std::string resolved =
                    input == "sceneColor" ? "postfxInput" : input;
                const auto found = resourceIds.find(resolved);
                if (found == resourceIds.end()) {
                    throw std::runtime_error(
                        "Postprocess pass reads an undeclared resource: " +
                        pass.desc.name + " / " + resolved);
                }
                graphPass.resources.push_back({
                    found->second,
                    rpge::render::GraphAccess::Read,
                    rpge::render::GraphUsage::Sampled
                });
            }
            const auto output = resourceIds.find(pass.desc.output);
            if (output == resourceIds.end()) {
                throw std::runtime_error(
                    "Postprocess pass writes an undeclared resource: " +
                    pass.desc.name + " / " + pass.desc.output);
            }
            graphPass.resources.push_back({
                output->second,
                rpge::render::GraphAccess::Write,
                rpge::render::GraphUsage::ColorAttachment
            });
            graph.addPass(graphPass);
        }

        // The postColor attachment remains live until the FXAA/presentation pass.
        graph.addPass({
            "fxaa_composite",
            rpge::render::GraphQueue::Graphics,
            {
                {resourceIds.at("postColor"),
                 rpge::render::GraphAccess::Read,
                 rpge::render::GraphUsage::Sampled},
                {swapchainId,
                 rpge::render::GraphAccess::Write,
                 rpge::render::GraphUsage::Present}
            },
            {}
        });

        const rpge::render::CompiledRenderGraph compiled = graph.compile();
        if (!compiled.valid) {
            throw std::runtime_error(
                "Postprocess RenderGraph compilation failed: " + compiled.error);
        }
        // All postprocess passes currently execute on the graphics queue.
        // Translate their incoming graph dependencies to Vulkan memory
        // barriers. Attachment layout transitions remain owned by render passes.
        compiledGraph = compiled;
        barriersBeforePass.assign(
            passes.size() + 1,
            rpge::render::VulkanGraphBarrierBatch{});
        for (std::size_t passIndex = 0;
             passIndex < barriersBeforePass.size();
             ++passIndex) {
            std::string barrierError;
            if (!rpge::render::buildVulkanGraphBarrierBatch(
                    compiledGraph,
                    static_cast<rpge::render::GraphPassId>(passIndex),
                    barriersBeforePass[passIndex],
                    &barrierError)) {
                throw std::runtime_error(
                    "Postprocess Vulkan synchronization planning failed: " +
                    barrierError);
            }
        }

        physicalTargets.resize(compiled.aliasSlots.size());
        for (const auto& target : targetIndices) {
            const rpge::render::GraphResourceId resource =
                targetResourceIds[target.second];
            const std::size_t physicalIndex =
                compiled.resourceAliasSlots[resource];
            if (physicalIndex >= physicalTargets.size()) {
                throw std::runtime_error(
                    "Postprocess RenderGraph did not allocate target: " +
                    target.first);
            }
            LogicalTarget& logical = targets[target.first];
            logical.extent = targetExtents[target.second];
            logical.physicalIndex = physicalIndex;
            PhysicalTarget& physical = physicalTargets[physicalIndex];
            if (physical.label.empty()) {
                physical.extent = logical.extent;
                physical.label = target.first;
            } else if (physical.extent.width != logical.extent.width ||
                       physical.extent.height != logical.extent.height) {
                throw std::runtime_error(
                    "Postprocess RenderGraph attempted an incompatible image alias");
            }
        }

        std::vector<std::vector<std::string>> slotTargets(
            physicalTargets.size());
        for (const auto& target : targetIndices) {
            const LogicalTarget& logical = targets.at(target.first);
            slotTargets[logical.physicalIndex].push_back(target.first);
        }

        for (std::size_t slotIndex = 0;
             slotIndex < physicalTargets.size();
             ++slotIndex) {
            PhysicalTarget& physical = physicalTargets[slotIndex];
            const auto& names = slotTargets[slotIndex];
            if (names.empty()) continue;
            for (std::size_t frameIndex = 0;
                 frameIndex < config.frameCount;
                 ++frameIndex) {
                if (config.resourceCatalog && names.size() > 1) {
                    std::vector<rpge::render::VulkanImageAliasDesc> aliasImages;
                    aliasImages.reserve(names.size());
                    for (const std::string& name : names) {
                        const LogicalTarget& logical = targets.at(name);
                        rpge::render::VulkanImageAliasDesc desc;
                        desc.key = "postfx/" + name + "/frame/" +
                            std::to_string(frameIndex);
                        desc.extent = logical.extent;
                        desc.format = config.colorFormat;
                        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                            VK_IMAGE_USAGE_SAMPLED_BIT;
                        desc.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                        aliasImages.push_back(std::move(desc));
                    }
                    const std::string allocationKey =
                        "postfx/alias-slot/" + std::to_string(slotIndex) +
                        "/frame/" + std::to_string(frameIndex);
                    const auto handles =
                        config.resourceCatalog->createAliasedImages(
                            allocationKey, aliasImages, 0);
                    if (handles.size() != names.size()) {
                        throw std::runtime_error(
                            "Vulkan resource catalog could not allocate aliased "
                            "postprocess slot " + std::to_string(slotIndex));
                    }
                    for (std::size_t aliasIndex = 0;
                         aliasIndex < names.size();
                         ++aliasIndex) {
                        LogicalTarget& logical = targets.at(names[aliasIndex]);
                        if (logical.frames.size() < config.frameCount)
                            logical.frames.resize(config.frameCount);
                        ColorTarget& frame = logical.frames[frameIndex];
                        frame.resource = handles[aliasIndex];
                        frame.image = config.resourceCatalog->image(frame.resource);
                        frame.view = config.resourceCatalog->imageView(frame.resource);
                        rememberResource(frame.resource);
                        if (frame.image == VK_NULL_HANDLE ||
                            frame.view == VK_NULL_HANDLE) {
                            throw std::runtime_error(
                                "Catalog returned an incomplete aliased postprocess image");
                        }
                    }
                } else if (config.resourceCatalog) {
                    const std::string& name = names.front();
                    LogicalTarget& logical = targets.at(name);
                    logical.frames.resize(config.frameCount);
                    createColorTarget(
                        logical.frames[frameIndex],
                        logical.extent,
                        "postfx/" + name + "/frame/" +
                            std::to_string(frameIndex));
                } else {
                    physical.frames.resize(config.frameCount);
                    createColorTarget(
                        physical.frames[frameIndex],
                        physical.extent,
                        "postfx/" + physical.label + "/frame/" +
                            std::to_string(frameIndex));
                }
            }
        }
    }

    VkImageView inputView(
        const std::string& name,
        std::size_t imageIndex,
        std::size_t frameIndex,
        std::uint32_t historyIndex) const {
        if (name == "taauRaw") {
            if (historyIndex >= config.taauHistoryViews.size()) {
                throw std::runtime_error("Invalid TAAU postprocess history index");
            }
            return config.taauHistoryViews[historyIndex];
        }
        if (name == "depth") {
            if (imageIndex >= config.depthViews.size()) {
                throw std::runtime_error("Invalid postprocess depth image index");
            }
            return config.depthViews[imageIndex];
        }
        const auto target = targets.find(name == "sceneColor" ? "postfxInput" : name);
        if (target == targets.end() ||
            target->second.physicalIndex >= physicalTargets.size() ||
            frameIndex >= config.frameCount) {
            throw std::runtime_error(
                "Unknown postprocess input resource: " + name);
        }
        if (config.resourceCatalog) {
            return target->second.frames.at(frameIndex).view;
        }
        return physicalTargets[target->second.physicalIndex]
            .frames.at(frameIndex).view;
    }

    VkShaderModule createShaderModule(const std::string& path) const {
        const std::vector<char> code = readFile(path);
        VkShaderModuleCreateInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = code.size();
        info.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
        VkShaderModule shader = VK_NULL_HANDLE;
        checkVk(
            vkCreateShaderModule(config.device, &info, nullptr, &shader),
            "vkCreateShaderModule(postprocess)");
        return shader;
    }

    VkPipeline createPipeline(
        VkShaderModule vertex,
        VkShaderModule fragment,
        VkPipelineLayout layout) const {
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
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
        raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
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
        depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
        depthStencil.depthBoundsTestEnable = VK_FALSE;
        depthStencil.stencilTestEnable = VK_FALSE;
        VkPipelineColorBlendAttachmentState colorAttachment = {};
        colorAttachment.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo colorBlend = {};
        colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.attachmentCount = 1;
        colorBlend.pAttachments = &colorAttachment;
        const VkDynamicState dynamicStates[] = {
            VK_DYNAMIC_STATE_VIEWPORT,
            VK_DYNAMIC_STATE_SCISSOR,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE
        };
        VkPipelineDynamicStateCreateInfo dynamic = {};
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = 3;
        dynamic.pDynamicStates = dynamicStates;
        VkGraphicsPipelineCreateInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depthStencil;
        info.pColorBlendState = &colorBlend;
        info.pDynamicState = &dynamic;
        info.layout = layout;
        info.renderPass = config.renderPass;
        VkPipeline pipeline = VK_NULL_HANDLE;
        checkVk(
            vkCreateGraphicsPipelines(
                config.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline),
            "vkCreateGraphicsPipelines(postprocess)");
        return pipeline;
    }

    void createPassResources() {
        std::uint32_t descriptorTotal = 0;
        std::uint32_t descriptorSetTotal = 0;
        for (Pass& pass : passes) {
            pass.descriptorBindingCount =
                pass.desc.shader == "composite.frag"
                    ? 3u
                    : static_cast<std::uint32_t>(pass.desc.inputs.size());
            if (pass.descriptorBindingCount == 0 ||
                pass.descriptorBindingCount > 3) {
                throw std::runtime_error(
                    "Unsupported postprocess input count in pass: " +
                    pass.desc.name);
            }
            if (pass.desc.inputs.size() > pass.descriptorBindingCount) {
                throw std::runtime_error(
                    "Postprocess pass has more inputs than shader bindings: " +
                    pass.desc.name);
            }

            std::array<VkDescriptorSetLayoutBinding, 3> bindings = {};
            for (std::uint32_t binding = 0;
                 binding < pass.descriptorBindingCount;
                 ++binding) {
                bindings[binding].binding = binding;
                bindings[binding].descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                bindings[binding].descriptorCount = 1;
                bindings[binding].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            }
            VkDescriptorSetLayoutCreateInfo layoutInfo = {};
            layoutInfo.sType =
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            layoutInfo.bindingCount = pass.descriptorBindingCount;
            layoutInfo.pBindings = bindings.data();
            checkVk(
                vkCreateDescriptorSetLayout(
                    config.device, &layoutInfo, nullptr,
                    &pass.descriptorSetLayout),
                "vkCreateDescriptorSetLayout(postprocess)");

            VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
            pipelineLayoutInfo.sType =
                VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            pipelineLayoutInfo.setLayoutCount = 1;
            pipelineLayoutInfo.pSetLayouts = &pass.descriptorSetLayout;
            VkPushConstantRange pushRange = {};
            pushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            pushRange.offset = 0;
            pushRange.size = static_cast<std::uint32_t>(
                pass.desc.pushCount * sizeof(float));
            if (pushRange.size > 0) {
                pipelineLayoutInfo.pushConstantRangeCount = 1;
                pipelineLayoutInfo.pPushConstantRanges = &pushRange;
            }
            checkVk(
                vkCreatePipelineLayout(
                    config.device, &pipelineLayoutInfo, nullptr,
                    &pass.pipelineLayout),
                "vkCreatePipelineLayout(postprocess)");

            const std::uint32_t variants =
                pass.desc.name == "crop_taau" ? 2u : 1u;
            const std::uint32_t imageFrameCount =
                static_cast<std::uint32_t>(
                    config.swapchainImageCount * config.frameCount);
            descriptorTotal +=
                pass.descriptorBindingCount * imageFrameCount * variants;
            descriptorSetTotal += imageFrameCount * variants;
        }

        if (!config.resourceCatalog) {
            VkDescriptorPoolSize poolSize = {};
            poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            poolSize.descriptorCount = descriptorTotal;
            VkDescriptorPoolCreateInfo poolInfo = {};
            poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            poolInfo.maxSets = descriptorSetTotal;
            poolInfo.poolSizeCount = 1;
            poolInfo.pPoolSizes = &poolSize;
            checkVk(
                vkCreateDescriptorPool(
                    config.device, &poolInfo, nullptr, &descriptorPool),
                "vkCreateDescriptorPool(postprocess)");
        }

        const std::string shaderDir =
            std::string(TFFSEL_SHADER_DIR) + "/postprocess";
        VkShaderModule vertex = createShaderModule(
            std::string(TFFSEL_SHADER_DIR) + "/fullscreen.vert.spv");
        try {
            for (Pass& pass : passes) {
                const auto output = targets.find(pass.desc.output);
                if (output == targets.end()) {
                    throw std::runtime_error(
                        "Postprocess pass has no output target: " +
                        pass.desc.output);
                }
                pass.framebuffers.resize(config.frameCount);
                for (std::size_t frameIndex = 0;
                     frameIndex < config.frameCount;
                     ++frameIndex) {
                    VkFramebufferCreateInfo framebufferInfo = {};
                    framebufferInfo.sType =
                        VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
                    framebufferInfo.renderPass = config.renderPass;
                    framebufferInfo.attachmentCount = 1;
                    framebufferInfo.pAttachments =
                        config.resourceCatalog
                            ? &output->second.frames.at(frameIndex).view
                            : &physicalTargets[output->second.physicalIndex]
                                  .frames.at(frameIndex).view;
                    framebufferInfo.width = output->second.extent.width;
                    framebufferInfo.height = output->second.extent.height;
                    framebufferInfo.layers = 1;
                    checkVk(
                        vkCreateFramebuffer(
                            config.device, &framebufferInfo, nullptr,
                            &pass.framebuffers[frameIndex]),
                        "vkCreateFramebuffer(postprocess)");
                }

                const std::size_t variants =
                    pass.desc.name == "crop_taau" ? 2u : 1u;
                std::vector<VkDescriptorSetLayout> layouts(
                    config.swapchainImageCount * config.frameCount * variants,
                    pass.descriptorSetLayout);
                pass.descriptorSets.resize(layouts.size(), VK_NULL_HANDLE);
                pass.descriptorMaterials.resize(layouts.size());
                if (!config.resourceCatalog) {
                    VkDescriptorSetAllocateInfo allocation{};
                    allocation.sType =
                        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                    allocation.descriptorPool = descriptorPool;
                    allocation.descriptorSetCount =
                        static_cast<std::uint32_t>(layouts.size());
                    allocation.pSetLayouts = layouts.data();
                    checkVk(
                        vkAllocateDescriptorSets(
                            config.device, &allocation,
                            pass.descriptorSets.data()),
                        "vkAllocateDescriptorSets(postprocess)");
                }

                for (std::size_t imageIndex = 0;
                     imageIndex < config.swapchainImageCount;
                     ++imageIndex) {
                    for (std::size_t frameIndex = 0;
                         frameIndex < config.frameCount;
                         ++frameIndex) {
                        for (std::size_t historyVariant = 0;
                             historyVariant < variants;
                             ++historyVariant) {
                            const std::size_t setIndex =
                                (imageIndex * config.frameCount + frameIndex) *
                                    variants +
                                historyVariant;
                            std::array<VkDescriptorImageInfo, 3> imageInfos{};
                            std::array<VkWriteDescriptorSet, 3> writes{};
                            rpge::render::MaterialKey materialKey;
                            materialKey.shaderVariant =
                                hashString(pass.desc.name) ^
                                (hashString(pass.desc.shader) << 1);
                            materialKey.pipelineState =
                                static_cast<std::uint64_t>(config.colorFormat);
                            materialKey.layoutSignature =
                                pass.descriptorBindingCount;
                            materialKey.featureFlags = historyVariant;

                            for (std::uint32_t binding = 0;
                                 binding < pass.descriptorBindingCount;
                                 ++binding) {
                                const std::size_t inputIndex =
                                    std::min<std::size_t>(
                                        binding, pass.desc.inputs.size() - 1);
                                const std::string& input =
                                    pass.desc.inputs[inputIndex];
                                const auto view = inputView(
                                    input, imageIndex, frameIndex,
                                    static_cast<std::uint32_t>(historyVariant));
                                if (config.resourceCatalog) {
                                    const auto resource = inputResource(
                                        input, imageIndex, frameIndex,
                                        static_cast<std::uint32_t>(historyVariant));
                                    if (!resource) {
                                        throw std::runtime_error(
                                            "Postprocess material has an unregistered input: " +
                                            pass.desc.name + " / " + input);
                                    }
                                    materialKey.textures.push_back(resource);
                                } else {
                                    imageInfos[binding].sampler = config.sampler;
                                    imageInfos[binding].imageView = view;
                                    imageInfos[binding].imageLayout =
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                                    writes[binding].sType =
                                        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                                    writes[binding].dstSet =
                                        pass.descriptorSets[setIndex];
                                    writes[binding].dstBinding = binding;
                                    writes[binding].descriptorCount = 1;
                                    writes[binding].descriptorType =
                                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                                    writes[binding].pImageInfo = &imageInfos[binding];
                                }
                            }

                            if (config.resourceCatalog) {
                                std::string materialError;
                                if (!config.resourceCatalog->acquireMaterial(
                                        std::move(materialKey),
                                        pass.descriptorSetLayout,
                                        config.sampler,
                                        config.retireAfterSerial,
                                        pass.descriptorMaterials[setIndex],
                                        pass.descriptorSets[setIndex],
                                        &materialError)) {
                                    throw std::runtime_error(
                                        "Postprocess material creation failed for " +
                                        pass.desc.name + ": " + materialError);
                                }
                                rememberMaterial(pass.descriptorMaterials[setIndex]);
                            } else {
                                vkUpdateDescriptorSets(
                                    config.device, pass.descriptorBindingCount,
                                    writes.data(), 0, nullptr);
                            }
                        }
                    }
                }

                VkShaderModule fragment = VK_NULL_HANDLE;
                try {
                    fragment = createShaderModule(
                        shaderDir + "/" + pass.desc.shader + ".spv");
                    pass.pipeline = createPipeline(
                        vertex, fragment, pass.pipelineLayout);
                } catch (...) {
                    if (fragment != VK_NULL_HANDLE) {
                        vkDestroyShaderModule(config.device, fragment, nullptr);
                    }
                    throw;
                }
                vkDestroyShaderModule(config.device, fragment, nullptr);
            }
        } catch (...) {
            vkDestroyShaderModule(config.device, vertex, nullptr);
            throw;
        }
        vkDestroyShaderModule(config.device, vertex, nullptr);
    }

    void createFxaaDescriptors() {
        constexpr std::size_t SOURCES_PER_IMAGE = 3;
        const std::size_t descriptorCount =
            config.swapchainImageCount * config.frameCount * SOURCES_PER_IMAGE;
        const auto postColor = targets.find("postColor");
        if (postColor == targets.end()) {
            throw std::runtime_error(
                "Postprocess pass list does not produce postColor");
        }
        if (!config.resourceCatalog) {
            VkDescriptorPoolSize poolSize{};
            poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            poolSize.descriptorCount =
                static_cast<std::uint32_t>(descriptorCount);
            VkDescriptorPoolCreateInfo poolInfo{};
            poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            poolInfo.maxSets = static_cast<std::uint32_t>(descriptorCount);
            poolInfo.poolSizeCount = 1;
            poolInfo.pPoolSizes = &poolSize;
            checkVk(
                vkCreateDescriptorPool(
                    config.device, &poolInfo, nullptr, &fxaaDescriptorPool),
                "vkCreateDescriptorPool(FXAA)");

            std::vector<VkDescriptorSetLayout> layouts(
                descriptorCount, config.fxaaDescriptorSetLayout);
            fxaaDescriptorSets.resize(layouts.size(), VK_NULL_HANDLE);
            VkDescriptorSetAllocateInfo allocation{};
            allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            allocation.descriptorPool = fxaaDescriptorPool;
            allocation.descriptorSetCount =
                static_cast<std::uint32_t>(layouts.size());
            allocation.pSetLayouts = layouts.data();
            checkVk(
                vkAllocateDescriptorSets(
                    config.device, &allocation, fxaaDescriptorSets.data()),
                "vkAllocateDescriptorSets(FXAA)");
        } else {
            fxaaDescriptorSets.resize(descriptorCount, VK_NULL_HANDLE);
            fxaaDescriptorMaterials.resize(descriptorCount);
        }

        for (std::size_t imageIndex = 0;
             imageIndex < config.swapchainImageCount;
             ++imageIndex) {
            for (std::size_t frameIndex = 0;
                 frameIndex < config.frameCount;
                 ++frameIndex) {
                const VkImageView sourceViews[SOURCES_PER_IMAGE] = {
                    config.resourceCatalog
                        ? postColor->second.frames.at(frameIndex).view
                        : physicalTargets[postColor->second.physicalIndex]
                              .frames.at(frameIndex).view,
                    config.taauHistoryViews[0],
                    config.taauHistoryViews[1]
                };
                for (std::size_t sourceIndex = 0;
                     sourceIndex < SOURCES_PER_IMAGE;
                     ++sourceIndex) {
                    const std::size_t descriptorIndex =
                        (imageIndex * config.frameCount + frameIndex) *
                            SOURCES_PER_IMAGE +
                        sourceIndex;
                    if (config.resourceCatalog) {
                        rpge::render::MaterialKey materialKey;
                        materialKey.shaderVariant = hashString("fxaa");
                        materialKey.pipelineState =
                            static_cast<std::uint64_t>(config.colorFormat);
                        materialKey.layoutSignature = 1;
                        materialKey.featureFlags = sourceIndex;
                        const std::string sourceName =
                            sourceIndex == 0 ? "postColor" : "taauRaw";
                        const auto resource = inputResource(
                            sourceName,
                            imageIndex,
                            frameIndex,
                            sourceIndex == 0 ? 0u
                                : static_cast<std::uint32_t>(sourceIndex - 1));
                        if (!resource) {
                            throw std::runtime_error(
                                "FXAA material has an unregistered input image");
                        }
                        materialKey.textures.push_back(resource);
                        std::string materialError;
                        if (!config.resourceCatalog->acquireMaterial(
                                std::move(materialKey),
                                config.fxaaDescriptorSetLayout,
                                config.sampler,
                                config.retireAfterSerial,
                                fxaaDescriptorMaterials[descriptorIndex],
                                fxaaDescriptorSets[descriptorIndex],
                                &materialError)) {
                            throw std::runtime_error(
                                "FXAA material creation failed: " + materialError);
                        }
                        rememberMaterial(fxaaDescriptorMaterials[descriptorIndex]);
                    } else {
                        VkDescriptorImageInfo imageInfo{};
                        imageInfo.sampler = config.sampler;
                        imageInfo.imageView = sourceViews[sourceIndex];
                        imageInfo.imageLayout =
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        VkWriteDescriptorSet write{};
                        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                        write.dstSet = fxaaDescriptorSets[descriptorIndex];
                        write.dstBinding = 0;
                        write.descriptorCount = 1;
                        write.descriptorType =
                            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                        write.pImageInfo = &imageInfo;
                        vkUpdateDescriptorSets(
                            config.device, 1, &write, 0, nullptr);
                    }
                }
            }
        }
    }

    void recordFinalCompositeBarrier(VkCommandBuffer commandBuffer) const {
        if (barriersBeforePass.size() > passes.size()) {
            rpge::render::recordVulkanGraphBarrierBatch(
                commandBuffer, barriersBeforePass[passes.size()]);
        }
    }

    void destroy() {
        if (config.device == VK_NULL_HANDLE) return;
        for (Pass& pass : passes) {
            for (VkFramebuffer framebuffer : pass.framebuffers) {
                if (framebuffer != VK_NULL_HANDLE) {
                    vkDestroyFramebuffer(config.device, framebuffer, nullptr);
                }
            }
            pass.framebuffers.clear();
            if (pass.pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(config.device, pass.pipeline, nullptr);
                pass.pipeline = VK_NULL_HANDLE;
            }
        }
        if (config.resourceCatalog) {
            for (rpge::render::MaterialHandle material : ownedMaterials) {
                config.resourceCatalog->retireMaterial(
                    material, config.retireAfterSerial);
            }
            for (rpge::render::ResourceHandle resource : ownedResources) {
                config.resourceCatalog->retireResource(
                    resource, config.retireAfterSerial);
            }
            config.resourceCatalog->collect(config.retireAfterSerial);
        }
        if (descriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(config.device, descriptorPool, nullptr);
            descriptorPool = VK_NULL_HANDLE;
        }
        for (Pass& pass : passes) {
            pass.descriptorSets.clear();
            if (pass.pipelineLayout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(
                    config.device, pass.pipelineLayout, nullptr);
                pass.pipelineLayout = VK_NULL_HANDLE;
            }
            if (pass.descriptorSetLayout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(
                    config.device, pass.descriptorSetLayout, nullptr);
                pass.descriptorSetLayout = VK_NULL_HANDLE;
            }
        }
        if (fxaaDescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(
                config.device, fxaaDescriptorPool, nullptr);
            fxaaDescriptorPool = VK_NULL_HANDLE;
        }
        fxaaDescriptorSets.clear();
        fxaaDescriptorMaterials.clear();
        for (PhysicalTarget& physical : physicalTargets) {
            for (ColorTarget& target : physical.frames) {
                if (!target.resource) {
                    if (target.view != VK_NULL_HANDLE)
                        vkDestroyImageView(config.device, target.view, nullptr);
                    if (target.image != VK_NULL_HANDLE)
                        vkDestroyImage(config.device, target.image, nullptr);
                    if (target.memory != VK_NULL_HANDLE)
                        vkFreeMemory(config.device, target.memory, nullptr);
                }
                target = {};
            }
        }
        for (auto& targetPair : targets) {
            for (ColorTarget& target : targetPair.second.frames) {
                if (!target.resource) {
                    if (target.view != VK_NULL_HANDLE)
                        vkDestroyImageView(config.device, target.view, nullptr);
                    if (target.image != VK_NULL_HANDLE)
                        vkDestroyImage(config.device, target.image, nullptr);
                    if (target.memory != VK_NULL_HANDLE)
                        vkFreeMemory(config.device, target.memory, nullptr);
                }
                target = {};
            }
            targetPair.second.frames.clear();
        }
        targets.clear();
        physicalTargets.clear();
        passes.clear();
        ownedMaterials.clear();
        ownedResources.clear();
        taauResourceHandles = {};
        depthResourceHandles.clear();
    }

    void record(
        VkCommandBuffer commandBuffer,
        std::uint32_t imageIndex,
        std::uint32_t frameIndex,
        std::uint32_t historyIndex,
        std::uint32_t frameCounter,
        float exposure,
        VkQueryPool timestampPool,
        std::uint32_t timestampBase,
        std::uint64_t frameSerial) const {
        for (std::size_t passIndex = 0; passIndex < passes.size(); ++passIndex) {
            const Pass& pass = passes[passIndex];
            if (config.resourceCatalog &&
                pass.descriptorMaterials.size() == pass.descriptorSets.size()) {
                const std::size_t variants =
                    pass.desc.name == "crop_taau" ? 2u : 1u;
                const std::size_t descriptorIndex =
                    (imageIndex * config.frameCount + frameIndex) * variants +
                    (variants == 2 ? historyIndex : 0u);
                config.resourceCatalog->markMaterialUsed(
                    pass.descriptorMaterials.at(descriptorIndex), frameSerial);
            }
            rpge::render::recordVulkanGraphBarrierBatch(
                commandBuffer, barriersBeforePass[passIndex]);
            std::array<float, 24> push = pass.desc.push;
            if (pass.desc.name == "ssao" && pass.desc.pushCount > 4) {
                push[4] = static_cast<float>(frameCounter & 15u);
            } else if (pass.desc.name == "composite" &&
                       pass.desc.pushCount > 6) {
                push[0] = exposure;
                push[6] = static_cast<float>(frameCounter & 1023u);
            }

            const auto output = targets.find(pass.desc.output);
            if (output == targets.end()) {
                throw std::runtime_error(
                    "Postprocess output disappeared: " + pass.desc.output);
            }
            const std::uint32_t firstQuery =
                timestampBase + static_cast<std::uint32_t>(passIndex * 2);
            if (timestampPool != VK_NULL_HANDLE) {
                vkCmdWriteTimestamp(
                    commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                    timestampPool, firstQuery);
            }
            VkRenderPassBeginInfo renderBegin = {};
            renderBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            renderBegin.renderPass = config.renderPass;
            renderBegin.framebuffer = pass.framebuffers.at(frameIndex);
            renderBegin.renderArea.extent = output->second.extent;
            vkCmdBeginRenderPass(
                commandBuffer, &renderBegin, VK_SUBPASS_CONTENTS_INLINE);

            VkViewport viewport = {};
            viewport.width = static_cast<float>(output->second.extent.width);
            viewport.height = static_cast<float>(output->second.extent.height);
            viewport.minDepth = 0.0f;
            viewport.maxDepth = 1.0f;
            VkRect2D scissor = {};
            scissor.extent = output->second.extent;
            vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
            vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
            vkCmdBindPipeline(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pass.pipeline);
            const std::size_t variants =
                pass.desc.name == "crop_taau" ? 2u : 1u;
            const std::size_t descriptorIndex =
                (imageIndex * config.frameCount + frameIndex) * variants +
                (variants == 2 ? historyIndex : 0u);
            const VkDescriptorSet descriptorSet =
                pass.descriptorSets.at(descriptorIndex);
            vkCmdBindDescriptorSets(
                commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                pass.pipelineLayout, 0, 1, &descriptorSet, 0, nullptr);
            const std::uint32_t pushSize =
                static_cast<std::uint32_t>(
                    pass.desc.pushCount * sizeof(float));
            if (pushSize > 0) {
                vkCmdPushConstants(
                    commandBuffer, pass.pipelineLayout,
                    VK_SHADER_STAGE_FRAGMENT_BIT, 0, pushSize, push.data());
            }
            vkCmdDraw(commandBuffer, 3, 1, 0, 0);
            vkCmdEndRenderPass(commandBuffer);
            if (timestampPool != VK_NULL_HANDLE) {
                vkCmdWriteTimestamp(
                    commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                    timestampPool, firstQuery + 1);
            }
        }
    }
};

VulkanPostFxExecutor::VulkanPostFxExecutor(Config config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

VulkanPostFxExecutor::~VulkanPostFxExecutor() = default;

void VulkanPostFxExecutor::record(
    VkCommandBuffer commandBuffer,
    std::uint32_t imageIndex,
    std::uint32_t frameIndex,
    std::uint32_t historyIndex,
    std::uint32_t frameCounter,
    float exposure,
    VkQueryPool timestampPool,
    std::uint32_t timestampBase,
    std::uint64_t frameSerial) const {
    impl_->record(
        commandBuffer, imageIndex, frameIndex, historyIndex, frameCounter,
        exposure, timestampPool, timestampBase, frameSerial);
}

VkDescriptorSet VulkanPostFxExecutor::fxaaDescriptorSet(
    std::size_t imageIndex,
    std::size_t frameIndex,
    std::size_t sourceIndex,
    std::uint64_t frameSerial) const {
    constexpr std::size_t SOURCES_PER_IMAGE = 3;
    const std::size_t index =
        (imageIndex * impl_->config.frameCount + frameIndex) *
            SOURCES_PER_IMAGE +
        sourceIndex;
    if (impl_->config.resourceCatalog &&
        index < impl_->fxaaDescriptorMaterials.size()) {
        impl_->config.resourceCatalog->markMaterialUsed(
            impl_->fxaaDescriptorMaterials[index], frameSerial);
    }
    return impl_->fxaaDescriptorSets.at(index);
}

void VulkanPostFxExecutor::setRetireAfterSerial(
    std::uint64_t completedSerial) noexcept {
    impl_->config.retireAfterSerial = std::max(
        impl_->config.retireAfterSerial, completedSerial);
}

void VulkanPostFxExecutor::recordFinalCompositeBarrier(
    VkCommandBuffer commandBuffer) const {
    impl_->recordFinalCompositeBarrier(commandBuffer);
}

std::size_t VulkanPostFxExecutor::passCount() const {
    return impl_->passes.size();
}

std::size_t VulkanPostFxExecutor::logicalTargetCount() const {
    return impl_->targets.size();
}

std::size_t VulkanPostFxExecutor::physicalTargetCount() const {
    return impl_->physicalTargets.size();
}

const std::string& VulkanPostFxExecutor::passName(std::size_t index) const {
    return impl_->passes.at(index).desc.name;
}
