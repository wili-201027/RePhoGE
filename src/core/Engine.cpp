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
#include "render/RenderSnapshot.h"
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
#include <sstream>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif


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

Engine::Engine() {
    scriptRuntime_.registerFunction("sin", [](const double* a, int n) {
        return n > 0 ? std::sin(a[0]) : 0.0;
    });
    scriptRuntime_.registerFunction("sqrt", [](const double* a, int n) {
        return n > 0 && a[0] >= 0.0 ? std::sqrt(a[0]) : 0.0;
    });
    scriptRuntime_.registerFunction("min", [](const double* a, int n) {
        return n > 1 ? std::fmin(a[0], a[1]) : 0.0;
    });
    scriptRuntime_.registerFunction("max", [](const double* a, int n) {
        return n > 1 ? std::fmax(a[0], a[1]) : 0.0;
    });
    scriptRuntime_.registerFunction("spawnCube", [this](const double* a, int n) {
        if (!scene_ || !scene_->hasEditorWorld()) return 0.0;
        const std::string name = "ScriptCube_" + std::to_string(scriptObjectCounter_++);
        if (!scene_->addEditorObject("Cube", name)) return 0.0;
        if (n >= 3) {
            std::ostringstream value;
            value.precision(10); value << a[0] << ' ' << a[1] << ' ' << a[2];
            scene_->setEditorObjectProperty(name, "position", value.str());
        }
        return static_cast<double>(scriptObjectCounter_ - 1);
    });
    scriptRuntime_.registerFunction("spawnPointLight", [this](const double* a, int n) {
        if (!scene_ || !scene_->hasEditorWorld()) return 0.0;
        const std::string name = "ScriptLight_" + std::to_string(scriptObjectCounter_++);
        if (!scene_->addEditorObject("PointLight", name)) return 0.0;
        if (n >= 3) {
            std::ostringstream value;
            value.precision(10); value << a[0] << ' ' << a[1] << ' ' << a[2];
            scene_->setEditorObjectProperty(name, "position", value.str());
        }
        return static_cast<double>(scriptObjectCounter_ - 1);
    });
    scriptRuntime_.registerFunction("setObjectPosition", [this](const double* a, int n) {
        if (!scene_ || !scene_->hasEditorWorld() || n < 4 ||
            a[0] < 0.0 || std::floor(a[0]) != a[0]) return 0.0;
        const std::string name = scene_->editorObjectNameAt(static_cast<std::size_t>(a[0]));
        if (name.empty()) return 0.0;
        std::ostringstream value;
        value.precision(10); value << a[1] << ' ' << a[2] << ' ' << a[3];
        return scene_->setEditorObjectProperty(name, "position", value.str()) ? 1.0 : 0.0;
    });
    scriptRuntime_.registerFunction("setObjectColor", [this](const double* a, int n) {
        if (!scene_ || !scene_->hasEditorWorld() || n < 4 ||
            a[0] < 0.0 || std::floor(a[0]) != a[0]) return 0.0;
        const std::string name = scene_->editorObjectNameAt(static_cast<std::size_t>(a[0]));
        if (name.empty()) return 0.0;
        std::ostringstream value;
        value.precision(10); value << std::clamp(a[1], 0.0, 1.0) << ' '
            << std::clamp(a[2], 0.0, 1.0) << ' '
            << std::clamp(a[3], 0.0, 1.0);
        return scene_->setEditorObjectProperty(name, "color", value.str()) ? 1.0 : 0.0;
    });
    scriptRuntime_.registerFunction("removeObject", [this](const double* a, int n) {
        if (!scene_ || !scene_->hasEditorWorld() || n < 1 ||
            a[0] < 0.0 || std::floor(a[0]) != a[0]) return 0.0;
        const std::string name = scene_->editorObjectNameAt(static_cast<std::size_t>(a[0]));
        return !name.empty() && scene_->removeEditorObject(name) ? 1.0 : 0.0;
    });
    scriptRuntime_.printSink = [](const std::string& message) {
        ErrorReporter::logInfo("[VisualScript] " + message);
    };
}

void Engine::configureEditorHost(std::uint64_t parentWindowHandle,
                                 const std::string& pipePath) {
    if (window_ || scene_) throw std::logic_error(
        "Editor host options must be configured before Engine::init().");
    editorParentWindowHandle_ = parentWindowHandle;
    editorPipePath_ = pipePath;
}

Engine::~Engine() {
    if (gameLayerInitialized_ && gameLayer_) { gameLayer_->onShutdown(); gameLayerInitialized_ = false; }
    widgetRuntime_.shutdown();
    closeEditorPipe();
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
    const bool embeddedEditor = editorParentWindowHandle_ != 0 &&
        !editorPipePath_.empty();
    glfwWindowHint(GLFW_MAXIMIZED, embeddedEditor ? GLFW_FALSE : GLFW_TRUE);
    if (embeddedEditor) glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    window_ = glfwCreateWindow(
        embeddedEditor ? 1280 : 1600, embeddedEditor ? 720 : 900,
        "RePhoGE | Runtime", nullptr, nullptr);
    if (!window_) {
        throw std::runtime_error("GLFW could not create the runtime window.");
    }
#ifdef _WIN32
    if (embeddedEditor) {
        HWND child = glfwGetWin32Window(window_);
        HWND parent = reinterpret_cast<HWND>(
            static_cast<std::uintptr_t>(editorParentWindowHandle_));
        if (!IsWindow(parent) || !IsWindow(child))
            throw std::runtime_error("The WPF viewport HWND is no longer valid.");
        LONG_PTR style = GetWindowLongPtrW(child, GWL_STYLE);
        style &= ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_SYSMENU |
                   WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
        style |= WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
        SetWindowLongPtrW(child, GWL_STYLE, style);
        SetParent(child, parent);
        SetWindowPos(child, nullptr, 0, 0, 1, 1,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED |
                     SWP_SHOWWINDOW);
    }
#else
    if (embeddedEditor) {
        throw std::runtime_error("Embedded native viewports are currently supported on Windows only.");
    }
#endif
    ErrorReporter::logInfo("Runtime window created");
    scene_ = std::make_unique<Scene>(true);
    scene_->setMap(TestMap::EditorWorld);
    editorPreviewOnly_ = embeddedEditor;
    scene_->setPreviewOnly(editorPreviewOnly_);
    scene_->setCameraMouseLookEnabled(true);
    inputSystem_.setPointerHandler([this](double x, double y) {
        if (scene_ && (!runtimePaused_ ||
            inputSystem_.state().isMouseButtonDown(GLFW_MOUSE_BUTTON_RIGHT))) {
            scene_->onMouseMove(x, y);
        }
    });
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
    runtimePaused_ = false;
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
    renderer_->setEditorRenderScale(editorRenderScaleIndex_);
    renderer_->setEditorFxaaEnabled(editorFxaaEnabled_);
    renderer_->setEditorFpsVisible(showFpsInViewport_);
    renderer_->setEditorFogEnabled(editorFogEnabled_);
    renderer_->setEditorTaauDebugMode(editorTaauDebugMode_);
    ErrorReporter::logInfo("Vulkan renderer initialized");
    if (embeddedEditor && !connectEditorPipe())
        throw std::runtime_error("Could not establish the editor runtime pipe.");
#ifdef REPHOGE_GAME_LAYER_FACTORY
    if (!gameLayer_) gameLayer_.reset(REPHOGE_GAME_LAYER_FACTORY());
#endif
    if (gameLayer_) { gameLayer_->onInit(*scene_); gameLayerInitialized_ = true; }
    fpsLastUpdate_ = glfwGetTime();
    return true;
}

bool Engine::loadWorldFile(const std::string& path, bool previewOnly) {
    if (!scene_ || path.empty() || !scene_->loadEditorWorld(path)) return false;
    editorWorldPath_ = path;
    editorPreviewOnly_ = previewOnly;
    scene_->setPreviewOnly(previewOnly);
    editorScriptLoaded_ = false;
    editorScriptStarted_ = false;
    const std::string scriptPath = scene_->editorVisualScriptPath();
    if (!scriptPath.empty() && std::filesystem::exists(std::filesystem::u8path(scriptPath))) {
        if (!scriptRuntime_.load(std::filesystem::u8path(scriptPath))) {
            ErrorReporter::logInfo("[VisualScript] " + scriptRuntime_.lastError());
            return false;
        }
        editorScriptLoaded_ = true;
        if (!editorPreviewOnly_) {
            scriptRuntime_.fireEvent("OnStart");
            editorScriptStarted_ = scriptRuntime_.lastError().empty();
        }
    }
    return true;
}

void Engine::processInput(double dt) {
    if (!window_ || !scene_) return;
    inputSystem_.beginFrame();
    glfwPollEvents();
    pollEditorPipe();
    const InputState& inputState = inputSystem_.state();
    if (inputState.wasKeyPressed(GLFW_KEY_ESCAPE)) {
        if (editorPipeHandle_ != -1) {
            setRuntimePaused(!runtimePaused_);
        } else {
            stop();
        }
    }
    if (gameLayer_ && !editorPreviewOnly_ && !runtimePaused_)
        gameLayer_->onInput(inputState);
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
    // In pause, dt=0 keeps player translation fixed while allowing RMB camera
    // orbit and wheel dolly. The Vulkan renderer continues presenting snapshots.
    scene_->processInput(window_, runtimePaused_ ? 0.0 : dt, &inputState);
}

void Engine::update(double dt) {
    if (runtimePaused_ || !scene_ || !std::isfinite(dt) || dt <= 0.0) return;

#ifdef REPHOGE_BUILD_MODULES
    if (moduleHost_) {
        moduleHost_->pollReload();
        if (!editorPreviewOnly_) moduleHost_->update(dt);
    }
#endif
    if (editorPreviewOnly_) {
        scene_->update(dt);
        return;
    }
    effects_.update(dt);
    if (editorScriptLoaded_) {
        scriptRuntime_.update(dt);
        if (!scriptRuntime_.lastError().empty()) {
            ErrorReporter::logInfo("[VisualScript] " + scriptRuntime_.lastError());
        }
    }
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
    if (gameLayer_ && !runtimePaused_) gameLayer_->onRender(*scene_);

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

    const auto snapshot = scene_->buildRenderSnapshot(++renderFrameId_);
    renderer_->draw(
        snapshot, width, height, displayedFps_);
}

bool Engine::isRunning() const {
    return m_running && window_ && !glfwWindowShouldClose(window_);
}

bool Engine::sendEditorPipeLine(const std::string& line) {
#ifdef _WIN32
    if (editorPipeHandle_ == -1) return false;
    HANDLE pipe = reinterpret_cast<HANDLE>(editorPipeHandle_);
    std::string payload = line + "\n";
    DWORD written = 0;
    return WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()),
                     &written, nullptr) && written == payload.size();
#else
    (void)line;
    return false;
#endif
}

bool Engine::connectEditorPipe() {
#ifdef _WIN32
    if (editorPipePath_.empty()) return true;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 250; ++attempt) {
        pipe = CreateFileA(editorPipePath_.c_str(), GENERIC_READ | GENERIC_WRITE,
                           0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY &&
            GetLastError() != ERROR_FILE_NOT_FOUND) break;
        WaitNamedPipeA(editorPipePath_.c_str(), 100);
    }
    if (pipe == INVALID_HANDLE_VALUE) return false;
    DWORD mode = PIPE_READMODE_BYTE;
    if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
        CloseHandle(pipe);
        return false;
    }
    editorPipeHandle_ = reinterpret_cast<std::intptr_t>(pipe);
    HWND hwnd = glfwGetWin32Window(window_);
    if (!sendEditorPipeLine("READY\t1") ||
        !sendEditorPipeLine("WINDOW\t" + std::to_string(
            static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(hwnd))))) {
        closeEditorPipe();
        return false;
    }
    return true;
#else
    return editorPipePath_.empty();
#endif
}

void Engine::closeEditorPipe() noexcept {
#ifdef _WIN32
    if (editorPipeHandle_ != -1) {
        CloseHandle(reinterpret_cast<HANDLE>(editorPipeHandle_));
        editorPipeHandle_ = -1;
    }
#endif
    editorPipeBuffer_.clear();
}

void Engine::pollEditorPipe() {
#ifdef _WIN32
    if (editorPipeHandle_ == -1) return;
    HANDLE pipe = reinterpret_cast<HANDLE>(editorPipeHandle_);
    DWORD available = 0;
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
        closeEditorPipe();
        return;
    }
    if (available == 0) return;
    const DWORD amount = std::min<DWORD>(available, 65536);
    std::string chunk(amount, '\0');
    DWORD read = 0;
    if (!ReadFile(pipe, chunk.data(), amount, &read, nullptr) || read == 0) {
        closeEditorPipe();
        return;
    }
    chunk.resize(read);
    editorPipeBuffer_ += chunk;
    if (editorPipeBuffer_.size() > 1024 * 1024) {
        sendEditorPipeLine("ERROR\tEditor command buffer exceeded 1 MiB");
        closeEditorPipe();
        return;
    }
    for (;;) {
        const std::size_t end = editorPipeBuffer_.find('\n');
        if (end == std::string::npos) break;
        std::string line = editorPipeBuffer_.substr(0, end);
        editorPipeBuffer_.erase(0, end + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        sendEditorPipeLine(handleEditorPipeCommand(line));
    }
#endif
}

std::string Engine::handleEditorPipeCommand(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    for (;;) {
        const std::size_t separator = line.find('\t', start);
        fields.push_back(line.substr(start, separator == std::string::npos
            ? std::string::npos : separator - start));
        if (separator == std::string::npos) break;
        start = separator + 1;
    }
    const auto error = [](const std::string& message) {
        std::string safe = message;
        for (char& ch : safe) if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
        return "ERROR\t" + safe;
    };
    const std::string& command = fields.front();
    if (command == "PING") return "OK\tPONG";
    if (command == "LOAD") {
        if (fields.size() != 2 || !scene_ || !scene_->loadEditorWorld(fields[1]))
            return error("The world file could not be loaded: " +
                (fields.size() > 1 ? fields[1] : std::string("<missing path>")));
        editorWorldPath_ = fields[1];
        editorScriptLoaded_ = false;
        editorScriptStarted_ = false;
        const std::string scriptPath = scene_->editorVisualScriptPath();
        if (!scriptPath.empty() && std::filesystem::exists(std::filesystem::u8path(scriptPath))) {
            if (!scriptRuntime_.load(std::filesystem::u8path(scriptPath)))
                return error("Associated .vs file is invalid: " + scriptRuntime_.lastError());
            editorScriptLoaded_ = true;
        }
        editorPreviewOnly_ = true;
        setRuntimePaused(false);
        scene_->setPreviewOnly(true);
        return "OK\tLOAD";
    }
    if (command == "UNLOAD") {
        editorWorldPath_.clear();
        editorScriptLoaded_ = false;
        editorScriptStarted_ = false;
        return scene_ && scene_->unloadEditorWorld()
            ? "OK\tUNLOAD" : error("Could not unload the editor world.");
    }
    if (command == "SET") {
        if (fields.size() != 4 || !scene_ ||
            !scene_->setEditorObjectProperty(fields[1], fields[2], fields[3]))
            return error("The selected object property was rejected.");
        return "OK\tSET";
    }
    if (command == "ADD") {
        if (fields.size() != 3 || !scene_ ||
            !scene_->addEditorObject(fields[1], fields[2]))
            return error("The object could not be created.");
        return "OK\tADD";
    }
    if (command == "REMOVE") {
        if (fields.size() != 2 || !scene_ ||
            !scene_->removeEditorObject(fields[1]))
            return error("The object could not be removed.");
        return "OK\tREMOVE";
    }
    if (command == "SELECT") {
        if (scene_) scene_->setEditorSelection(fields.size() > 1 ? fields[1] : std::string());
        return "OK\tSELECT";
    }
    if (command == "SAVE") {
        if (!scene_ || !scene_->saveEditorWorld())
            return error("No editable world is loaded or the save failed.");
        return "OK\tSAVE";
    }
    if (command == "METRICS") {
        return "OK\tMETRICS\t" + std::to_string(displayedFps_) + "\t" +
            std::to_string(scene_ ? scene_->editorObjectCount() : 0) + "\t" +
            (runtimePaused_ ? "1" : "0") + "\t" +
            std::to_string(editorRenderScaleIndex_) + "\t" +
            (editorFxaaEnabled_ ? "1" : "0") + "\t" +
            (showFpsInViewport_ ? "1" : "0") + "\t" +
            (editorFogEnabled_ ? "1" : "0") + "\t" +
            std::to_string(editorTaauDebugMode_) + "\\t" +
            (editorPreviewOnly_ ? "1" : "0");
    }
    if (command == "LOAD_SCRIPT") {
        if (fields.size() != 2 ||
            !scriptRuntime_.load(std::filesystem::u8path(fields[1]))) {
            return error(scriptRuntime_.lastError().empty()
                ? "The visual script could not be loaded." : scriptRuntime_.lastError());
        }
        editorScriptLoaded_ = true;
        editorScriptStarted_ = false;
        if (!editorPreviewOnly_) {
            scriptRuntime_.fireEvent("OnStart");
            editorScriptStarted_ = scriptRuntime_.lastError().empty();
            if (!editorScriptStarted_) return error(scriptRuntime_.lastError());
        }
        return "OK\tLOAD_SCRIPT";
    }
    if (command == "PREVIEW") {
        if (fields.size() != 2 || (fields[1] != "0" && fields[1] != "1"))
            return error("PREVIEW requires 0 (play) or 1 (pause).");
        editorPreviewOnly_ = fields[1] == "1";
        if (scene_) scene_->setPreviewOnly(editorPreviewOnly_);
        setRuntimePaused(false);
        if (!editorPreviewOnly_ && editorScriptLoaded_ && !editorScriptStarted_) {
            scriptRuntime_.fireEvent("OnStart");
            if (!scriptRuntime_.lastError().empty()) return error(scriptRuntime_.lastError());
            editorScriptStarted_ = true;
        }
        return editorPreviewOnly_ ? "OK\tPAUSED" : "OK\tPLAYING";
    }
    if (command == "PAUSE") {
        if (fields.size() != 2 || (fields[1] != "0" && fields[1] != "1"))
            return error("PAUSE requires 0 (resume) or 1 (pause).");
        setRuntimePaused(fields[1] == "1");
        return runtimePaused_ ? "OK\tPAUSED" : "OK\tPLAYING";
    }
    if (command == "RENDER_SCALE") {
        if (fields.size() != 2 || !renderer_)
            return error("RENDER_SCALE requires a scale index.");
        int index = -1;
        try { index = std::stoi(fields[1]); } catch (...) {
            return error("Invalid render scale index.");
        }
        if (index < 0 || index > 2)
            return error("Render scale index must be 0, 1 or 2.");
        editorRenderScaleIndex_ = static_cast<std::uint32_t>(index);
        renderer_->setEditorRenderScale(editorRenderScaleIndex_);
        return "OK\tRENDER_SCALE\t" + std::to_string(index);
    }
    if (command == "FXAA" || command == "FPS" || command == "FOG") {
        if (fields.size() != 2 || (fields[1] != "0" && fields[1] != "1"))
            return error(command + " requires 0 or 1.");
        const bool enabled = fields[1] == "1";
        if (!renderer_) return error("Renderer is not initialized.");
        if (command == "FXAA") {
            editorFxaaEnabled_ = enabled;
            renderer_->setEditorFxaaEnabled(enabled);
        } else if (command == "FPS") {
            showFpsInViewport_ = enabled;
            renderer_->setEditorFpsVisible(enabled);
        } else {
            editorFogEnabled_ = enabled;
            renderer_->setEditorFogEnabled(enabled);
        }
        return "OK\t" + command + "\t" + fields[1];
    }
    if (command == "TAAU") {
        if (fields.size() != 2 || !renderer_)
            return error("TAAU requires a debug mode.");
        int mode = -1;
        try { mode = std::stoi(fields[1]); } catch (...) {
            return error("Invalid TAAU debug mode.");
        }
        if (mode < 0 || mode > 2)
            return error("TAAU debug mode must be 0, 1 or 2.");
        editorTaauDebugMode_ = static_cast<std::uint32_t>(mode);
        renderer_->setEditorTaauDebugMode(editorTaauDebugMode_);
        return "OK\tTAAU\t" + std::to_string(mode);
    }
    if (command == "DEBUG") {
        if (fields.size() != 2 || !scene_) return error("DEBUG requires a view index.");
        int view = -1;
        try { view = std::stoi(fields[1]); } catch (...) { return error("Invalid debug view index."); }
        if (view < 0 || view > 6) return error("Debug view index must be between 0 and 6.");
        scene_->setDebugView(static_cast<RenderDebugView>(view));
        return "OK\tDEBUG";
    }
    if (command == "FIRE_SCRIPT") {
        if (fields.size() != 2) return error("FIRE_SCRIPT requires an event name.");
        scriptRuntime_.fireEvent(fields[1]);
        return scriptRuntime_.lastError().empty()
            ? "OK\tFIRE_SCRIPT" : error(scriptRuntime_.lastError());
    }
    if (command == "STOP") {
        stop();
        return "OK\tSTOP";
    }
    return error("Unknown editor command: " + command);
}

void Engine::setRuntimePaused(bool paused) {
    if (runtimePaused_ == paused || !window_) return;
    runtimePaused_ = paused;
    if (scene_) scene_->setCameraMouseLookEnabled(true);
    if (paused) {
        glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
        if (glfwRawMouseMotionSupported())
            glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, GLFW_FALSE);
    } else {
        glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
        if (glfwRawMouseMotionSupported())
            glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
    }
    fixedStepAccumulator_ = 0.0;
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