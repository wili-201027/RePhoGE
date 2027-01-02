#include "render/RenderSnapshot.h"
#include "scenes/Scene.h"

#include <atomic>
#include <cassert>
#include <cmath>
#include <memory>
#include <thread>
#include <filesystem>
#include <stdexcept>

using namespace rpge::render;

static std::shared_ptr<const RenderSnapshot> makeFrame(std::uint64_t id) {
    auto frame = std::make_shared<RenderSnapshot>();
    frame->frameId = id;
    return frame;
}

int main() {
    RenderSnapshotQueue queue(2);
    assert(queue.capacity() == 2);
    assert(!queue.publish({}));

    auto invalid = std::make_shared<RenderSnapshot>();
    assert(!queue.publish(invalid));

    auto first = makeFrame(1);
    auto second = makeFrame(2);
    auto third = makeFrame(3);
    assert(queue.publish(first));
    assert(queue.publish(second));
    assert(!queue.publish(third));
    assert(queue.size() == 2);

    auto acquired = queue.acquire();
    assert(acquired && acquired->frameId == 1);
    assert(queue.publish(third));
    assert(queue.size() == 2);

    assert(!queue.publish(makeFrame(2)));
    assert(queue.acquire()->frameId == 2);
    assert(queue.acquire()->frameId == 3);
    assert(!queue.acquire());
    assert(first->frameId == 1);

    RenderSnapshot withInstance;
    withInstance.frameId = 4;
    RenderInstanceSnapshot instance;
    instance.object = {7, 2};
    instance.mesh = {3, 5};
    withInstance.instances.push_back(instance);
    assert(withInstance.valid());
    withInstance.instances[0].mesh = {};
    assert(!withInstance.valid());

    // Snapshot values own their arrays and vectors; copying never aliases Scene data.
    RenderSnapshot source = *makeFrame(30);
    source.cameraPosition = {1.0, 2.0, 3.0};
    source.movingObjects.push_back({42, {4.0, 5.0, 6.0}});
    RenderSnapshot copied = source;
    source.cameraPosition[0] = 99.0;
    source.movingObjects[0].position[0] = 99.0;
    assert(copied.cameraPosition[0] == 1.0);
    assert(copied.movingObjects[0].position[0] == 4.0);

    RenderSnapshot dynamicSource = *makeFrame(31);
    RenderPropSnapshot prop;
    prop.stableId = 123;
    auto geometry = std::make_shared<RenderGeometrySnapshot>();
    geometry->vertices.push_back(Vec3(1.0, 2.0, 3.0));
    geometry->indices = {0, 0, 0};
    geometry->revision = 7;
    prop.geometry = geometry;
    prop.geometryRevision = 7;
    prop.center = Vec3(4.0, 5.0, 6.0);
    prop.material = "Materials/Test.rephoge.mat";
    dynamicSource.props.push_back(prop);
    RenderSnapshot dynamicCopy = dynamicSource;
    dynamicSource.props[0].material = "mutated";
    assert(dynamicCopy.props[0].meshVertices()[0].x == 1.0);
    assert(dynamicCopy.props[0].material == "Materials/Test.rephoge.mat");
    // Immutable mesh payloads are intentionally shared between snapshots.
    assert(dynamicCopy.props[0].geometry == dynamicSource.props[0].geometry);

    Scene geometryScene;
    geometryScene.mutableMovingProps().clear();
    MovingTestProp geometryProp;
    geometryProp.stableId = 9001;
    geometryProp.primitive = DynamicPrimitive::Mesh;
    geometryProp.meshVertices = {Vec3(0,0,0), Vec3(1,0,0), Vec3(0,1,0)};
    geometryProp.meshIndices = {0,1,2};
    geometryProp.geometryRevision = 1;
    MovingTestProp& retainedGeometryProp =
        geometryScene.spawnMovingProp(std::move(geometryProp));
    const auto firstGeometryFrame = geometryScene.buildRenderSnapshot(100);
    const auto secondGeometryFrame = geometryScene.buildRenderSnapshot(101);
    assert(firstGeometryFrame.props.size() == 1);
    assert(firstGeometryFrame.props[0].geometry);
    assert(firstGeometryFrame.props[0].geometry == secondGeometryFrame.props[0].geometry);
    assert(firstGeometryFrame.props[0].geometry->revision == 1);

    // A caller may retain the legacy mutable reference. In-place mesh edits
    // must publish a new immutable geometry lease and preserve old snapshots.
    retainedGeometryProp.meshVertices[0].x = 0.25;
    const auto changedGeometryFrame = geometryScene.buildRenderSnapshot(102);
    assert(changedGeometryFrame.props[0].geometry);
    assert(changedGeometryFrame.props[0].geometry != firstGeometryFrame.props[0].geometry);
    assert(changedGeometryFrame.props[0].geometryRevision == 2);
    assert(changedGeometryFrame.props[0].instanceRevision >
           firstGeometryFrame.props[0].instanceRevision);
    assert(changedGeometryFrame.props[0].geometry->vertices[0].x == 0.25);
    assert(firstGeometryFrame.props[0].geometry->vertices[0].x == 0.0);
    const auto stableGeometryFrame = geometryScene.buildRenderSnapshot(103);
    assert(stableGeometryFrame.props[0].geometry ==
           changedGeometryFrame.props[0].geometry);
    assert(stableGeometryFrame.props[0].geometryRevision == 2);

    // Revisions also detect edits made through a mutable reference retained
    // after mutableMovingProps() returned it; publishing an unchanged state
    // does not spuriously bump the revision.
    Scene mutableScene;
    mutableScene.mutableMovingProps().clear();
    MovingTestProp mutableProp;
    mutableProp.stableId = 9002;
    MovingTestProp& retainedProp = mutableScene.spawnMovingProp(
        std::move(mutableProp));
    const auto mutableFrame0 = mutableScene.buildRenderSnapshot(110);
    const std::uint64_t initialRevision =
        mutableFrame0.props[0].instanceRevision;
    const auto mutableFrame1 = mutableScene.buildRenderSnapshot(111);
    assert(mutableFrame1.props[0].instanceRevision == initialRevision);

    retainedProp.color[0] = 0.25f;
    const auto mutableFrame2 = mutableScene.buildRenderSnapshot(112);
    assert(mutableFrame2.props[0].instanceRevision > initialRevision);
    const std::uint64_t colorRevision =
        mutableFrame2.props[0].instanceRevision;

    retainedProp.surfaceMaterial.roughness = 0.31f;
    retainedProp.room = 3;
    const auto mutableFrame3 = mutableScene.buildRenderSnapshot(113);
    assert(mutableFrame3.props[0].instanceRevision > colorRevision);
    assert(mutableFrame3.props[0].room == 3);
    assert(mutableFrame3.props[0].surfaceMaterial.roughness == 0.31f);
    const auto mutableFrame4 = mutableScene.buildRenderSnapshot(114);
    assert(mutableFrame4.props[0].instanceRevision ==
           mutableFrame3.props[0].instanceRevision);

    // Versioned props do not expose mutable references, so stable snapshots
    // reuse the same revisions without scanning the full mesh payload.
    Scene versionedScene;
    versionedScene.mutableMovingProps().clear();
    MovingTestProp versionedProp;
    versionedProp.primitive = DynamicPrimitive::Mesh;
    const std::uint64_t versionedId =
        versionedScene.addMovingProp(std::move(versionedProp));
    assert(versionedId != 0);

    MovingTestProp duplicateVersioned;
    duplicateVersioned.stableId = versionedId;
    assert(versionedScene.addMovingProp(std::move(duplicateVersioned)) == 0);

    MovingTestProp duplicateLegacy;
    duplicateLegacy.stableId = versionedId;
    MovingTestProp& remappedLegacy =
        versionedScene.spawnMovingProp(std::move(duplicateLegacy));
    assert(remappedLegacy.stableId != versionedId);
    assert(remappedLegacy.stableId != 0);

    const auto versionedFrame0 = versionedScene.buildRenderSnapshot(120);
    const auto versionedFrame1 = versionedScene.buildRenderSnapshot(121);
    const auto findPropByStableId = [](const RenderSnapshot& frame,
                                       std::uint64_t stableId)
        -> const RenderPropSnapshot& {
        for (const RenderPropSnapshot& prop : frame.props) {
            if (prop.stableId == stableId) return prop;
        }
        throw std::logic_error("Expected stable ID is missing from render snapshot");
    };
    // The rejected versioned duplicate is not inserted, while the legacy
    // API remaps its duplicate ID and therefore contributes a second prop.
    assert(versionedFrame0.props.size() == 2);
    assert(versionedFrame1.props.size() == 2);
    assert(findPropByStableId(versionedFrame0, remappedLegacy.stableId).stableId ==
           remappedLegacy.stableId);
    assert(findPropByStableId(versionedFrame1, versionedId).instanceRevision ==
           findPropByStableId(versionedFrame0, versionedId).instanceRevision);

    const std::uint64_t initialVersionedRevision =
        findPropByStableId(versionedFrame1, versionedId).instanceRevision;
    assert(versionedScene.setMovingPropTransform(
        versionedId, Vec3(1.0,2.0,3.0), Vec3(2.0,2.0,2.0),
        Quat::fromAxisAngle(Vec3(0,1,0),0.25)));
    const auto versionedTransformFrame =
        versionedScene.buildRenderSnapshot(122);
    assert(findPropByStableId(versionedTransformFrame, versionedId).instanceRevision ==
           initialVersionedRevision + 1);
    assert(versionedScene.setMovingPropTransform(
        versionedId, Vec3(1.0,2.0,3.0), Vec3(2.0,2.0,2.0),
        Quat::fromAxisAngle(Vec3(0,1,0),0.25)));
    const auto versionedTransformStable =
        versionedScene.buildRenderSnapshot(123);
    assert(findPropByStableId(versionedTransformStable, versionedId).instanceRevision ==
           findPropByStableId(versionedTransformFrame, versionedId).instanceRevision);

    SurfaceMaterial versionedMaterial;
    versionedMaterial.roughness = 0.42f;
    const std::array<float,3> versionedColor{0.2f,0.4f,0.6f};
    assert(versionedScene.setMovingPropAppearance(
        versionedId,versionedColor,versionedMaterial,"Materials/Versioned.mat"));
    const auto versionedAppearanceFrame =
        versionedScene.buildRenderSnapshot(124);
    assert(findPropByStableId(versionedAppearanceFrame, versionedId).instanceRevision ==
           findPropByStableId(versionedTransformStable, versionedId).instanceRevision + 1);
    assert(findPropByStableId(versionedAppearanceFrame, versionedId).color[1] == 0.4f);
    assert(findPropByStableId(versionedAppearanceFrame, versionedId).surfaceMaterial.roughness == 0.42f);
    const auto versionedAppearanceStable =
        versionedScene.buildRenderSnapshot(125);
    assert(findPropByStableId(versionedAppearanceStable, versionedId).instanceRevision ==
           findPropByStableId(versionedAppearanceFrame, versionedId).instanceRevision);

    assert(versionedScene.setMovingPropRoom(versionedId,4));
    const auto versionedRoomFrame=versionedScene.buildRenderSnapshot(126);
    assert(findPropByStableId(versionedRoomFrame, versionedId).room==4);
    assert(findPropByStableId(versionedRoomFrame, versionedId).instanceRevision ==
           findPropByStableId(versionedAppearanceStable, versionedId).instanceRevision + 1);
    assert(versionedScene.setMovingPropRoom(versionedId,4));
    const auto versionedRoomStable=versionedScene.buildRenderSnapshot(127);
    assert(findPropByStableId(versionedRoomStable, versionedId).instanceRevision ==
           findPropByStableId(versionedRoomFrame, versionedId).instanceRevision);

    const std::vector<Vec3> versionedVertices{
        Vec3(0,0,0),Vec3(1,0,0),Vec3(0,1,0)};
    const std::vector<std::uint32_t> versionedIndices{0,1,2};
    assert(versionedScene.setMovingPropGeometry(
        versionedId,versionedVertices,versionedIndices));
    const auto versionedGeometryFrame=versionedScene.buildRenderSnapshot(128);
    assert(findPropByStableId(versionedGeometryFrame, versionedId).geometry);
    assert(findPropByStableId(versionedGeometryFrame, versionedId).geometryRevision==1);
    assert(findPropByStableId(versionedGeometryFrame, versionedId).instanceRevision ==
           findPropByStableId(versionedRoomStable, versionedId).instanceRevision + 1);
    const auto versionedGeometryStable=versionedScene.buildRenderSnapshot(129);
    assert(findPropByStableId(versionedGeometryStable, versionedId).geometry ==
           findPropByStableId(versionedGeometryFrame, versionedId).geometry);
    assert(findPropByStableId(versionedGeometryStable, versionedId).instanceRevision ==
           findPropByStableId(versionedGeometryFrame, versionedId).instanceRevision);
    assert(!versionedScene.setMovingPropGeometry(
        versionedId,versionedVertices,{0,1,99}));
    assert(versionedScene.addMovingProp(MovingTestProp{}) != 0);
    assert(!versionedScene.setMovingPropTransform(
        999999,Vec3(),Vec3(1,1,1),Quat::identity()));

    // Engine-driven animation increments the transform revision once per
    // simulation change, and snapshot publication must not increment it again.
    Scene animatedVersionedScene;
    animatedVersionedScene.mutableMovingProps().clear();
    MovingTestProp animatedProp;
    animatedProp.baseCenter = animatedProp.center = Vec3(0.0,0.0,0.0);
    animatedProp.motionAxis = Vec3(1.0,0.0,0.0);
    animatedProp.motionAmplitude = 1.0;
    animatedProp.motionFrequency = 1.0;
    const std::uint64_t animatedId =
        animatedVersionedScene.addMovingProp(std::move(animatedProp));
    assert(animatedId != 0);
    const auto animatedInitial =
        animatedVersionedScene.buildRenderSnapshot(130);
    animatedVersionedScene.update(0.25);
    const auto animatedFirst =
        animatedVersionedScene.buildRenderSnapshot(131);
    assert(animatedFirst.props[0].center.x > animatedInitial.props[0].center.x);
    assert(animatedFirst.props[0].instanceRevision ==
           animatedInitial.props[0].instanceRevision + 1);
    const auto animatedStable =
        animatedVersionedScene.buildRenderSnapshot(132);
    assert(animatedStable.props[0].instanceRevision ==
           animatedFirst.props[0].instanceRevision);

    // Updating a versioned transform on an animated object moves the base
    // position but preserves its current sinusoidal offset on the next tick.
    const double currentAnimatedX = animatedStable.props[0].center.x;
    assert(animatedVersionedScene.setMovingPropTransform(
        animatedId, Vec3(5.0,0.0,0.0), Vec3(1.0,1.0,1.0),
        Quat::identity()));
    const auto afterAnimatedSetter =
        animatedVersionedScene.buildRenderSnapshot(133);
    assert(afterAnimatedSetter.props[0].center.x == 5.0);
    animatedVersionedScene.update(0.0);
    const auto afterZeroTick =
        animatedVersionedScene.buildRenderSnapshot(134);
    assert(std::abs(afterZeroTick.props[0].center.x -
                    afterAnimatedSetter.props[0].center.x) < 1e-9);
    assert(currentAnimatedX > 0.0);
    // Snapshot copies share leases, so a resource cannot be evicted until
    // the final in-flight snapshot copy has been released.
    RenderResourceManager snapshotResources(64, 0);
    ResourceHandle snapshotMesh = snapshotResources.registerResource(
        {"snapshot/mesh", ResourceKind::Mesh, 64, 1, false});
    assert(snapshotMesh);
    assert(snapshotResources.commitResident(snapshotMesh, 64, 1).accepted);
    RenderSnapshot leasedFrame;
    leasedFrame.frameId = 32;
    assert(leasedFrame.retainResource(snapshotResources, snapshotMesh));
    assert(leasedFrame.valid());
    {
        RenderSnapshot queuedCopy = leasedFrame;
        assert(queuedCopy.valid());
        assert(!snapshotResources.markEvicted(snapshotMesh));
        assert(!snapshotResources.unregisterResource(snapshotMesh));
    }
    assert(!snapshotResources.markEvicted(snapshotMesh));
    leasedFrame.resourceLeases.clear();
    leasedFrame.retainedResources.clear();
    assert(snapshotResources.markEvicted(snapshotMesh));

    MaterialCache snapshotMaterials;
    MaterialKey snapshotKey;
    snapshotKey.shaderVariant = 1234;
    MaterialHandle snapshotMaterial = snapshotMaterials.intern(snapshotKey, 1);
    RenderSnapshot materialFrame;
    materialFrame.frameId = 33;
    assert(materialFrame.retainMaterial(snapshotMaterials, snapshotMaterial));
    {
        RenderSnapshot materialCopy = materialFrame;
        assert(materialCopy.valid());
        assert(!snapshotMaterials.erase(snapshotMaterial));
        assert(snapshotMaterials.evictUnused(100, 1) == 0);
    }
    materialFrame.materialLeases.clear();
    assert(snapshotMaterials.erase(snapshotMaterial));

    // A waiting consumer wakes when a producer publishes a snapshot.
    RenderSnapshotQueue blockingQueue(2);
    std::atomic<std::uint64_t> consumed{0};
    std::thread consumer([&] {
        auto frame = blockingQueue.waitAcquire();
        if (frame) consumed.store(frame->frameId, std::memory_order_release);
    });
    assert(blockingQueue.publish(makeFrame(10)));
    consumer.join();
    assert(consumed.load(std::memory_order_acquire) == 10);

    // close() wakes idle consumers and prevents new publication.
    RenderSnapshotQueue shutdownQueue(1);
    std::atomic<bool> woke{false};
    std::thread idleConsumer([&] {
        woke.store(!shutdownQueue.waitAcquire(), std::memory_order_release);
    });
    shutdownQueue.close();
    idleConsumer.join();
    assert(woke.load(std::memory_order_acquire));
    assert(shutdownQueue.closed());
    assert(!shutdownQueue.publish(makeFrame(11)));
    assert(!shutdownQueue.waitAcquire());

    // Closing drains already-published work before the consumer exits.
    RenderSnapshotQueue drainQueue(1);
    assert(drainQueue.publish(makeFrame(20)));
    drainQueue.close();
    assert(drainQueue.waitAcquire()->frameId == 20);
    assert(!drainQueue.waitAcquire());

#ifdef REPHOGE_PROJECT_CONTENT_DIR
    // The full FirstPerson engine laboratory must load through the same World parser
    // used by the editor and produce a substantial, renderable snapshot.
    Scene editorPreview(true);
    editorPreview.setPreviewOnly(true);
    const std::filesystem::path firstPersonPath =
        std::filesystem::path(REPHOGE_PROJECT_CONTENT_DIR) /
        "Levels" / "FirstPersonEngineLab.world";
    assert(std::filesystem::exists(firstPersonPath));
    assert(editorPreview.loadEditorWorld(firstPersonPath.string()));
    assert(editorPreview.hasEditorWorld());
    assert(editorPreview.editorObjectCount() >= 180);
    const auto firstPersonFrame =
        editorPreview.buildRenderSnapshot(2000);
    assert(firstPersonFrame.mapId ==
           static_cast<std::uint32_t>(TestMap::EditorWorld));
    assert(firstPersonFrame.props.size() >= 170);
    assert(!firstPersonFrame.activeEnvironment.lights.empty());
    assert(firstPersonFrame.physicsShowcaseRoom == 3);
    assert(editorPreview.labFluidParticleCount() >= 200);
    assert(!firstPersonFrame.physicsShowcaseMesh.empty());

    // Selection must preserve stable IDs and geometry leases for every
    // unaffected object; only the selected item's appearance revision changes.
    const std::string selectedName = "Room0Floor";
    const std::uint64_t selectedId = firstPersonFrame.props[0].stableId;
    const auto findById = [](const RenderSnapshot& frame, std::uint64_t id)
        -> const RenderPropSnapshot* {
        for (const RenderPropSnapshot& prop : frame.props)
            if (prop.stableId == id) return &prop;
        return nullptr;
    };
    assert(selectedId != 0);
    const RenderPropSnapshot* originalSelected =
        findById(firstPersonFrame, selectedId);
    assert(originalSelected);
    std::uint64_t unaffectedId = 0;
    for (const RenderPropSnapshot& prop : firstPersonFrame.props) {
        if (prop.stableId != selectedId) {
            unaffectedId = prop.stableId;
            break;
        }
    }
    assert(unaffectedId != 0);
    const RenderPropSnapshot* originalUnaffected =
        findById(firstPersonFrame, unaffectedId);
    assert(originalUnaffected);
    const std::uint64_t unaffectedRevision =
        originalUnaffected->instanceRevision;
    const auto originalGeometry = originalUnaffected->geometry;

    editorPreview.setEditorSelection(selectedName);
    const auto selectedFrame = editorPreview.buildRenderSnapshot(2001);
    const RenderPropSnapshot* selectedAfter =
        findById(selectedFrame, selectedId);
    const RenderPropSnapshot* unaffectedAfter =
        findById(selectedFrame, unaffectedId);
    assert(selectedAfter && unaffectedAfter);
    assert(selectedAfter->stableId == selectedId);
    assert(selectedAfter->instanceRevision >
           originalSelected->instanceRevision);
    assert(unaffectedAfter->instanceRevision == unaffectedRevision);
    assert(unaffectedAfter->geometry == originalGeometry);

    // Editor preview advances authored motion and physicsx, without running
    // the gameplay physics/chemistry loop.
    std::uint64_t movingPropId = 0;
    Vec3 previewMoverBefore;
    for (const MovingTestProp& prop : editorPreview.movingProps()) {
        if (prop.motionAmplitude > 0.0) {
            movingPropId = prop.stableId;
            previewMoverBefore = prop.center;
            break;
        }
    }
    assert(movingPropId != 0);
    editorPreview.update(1.0 / 30.0);
    const auto animatedFrame = editorPreview.buildRenderSnapshot(2002);
    assert(!animatedFrame.physicsShowcaseMesh.empty());
    assert(editorPreview.chem.species["C"] > 0.0);
    bool movingPropAdvanced = false;
    for (const RenderPropSnapshot& prop : animatedFrame.props) {
        if (prop.stableId != movingPropId) continue;
        movingPropAdvanced =
            prop.center.x != previewMoverBefore.x ||
            prop.center.y != previewMoverBefore.y ||
            prop.center.z != previewMoverBefore.z;
        break;
    }
    assert(movingPropAdvanced);

    // A normal project world must not inherit FirstPerson showcase systems.
    Scene ordinaryPreview(true);
    ordinaryPreview.setPreviewOnly(true);
    const std::filesystem::path ordinaryWorldPath =
        std::filesystem::path(REPHOGE_PROJECT_CONTENT_DIR) /
        "Levels" / "ThirdPersonMap.world";
    assert(std::filesystem::exists(ordinaryWorldPath));
    assert(ordinaryPreview.loadEditorWorld(ordinaryWorldPath.string()));
    const auto ordinaryFrame0 =
        ordinaryPreview.buildRenderSnapshot(2100);
    assert(ordinaryFrame0.mapId ==
           static_cast<std::uint32_t>(TestMap::EditorWorld));
    assert(ordinaryFrame0.physicsShowcaseRoom == -1);
    assert(ordinaryPreview.labFluidParticleCount() == 0);
    assert(ordinaryFrame0.physicsShowcaseMesh.empty());
    assert(ordinaryFrame0.skinningVertices.empty());
    assert(std::string(ordinaryPreview.zoneName()) == "EDITOR SCENE");
    ordinaryPreview.update(1.0 / 30.0);
    const auto ordinaryFrame1 =
        ordinaryPreview.buildRenderSnapshot(2101);
    assert(ordinaryFrame1.physicsShowcaseRoom == -1);
    assert(ordinaryFrame1.physicsShowcaseMesh.empty());
    assert(ordinaryFrame1.particleEmit.count == 0);

    // Built-in demo maps keep their original names and behavior.
    Scene demoScene;
    assert(std::string(demoScene.zoneName()) == "PORTAL A");
#endif
    return 0;
}
