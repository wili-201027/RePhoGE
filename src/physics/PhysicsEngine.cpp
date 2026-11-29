#include "PhysicsEngine.h"
#include <algorithm>
#include <cmath>
#include <utility>

void PhysicsEngine::step(std::vector<RigidBody*>& bodies, double dt) {
    // Semi-implicit Euler integration
    for (auto b : bodies) {
        if (!b) continue;
        // apply gravity
        b->vel.x += gravity.x * dt;
        b->vel.y += gravity.y * dt;
        b->vel.z += gravity.z * dt;

        // integrate position
        b->pos.x += b->vel.x * dt;
        b->pos.y += b->vel.y * dt;
        b->pos.z += b->vel.z * dt;
    }

    std::vector<std::size_t> sweepOrder;
    sweepOrder.reserve(bodies.size());
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        if (bodies[i]) sweepOrder.push_back(i);
    }
    const auto minX = [&bodies](std::size_t index) {
        const RigidBody& body = *bodies[index];
        return body.pos.x - std::abs(body.radius);
    };
    std::sort(
        sweepOrder.begin(),
        sweepOrder.end(),
        [&](std::size_t a, std::size_t b) {
            const double leftA = minX(a);
            const double leftB = minX(b);
            return leftA == leftB ? a < b : leftA < leftB;
        });

    std::vector<std::pair<std::size_t, std::size_t>> candidatePairs;
    for (std::size_t i = 0; i < sweepOrder.size(); ++i) {
        const std::size_t indexA = sweepOrder[i];
        const RigidBody& a = *bodies[indexA];
        const double radiusA = std::abs(a.radius);
        const double maxXA = a.pos.x + radiusA;
        for (std::size_t j = i + 1; j < sweepOrder.size(); ++j) {
            const std::size_t indexB = sweepOrder[j];
            const RigidBody& b = *bodies[indexB];
            if (minX(indexB) > maxXA) break;

            const double radiusSum = radiusA + std::abs(b.radius);
            if (std::abs(a.pos.y - b.pos.y) > radiusSum ||
                std::abs(a.pos.z - b.pos.z) > radiusSum) {
                continue;
            }
            candidatePairs.emplace_back(
                std::min(indexA, indexB), std::max(indexA, indexB));
        }
    }
    std::sort(candidatePairs.begin(), candidatePairs.end());
    lastBroadPhaseCandidateCount_ = candidatePairs.size();

    for (const auto& pair : candidatePairs) {
        RigidBody* a = bodies[pair.first];
        RigidBody* b = bodies[pair.second];
        if (!Collision::sphereSphere(*a, *b)) continue;

        // compute normal
        double nx = b->pos.x - a->pos.x;
        double ny = b->pos.y - a->pos.y;
        double nz = b->pos.z - a->pos.z;
        double dist2 = nx*nx + ny*ny + nz*nz;
        double dist = std::sqrt(dist2);
        if (dist < 1e-8) {
            // jitter to avoid division by zero
            nx = 1.0; ny = 0.0; nz = 0.0; dist = 1.0;
        } else {
            nx /= dist; ny /= dist; nz /= dist;
        }

        // relative velocity along normal
        double rv =
            (b->vel.x - a->vel.x) * nx +
            (b->vel.y - a->vel.y) * ny +
            (b->vel.z - a->vel.z) * nz;

        // compute restitution from materials
        double e = std::min(a->material.restitution, b->material.restitution);

        double invMassA = (a->mass > 0.0) ? (1.0 / a->mass) : 0.0;
        double invMassB = (b->mass > 0.0) ? (1.0 / b->mass) : 0.0;
        const double inverseMassSum = invMassA + invMassB;
        if (inverseMassSum <= 0.0) continue;

        double j_impulse = 0.0;
        if (rv < 0.0) {
            j_impulse = -(1.0 + e) * rv / inverseMassSum;
        }

        // apply normal impulse
        Vec3 impulse(nx * j_impulse, ny * j_impulse, nz * j_impulse);
        a->applyImpulse(Vec3(-impulse.x, -impulse.y, -impulse.z));
        b->applyImpulse(impulse);

        // basic positional correction to avoid sinking
        double percent = 0.2; // baumgarte
        double penetration = std::max(0.0, (a->radius + b->radius) - dist);
        double correction = penetration / inverseMassSum * percent;
        if (correction > 0.0) {
            if (invMassA > 0.0) {
                a->pos.x -= nx * correction * invMassA;
                a->pos.y -= ny * correction * invMassA;
                a->pos.z -= nz * correction * invMassA;
            }
            if (invMassB > 0.0) {
                b->pos.x += nx * correction * invMassB;
                b->pos.y += ny * correction * invMassB;
                b->pos.z += nz * correction * invMassB;
            }
        }
    }
}
