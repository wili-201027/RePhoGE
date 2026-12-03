#pragma once

#include "physics/Vec3.h"

#include <algorithm>
#include <cmath>
#include <functional>

struct GroundHit {
    Vec3 position;
    Vec3 normal{0.0, 1.0, 0.0};
};

struct FootPlacement {
    Vec3 position;
    Vec3 normal{0.0, 1.0, 0.0};
    bool hasGround = false;
};

class ProceduralFootPlacement {
public:
    using Raycast = std::function<bool(
        const Vec3& origin, const Vec3& direction, double maxDistance, GroundHit& hit)>;

    double rayLength = 1.8;
    double soleClearance = 0.025;
    double response = 14.0;

    FootPlacement update(const Vec3& hipPosition, const Vec3& plannedFootPosition,
                         double deltaTime, const Raycast& raycast) {
        GroundHit hit;
        const Vec3 origin(plannedFootPosition.x, hipPosition.y, plannedFootPosition.z);
        const Vec3 down(0.0, -1.0, 0.0);
        const bool found = raycast && rayLength > 0.0 &&
            raycast(origin, down, rayLength, hit) &&
            std::isfinite(hit.position.y) &&
            std::isfinite(hit.normal.x) && std::isfinite(hit.normal.y) &&
            std::isfinite(hit.normal.z);

        Vec3 target = plannedFootPosition;
        Vec3 targetNormal(0.0, 1.0, 0.0);
        if (found) {
            target.y = hit.position.y + soleClearance;
            targetNormal = normalizedOrUp(hit.normal);
        }

        if (!initialized_) {
            current_ = plannedFootPosition;
            currentNormal_ = Vec3(0.0, 1.0, 0.0);
            initialized_ = true;
        }
        const double dt = std::max(0.0, std::min(deltaTime, 0.25));
        const double alpha = 1.0 - std::exp(-std::max(0.0, response) * dt);
        current_ = interpolate(current_, target, alpha);
        currentNormal_ = normalizedOrUp(interpolate(currentNormal_, targetNormal, alpha));
        return {current_, currentNormal_, found};
    }

    void reset() { initialized_ = false; }

private:
    Vec3 current_;
    Vec3 currentNormal_{0.0, 1.0, 0.0};
    bool initialized_ = false;

    static Vec3 interpolate(const Vec3& a, const Vec3& b, double t) {
        return Vec3(a.x + (b.x - a.x) * t,
                    a.y + (b.y - a.y) * t,
                    a.z + (b.z - a.z) * t);
    }
    static Vec3 normalizedOrUp(const Vec3& value) {
        const double length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
        return length > 1e-8 ? Vec3(value.x / length, value.y / length, value.z / length)
                             : Vec3(0.0, 1.0, 0.0);
    }
};
