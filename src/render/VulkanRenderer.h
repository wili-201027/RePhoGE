#pragma once

#include "modules/particles/ParticleGpuLayout.h"

#include <memory>
#include <string>

struct GLFWwindow;
class Scene;

class VulkanRenderer {
public:
    VulkanRenderer();
    ~VulkanRenderer();

    VulkanRenderer(const VulkanRenderer&) = delete;
    VulkanRenderer& operator=(const VulkanRenderer&) = delete;

    void initialize(GLFWwindow* window, const Scene& scene);
    void draw(
        Scene& scene,
        int framebufferWidth,
        int framebufferHeight,
        int fps);
    // Override the Scene's emitter input for the next recorded frame.
    void setGpuParticleFrameInput(
        const particles::GpuEmitParams& emit,
        const particles::GpuUpdateParams& update);
    bool supportsGpuParticleRendering() const;
    std::string gpuParticleFallbackReason() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
