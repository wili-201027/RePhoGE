#include "render/DynamicVirtualGeometry.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main(){
    rpge::render::DynamicVirtualGeometry cache;
    rpge::render::DynamicMeshSource source;
    source.stableId=44;source.geometryRevision=1;
    source.vertices={{-1,0,-1},{1,0,-1},{1,0,1},{-1,0,1}};
    source.indices={0,1,2,0,2,3};
    assert(cache.buildOrUpdate(source));
    assert(!cache.buildOrUpdate(source));
    vgeo::View view;view.cameraPosition={0,0,-4};view.useFrustum=false;
    view.pixelErrorThreshold=1.0f;
    rpge::render::DynamicMeshSelection selection;
    assert(cache.select(source,view,0,selection));
    assert(selection.sourceIndices.size()>=3);
    std::vector<Vec3> positions;std::vector<std::uint32_t> indices;
    assert(cache.expandWorld(source,selection,positions,indices));
    assert(positions.size()==4&&indices.size()==selection.sourceIndices.size());
    source.position=Vec3(10,0,0);
    assert(cache.select(source,view,0,selection));
    assert(cache.expandWorld(source,selection,positions,indices));
    source.geometryRevision=2;source.vertices.push_back({0,1,0});source.indices={0,1,4,1,2,4,2,3,4,3,0,4};
    assert(cache.buildOrUpdate(source));
    assert(cache.size()==1);
    assert(cache.erase(source.stableId));
}
