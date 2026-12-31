#pragma once

#include "math/Quat.h"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace rpge::render {

// Column-major matrices, matching GLSL mat4 and Vulkan's shader interface.
using InstanceMatrix = std::array<float, 16>;

struct InstanceTransform {
    Vec3 position;
    Quat orientation;
    Vec3 scale{1.0, 1.0, 1.0};
};

inline InstanceMatrix makeInstanceMatrix(const InstanceTransform& transform) noexcept {
    const Quat q = transform.orientation.normalized();
    const double xx = q.x*q.x, yy = q.y*q.y, zz = q.z*q.z;
    const double xy = q.x*q.y, xz = q.x*q.z, yz = q.y*q.z;
    const double wx = q.w*q.x, wy = q.w*q.y, wz = q.w*q.z;

    // Rotation basis stored as columns, each scaled independently.
    const double r00 = 1.0 - 2.0*(yy+zz);
    const double r01 = 2.0*(xy-wz);
    const double r02 = 2.0*(xz+wy);
    const double r10 = 2.0*(xy+wz);
    const double r11 = 1.0 - 2.0*(xx+zz);
    const double r12 = 2.0*(yz-wx);
    const double r20 = 2.0*(xz-wy);
    const double r21 = 2.0*(yz+wx);
    const double r22 = 1.0 - 2.0*(xx+yy);

    return {
        static_cast<float>(r00*transform.scale.x),
        static_cast<float>(r10*transform.scale.x),
        static_cast<float>(r20*transform.scale.x), 0.0f,
        static_cast<float>(r01*transform.scale.y),
        static_cast<float>(r11*transform.scale.y),
        static_cast<float>(r21*transform.scale.y), 0.0f,
        static_cast<float>(r02*transform.scale.z),
        static_cast<float>(r12*transform.scale.z),
        static_cast<float>(r22*transform.scale.z), 0.0f,
        static_cast<float>(transform.position.x),
        static_cast<float>(transform.position.y),
        static_cast<float>(transform.position.z), 1.0f
    };
}

class InstanceTransformHistory {
public:
    struct Pair {
        InstanceMatrix current{};
        InstanceMatrix previous{};
        bool hadPrevious = false;
    };

    Pair resolve(std::uint64_t stableId, const InstanceTransform& transform) const {
        Pair result;
        result.current = makeInstanceMatrix(transform);
        const auto it = committed_.find(stableId);
        if (stableId != 0 && it != committed_.end()) {
            result.previous = it->second;
            result.hadPrevious = true;
        } else {
            // New objects must not generate a spurious full-screen motion vector.
            result.previous = result.current;
        }
        return result;
    }

    Pair resolveMatrix(std::uint64_t stableId, const InstanceMatrix& current) const {
        Pair result;
        result.current = current;
        const auto it = committed_.find(stableId);
        if (stableId != 0 && it != committed_.end()) {
            result.previous = it->second;
            result.hadPrevious = true;
        } else {
            result.previous = current;
        }
        return result;
    }

    void beginFrame() noexcept { staged_.clear(); }

    void stage(std::uint64_t stableId, const InstanceTransform& transform) {
        stageMatrix(stableId, makeInstanceMatrix(transform));
    }

    void stageMatrix(std::uint64_t stableId, const InstanceMatrix& matrix) {
        if (stableId == 0) return;
        staged_[stableId] = matrix;
    }

    bool stageCommitted(std::uint64_t stableId) {
        const auto it = committed_.find(stableId);
        if (stableId == 0 || it == committed_.end()) return false;
        staged_[stableId] = it->second;
        return true;
    }

    void commitFrame() {
        committed_.swap(staged_);
        staged_.clear();
    }

    void reset() noexcept {
        committed_.clear();
        staged_.clear();
    }

    std::size_t size() const noexcept { return committed_.size(); }

private:
    std::unordered_map<std::uint64_t, InstanceMatrix> committed_;
    std::unordered_map<std::uint64_t, InstanceMatrix> staged_;
};

} // namespace rpge::render
