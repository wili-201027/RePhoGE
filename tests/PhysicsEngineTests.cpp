#include "physics/PhysicsEngine.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <vector>

int main() {
    PhysicsEngine physics;
    physics.gravity = Vec3();

    std::vector<RigidBody> separatedBodies(400);
    std::vector<RigidBody*> separatedPointers;
    separatedPointers.reserve(separatedBodies.size());
    for (std::size_t i = 0; i < separatedBodies.size(); ++i) {
        separatedBodies[i].pos.x = static_cast<double>(i) * 4.0;
        separatedPointers.push_back(&separatedBodies[i]);
    }
    physics.step(separatedPointers, 0.0);
    assert(physics.lastBroadPhaseCandidateCount() == 0);

    RigidBody first;
    RigidBody second;
    first.radius = 0.5;
    second.radius = 0.5;
    first.pos = Vec3(0.0, 0.0, 0.0);
    second.pos = Vec3(0.75, 0.0, 0.0);
    first.vel = Vec3(1.0, 0.0, 0.0);
    second.vel = Vec3(-1.0, 0.0, 0.0);
    std::vector<RigidBody*> collidingBodies = {&first, &second};

    physics.step(collidingBodies, 0.0);
    assert(physics.lastBroadPhaseCandidateCount() == 1);
    assert(first.vel.x < 0.0);
    assert(second.vel.x > 0.0);
    assert(second.pos.x - first.pos.x > 0.75);
}
