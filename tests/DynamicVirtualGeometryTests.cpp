#include "render/DynamicVirtualGeometry.h"
#include "render/RenderSnapshot.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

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
