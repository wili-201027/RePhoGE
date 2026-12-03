#pragma once

#include <memory>

struct GLFWwindow;
class Scene;
struct EditorOverlayModel;

class VulkanRenderer {
public:
    VulkanRenderer();
    ~VulkanRenderer();

    VulkanRenderer(const VulkanRenderer&) = delete;
    VulkanRenderer& operator=(const VulkanRenderer&) = delete;

    void initialize(GLFWwindow* window);
    void draw(
        const Scene& scene,
        int framebufferWidth,
        int framebufferHeight,
        int fps,
        const EditorOverlayModel* editorOverlay = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
