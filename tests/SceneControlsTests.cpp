#include "scenes/Scene.h"

#include <cassert>
#include <cstring>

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

    scene.onScroll(0.5);
    assert(scene.debugView() == RenderDebugView::Lit);
    scene.onScroll(0.5);
    assert(scene.debugView() == RenderDebugView::TffIndirect);
    scene.onScroll(1.0);
    assert(scene.debugView() == RenderDebugView::SelDirect);
    scene.onScroll(-1.0);
    assert(scene.debugView() == RenderDebugView::TffIndirect);

    scene.onScroll(5.0);
    assert(scene.debugView() == RenderDebugView::Albedo);
    scene.onScroll(1.0);
    assert(scene.debugView() == RenderDebugView::Lit);
    scene.onScroll(4.0);
    assert(scene.debugView() == RenderDebugView::Depth);
    assert(std::strcmp(scene.debugViewName(), "DISTANCE LOG") == 0);

    scene.setCameraMouseLookEnabled(false);
    const double yawBeforeMouseMotion = scene.cameraYaw();
    scene.onMouseMove(0.0, 0.0);
    scene.onMouseMove(100.0, 50.0);
    scene.onScroll(1.0);
    scene.update(1.0 / 60.0);
    assert(scene.cameraYaw() == yawBeforeMouseMotion);
    assert(scene.debugView() == RenderDebugView::Depth);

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
