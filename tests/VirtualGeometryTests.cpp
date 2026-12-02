#include "render/VirtualGeometry.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

using namespace vgeo;

namespace {
constexpr int N = 96;  // N x N quads -> 18432 triangles

void makeTerrain(std::vector<V3>& positions, std::vector<std::uint32_t>& indices) {
    for (int z = 0; z <= N; ++z) {
        for (int x = 0; x <= N; ++x) {
            const float fx = x * 0.25f, fz = z * 0.25f;
            positions.push_back({fx, 0.8f * std::sin(fx * 0.35f) * std::cos(fz * 0.3f) +
                                     0.05f * std::sin(fx * 5.1f) * std::cos(fz * 4.3f), fz});
        }
    }
    for (int z = 0; z < N; ++z) {
        for (int x = 0; x < N; ++x) {
            const std::uint32_t a = z * (N + 1) + x, b = a + 1, c = a + (N + 1), d = c + 1;
            indices.insert(indices.end(), {a, c, b, b, c, d});
        }
    }
}

View makeView(const V3& eye, float pixelError) {
    View v;
    v.cameraPosition = eye;
    v.useFrustum = false;
    v.focalPixels = 0.5f * 1080.0f / std::tan(0.5f * 1.0471976f);
    v.pixelErrorThreshold = pixelError;
    return v;
}

// Boundary edges (used by exactly one selected triangle) of a triangle list.
std::vector<std::pair<std::uint32_t, std::uint32_t>> boundaryEdges(const std::vector<std::uint32_t>& idx) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> uses;
    for (std::size_t t = 0; t + 2 < idx.size(); t += 3) {
        for (int k = 0; k < 3; ++k) {
            std::uint32_t a = idx[t + k], b = idx[t + (k + 1) % 3];
            if (a > b) std::swap(a, b);
            ++uses[{a, b}];
        }
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    for (const auto& e : uses) if (e.second == 1) out.push_back(e.first);
    return out;
}
}

int main() {
    std::vector<V3> positions;
    std::vector<std::uint32_t> indices;
    makeTerrain(positions, indices);

    VirtualMesh mesh;
    const auto t0 = std::chrono::steady_clock::now();
    mesh.build(positions, indices);
    const double buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("build: %.1f ms, clusters=%zu levels=%u\n", buildMs, mesh.clusters().size(), mesh.levelCount());
    assert(mesh.levelCount() >= 4);
    assert(mesh.sourceTriangleCount() == indices.size() / 3);

    // Terrain outline edges that must remain after any LOD selection.
    const auto onOuterBorder = [&](std::uint32_t v) {
        const V3& p = positions[v];
        const float max = N * 0.25f;
        return p.x <= 1e-4f || p.z <= 1e-4f || p.x >= max - 1e-4f || p.z >= max - 1e-4f;
    };

    std::vector<std::uint32_t> selected, triIdx;
    SelectionStats stats;

    // 1) threshold 0 reproduces the source mesh exactly.
    mesh.select(makeView({12, 5, 12}, 0.0f), 0, selected, stats);
    assert(stats.triangles == mesh.sourceTriangleCount());
    triIdx.clear();
    mesh.appendIndices(selected, triIdx);
    std::multiset<std::set<std::uint32_t>> original, rebuilt;
    for (std::size_t t = 0; t < indices.size(); t += 3) original.insert({indices[t], indices[t + 1], indices[t + 2]});
    for (std::size_t t = 0; t < triIdx.size(); t += 3) rebuilt.insert({triIdx[t], triIdx[t + 1], triIdx[t + 2]});
    assert(original == rebuilt);

    // 2) coarser thresholds => fewer triangles, monotonically; and watertight (no cracks).
    std::uint32_t previous = stats.triangles;
    for (float px : {0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f}) {
        for (const V3& eye : {V3{12, 5, 12}, V3{0, 2, 0}, V3{30, 20, -10}, V3{12, 0.4f, 24}}) {
            mesh.select(makeView(eye, px), 0, selected, stats);
            triIdx.clear();
            mesh.appendIndices(selected, triIdx);
            assert(triIdx.size() / 3 == stats.triangles);
            for (const auto& e : boundaryEdges(triIdx)) {
                assert(onOuterBorder(e.first) && onOuterBorder(e.second));  // would be a crack otherwise
            }
        }
        mesh.select(makeView({12, 5, 12}, px), 0, selected, stats);
        assert(stats.triangles <= previous);
        previous = stats.triangles;
    }
    // Seen from afar at a few pixels of tolerance the mesh collapses a lot.
    mesh.select(makeView({12, 80, 12}, 16.0f), 0, selected, stats);
    assert(stats.triangles < mesh.sourceTriangleCount() / 4);
    std::printf("far view: %u / %u triangles (%u clusters)\n", stats.triangles,
                mesh.sourceTriangleCount(), stats.clustersSelected);

    // 3) distance LOD: moving the camera away reduces triangles.
    mesh.select(makeView({12, 2, 12}, 1.0f), 0, selected, stats);
    const std::uint32_t nearTris = stats.triangles;
    mesh.select(makeView({12, 200, 12}, 1.0f), 0, selected, stats);
    assert(stats.triangles < nearTris);

    // 4) budget enforcement.
    mesh.select(makeView({12, 2, 12}, 0.25f), 2000, selected, stats);
    assert(stats.triangles <= 2000 && stats.thresholdUsed > 0.25f && stats.budgetIterations > 0);

    // 5) frustum culling removes clusters behind the camera.
    View culling = makeView({12, 3, 12}, 1.0f);
    culling.useFrustum = true;
    // Looking along +x: only x >= 12 is inside (single plane pair is enough for the test).
    for (auto& p : culling.frustum) p = {0, 0, 0, 1};
    culling.frustum[0] = {1, 0, 0, -12};
    mesh.select(culling, 0, selected, stats);
    assert(stats.clustersCulled > 0);
    for (std::uint32_t id : selected) {
        assert(mesh.clusters()[id].bounds.hi.x >= 12 - 1e-3f);
    }

    // 6) frustum plane extraction on an identity-like projection (clip = world).
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const auto planes = extractFrustumPlanes(identity);
    // Plane 0 (left): x + w >= 0 -> normal (1,0,0), d = 1.
    assert(std::abs(planes[0][0] - 1.0f) < 1e-5f && std::abs(planes[0][3] - 1.0f) < 1e-5f);

    // 7) degenerate inputs do not crash.
    VirtualMesh tiny;
    tiny.build({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {0, 1, 2});
    tiny.select(makeView({0, 0, 5}, 1.0f), 0, selected, stats);
    assert(stats.triangles == 1);
    VirtualMesh none;
    none.build({}, {});
    none.select(makeView({0, 0, 5}, 1.0f), 0, selected, stats);
    assert(stats.triangles == 0);
}
