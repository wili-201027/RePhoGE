#pragma once
#include <cstddef>
#include <vector>
#include "RigidBody.h"
#include "Collision.h"

class PhysicsEngine {
public:
    Vec3 gravity = Vec3(0.0, -9.81, 0.0);

    // Integrate velocities/positions and resolve collisions
    void step(std::vector<RigidBody*>& bodies, double dt);
    std::size_t lastBroadPhaseCandidateCount() const {
        return lastBroadPhaseCandidateCount_;
    }

private:
    std::size_t lastBroadPhaseCandidateCount_ = 0;
};
