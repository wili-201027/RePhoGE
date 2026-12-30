#include "scenes/Scene.h"

#include <cassert>
#include <cstring>
#include <limits>

int main() {
    Scene scene;
    assert(scene.map() == TestMap::PortalRooms);
    assert(std::strcmp(scene.zoneName(), "PORTAL A") == 0);
    assert(!scene.portalWorld().geometryObjects().empty());
    assert(scene.portalWorld().geometryObjects().size() >= 20);
    assert(scene.movingProps().size() == 2);
    assert(scene.movingLights().size() == 2);
    const Portal mirror = scene.mirrorSurface();
    assert(mirror.center.x == 40.0);
    const Vec3 initialMover = scene.movingProps().front().center;
    scene.update(0.25);
    assert(scene.movingProps().front().center.x != initialMover.x ||
           scene.movingProps().front().center.y != initialMover.y ||
           scene.movingProps().front().center.z != initialMover.z);

    scene.setMap(TestMap::OpenLighting);
    assert(scene.map() == TestMap::OpenLighting);
    assert(std::strcmp(scene.zoneName(), "OPEN LIGHTING LAB") == 0);
    assert(scene.cameraPosition().x == 80.0);
    assert(!scene.lightingWorld().geometryObjects().empty());
    lighting::Environment editorEnvironment;
    scene.setEditorEnvironment(&editorEnvironment);
    assert(&scene.environment() == &editorEnvironment);
    assert(std::strcmp(scene.zoneName(), "DREAMCORE") == 0);
    scene.setEditorEnvironment(nullptr);

    scene.setMap(TestMap::PortalRooms);
    assert(scene.map() == TestMap::PortalRooms);
    assert(scene.cameraPosition().x == 0.0);

    // Match Engine::init(): the editor constructs Scene(true), without
    // loading PortalRooms demo geometry or its required Mirror object.
    Scene editorScene(true);
    assert(editorScene.map() == TestMap::EditorWorld);
    assert(editorScene.portalWorld().geometryObjects().empty());
    const Portal absentEditorMirror = editorScene.mirrorSurface();
    assert(absentEditorMirror.halfWidth == 0.0);
    assert(absentEditorMirror.halfHeight == 0.0);

    const auto distanceSquared = [](const Vec3& lhs, const Vec3& rhs) {
        const double dx = lhs.x - rhs.x;
        const double dy = lhs.y - rhs.y;
        const double dz = lhs.z - rhs.z;
        return dx * dx + dy * dy + dz * dz;
    };

    // The mouse wheel is camera dolly/zoom, not a debug-view selector.
    scene.setDebugView(RenderDebugView::Lit);
    const Vec3 initialCameraPosition = scene.cameraPosition();
    scene.onScroll(0.5);
    const Vec3 firstZoomPosition = scene.cameraPosition();
    assert(distanceSquared(initialCameraPosition, firstZoomPosition) > 1e-8);
    assert(scene.debugView() == RenderDebugView::Lit);

    scene.onScroll(0.5);
    assert(distanceSquared(firstZoomPosition, scene.cameraPosition()) > 1e-8);
    assert(scene.debugView() == RenderDebugView::Lit);

    // Large wheel deltas are clamped to 10 steps (10 * 0.75 world units).
    scene.setDebugView(RenderDebugView::Albedo);
    const Vec3 beforeClampedScroll = scene.cameraPosition();
    scene.onScroll(100.0);
    const double clampedMovementSquared =
        distanceSquared(beforeClampedScroll, scene.cameraPosition());
    assert(clampedMovementSquared >= 56.20);
    assert(clampedMovementSquared <= 56.26);
    assert(scene.debugView() == RenderDebugView::Albedo);

    scene.setDebugView(RenderDebugView::Depth);
    assert(std::strcmp(scene.debugViewName(), "DISTANCE LOG") == 0);
    scene.setCameraMouseLookEnabled(false);
    const Vec3 cameraPositionBeforeDisabledInput = scene.cameraPosition();
    const double yawBeforeMouseMotion = scene.cameraYaw();
    scene.onMouseMove(0.0, 0.0);
    scene.onMouseMove(100.0, 50.0);
    scene.onScroll(1.0);
    scene.update(1.0 / 60.0);
    assert(scene.cameraYaw() == yawBeforeMouseMotion);
    assert(distanceSquared(cameraPositionBeforeDisabledInput, scene.cameraPosition()) < 1e-12);
    assert(scene.debugView() == RenderDebugView::Depth);

    scene.setCameraMouseLookEnabled(true);
    const Vec3 cameraPositionBeforeInvalidScroll = scene.cameraPosition();
    scene.onScroll(std::numeric_limits<double>::quiet_NaN());
    scene.onScroll(std::numeric_limits<double>::infinity());
    assert(distanceSquared(cameraPositionBeforeInvalidScroll, scene.cameraPosition()) < 1e-12);

    Scene animatedScene;
    assert(animatedScene.skinningVertices().size() == 36);
    assert(animatedScene.skinningPalette().size() == 2);
    std::vector<anim::SkinnedVertex> skinned;
    assert(anim::skinVertices(
        animatedScene.skinningVertices(),
        animatedScene.skinningPalette(),
        skinned));
    assert(skinned.size() == animatedScene.skinningVertices().size());
    animatedScene.update(1.0);
    assert(animatedScene.previousSkinningPalette().size() == 2);
    particles::GpuEmitParams emit{};
    particles::GpuUpdateParams update{};
    animatedScene.consumeGpuParticleFrameInput(emit, update);
    assert(emit.count == 36);
    assert(update.dt == 0.25f);
    animatedScene.consumeGpuParticleFrameInput(emit, update);
    assert(emit.count == 0);
    assert(update.dt == 0.0f);
}
