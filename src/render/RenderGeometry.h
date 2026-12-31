#pragma once

#include "physics/Vec3.h"

#include <cstdint>
#include <vector>

namespace rpge::render {

// Immutable, versioned CPU mesh payload shared by Scene snapshots and renderer caches.
// Ownership is shared; writers must publish a new payload instead of mutating this one.
struct RenderGeometrySnapshot {
    std::uint64_t revision = 0;
    std::vector<Vec3> vertices;
    std::vector<std::uint32_t> indices;
};

} // namespace rpge::render
