#pragma once

#include "modules/particles/ParticleGpuLayout.h"

#include <memory>
#include <string>
#include <vector>
#include <cstdint>

struct GLFWwindow;
class Scene;
namespace rpge::render { struct RenderSnapshot; }

class VulkanRenderer {
public:
    VulkanRenderer();
    ~VulkanRenderer();

    VulkanRenderer(const VulkanRenderer&) = delete;
    VulkanRenderer& operator=(const VulkanRenderer&) = delete;

    void initialize(GLFWwindow* window, const Scene& scene);
    void draw(
        const rpge::render::RenderSnapshot& snapshot,
        int framebufferWidth,
        int framebufferHeight,
        int fps);
    // Editor-owned viewport settings. These are consumed on the render thread.
    void setEditorRenderScale(std::uint32_t scaleIndex);
    void setEditorFxaaEnabled(bool enabled);
    void setEditorFpsVisible(bool visible);
    void setEditorFogEnabled(bool enabled);
    void setEditorTaauDebugMode(std::uint32_t mode);
    // Override the Scene's emitter input for the next recorded frame.
    void setGpuParticleFrameInput(
        const particles::GpuEmitParams& emit,
        const particles::GpuUpdateParams& update);
    void setWidgetFrame(const std::vector<std::uint8_t>& rgba8,std::uint32_t width,
                        std::uint32_t height,std::uint64_t revision);
    bool requestFrameCapture();
    bool captureFrame(std::vector<std::uint8_t>& rgba8, int& width, int& height) const;
    bool supportsFrameCapture() const;
    bool supportsGpuParticleRendering() const;
    std::string gpuParticleFallbackReason() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
