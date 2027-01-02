#pragma once
#include <cstddef>
#include <vector>
#include "RigidBody.h"
#include "Collision.h"
#include "physics/FrictionVolume.h"
#include <utility>

class PhysicsEngine {
public:
    Vec3 gravity = Vec3(0.0, -9.81, 0.0);

    void setFrictionVolumes(std::vector<rpge::physics::FrictionVolume> volumes) { frictionVolumes_ = std::move(volumes); }
    const std::vector<rpge::physics::FrictionVolume>& frictionVolumes() const noexcept { return frictionVolumes_; }

    // Integrate velocities/positions and resolve collisions
    void step(std::vector<RigidBody*>& bodies, double dt);
    std::size_t lastBroadPhaseCandidateCount() const {
        return lastBroadPhaseCandidateCount_;
    }

private:
    std::size_t lastBroadPhaseCandidateCount_ = 0;
    std::vector<rpge::physics::FrictionVolume> frictionVolumes_;
};
