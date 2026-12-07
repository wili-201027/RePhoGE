#pragma once

#include <memory>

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
        const Scene& scene,
        int framebufferWidth,
        int framebufferHeight,
        int fps);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
