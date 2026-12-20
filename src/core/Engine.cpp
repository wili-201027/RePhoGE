#include "Engine.h"
#include "core/IGameLayer.h"
#include "core/LocalEditorBridge.h"
#include "ui/BridgeWidgetBackend.h"
#ifdef REPHOGE_GAME_LAYER_FACTORY
extern "C" IGameLayer* REPHOGE_GAME_LAYER_FACTORY();
#endif

#include "core/ErrorReporter.h"
#include "scenes/Scene.h"
#include "render/VulkanRenderer.h"
#ifdef REPHOGE_BUILD_MODULES
#include "modules/host/ModuleHost.h"
#endif
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <chrono>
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

}

Engine::Engine() = default;

Engine::~Engine() {
    if (gameLayerInitialized_ && gameLayer_) { gameLayer_->onShutdown(); gameLayerInitialized_ = false; }
    widgetRuntime_.shutdown();
    bridge_.stop();
    inputSystem_.detach();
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
        1600, 900, "RePhoGE | Runtime", nullptr, nullptr);
    if (!window_) {
        throw std::runtime_error("GLFW could not create the runtime window.");
    }
    ErrorReporter::logInfo("Runtime window created");
    scene_ = std::make_unique<Scene>();
    scene_->setCameraMouseLookEnabled(true);
    inputSystem_.setPointerHandler([this](double x, double y) { if (scene_) scene_->onMouseMove(x, y); });
    inputSystem_.setScrollHandler([this](double, double y) { if (scene_) scene_->onScroll(y); });
    inputSystem_.attach(window_);
    try {
        const auto bridgeDirectory = std::filesystem::temp_directory_path() / "RePhoGE";
        std::filesystem::create_directories(bridgeDirectory);
        const auto nonce = std::chrono::high_resolution_clock::now().time_since_epoch().count();
        const auto endpoint = bridgeDirectory / ("runtime-" + std::to_string(nonce) + ".endpoint");
        std::string bridgeError;
        if (!bridge_.start(0, endpoint.string(), &bridgeError))
            ErrorReporter::logInfo("Local editor bridge unavailable: " + bridgeError);
        else
            ErrorReporter::logInfo("Local editor bridge listening on 127.0.0.1:" + std::to_string(bridge_.port()));
    } catch (const std::exception& error) {
        ErrorReporter::logInfo(std::string("Local editor bridge setup failed: ") + error.what());
    }
    // The browser is a separate process. The C++ runtime owns only the
    // transport/backend abstraction; it never embeds WebView2 or the editor.
    if (!pendingWidgetBackend_) {
        auto backend = std::make_unique<rpge::ui::BridgeWidgetBackend>(bridge_);
        bridgeWidgetBackend_ = backend.get();
        pendingWidgetBackend_ = std::move(backend);
    }
    widgetBackendInfo_.nativeWindow = window_;
    int widgetWidth = 0, widgetHeight = 0;
    glfwGetFramebufferSize(window_, &widgetWidth, &widgetHeight);
    widgetBackendInfo_.width = static_cast<std::uint32_t>(std::max(widgetWidth, 0));
    widgetBackendInfo_.height = static_cast<std::uint32_t>(std::max(widgetHeight, 0));
    std::string widgetError;
    if (!widgetRuntime_.initialize(std::move(pendingWidgetBackend_), widgetBackendInfo_, &widgetError))
        ErrorReporter::logInfo("Widget runtime unavailable: " + widgetError);

    std::string bindingError;
    if (!inputSystem_.loadBindings("config/input.cfg", &bindingError) && !bindingError.empty()) ErrorReporter::logInfo(bindingError);
    glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
    }
#ifdef REPHOGE_BUILD_MODULES
    moduleHost_ = std::make_unique<rpge::ModuleHost>();
    moduleHost_->setLogSink(logModuleMessage);
    loadRuntimeModules(*moduleHost_);
#endif
    renderer_ = std::make_unique<VulkanRenderer>();
    try {
        renderer_->initialize(window_, *scene_);
    } catch (const std::exception& error) {
        throw std::runtime_error(
            std::string("Vulkan renderer initialization failed: ") +
            error.what());
    }
    ErrorReporter::logInfo("Vulkan renderer initialized");
#ifdef REPHOGE_GAME_LAYER_FACTORY
    if (!gameLayer_) gameLayer_.reset(REPHOGE_GAME_LAYER_FACTORY());
#endif
    if (gameLayer_) { gameLayer_->onInit(*scene_); gameLayerInitialized_ = true; }
    fpsLastUpdate_ = glfwGetTime();
    return true;
}

void Engine::processInput(double dt) {
    if (!window_ || !scene_) return;
    inputSystem_.beginFrame();
    glfwPollEvents();
    const InputState& inputState = inputSystem_.state();
    if (inputState.isKeyDown(GLFW_KEY_ESCAPE)) stop();
    if (gameLayer_) gameLayer_->onInput(inputState);
    rpge::core::BridgeMessage bridgeMessage;
    while (bridge_.poll(bridgeMessage)) {
        const std::string command = bridgeMessage.payload["type"].string();
        if (bridgeMessage.role == "widget-host" && bridgeWidgetBackend_ &&
            bridgeWidgetBackend_->handleMessage(bridgeMessage.payload)) {
            continue;
        }
        if (command == "ping") {
            bridge_.send(bridgeMessage.clientId, rpge::json::Value::Object{
                {"type","pong"},{"requestId",bridgeMessage.payload["requestId"]}});
        } else if (command == "editor.status") {
            bridge_.send(bridgeMessage.clientId, rpge::json::Value::Object{
                {"type","editor.status.result"},{"running",true},
                {"widgetBackendAvailable",widgetRuntime_.available()},
                {"gameLayerAvailable",gameLayer_!=nullptr}});
        } else if (gameLayer_) {
            rpge::json::Value response = gameLayer_->onBridgeMessage(bridgeMessage.payload);
            if (!response.isNull()) bridge_.send(bridgeMessage.clientId, response);
        } else {
            bridge_.send(bridgeMessage.clientId, rpge::json::Value::Object{
                {"type","error"},{"requestId",bridgeMessage.payload["requestId"]},
                {"error","No game layer is registered to handle this command"}});
        }
    }
    if (bridgeWidgetBackend_) bridgeWidgetBackend_->flush();
    scene_->processInput(window_, dt, &inputState);
}

void Engine::update(double dt) {
    if (!scene_ || !std::isfinite(dt) || dt <= 0.0) return;

#ifdef REPHOGE_BUILD_MODULES
    if (moduleHost_) {
        moduleHost_->pollReload();
        moduleHost_->update(dt);
    }
#endif
    effects_.update(dt);
    if (gameLayer_) gameLayer_->onUpdate(*scene_, dt);

    constexpr double fixedStep = 1.0 / 60.0;
    constexpr double maxFrameDelta = 0.25;
    constexpr int maxSubsteps = 8;
    fixedStepAccumulator_ += std::min(dt, maxFrameDelta);

    int substeps = 0;
    while (fixedStepAccumulator_ >= fixedStep && substeps < maxSubsteps) {
        scene_->update(fixedStep);
        if (gameLayer_) gameLayer_->onFixedUpdate(*scene_, fixedStep);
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
    if (gameLayer_) gameLayer_->onRender(*scene_);

    // Compose only when a widget/browser surface revision has changed.
    // The renderer retains the last uploaded image on unchanged frames.
    if (widgetRuntime_.available() && width > 0 && height > 0) {
        rpge::ui::WidgetFrame widgetFrame;
        const auto widgetWidth = static_cast<std::uint32_t>(std::min(width, 1920));
        const auto widgetHeight = static_cast<std::uint32_t>(std::min(height, 1080));
        if (widgetRuntime_.renderComposition(
                widgetWidth, widgetHeight, widgetFrame, nullptr) &&
            !widgetFrame.rgba8.empty()) {
            renderer_->setWidgetFrame(
                widgetFrame.rgba8, widgetFrame.width, widgetFrame.height,
                widgetFrame.revision);
        }
    }

    renderer_->draw(
        *scene_, width, height, displayedFps_);
}

bool Engine::isRunning() const {
    return m_running && window_ && !glfwWindowShouldClose(window_);
}

void Engine::setGameLayer(std::unique_ptr<IGameLayer> gameLayer) {
    if (window_ || scene_) throw std::logic_error("Set the game layer before Engine::init()");
    gameLayer_ = std::move(gameLayer);
}
void Engine::configureWidgets(std::unique_ptr<rpge::ui::IWidgetBackend> backend, const rpge::ui::WidgetBackendInfo& info) {
    if (window_ || scene_) throw std::logic_error("Configure widgets before Engine::init()");
    pendingWidgetBackend_ = std::move(backend); widgetBackendInfo_ = info;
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

EntityID Engine::createEntity() { EntityID id = m_nextEntityID++; m_entities.insert(id); return id; }

void Engine::destroyEntity(EntityID id) {
    auto it = m_entities.find(id);
    if (it != m_entities.end()) {
        for (auto& storage : m_componentStorages) {
            storage.second->erase(id);
        }
        m_entities.erase(it);
    }
}