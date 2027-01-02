#pragma once
#include <cstddef>
#include <vector>
#include "RigidBody.h"
#include "Collision.h"
#include "physics/FrictionVolume.h"
#include "physics/GravityField.h"
#include <memory>
#include <utility>

class PhysicsEngine {
public:
    Vec3 gravity = Vec3(0.0, -9.81, 0.0);

    void setFrictionVolumes(std::vector<rpge::physics::FrictionVolume> volumes) { frictionVolumes_ = std::move(volumes); }
    const std::vector<rpge::physics::FrictionVolume>& frictionVolumes() const noexcept { return frictionVolumes_; }
    void setGravityField(
        std::shared_ptr<const rpge::physics::GravityFieldMesh> mesh,
        std::shared_ptr<const rpge::physics::GravityFieldResult> field) noexcept {
        gravityFieldMesh_ = std::move(mesh);
        gravityField_ = std::move(field);
    }
    void clearGravityField() noexcept {
        gravityField_.reset();
        gravityFieldMesh_.reset();
    }
    // Multiplies the physical FEM acceleration (default 1 = SI units).
    double gravityFieldScale = 1.0;
    bool gravityFieldReplacesUniform = true;


    // Integrate velocities/positions and resolve collisions
    void step(std::vector<RigidBody*>& bodies, double dt);
    std::size_t lastBroadPhaseCandidateCount() const {
        return lastBroadPhaseCandidateCount_;
    }

private:
    std::size_t lastBroadPhaseCandidateCount_ = 0;
    std::vector<rpge::physics::FrictionVolume> frictionVolumes_;
    std::shared_ptr<const rpge::physics::GravityFieldMesh> gravityFieldMesh_;
    std::shared_ptr<const rpge::physics::GravityFieldResult> gravityField_;

};
