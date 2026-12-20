#include "physics/CollisionQueries.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>

using namespace rpge::physics;
int main() {
    CollisionWorld world;
    const auto wall=world.addAABB(Vec3(0,0,-3),Vec3(2,2,0.25));
    const auto rotated=world.addOBB(Vec3(4,0,0),Vec3(1,1,0.25),
                                    Quat::fromAxisAngle(Vec3(0,1,0),0.78539816339));
    world.addSphere(Vec3(-3,0,0),0.75);
    assert(world.valid(wall)&&world.valid(rotated));

    RaycastHit hit;
    assert(world.raycast({Vec3(0,0,0),Vec3(0,0,-1),10},hit));
    assert(hit.collider==wall);
    assert(std::abs(hit.distance-2.75)<1e-6);
    assert(world.overlapSphere(Vec3(0,0,-2.8),0.2).size()==1);
    assert(world.overlapAABB(Vec3(4,0,0),Vec3(0.1,0.1,0.1)).size()==1);

    CharacterController controller;
    auto moved=controller.move(world,Vec3(0,0,0),Vec3(0,0,-4));
    assert(moved.collided);
    assert(moved.position.z>-3.0);

    assert(world.remove(wall));
    assert(!world.valid(wall));
    assert(world.overlapSphere(Vec3(0,0,-3),0.2).empty());
}
