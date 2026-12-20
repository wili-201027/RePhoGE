#include "physics/SpatialCollisionWorld.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>

using namespace rpge::physics;
int main(){
    SpatialCollisionWorld grid;
    std::vector<ColliderHandle> handles;
    for(int i=0;i<200;++i)handles.push_back(grid.addAABB(Vec3(i*10.0,0,0),Vec3(1,1,1)));
    const auto near=grid.addOBB(Vec3(0,0,-5),Vec3(2,1,0.5),
        Quat::fromAxisAngle(Vec3(0,1,0),0.4));
    assert(grid.cellCount()>0);
    RaycastHit hit;
    assert(grid.raycast({Vec3(1.1,0,0),Vec3(0,0,-1),10},hit));
    assert(hit.collider==near);
    assert(grid.overlapSphere(Vec3(0,0,-5),0.2).size()==1);
    assert(grid.overlapAABB(Vec3(100,0,0),Vec3(1.1,1.1,1.1)).size()==1);
    Collider changed;changed.kind=ColliderKind::Sphere;changed.center=Vec3(1,0,0);changed.radius=0.5;
    assert(grid.update(handles[0],changed));
    assert(grid.overlapSphere(Vec3(1,0,0),0.1).size()==1);
    assert(grid.remove(handles[0]));
    assert(!grid.valid(handles[0]));
    assert(grid.overlapSphere(Vec3(1,0,0),0.1).empty());
}