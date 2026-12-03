#include "Engine.h"

#include "core/ErrorReporter.h"
#include "editor/EditorInput.h"
#include "editor/EditorOverlay.h"
#include "editor/EditorSession.h"
#include "scenes/Scene.h"
#include "render/VulkanRenderer.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace {
void handleGlfwError(int code, const char* description) {
    ErrorReporter::logInfo(
        "GLFW error " + std::to_string(code) + ": " +
        (description ? description : "no description"));
}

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
    glfwSetErrorCallback(handleGlfwError);
    if (!glfwInit()) {
        throw std::runtime_error("GLFW could not initialize.");
    }

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_MAXIMIZED, GLFW_TRUE);
    window_ = glfwCreateWindow(
        1600, 900, "RePhoGE | DREAMCORE Editor", nullptr, nullptr);
    if (!window_) {
        throw std::runtime_error("GLFW could not create the editor window.");
    }
    ErrorReporter::logInfo("Editor window created");
    scene_ = std::make_unique<Scene>();
    editorSession_ = std::make_unique<EditorSession>();
    editorInput_ = std::make_unique<EditorInput>();
    scene_->setCameraMouseLookEnabled(false);
    glfwSetWindowUserPointer(window_, scene_.get());
    glfwSetCursorPosCallback(window_, handleMouseMove);
    glfwSetScrollCallback(window_, handleMouseScroll);
    glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    renderer_ = std::make_unique<VulkanRenderer>();
    try {
        renderer_->initialize(window_);
    } catch (const std::exception& error) {
        throw std::runtime_error(
            std::string("Vulkan renderer initialization failed: ") +
            error.what());
    }
    ErrorReporter::logInfo("Vulkan renderer initialized");
    fpsLastUpdate_ = glfwGetTime();
    return true;
}

void Engine::processInput(double dt) {
    if (!window_ || !scene_) return;
    glfwPollEvents();
    if (glfwGetKey(window_, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        stop();
    }
    if (editorInput_ && editorSession_ &&
        editorInput_->process(window_, *scene_, *editorSession_)) {
        return;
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
    const double now = glfwGetTime();
    ++fpsFrameCount_;
    const double elapsed = now - fpsLastUpdate_;
    if (elapsed >= 0.25) {
        displayedFps_ = static_cast<int>(
            static_cast<double>(fpsFrameCount_) / elapsed + 0.5);
        fpsFrameCount_ = 0;
        fpsLastUpdate_ = now;
    }
    const EditorOverlayModel editorOverlay =
        editorSession_ && editorInput_
            ? EditorOverlay::build(*editorSession_, editorInput_->active())
            : EditorOverlayModel();
    renderer_->draw(
        *scene_, width, height, displayedFps_, &editorOverlay);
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