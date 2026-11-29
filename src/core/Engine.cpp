#include "Engine.h"

#include "scenes/Scene.h"
#include "render/VulkanRenderer.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void handleMouseMove(GLFWwindow* window, double x, double y) {
    Scene* scene = static_cast<Scene*>(glfwGetWindowUserPointer(window));
    if (scene) {
        scene->onMouseMove(x, y);
    }
}

void handleMouseScroll(GLFWwindow* window, double, double yOffset) {
    Scene* scene = static_cast<Scene*>(glfwGetWindowUserPointer(window));
    if (scene) {
        scene->onScroll(yOffset);
    }
}
}

Engine::Engine() = default;

Engine::~Engine() {
    renderer_.reset();
    scene_.reset();
    if (window_) {
        glfwDestroyWindow(window_);
    }
    glfwTerminate();
}

bool Engine::init() {
    if (!glfwInit()) {
        std::cerr << "Could not initialize GLFW.\n";
        return false;
    }

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    window_ = glfwCreateWindow(
        1280, 720, "TFFSEL Portal Lab | Esc to exit", nullptr, nullptr);
    if (!window_) {
        std::cerr << "Could not create a Vulkan window.\n";
        glfwTerminate();
        return false;
    }
    scene_ = std::make_unique<Scene>();
    glfwSetWindowUserPointer(window_, scene_.get());
    glfwSetCursorPosCallback(window_, handleMouseMove);
    glfwSetScrollCallback(window_, handleMouseScroll);
    glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
    }
    renderer_ = std::make_unique<VulkanRenderer>();
    try {
        renderer_->initialize(window_);
    } catch (const std::exception& error) {
        std::cerr << "Vulkan initialization failed: " << error.what() << '\n';
        renderer_.reset();
        return false;
    }
    fpsLastUpdate_ = glfwGetTime();
    return true;
}

void Engine::processInput(double dt) {
    if (!window_ || !scene_) return;
    glfwPollEvents();
    if (glfwGetKey(window_, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        stop();
    }
    scene_->processInput(window_, dt);
}

void Engine::update(double dt) {
    if (!scene_ || !std::isfinite(dt) || dt <= 0.0) return;

    constexpr double fixedStep = 1.0 / 60.0;
    constexpr double maxFrameDelta = 0.25;
    constexpr int maxSubsteps = 8;
    fixedStepAccumulator_ += std::min(dt, maxFrameDelta);

    int substeps = 0;
    while (fixedStepAccumulator_ >= fixedStep && substeps < maxSubsteps) {
        scene_->update(fixedStep);
        fixedStepAccumulator_ -= fixedStep;
        ++substeps;
    }

    if (substeps == maxSubsteps && fixedStepAccumulator_ >= fixedStep) {
        fixedStepAccumulator_ = std::fmod(fixedStepAccumulator_, fixedStep);
    }
}

void Engine::render() {
    if (!window_ || !scene_) return;

    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(window_, &width, &height);
    try {
        const double now = glfwGetTime();
        ++fpsFrameCount_;
        const double elapsed = now - fpsLastUpdate_;
        if (elapsed >= 0.25) {
            displayedFps_ = static_cast<int>(
                static_cast<double>(fpsFrameCount_) / elapsed + 0.5);
            fpsFrameCount_ = 0;
            fpsLastUpdate_ = now;
        }
        renderer_->draw(*scene_, width, height, displayedFps_);
    } catch (const std::exception& error) {
        std::cerr << "Vulkan rendering failed: " << error.what() << '\n';
        stop();
    }
}

bool Engine::isRunning() const {
    return m_running && window_ && !glfwWindowShouldClose(window_);
}

EntityID Engine::createEntity() {
    EntityID id = m_nextEntityID++;
    m_entities.push_back(id);
    return id;
}

void Engine::destroyEntity(EntityID id) {
    auto it = std::find(m_entities.begin(), m_entities.end(), id);
    if (it != m_entities.end()) {
        for (auto& storage : m_componentStorages) {
            storage.second->erase(id);
        }
        m_entities.erase(it);
    }
}