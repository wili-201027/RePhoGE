#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>
#include <unordered_set>
#include "core/EntityRegistry.h"
#include "core/InputSystem.h"
#include "ui/WidgetRuntime.h"
#include "ui/BridgeWidgetBackend.h"
#include "core/LocalEditorBridge.h"
#include "physics/SpatialCollisionWorld.h"
#include "render/DynamicVirtualGeometry.h"
#include "runtime/RuntimeSystems.h"
#include "modules/scripting/VisualScript.h"

using EntityID = std::size_t;

struct GLFWwindow;
class Scene;
class VulkanRenderer;
class IGameLayer;
namespace rpge {
class ModuleHost;
}

class Engine {
public:
    Engine();
    ~Engine();

    bool init();
    bool loadWorldFile(const std::string& path, bool previewOnly = false);
    void configureEditorHost(std::uint64_t parentWindowHandle,
                             const std::string& pipePath);
    void processInput(double dt);
    void update(double dt);
    void render();
    bool isRunning() const;
    void stop() { m_running = false; }
    void* queryModuleService(
        const std::string& name, std::uint32_t minimumVersion = 0) const;

    // [GAME-HOOK G-01] Accessors for an external game layer. Valid after init().
    Scene* scene() { return scene_.get(); }
    GLFWwindow* window() const { return window_; }
    void setGameLayer(std::unique_ptr<IGameLayer> gameLayer);
    IGameLayer* gameLayer() noexcept { return gameLayer_.get(); }
    InputSystem& input() noexcept { return inputSystem_; }
    rpge::core::LocalEditorBridge& bridge() noexcept { return bridge_; }
    rpge::physics::SpatialCollisionWorld& collisionWorld() noexcept { return collisionWorld_; }
    rpge::runtime::AISystem& ai() noexcept { return aiSystem_; }
    rpge::runtime::AIToolRegistry& aiTools() noexcept { return aiTools_; }
    rpge::runtime::AdaptiveNavMesh& navigation() noexcept { return navigation_; }
    rpge::runtime::ProceduralGenerator& procedural() noexcept { return procedural_; }
    rpge::runtime::VisualEffectsSystem& effects() noexcept { return effects_; }
    rpge::runtime::RuntimeScheduler& scheduler() noexcept { return scheduler_; }
    rpge::render::DynamicVirtualGeometry& dynamicGeometry() noexcept { return dynamicGeometry_; }
    const rpge::core::LocalEditorBridge& bridge() const noexcept { return bridge_; }
    void configureWidgets(std::unique_ptr<rpge::ui::IWidgetBackend> backend, const rpge::ui::WidgetBackendInfo& info);
    rpge::ui::WidgetRuntime& widgets() noexcept { return widgetRuntime_; }
    EntityHandle createEntityHandle() { return entityRegistry_.create(); }
    bool destroyEntity(EntityHandle handle) { return entityRegistry_.destroy(handle); }
    bool isAlive(EntityHandle handle) const noexcept { return entityRegistry_.valid(handle); }
    template<typename T, typename... Args> T& emplaceComponent(EntityHandle handle, Args&&... args) { return entityRegistry_.emplace<T>(handle, std::forward<Args>(args)...); }
    template<typename T> T* getComponent(EntityHandle handle) noexcept { return entityRegistry_.get<T>(handle); }
    template<typename T> bool removeComponent(EntityHandle handle) { return entityRegistry_.remove<T>(handle); }
    EntityRegistry& entities() noexcept { return entityRegistry_; }

    EntityID createEntity();
    void destroyEntity(EntityID id);

    template<typename T, typename... Args>
    void addComponent(EntityID id, Args&&... args);

    template<typename T>
    T* getComponent(EntityID id);

    template<typename T>
    const T* getComponent(EntityID id) const;

    template<typename T>
    bool removeComponent(EntityID id);

private:
    struct ComponentStorageBase {
        virtual ~ComponentStorageBase() = default;
        virtual void erase(EntityID id) = 0;
    };

    template<typename T>
    struct ComponentStorage final : ComponentStorageBase {
        std::unordered_map<EntityID, T> values;

        void erase(EntityID id) override {
            values.erase(id);
        }
    };

    bool m_running = true;
    std::uint64_t editorParentWindowHandle_ = 0;
    std::string editorPipePath_;
    std::string editorWorldPath_;
    std::intptr_t editorPipeHandle_ = -1;
    std::string editorPipeBuffer_;
    script::ScriptRuntime scriptRuntime_;
    bool editorScriptLoaded_ = false;
    bool editorScriptStarted_ = false;
    bool editorPreviewOnly_ = true;
    bool runtimePaused_ = false;
    bool showFpsInViewport_ = true;
    std::uint32_t editorRenderScaleIndex_ = 1;
    bool editorFxaaEnabled_ = false;
    bool editorFogEnabled_ = true;
    std::uint32_t editorTaauDebugMode_ = 0;
    std::uint64_t scriptObjectCounter_ = 1;

    bool connectEditorPipe();
    void pollEditorPipe();
    void closeEditorPipe() noexcept;
    bool sendEditorPipeLine(const std::string& line);
    void setRuntimePaused(bool paused);
    std::string handleEditorPipeCommand(const std::string& line);
    std::unordered_set<EntityID> m_entities;
    EntityRegistry entityRegistry_;
    InputSystem inputSystem_;
    rpge::core::LocalEditorBridge bridge_;
    rpge::ui::BridgeWidgetBackend* bridgeWidgetBackend_ = nullptr;
    rpge::physics::SpatialCollisionWorld collisionWorld_;
    rpge::runtime::AISystem aiSystem_;
    rpge::runtime::AIToolRegistry aiTools_;
    rpge::runtime::AdaptiveNavMesh navigation_;
    rpge::runtime::ProceduralGenerator procedural_{1};
    rpge::runtime::VisualEffectsSystem effects_{1};
    rpge::runtime::RuntimeScheduler scheduler_;
    rpge::render::DynamicVirtualGeometry dynamicGeometry_;
    rpge::ui::WidgetRuntime widgetRuntime_;
    std::unique_ptr<rpge::ui::IWidgetBackend> pendingWidgetBackend_;
    rpge::ui::WidgetBackendInfo widgetBackendInfo_;
    std::unique_ptr<IGameLayer> gameLayer_;
    bool gameLayerInitialized_ = false;
    std::unordered_map<std::type_index, std::unique_ptr<ComponentStorageBase>>
        m_componentStorages;
    EntityID m_nextEntityID = 0;
    GLFWwindow* window_ = nullptr;
    std::unique_ptr<Scene> scene_;
    std::unique_ptr<VulkanRenderer> renderer_;
#ifdef REPHOGE_BUILD_MODULES
    std::unique_ptr<rpge::ModuleHost> moduleHost_;
#endif
    double fixedStepAccumulator_ = 0.0;
    double fpsLastUpdate_ = 0.0;
    std::uint64_t fpsFrameCount_ = 0;
    int displayedFps_ = 0;
    std::uint64_t renderFrameId_ = 0;
};

template<typename T, typename... Args>
void Engine::addComponent(EntityID id, Args&&... args) {
    if (m_entities.find(id) == m_entities.end()) {
        throw std::out_of_range("Cannot add a component to an unknown entity");
    }

    const std::type_index type(typeid(T));
    auto& storage = m_componentStorages[type];
    if (!storage) {
        storage = std::make_unique<ComponentStorage<T>>();
    }
    static_cast<ComponentStorage<T>*>(storage.get())->values.insert_or_assign(
        id, T(std::forward<Args>(args)...));
}

template<typename T>
T* Engine::getComponent(EntityID id) {
    const auto found = m_componentStorages.find(std::type_index(typeid(T)));
    if (found == m_componentStorages.end()) return nullptr;
    auto* storage = static_cast<ComponentStorage<T>*>(found->second.get());
    const auto component = storage->values.find(id);
    return component == storage->values.end() ? nullptr : &component->second;
}

template<typename T>
const T* Engine::getComponent(EntityID id) const {
    const auto found = m_componentStorages.find(std::type_index(typeid(T)));
    if (found == m_componentStorages.end()) return nullptr;
    const auto* storage =
        static_cast<const ComponentStorage<T>*>(found->second.get());
    const auto component = storage->values.find(id);
    return component == storage->values.end() ? nullptr : &component->second;
}

template<typename T>
bool Engine::removeComponent(EntityID id) {
    const auto found = m_componentStorages.find(std::type_index(typeid(T)));
    if (found == m_componentStorages.end()) return false;
    auto* storage = static_cast<ComponentStorage<T>*>(found->second.get());
    return storage->values.erase(id) != 0;
}