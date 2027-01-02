#include "PhysicsEngine.h"
#include "physics/GravityField.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
bool finiteVec3(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

struct SweepEntry {
    std::size_t bodyIndex;
    double minX;
    double maxX;
    double radius;
};
} // namespace

void PhysicsEngine::step(std::vector<RigidBody*>& bodies, double dt) {
    lastBroadPhaseCandidateCount_ = 0;
    if (!std::isfinite(dt) || dt < 0.0) return;

    const Vec3 safeGravity(
        std::isfinite(gravity.x) ? gravity.x : 0.0,
        std::isfinite(gravity.y) ? gravity.y : 0.0,
        std::isfinite(gravity.z) ? gravity.z : 0.0);

    // Semi-implicit Euler integration. Static bodies are never integrated;
    // clear their stored velocities even on dt==0 collision-only steps.
    for (RigidBody* body : bodies) {
        if (!body) continue;
        if (!body->isDynamic()) {
            body->vel = Vec3();
            body->angularVelocity = Vec3();
            continue;
        }
        if (dt <= 0.0 || !finiteVec3(body->pos) || !finiteVec3(body->vel) ||
            !finiteVec3(body->angularVelocity)) {
            continue;
        }

        Vec3 acceleration = safeGravity;
        if (gravityFieldMesh_ && gravityField_ && *gravityField_) {
            const Vec3 fieldAcceleration =
                rpge::physics::GravityFieldSolver::sampleAcceleration(
                    *gravityFieldMesh_, *gravityField_, body->pos);
            const double fieldScale =
                std::isfinite(gravityFieldScale) ? gravityFieldScale : 1.0;
            if(gravityFieldReplacesUniform) acceleration=Vec3();
            acceleration.x += fieldAcceleration.x * fieldScale;
            acceleration.y += fieldAcceleration.y * fieldScale;
            acceleration.z += fieldAcceleration.z * fieldScale;
        }
        for (const rpge::physics::FrictionVolume& volume : frictionVolumes_) {
            const double influence = volume.influence(body->pos);
            if (influence <= 0.0) continue;
            const Vec3 relativeVelocity(body->vel.x-volume.airVelocity.x, body->vel.y-volume.airVelocity.y, body->vel.z-volume.airVelocity.z);
            const double speed = std::sqrt(relativeVelocity.x*relativeVelocity.x+relativeVelocity.y*relativeVelocity.y+relativeVelocity.z*relativeVelocity.z);
            const double drag = influence*volume.multiplier(body->pos,relativeVelocity)*(std::max(0.0,volume.linearDrag)+std::max(0.0,volume.quadraticDrag)*speed);
            acceleration.x -= drag*relativeVelocity.x; acceleration.y -= drag*relativeVelocity.y; acceleration.z -= drag*relativeVelocity.z;
        }
        const Vec3 nextVelocity(
            body->vel.x + acceleration.x * dt,
            body->vel.y + acceleration.y * dt,
            body->vel.z + acceleration.z * dt);
        if (!finiteVec3(nextVelocity)) continue;
        body->vel = nextVelocity;
        body->integrate(dt);
    }

    // Sweep-and-prune over only finite, representable bounds. Invalid bodies
    // are ignored rather than poisoning the sort comparator with NaNs.
    std::vector<SweepEntry> sweepOrder;
    sweepOrder.reserve(bodies.size());
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        const RigidBody* body = bodies[i];
        if (!body || !finiteVec3(body->pos) || !finiteVec3(body->vel) ||
            !std::isfinite(body->radius)) {
            continue;
        }
        const double radius = std::abs(body->radius);
        const double minX = body->pos.x - radius;
        const double maxX = body->pos.x + radius;
        if (!std::isfinite(radius) || !std::isfinite(minX) || !std::isfinite(maxX)) {
            continue;
        }
        sweepOrder.push_back({i, minX, maxX, radius});
    }
    std::sort(
        sweepOrder.begin(), sweepOrder.end(),
        [](const SweepEntry& a, const SweepEntry& b) {
            return a.minX == b.minX
                ? a.bodyIndex < b.bodyIndex
                : a.minX < b.minX;
        });

    std::vector<std::pair<std::size_t, std::size_t>> candidatePairs;
    for (std::size_t i = 0; i < sweepOrder.size(); ++i) {
        const SweepEntry& entryA = sweepOrder[i];
        const RigidBody& a = *bodies[entryA.bodyIndex];
        for (std::size_t j = i + 1; j < sweepOrder.size(); ++j) {
            const SweepEntry& entryB = sweepOrder[j];
            if (entryB.minX > entryA.maxX) break;
            const RigidBody& b = *bodies[entryB.bodyIndex];
            const double radiusSum = entryA.radius + entryB.radius;
            const double deltaY = std::abs(a.pos.y - b.pos.y);
            const double deltaZ = std::abs(a.pos.z - b.pos.z);
            if (!std::isfinite(radiusSum) || !std::isfinite(deltaY) ||
                !std::isfinite(deltaZ) || deltaY > radiusSum || deltaZ > radiusSum) {
                continue;
            }
            candidatePairs.emplace_back(
                std::min(entryA.bodyIndex, entryB.bodyIndex),
                std::max(entryA.bodyIndex, entryB.bodyIndex));
        }
    }
    std::sort(candidatePairs.begin(), candidatePairs.end());
    lastBroadPhaseCandidateCount_ = candidatePairs.size();

    for (const auto& pair : candidatePairs) {
        RigidBody* a = bodies[pair.first];
        RigidBody* b = bodies[pair.second];
        if (!Collision::sphereSphere(*a, *b)) continue;
        Collision::resolve(*a, *b);
    }
}
