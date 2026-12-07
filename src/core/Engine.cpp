#include "Engine.h"

#include "core/ErrorReporter.h"
#include "editor/EditorInput.h"
#include "editor/EditorOverlay.h"
#include "editor/EditorSession.h"
#include "scenes/Scene.h"
#include "render/VulkanRenderer.h"
#ifdef REPHOGE_BUILD_MODULES
#include "modules/host/ModuleHost.h"
#endif
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
#ifdef REPHOGE_BUILD_MODULES
void logModuleMessage(int level, const char* message) {
    ErrorReporter::logInfo(
        "Module [" + std::to_string(level) + "]: " +
        (message ? message : "no message"));
}

void loadRuntimeModules(rpge::ModuleHost& host) {
    const std::filesystem::path moduleDirectory(REPHOGE_MODULE_DIR);
    std::error_code error;
    if (!std::filesystem::is_directory(moduleDirectory, error)) {
        ErrorReporter::logInfo(
            error
                ? "Could not inspect module directory: " + error.message()
                : "Module directory does not exist: " +
                    moduleDirectory.string());
        return;
    }

    std::vector<std::filesystem::path> libraries;
    std::filesystem::directory_iterator entry(moduleDirectory, error);
    const std::filesystem::directory_iterator end;
    while (!error && entry != end) {
        const std::filesystem::path path = entry->path();
        const std::string filename = path.filename().string();
        if (filename.rfind("rephoge_", 0) == 0 &&
            std::filesystem::is_regular_file(path, error)) {
            libraries.push_back(path);
        }
        if (error) break;
        entry.increment(error);
    }
    if (error) {
        ErrorReporter::logInfo(
            "Could not enumerate module directory: " + error.message());
        return;
    }

    std::sort(libraries.begin(), libraries.end());
    for (const std::filesystem::path& library : libraries) {
        if (host.load(library).empty()) {
            ErrorReporter::logInfo(
                "Could not load module " + library.string() + ": " +
                host.lastError());
        }
    }
}
#endif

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
#ifdef REPHOGE_BUILD_MODULES
    moduleHost_.reset();
#endif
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
#ifdef REPHOGE_BUILD_MODULES
    moduleHost_ = std::make_unique<rpge::ModuleHost>();
    moduleHost_->setLogSink(logModuleMessage);
    loadRuntimeModules(*moduleHost_);
#endif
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

#ifdef REPHOGE_BUILD_MODULES
    if (moduleHost_) {
        moduleHost_->pollReload();
        moduleHost_->update(dt);
    }
#endif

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

void* Engine::queryModuleService(
    const std::string& name, std::uint32_t minimumVersion) const {
#ifdef REPHOGE_BUILD_MODULES
    return moduleHost_
        ? moduleHost_->queryService(name, minimumVersion)
        : nullptr;
#else
    (void)name;
    (void)minimumVersion;
    return nullptr;
#endif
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