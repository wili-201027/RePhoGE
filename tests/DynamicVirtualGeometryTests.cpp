#include "render/DynamicVirtualGeometry.h"
#include "render/RenderSnapshot.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <unordered_map>

int main(){
    rpge::render::DynamicVirtualGeometry cache;
    rpge::render::DynamicMeshSource source;
    source.stableId=44;source.geometryRevision=1;
    auto geometry=std::make_shared<rpge::render::RenderGeometrySnapshot>();
    geometry->revision=1;
    geometry->vertices={Vec3(-1,0,-1),Vec3(1,0,-1),Vec3(1,0,1),Vec3(-1,0,1)};
    geometry->indices={0,1,2,0,2,3};
    source.geometry=geometry;
    assert(cache.buildOrUpdate(source));
    assert(!cache.buildOrUpdate(source));
    assert(cache.stats().rebuiltMeshes==1);
    vgeo::View view;view.cameraPosition={0,0,-4};view.useFrustum=false;
    view.pixelErrorThreshold=1.0f;
    auto impostor=std::make_shared<rpge::render::RenderGeometrySnapshot>(*geometry);
    rpge::render::DynamicMeshSource stale=source;
    stale.geometry=impostor;
    rpge::render::DynamicMeshSelection staleSelection;
    assert(!cache.select(stale,view,0,staleSelection));
    assert(cache.buildOrUpdate(stale));
    assert(cache.stats().rebuiltMeshes==2);
    assert(cache.select(stale,view,0,staleSelection));
    assert(cache.buildOrUpdate(source));
    assert(cache.stats().rebuiltMeshes==3);
    rpge::render::DynamicMeshSelection selection;
    assert(cache.select(source,view,0,selection));
    assert(selection.sourceIndices.size()>=3);
    assert(selection.selectionRevision!=0);
    assert(cache.stats().selectedTriangles==selection.stats.triangles);

    // LOD selection is invariant under a uniform object transform when the
    // world camera is transformed by the same rotation, translation and scale.
    rpge::render::DynamicMeshSource transformedSource=source;
    transformedSource.stableId=45;
    transformedSource.position=Vec3(10.0,3.0,-4.0);
    transformedSource.scale=Vec3(2.0,2.0,2.0);
    transformedSource.orientation=Quat::fromAxisAngle(
        Vec3(0.0,1.0,0.0),0.7);
    assert(cache.buildOrUpdate(transformedSource));
    // Same immutable source and build options reuse the CPU hierarchy.
    assert(cache.stats().rebuiltMeshes==3);
    vgeo::View transformedWorldView=view;
    const Vec3 localEye(
        view.cameraPosition.x,view.cameraPosition.y,view.cameraPosition.z);
    const Vec3 worldEyeOffset=transformedSource.orientation.rotate(
        Vec3(localEye.x*2.0,localEye.y*2.0,localEye.z*2.0));
    transformedWorldView.cameraPosition={
        static_cast<float>(transformedSource.position.x+worldEyeOffset.x),
        static_cast<float>(transformedSource.position.y+worldEyeOffset.y),
        static_cast<float>(transformedSource.position.z+worldEyeOffset.z)};
    rpge::render::DynamicMeshSelection localSelection;
    rpge::render::DynamicMeshSelection transformedSelection;
    assert(cache.select(source,view,0,localSelection));
    assert(cache.select(
        transformedSource,transformedWorldView,0,transformedSelection));
    assert(localSelection.sourceIndices==transformedSelection.sourceIndices);
    assert(localSelection.stats.triangles==transformedSelection.stats.triangles);
    assert(cache.erase(transformedSource.stableId));

    // Frustum planes must also be transformed into object-local space. The
    // local and world frusta below describe the same transformed box volume.
    vgeo::View localFrustumView=view;
    localFrustumView.useFrustum=true;
    localFrustumView.frustum={{
        {{ 1.0f, 0.0f, 0.0f, 2.5f}},
        {{-1.0f, 0.0f, 0.0f, 2.5f}},
        {{ 0.0f, 1.0f, 0.0f, 2.5f}},
        {{ 0.0f,-1.0f, 0.0f, 2.5f}},
        {{ 0.0f, 0.0f, 1.0f, 2.0f}},
        {{ 0.0f, 0.0f,-1.0f, 3.0f}}
    }};
    rpge::render::DynamicMeshSource frustumSource=source;
    frustumSource.position=Vec3(5.0,3.0,-4.0);
    frustumSource.scale=Vec3(2.0,2.0,2.0);
    frustumSource.orientation=Quat::fromAxisAngle(
        Vec3(0.0,1.0,0.0),0.7);
    vgeo::View worldFrustumView=localFrustumView;
    worldFrustumView.frustum={};
    for(std::size_t planeIndex=0;
        planeIndex<localFrustumView.frustum.size();++planeIndex) {
        const auto& localPlane=localFrustumView.frustum[planeIndex];
        const Vec3 localNormal(
            localPlane[0],localPlane[1],localPlane[2]);
        const Vec3 worldNormal=frustumSource.orientation.rotate(localNormal);
        const double worldD=2.0*localPlane[3]-
            worldNormal.x*frustumSource.position.x-
            worldNormal.y*frustumSource.position.y-
            worldNormal.z*frustumSource.position.z;
        worldFrustumView.frustum[planeIndex]={
            static_cast<float>(worldNormal.x),
            static_cast<float>(worldNormal.y),
            static_cast<float>(worldNormal.z),
            static_cast<float>(worldD)};
    }
    const Vec3 localCamera(
        view.cameraPosition.x,view.cameraPosition.y,view.cameraPosition.z);
    const Vec3 cameraOffset=frustumSource.orientation.rotate(
        Vec3(localCamera.x*2.0,localCamera.y*2.0,localCamera.z*2.0));
    worldFrustumView.cameraPosition={
        static_cast<float>(frustumSource.position.x+cameraOffset.x),
        static_cast<float>(frustumSource.position.y+cameraOffset.y),
        static_cast<float>(frustumSource.position.z+cameraOffset.z)};
    rpge::render::DynamicMeshSelection localFrustumSelection;
    rpge::render::DynamicMeshSelection worldFrustumSelection;
    assert(cache.select(source,localFrustumView,0,localFrustumSelection));
    assert(cache.select(
        frustumSource,worldFrustumView,0,worldFrustumSelection));
    assert(localFrustumSelection.sourceIndices==
           worldFrustumSelection.sourceIndices);
    assert(localFrustumSelection.stats.triangles==
           worldFrustumSelection.stats.triangles);

    // Non-uniform scale uses max/min as a conservative projected-error
    // multiplier and minScale for near-plane conversion.
    rpge::render::DynamicMeshSource nonUniformSource=source;
    nonUniformSource.position=Vec3(3.0,-2.0,5.0);
    nonUniformSource.scale=Vec3(0.5,2.0,1.0);
    vgeo::View nonUniformWorldView=localFrustumView;
    nonUniformWorldView.focalPixels=view.focalPixels*4.0f;
    nonUniformWorldView.nearPlane=view.nearPlane/0.5f;
    nonUniformWorldView.cameraPosition={
        static_cast<float>(nonUniformSource.position.x+
            nonUniformSource.scale.x*view.cameraPosition.x),
        static_cast<float>(nonUniformSource.position.y+
            nonUniformSource.scale.y*view.cameraPosition.y),
        static_cast<float>(nonUniformSource.position.z+
            nonUniformSource.scale.z*view.cameraPosition.z)};
    nonUniformWorldView.frustum={};
    for(std::size_t planeIndex=0;
        planeIndex<localFrustumView.frustum.size();++planeIndex) {
        const auto& localPlane=localFrustumView.frustum[planeIndex];
        const double nx=localPlane[0]/nonUniformSource.scale.x;
        const double ny=localPlane[1]/nonUniformSource.scale.y;
        const double nz=localPlane[2]/nonUniformSource.scale.z;
        const double d=localPlane[3]-
            localPlane[0]*nonUniformSource.position.x/nonUniformSource.scale.x-
            localPlane[1]*nonUniformSource.position.y/nonUniformSource.scale.y-
            localPlane[2]*nonUniformSource.position.z/nonUniformSource.scale.z;
        const double norm=std::sqrt(nx*nx+ny*ny+nz*nz);
        nonUniformWorldView.frustum[planeIndex]={
            static_cast<float>(nx/norm),static_cast<float>(ny/norm),
            static_cast<float>(nz/norm),static_cast<float>(d/norm)};
    }
    rpge::render::DynamicMeshSelection localNonUniformSelection;
    rpge::render::DynamicMeshSelection worldNonUniformSelection;
    assert(cache.select(source,localFrustumView,0,localNonUniformSelection));
    assert(cache.select(
        nonUniformSource,nonUniformWorldView,0,worldNonUniformSelection));
    assert(localNonUniformSelection.sourceIndices==
           worldNonUniformSelection.sourceIndices);
    assert(localNonUniformSelection.stats.triangles==
           worldNonUniformSelection.stats.triangles);

    // The GPU path consumes compact local positions and triangle indices.
    // Every emitted index must address the compact array, and each unique
    // source index must appear exactly once in first-use order.
    // Refresh the source selection after the frustum-equivalence cases
    // above, then exercise the GPU path which requests cluster IDs only.
    assert(cache.select(source,view,0,selection,false));
    assert(selection.sourceIndices.empty());
    assert(!selection.selectedClusters.empty());
    std::vector<Vec3> localPositions;
    std::vector<std::uint32_t> localIndices;
    assert(cache.extractSelectedLocalGeometry(
        source,selection,localPositions,localIndices));
    assert(localIndices.size()==
           static_cast<std::size_t>(selection.stats.triangles)*3u);
    assert(!localPositions.empty());
    assert(localPositions.size()<=localIndices.size());

    // Compare the GPU cluster-only selection against the CPU expansion of
    // the same selected clusters.
    rpge::render::DynamicMeshSelection expandedSelection;
    assert(cache.select(source,view,0,expandedSelection,true));
    assert(expandedSelection.selectedClusters==selection.selectedClusters);
    assert(expandedSelection.sourceIndices.size()==localIndices.size());

    std::unordered_map<std::uint32_t,std::uint32_t> compactRemap;
    std::uint32_t nextCompact=0;
    for(std::size_t n=0;n<expandedSelection.sourceIndices.size();++n) {
        const std::uint32_t sourceIndex=expandedSelection.sourceIndices[n];
        auto inserted=compactRemap.emplace(sourceIndex,nextCompact);
        if(inserted.second) ++nextCompact;
        assert(localIndices[n]==inserted.first->second);
        assert(localIndices[n]<localPositions.size());
        const Vec3& sourceVertex=geometry->vertices[sourceIndex];
        const Vec3& compactVertex=localPositions[localIndices[n]];
        assert(compactVertex.x==sourceVertex.x);
        assert(compactVertex.y==sourceVertex.y);
        assert(compactVertex.z==sourceVertex.z);
    }
    assert(localPositions.size()==compactRemap.size());

    const auto oldSelectionRevision=selection.selectionRevision;
    vgeo::View changedView=view;
    changedView.cameraPosition={0,0,-8};
    assert(cache.select(source,changedView,0,selection));
    if(selection.selectionRevision!=oldSelectionRevision) {
        std::vector<Vec3> stalePositions;
        std::vector<std::uint32_t> staleIndices;
        rpge::render::DynamicMeshSelection stale=selection;
        stale.selectionRevision=oldSelectionRevision;
        assert(!cache.extractSelectedLocalGeometry(
            source,stale,stalePositions,staleIndices));
    }

    std::vector<Vec3> positions;std::vector<std::uint32_t> indices;
    assert(cache.expandWorld(source,selection,positions,indices));
    assert(positions.size()==4&&indices.size()==selection.sourceIndices.size());
    source.position=Vec3(10,0,0);
    assert(cache.select(source,view,0,selection));
    positions.clear();indices.clear();
    assert(cache.expandWorld(source,selection,positions,indices));
    const Vec3 movedFirst=positions.front();
    positions.clear();indices.clear();
    assert(cache.expandWorld(source,selection,positions,indices));
    assert(positions.front().x==movedFirst.x && positions.front().y==movedFirst.y &&
           positions.front().z==movedFirst.z);
    source.position=Vec3(11,0,0);
    positions.clear();indices.clear();
    assert(cache.expandWorld(source,selection,positions,indices));
    assert(positions.front().x==movedFirst.x+1.0);
    auto revised=std::make_shared<rpge::render::RenderGeometrySnapshot>();
    revised->revision=2;
    revised->vertices={Vec3(-1,0,-1),Vec3(1,0,-1),Vec3(1,0,1),Vec3(-1,0,1),Vec3(0,1,0)};
    revised->indices={0,1,4,1,2,4,2,3,4,3,0,4};
    source.geometryRevision=2;source.geometry=revised;
    assert(cache.buildOrUpdate(source));
    assert(cache.stats().rebuiltMeshes==4);
    assert(cache.size()==1);
    assert(cache.erase(source.stableId));
}
