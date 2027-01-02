#pragma once

#include "physics/RigidBody.h"
#include "physics/Material.h"
#include "physics/Collision.h"
#include "Systems/Chemistry.h"
#include "physics/PhysicsEngine.h"
#include "Systems/TFFSELSystem.h"
#include "Systems/PortalSystem.h"
#include "Systems/GravityConfig.h"
#include "physics/GravityField.h"
#include "Systems/CameraMath.h"
#include "lighting/Environment.h"
#include "modules/animation/Skinning.h"
#include "modules/particles/ParticleGpuLayout.h"
#include "modules/physicsx/PhysicsShowcase.h"
#include "modules/fluids/Fluids.h"
#include "modules/acoustics/Acoustics.h"
#include "world/world.h"
#include "core/InputSystem.h"
#include "render/RenderSnapshot.h"
#include <array>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct GLFWwindow;

enum class TestMap : std::uint32_t {
    PortalRooms = 0,
    OpenLighting = 1,
    EditorWorld = 2
};

enum class RenderDebugView : std::uint32_t {
    Lit = 0,
    TffIndirect = 1,
    SelDirect = 2,
    Normals = 3,
    Depth = 4,
    Material = 5,
    Albedo = 6,
    Unlit = 7
};

enum class DynamicPrimitive : std::uint8_t { Box, Sphere, Cylinder, Cone, Triangle, Polygon, Mesh };
struct MovingTestProp {
    std::uint64_t stableId = 0;
    std::uint64_t instanceRevision = 1;
    std::uint64_t renderStateFingerprint = 0;
    bool hasRenderStateFingerprint = false;
    std::uint64_t geometryContentFingerprint = 0;
    bool hasGeometryContentFingerprint = false;
    bool hasLegacyMutableAccess = false;
    DynamicPrimitive primitive = DynamicPrimitive::Box;
    Quat orientation;
    std::vector<Vec3> meshVertices;
    std::vector<std::uint32_t> meshIndices;
    std::uint64_t geometryRevision = 0;
    std::shared_ptr<const rpge::render::RenderGeometrySnapshot> geometrySnapshot;
    Vec3 center;
    Vec3 baseCenter;
    Vec3 size;
    std::array<float, 3> color;
    int room = 0;
    SurfaceMaterial surfaceMaterial;
    Vec3 motionAxis;
    double motionAmplitude = 0.0;
    double motionFrequency = 0.0;
    double motionPhase = 0.0;
    std::string material;
};

struct MovingTestLight {
    std::uint64_t stableId = 0;
    Vec3 position;
    Vec3 basePosition;
    Vec3 color;
    double energy = 1.0;
    int room = 0;
    Vec3 motionAxis;
    double motionAmplitude = 0.0;
    double motionFrequency = 0.0;
    double motionPhase = 0.0;
};

class Scene {
public:
    RigidBody bodyA;
    RigidBody bodyB;

    Chemistry chem;
    PhysicsEngine physics;
    TFFSELSystem tffsel;
    PortalSystem portals;
    GravityConfig gravityConfig;

    // [GAME-HOOK G-02..G-06] Minimal extension points for an external game layer.
    using FixedUpdateHook = std::function<void(Scene&, double)>;
    using InputHook = std::function<void(GLFWwindow*, double)>;
    void setFixedUpdateHook(FixedUpdateHook hook) { fixedUpdateHook_ = std::move(hook); }
    void setInputHook(InputHook hook) { inputHook_ = std::move(hook); }
    // Mutable access to the prop/light lists the renderer already consumes.
    // Do not change the vector size after the first rendered frame (TAAU history is index-keyed).
    // Mutate mesh payloads through setMovingPropGeometry so snapshots can share immutable data.
    // Legacy mutable access invalidates cached immutable mesh payloads. Prefer
    // setMovingPropGeometry() for edits that should be versioned explicitly.
    std::vector<MovingTestProp>& mutableMovingProps() {
        for (MovingTestProp& prop : movingProps_) {
            // Materialize the legacy vectors only when a caller explicitly
            // asks for mutable access. Versioned props otherwise keep a
            // single immutable geometry allocation shared with snapshots.
            if (prop.geometrySnapshot &&
                prop.meshVertices.empty() && prop.meshIndices.empty()) {
                prop.meshVertices = prop.geometrySnapshot->vertices;
                prop.meshIndices = prop.geometrySnapshot->indices;
            }
            prop.hasLegacyMutableAccess = true;
            if (!prop.meshVertices.empty() || !prop.meshIndices.empty()) {
                ++prop.geometryRevision;
                if (prop.geometryRevision == 0) ++prop.geometryRevision;
                prop.geometrySnapshot.reset();
                prop.hasGeometryContentFingerprint = false;
            }
            ++prop.instanceRevision;
            if (prop.instanceRevision == 0) ++prop.instanceRevision;
            prop.hasRenderStateFingerprint = false;
        }
        return movingProps_;
    }
    // Versioned API: does not expose a mutable reference, so render snapshots
    // can trust revisions and avoid rescanning large mesh payloads every frame.
    std::uint64_t addMovingProp(MovingTestProp prop);
    bool setMovingPropTransform(
        std::uint64_t stableId, const Vec3& center, const Vec3& size,
        const Quat& orientation);
    bool setMovingPropAppearance(
        std::uint64_t stableId, const std::array<float, 3>& color,
        const SurfaceMaterial& surfaceMaterial, std::string material = {});
    bool setMovingPropRoom(std::uint64_t stableId, int room);

    bool setMovingPropGeometry(std::uint64_t stableId,
        std::vector<Vec3> vertices, std::vector<std::uint32_t> indices);
    // Legacy compatibility API; returning a reference requires content
    // fingerprinting because callers may keep and mutate it later.
    MovingTestProp& spawnMovingProp(MovingTestProp prop) {
        // Legacy API guarantees uniqueness so the render batcher can use the
        // stable ID as temporal-history and resource-cache identity.
        const auto idInUse = [&](std::uint64_t id) {
            return std::any_of(movingProps_.begin(), movingProps_.end(),
                [id](const MovingTestProp& existing) {
                    return existing.stableId == id;
                });
        };
        if (prop.stableId == 0 || idInUse(prop.stableId) ||
            prop.stableId == std::numeric_limits<std::uint64_t>::max()) {
            while (nextStablePropId_ == 0 ||
                   nextStablePropId_ == std::numeric_limits<std::uint64_t>::max() ||
                   idInUse(nextStablePropId_)) {
                if (nextStablePropId_ ==
                    std::numeric_limits<std::uint64_t>::max()) {
                    throw std::overflow_error("Moving prop stable IDs exhausted");
                }
                ++nextStablePropId_;
            }
            prop.stableId = nextStablePropId_++;
        } else {
            nextStablePropId_ = std::max(nextStablePropId_, prop.stableId + 1);
        }
        prop.hasLegacyMutableAccess = true;
        movingProps_.push_back(std::move(prop));
        return movingProps_.back();
    }
    MovingTestLight& spawnMovingLight(MovingTestLight light) { if (light.stableId == 0) light.stableId = nextStableLightId_++; movingLights_.push_back(std::move(light)); return movingLights_.back(); }
    std::vector<MovingTestLight>& mutableMovingLights() { return movingLights_; }
    void setCameraPosition(const Vec3& position) { cameraPosition_ = position; }
    // HUD lines drawn by the overlay (glyph set: A-Z 0-9 : . > + | - and space).
    void setGameHud(std::vector<std::string> lines) { gameHud_ = std::move(lines); }
    const std::vector<std::string>& gameHud() const { return gameHud_; }

    explicit Scene(bool editorMode = false);
    void update(double dt);
    // Deep-copy the render-facing state for one frame. The returned value owns
    // all data it exposes and contains no pointers or references into Scene.
    rpge::render::RenderSnapshot buildRenderSnapshot(std::uint64_t frameId);

    // Live editor world. The renderer consumes the same props/lights and
    // lighting::Environment as the standalone runtime.
    bool loadEditorWorld(const std::string& path);
    bool unloadEditorWorld();
    bool saveEditorWorld() const;
    bool hasEditorWorld() const noexcept { return editorWorld_ != nullptr; }
    std::string editorVisualScriptPath() const;
    void setPreviewOnly(bool enabled) noexcept { previewOnly_ = enabled; }
    bool previewOnly() const noexcept { return previewOnly_; }
    void setDebugView(RenderDebugView view) noexcept { debugView_ = view; }
    std::size_t editorObjectCount() const;
    std::string editorObjectNameAt(std::size_t index) const;
    bool setEditorObjectProperty(const std::string& objectName,
                                 const std::string& property,
                                 const std::string& value);
    bool addEditorObject(const std::string& className,
                         const std::string& objectName);
    bool removeEditorObject(const std::string& objectName);
    void setEditorSelection(const std::string& objectName);
    void consumeGpuParticleFrameInput(
        particles::GpuEmitParams& emit,
        particles::GpuUpdateParams& update);
    void processInput(GLFWwindow* window, double dt, const InputState* inputState = nullptr);
    void onMouseMove(double x, double y);
    void onScroll(double yOffset);
    void setCameraMouseLookEnabled(bool enabled) {
        cameraMouseLookEnabled_ = enabled;
        pendingMouseDeltaX_ = 0.0;
        pendingMouseDeltaY_ = 0.0;
        firstMouseSample_ = true;
    }
    void setMap(TestMap map);
    void setEditorEnvironment(lighting::Environment* environment) {
        editorEnvironment_ = environment;
        pendingMouseDeltaX_ = 0.0;
        pendingMouseDeltaY_ = 0.0;
        firstMouseSample_ = true;
    }

    const Vec3& cameraPosition() const { return cameraPosition_; }
    const Quat& cameraRotation() const { return cameraRotation_; }
    // Derived read-only Euler angles (HUD / legacy callers).
    double cameraYaw() const {
        return cameraAnglesFromForward(cameraRotation_.forward(), cameraUp_).first;
    }
    double cameraPitch() const {
        return cameraAnglesFromForward(cameraRotation_.forward(), cameraUp_).second;
    }
    const std::vector<MovingTestProp>& movingProps() const {
        return movingProps_;
    }
    const std::vector<MovingTestLight>& movingLights() const {
        return movingLights_;
    }
    const std::vector<anim::SkinVertex>& skinningVertices() const {
        if (map_ == TestMap::EditorWorld &&
            (!editorWorld_ || editorWorld_->name != "firstpersonenginelab")) {
            static const std::vector<anim::SkinVertex> empty;
            return empty;
        }
        return skinningVertices_;
    }
    const std::vector<anim::SkinMatrix>& skinningPalette() const {
        return skinningPalette_;
    }
    const std::vector<anim::SkinMatrix>& previousSkinningPalette() const {
        return previousSkinningPalette_;
    }
    // Estado de las simulaciones activas del laboratorio.
    std::size_t labFluidParticleCount() const noexcept { return fluidRenderProps_.size(); }
    const acoustics::Result& labAcousticResult() const noexcept { return labAcousticResult_; }
    const acoustics::ReverbParams& labReverbParams() const noexcept { return labReverbParams_; }
    // Tela XPBD, coche raycast y fragmentos de fractura (módulo physicsx).
    // Su mesh (bit-compatible con el Vertex del renderer) se añade al mesh
    // dinámico de la sala indicada por physicsShowcase().room().
    const physicsx::PhysicsShowcase& physicsShowcase() const {
        return physicsShowcase_;
    }
    const physicsx::PhysicsShowcase& editorPhysicsShowcase() const {
        return editorPhysicsShowcase_;
    }
    // Lighting environments (lights, sky light, fog) per test map. The
    // renderer and a future editor both go through these objects.
    const lighting::Environment& environment() const {
        return environment(map_);
    }
    const lighting::Environment& environment(TestMap map) const {
        if (map == TestMap::EditorWorld ||
            (map == TestMap::OpenLighting && map_ == TestMap::EditorWorld))
            return editorEnvironment_ ? *editorEnvironment_ : emptyEnvironment_;
        if (map == TestMap::OpenLighting && editorEnvironment_ && map_ == TestMap::OpenLighting)
            return *editorEnvironment_;
        return map == TestMap::OpenLighting
            ? lightingWorld_.environment
            : portalWorld_.environment;
    }
    lighting::Environment& editableEnvironment(TestMap map) {
        if (map == TestMap::EditorWorld ||
            (map == TestMap::OpenLighting && map_ == TestMap::EditorWorld))
            return editorEnvironment_ ? *editorEnvironment_ : emptyEnvironment_;
        if (map == TestMap::OpenLighting && editorEnvironment_ && map_ == TestMap::OpenLighting)
            return *editorEnvironment_;
        return map == TestMap::OpenLighting
            ? lightingWorld_.environment
            : portalWorld_.environment;
    }
    const World& portalWorld() const { return portalWorld_; }
    const World& lightingWorld() const { return lightingWorld_; }
    Portal mirrorSurface() const;
    // Cycles the fog density model of the fog chamber (key F).
    void cycleChamberFog();
    lighting::FogDensityType chamberFogType() const {
        if (editorEnvironment_) {
            const lighting::FogVolume* fog = editorEnvironment_->fogForRoom(8);
            return fog ? fog->type : lighting::FogDensityType::None;
        }
        return chamberFog_ ? chamberFog_->type : lighting::FogDensityType::None;
    }
    const char* zoneName() const;
    bool helpVisible() const { return helpVisible_; }
    double exposure() const { return exposure_; }
    TestMap map() const { return map_; }
    RenderDebugView debugView() const { return debugView_; }
    const char* debugViewName() const;
    CameraFrame cameraFrame() const {
        return cameraFrameFromRotation(cameraRotation_);
    }

private:
    Vec3 cameraPosition_ = Vec3(0.0, 1.6, 3.0);
    Quat cameraRotation_;
    double lastMouseX_ = 0.0;
    double lastMouseY_ = 0.0;
    bool firstMouseSample_ = true;
    bool cameraMouseLookEnabled_ = true;
    double pendingMouseDeltaX_ = 0.0;
    double pendingMouseDeltaY_ = 0.0;
    double exposure_ = 1.0;
    Vec3 cameraUp_ = Vec3(0.0, 1.0, 0.0);
    double simulationTime_ = 0.0;
    bool helpVisible_ = false;
    TestMap map_ = TestMap::PortalRooms;
    RenderDebugView debugView_ = RenderDebugView::Lit;
    std::vector<MovingTestProp> movingProps_;
    std::vector<MovingTestLight> movingLights_;
    std::uint64_t nextStablePropId_ = 1;
    std::uint64_t nextStableLightId_ = 1;
    anim::Skeleton skinningSkeleton_;
    anim::Pose skinningPose_;
    std::vector<anim::SkinMatrix> inverseBind_;
    std::vector<anim::SkinVertex> skinningVertices_;
    std::vector<anim::SkinMatrix> skinningPalette_;
    std::vector<anim::SkinMatrix> previousSkinningPalette_;
    particles::GpuEmitParams particleEmitTemplate_{};
    particles::GpuUpdateParams particleUpdateTemplate_{};
    double particleSpawnAccumulator_ = 0.0;
    // Sala 3: tela XPBD, coche raycast y fragmentos de fractura.
    physicsx::PhysicsShowcase physicsShowcase_;  // OpenLighting demo, room 8
    physicsx::PhysicsShowcase editorPhysicsShowcase_{
        Vec3(30.0, 0.0, 0.0), 0.0, 3, 3.0};
    // Sala 8: fluido SPH visible, con un prop/batch por partícula.
    fluids::SphFluid labFluid_;
    std::vector<MovingTestProp> fluidRenderProps_;
    acoustics::AcousticScene labAcousticScene_;
    acoustics::Source labAcousticSource_;
    acoustics::Result labAcousticResult_{};
    acoustics::ReverbParams labReverbParams_{};
    bool firstPersonLabInitialized_ = false;
    double particlePendingDelta_ = 0.0;
    bool particlesEnabled_ = true;

    FixedUpdateHook fixedUpdateHook_;
    InputHook inputHook_;
    std::vector<std::string> gameHud_;
    void buildEnvironments();
    World portalWorld_;
    rpge::physics::GravityFieldSolver gravityFieldSolver_;
    rpge::physics::GravityFieldBuildConfig gravityFieldBuildConfig_;
    std::shared_ptr<const rpge::physics::GravityFieldMesh> gravityFieldMesh_;
    std::shared_ptr<const rpge::physics::GravityFieldResult> gravityFieldResult_;
    std::uint64_t gravitySourceFingerprint_ = 0;

    World lightingWorld_;
    std::unique_ptr<World> editorWorld_;
    std::string editorWorldPath_;
    std::string selectedEditorObject_;
    std::uint64_t editorWorldRevision_ = 0;
    std::unordered_map<std::string, std::uint64_t> editorPropStableIds_;
    std::unordered_map<std::string, std::uint64_t> editorPropRevisions_;
    std::unordered_map<std::string, std::uint64_t> editorPropFingerprints_;
    std::unordered_map<std::string, std::uint64_t> editorLightStableIds_;
    std::unordered_map<std::string, std::shared_ptr<const rpge::render::RenderGeometrySnapshot>> editorGeometryTemplates_;
    lighting::Environment* editorEnvironment_ = nullptr;
    lighting::Environment emptyEnvironment_;
    bool previewOnly_ = false;

    void rebuildEditorSceneView();
    void initializeFirstPersonLaboratory();
    void updateFirstPersonLaboratory(double dt);
    void updateFirstPersonLaboratoryHud();
    void updateGravityFieldFromWorld();
    lighting::FogVolume* chamberFog_ = nullptr;
};
