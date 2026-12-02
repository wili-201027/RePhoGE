#include "render/VirtualGeometry.h"

#include "core/WorkerPool.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <unordered_map>

namespace vgeo {
namespace {

struct D3 {
    double x, y, z;
};
D3 toD(const V3& v) { return {v.x, v.y, v.z}; }
D3 sub(const D3& a, const D3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
D3 cross(const D3& a, const D3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double dot(const D3& a, const D3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double len(const D3& a) { return std::sqrt(dot(a, a)); }

// Symmetric 4x4 error quadric.
struct Quadric {
    double a2 = 0, ab = 0, ac = 0, ad = 0, b2 = 0, bc = 0, bd = 0, c2 = 0, cd = 0, d2 = 0;
    void addPlane(double a, double b, double c, double d, double w) {
        a2 += w * a * a; ab += w * a * b; ac += w * a * c; ad += w * a * d;
        b2 += w * b * b; bc += w * b * c; bd += w * b * d;
        c2 += w * c * c; cd += w * c * d; d2 += w * d * d;
    }
    Quadric& operator+=(const Quadric& o) {
        a2 += o.a2; ab += o.ab; ac += o.ac; ad += o.ad; b2 += o.b2; bc += o.bc;
        bd += o.bd; c2 += o.c2; cd += o.cd; d2 += o.d2;
        return *this;
    }
    double error(const D3& p) const {
        return a2 * p.x * p.x + 2 * ab * p.x * p.y + 2 * ac * p.x * p.z + 2 * ad * p.x +
               b2 * p.y * p.y + 2 * bc * p.y * p.z + 2 * bd * p.y +
               c2 * p.z * p.z + 2 * cd * p.z + d2;
    }
};

std::uint64_t edgeKey(std::uint32_t a, std::uint32_t b) {
    if (a > b) std::swap(a, b);
    return (static_cast<std::uint64_t>(a) << 32) | b;
}

struct SimplifyResult {
    std::vector<std::uint32_t> indices;  // global vertex ids
    double maxCost = 0.0;                // max QEM cost applied (squared distance)
};

// Edge-collapse simplification where vertices stay at original positions
// (collapse onto one endpoint) and every boundary vertex of the triangle set is
// locked. Locking the boundary is what makes LOD transitions crack free.
SimplifyResult simplifyGroup(
    const std::vector<V3>& positions,
    const std::vector<std::uint32_t>& triIndices,
    std::size_t targetTriangles) {
    SimplifyResult result;
    const std::size_t triCount = triIndices.size() / 3;

    std::unordered_map<std::uint32_t, int> localOf;
    std::vector<std::uint32_t> globalOf;
    std::vector<std::array<int, 3>> tris(triCount);
    for (std::size_t t = 0; t < triCount; ++t) {
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t g = triIndices[t * 3 + k];
            auto it = localOf.find(g);
            if (it == localOf.end()) {
                it = localOf.emplace(g, static_cast<int>(globalOf.size())).first;
                globalOf.push_back(g);
            }
            tris[t][k] = it->second;
        }
    }
    const int vertexCount = static_cast<int>(globalOf.size());

    std::unordered_map<std::uint64_t, int> edgeUse;
    for (const auto& t : tris) {
        for (int k = 0; k < 3; ++k) ++edgeUse[edgeKey(t[k], t[(k + 1) % 3])];
    }
    std::vector<char> locked(vertexCount, 0);
    for (const auto& e : edgeUse) {
        if (e.second != 2) {  // boundary (1) or non-manifold (>2)
            locked[static_cast<std::uint32_t>(e.first >> 32)] = 1;
            locked[static_cast<std::uint32_t>(e.first & 0xFFFFFFFFu)] = 1;
        }
    }

    std::vector<Quadric> quadrics(vertexCount);
    std::vector<std::vector<int>> vertexTris(vertexCount);
    std::vector<char> alive(triCount, 1);
    const auto pos = [&](int v) { return toD(positions[globalOf[v]]); };
    for (std::size_t t = 0; t < triCount; ++t) {
        const D3 p0 = pos(tris[t][0]), p1 = pos(tris[t][1]), p2 = pos(tris[t][2]);
        D3 n = cross(sub(p1, p0), sub(p2, p0));
        const double area2 = len(n);
        if (area2 > 1e-20) {
            n = {n.x / area2, n.y / area2, n.z / area2};
            const double d = -dot(n, p0);
            for (int k = 0; k < 3; ++k) quadrics[tris[t][k]].addPlane(n.x, n.y, n.z, d, area2 * 0.5);
        }
        for (int k = 0; k < 3; ++k) vertexTris[tris[t][k]].push_back(static_cast<int>(t));
    }

    struct Candidate {
        double cost;
        int keep, remove;
        std::uint32_t keepVersion, removeVersion;
        bool operator>(const Candidate& o) const { return cost > o.cost; }
    };
    std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> heap;
    std::vector<std::uint32_t> version(vertexCount, 0);
    std::vector<char> removed(vertexCount, 0);

    const auto pushEdge = [&](int a, int b) {
        Candidate best{std::numeric_limits<double>::max(), -1, -1, 0, 0};
        Quadric q = quadrics[a];
        q += quadrics[b];
        if (!locked[b]) {  // keep a, remove b
            const double c = q.error(pos(a));
            if (c < best.cost) best = {c, a, b, version[a], version[b]};
        }
        if (!locked[a]) {  // keep b, remove a
            const double c = q.error(pos(b));
            if (c < best.cost) best = {c, b, a, version[b], version[a]};
        }
        if (best.keep >= 0) heap.push(best);
    };
    for (const auto& e : edgeUse) {
        pushEdge(static_cast<int>(e.first >> 32), static_cast<int>(e.first & 0xFFFFFFFFu));
    }

    const auto triangleNormal = [&](int a, int b, int c) {
        return cross(sub(pos(b), pos(a)), sub(pos(c), pos(a)));
    };
    const auto liveNeighbours = [&](int v) {
        std::vector<int> out;
        for (int t : vertexTris[v]) {
            if (!alive[t]) continue;
            for (int k = 0; k < 3; ++k) if (tris[t][k] != v) out.push_back(tris[t][k]);
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    };

    std::size_t aliveCount = triCount;
    while (aliveCount > targetTriangles && !heap.empty()) {
        const Candidate c = heap.top();
        heap.pop();
        if (removed[c.keep] || removed[c.remove] ||
            version[c.keep] != c.keepVersion || version[c.remove] != c.removeVersion) {
            continue;
        }
        // Collect triangles around `remove`; shared ones disappear.
        std::vector<int> shared;
        bool valid = true;
        for (int t : vertexTris[c.remove]) {
            if (!alive[t]) continue;
            const auto& tri = tris[t];
            const bool hasKeep = tri[0] == c.keep || tri[1] == c.keep || tri[2] == c.keep;
            if (hasKeep) { shared.push_back(t); continue; }
            std::array<int, 3> moved = tri;
            for (int& v : moved) if (v == c.remove) v = c.keep;
            const D3 before = triangleNormal(tri[0], tri[1], tri[2]);
            const D3 after = triangleNormal(moved[0], moved[1], moved[2]);
            const double lb = len(before), la = len(after);
            if (la < 1e-18 || dot(before, after) < 0.2 * lb * la) { valid = false; break; }
        }
        if (!valid || shared.empty()) continue;
        // Link condition: neighbours common to both ends must be exactly the
        // vertices opposite the shared triangles (keeps the mesh manifold).
        {
            const std::vector<int> na = liveNeighbours(c.keep), nb = liveNeighbours(c.remove);
            std::size_t common = 0;
            for (int v : na) if (std::binary_search(nb.begin(), nb.end(), v)) ++common;
            if (common > shared.size()) continue;
        }

        result.maxCost = std::max(result.maxCost, std::max(c.cost, 0.0));
        for (int t : shared) { alive[t] = 0; --aliveCount; }
        for (int t : vertexTris[c.remove]) {
            if (!alive[t]) continue;
            for (int& v : tris[t]) if (v == c.remove) v = c.keep;
            vertexTris[c.keep].push_back(t);
        }
        quadrics[c.keep] += quadrics[c.remove];
        removed[c.remove] = 1;
        ++version[c.keep];
        for (int n : liveNeighbours(c.keep)) pushEdge(c.keep, n);
    }

    for (std::size_t t = 0; t < triCount; ++t) {
        if (!alive[t]) continue;
        for (int k = 0; k < 3; ++k) result.indices.push_back(globalOf[tris[t][k]]);
    }
    return result;
}

std::uint32_t expandBits(std::uint32_t v) {
    v = (v * 0x00010001u) & 0xFF0000FFu;
    v = (v * 0x00000101u) & 0x0F00F00Fu;
    v = (v * 0x00000011u) & 0xC30C30C3u;
    v = (v * 0x00000005u) & 0x49249249u;
    return v;
}

Box boxOfPoints(const std::vector<V3>& positions, const std::vector<std::uint32_t>& idx,
                std::uint32_t begin, std::uint32_t count) {
    Box b;
    for (std::uint32_t i = begin; i < begin + count; ++i) {
        const V3& p = positions[idx[i]];
        b.lo = {std::min(b.lo.x, p.x), std::min(b.lo.y, p.y), std::min(b.lo.z, p.z)};
        b.hi = {std::max(b.hi.x, p.x), std::max(b.hi.y, p.y), std::max(b.hi.z, p.z)};
    }
    return b;
}

// Union of boxes. Boxes nest exactly (parent contains every child), which is
// what makes the projected error monotonic from leaf to root.
Box mergeBoxes(const std::vector<Box>& boxes) {
    Box out;
    for (const Box& b : boxes) {
        out.lo = {std::min(out.lo.x, b.lo.x), std::min(out.lo.y, b.lo.y), std::min(out.lo.z, b.lo.z)};
        out.hi = {std::max(out.hi.x, b.hi.x), std::max(out.hi.y, b.hi.y), std::max(out.hi.z, b.hi.z)};
    }
    return out;
}

}  // namespace

std::array<std::array<float, 4>, 6> extractFrustumPlanes(const float m[16]) {
    const auto row = [&](int r) { return std::array<float, 4>{m[r], m[4 + r], m[8 + r], m[12 + r]}; };
    const auto r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
    std::array<std::array<float, 4>, 6> planes;
    for (int i = 0; i < 4; ++i) {
        planes[0][i] = r3[i] + r0[i];  // left
        planes[1][i] = r3[i] - r0[i];  // right
        planes[2][i] = r3[i] + r1[i];  // bottom
        planes[3][i] = r3[i] - r1[i];  // top
        planes[4][i] = r2[i];          // near (z >= 0)
        planes[5][i] = r3[i] - r2[i];  // far
    }
    for (auto& p : planes) {
        const float l = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        if (l > 1e-12f) for (float& v : p) v /= l;
    }
    return planes;
}

void VirtualMesh::build(
    const std::vector<V3>& positions,
    const std::vector<std::uint32_t>& sourceIndices,
    const BuildOptions& options) {
    positions_ = positions;
    indices_.clear();
    clusters_.clear();
    levelCount_ = 0;
    sourceTriangles_ = static_cast<std::uint32_t>(sourceIndices.size() / 3);
    if (sourceTriangles_ == 0) return;

    const std::uint32_t clusterTris = std::max(options.clusterTriangles, 4u);
    const std::uint32_t groupSize = std::max(options.groupSize, 2u);

    // Bounds for Morton ordering.
    V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (const V3& p : positions_) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    const auto morton = [&](const V3& p) {
        const auto q = [](float v, float a, float b) {
            const float t = b > a ? (v - a) / (b - a) : 0.0f;
            return static_cast<std::uint32_t>(std::min(1023.0f, std::max(0.0f, t * 1023.0f)));
        };
        return expandBits(q(p.x, lo.x, hi.x)) | (expandBits(q(p.y, lo.y, hi.y)) << 1) |
               (expandBits(q(p.z, lo.z, hi.z)) << 2);
    };

    // ---- level 0: Morton-sorted triangles chunked into clusters ----
    std::vector<std::pair<std::uint32_t, std::uint32_t>> order(sourceTriangles_);
    for (std::uint32_t t = 0; t < sourceTriangles_; ++t) {
        const V3 &a = positions_[sourceIndices[t * 3]], &b = positions_[sourceIndices[t * 3 + 1]],
                 &c = positions_[sourceIndices[t * 3 + 2]];
        const V3 centroid{(a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3};
        order[t] = {morton(centroid), t};
    }
    std::sort(order.begin(), order.end());

    const auto addCluster = [&](const std::vector<std::uint32_t>& tri, std::uint32_t first,
                                std::uint32_t count, std::uint32_t level, float error,
                                const Box& lod) {
        Cluster c;
        c.indexOffset = static_cast<std::uint32_t>(indices_.size());
        c.indexCount = count;
        indices_.insert(indices_.end(), tri.begin() + first, tri.begin() + first + count);
        const Box b = boxOfPoints(positions_, indices_, c.indexOffset, c.indexCount);
        c.bounds = b;
        c.selfError = error;
        // Leaves have no producing group: their LOD box is their own bounds
        // (error 0 anyway). Parents' boxes must enclose these for monotonicity.
        const Box& own = level == 0 ? b : lod;
        c.selfLod = own;
        c.parentError = std::numeric_limits<float>::max();
        c.parentLod = own;
        c.level = level;
        clusters_.push_back(c);
        return static_cast<std::uint32_t>(clusters_.size() - 1);
    };

    std::vector<std::uint32_t> sortedTris;
    sortedTris.reserve(sourceIndices.size());
    for (const auto& o : order) {
        for (int k = 0; k < 3; ++k) sortedTris.push_back(sourceIndices[o.second * 3 + k]);
    }
    std::vector<std::uint32_t> current;
    for (std::uint32_t t = 0; t < sourceTriangles_; t += clusterTris) {
        const std::uint32_t count = std::min(clusterTris, sourceTriangles_ - t);
        current.push_back(addCluster(sortedTris, t * 3, count * 3, 0, 0.0f, Box{}));
    }
    levelCount_ = 1;

    // ---- higher levels ----
    while (current.size() > 1) {
        // Order this level's clusters spatially so groups are coherent.
        std::vector<std::pair<std::uint32_t, std::uint32_t>> keyed;
        for (std::uint32_t id : current) {
            const Box& cb = clusters_[id].bounds;
            keyed.push_back({morton({(cb.lo.x + cb.hi.x) * 0.5f, (cb.lo.y + cb.hi.y) * 0.5f,
                                     (cb.lo.z + cb.hi.z) * 0.5f}), id});
        }
        std::sort(keyed.begin(), keyed.end());

        std::vector<std::vector<std::uint32_t>> groups;
        for (std::size_t i = 0; i < keyed.size(); i += groupSize) {
            groups.emplace_back();
            for (std::size_t j = i; j < std::min(keyed.size(), i + groupSize); ++j) groups.back().push_back(keyed[j].second);
        }
        if (groups.size() > 1 && groups.back().size() == 1) {
            groups[groups.size() - 2].push_back(groups.back()[0]);
            groups.pop_back();
        }

        struct GroupOutput {
            std::vector<std::uint32_t> tris;
            double cost = 0;
            Box box;
            float childError = 0;
        };
        std::vector<GroupOutput> outputs(groups.size());
        const std::vector<Cluster> snapshot = clusters_;  // read-only for workers
        engine::parallelFor(groups.size(), 2, [&](std::size_t g) {
            std::vector<std::uint32_t> merged;
            std::vector<Box> childBoxes;
            float childError = 0;
            for (std::uint32_t id : groups[g]) {
                const Cluster& c = snapshot[id];
                merged.insert(merged.end(), indices_.begin() + c.indexOffset,
                              indices_.begin() + c.indexOffset + c.indexCount);
                childBoxes.push_back(c.selfLod);
                childBoxes.push_back(c.bounds);
                childError = std::max(childError, c.selfError);
            }
            SimplifyResult simplified = simplifyGroup(positions_, merged, merged.size() / 3 / 2);
            outputs[g].tris = std::move(simplified.indices);
            outputs[g].cost = simplified.maxCost;
            outputs[g].box = mergeBoxes(childBoxes);
            outputs[g].childError = childError;
        });

        std::vector<std::uint32_t> next;
        std::size_t nextCount = 0, currentCount = current.size();
        for (const GroupOutput& o : outputs) {
            nextCount += (o.tris.size() / 3 + clusterTris - 1) / clusterTris;
        }
        if (nextCount >= currentCount) break;  // cannot shrink further: current level = roots

        for (std::size_t g = 0; g < groups.size(); ++g) {
            GroupOutput& o = outputs[g];
            const float error = o.childError + static_cast<float>(std::sqrt(o.cost));
            for (std::uint32_t id : groups[g]) {
                clusters_[id].parentError = error;
                clusters_[id].parentLod = o.box;
            }
            // Re-sort the simplified triangles so split clusters are compact.
            std::vector<std::pair<std::uint32_t, std::uint32_t>> tk;
            const std::uint32_t triTotal = static_cast<std::uint32_t>(o.tris.size() / 3);
            for (std::uint32_t t = 0; t < triTotal; ++t) {
                const V3 &a = positions_[o.tris[t * 3]], &b = positions_[o.tris[t * 3 + 1]],
                         &c = positions_[o.tris[t * 3 + 2]];
                tk.push_back({morton({(a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3}), t});
            }
            std::sort(tk.begin(), tk.end());
            std::vector<std::uint32_t> ordered;
            ordered.reserve(o.tris.size());
            for (const auto& e : tk) for (int k = 0; k < 3; ++k) ordered.push_back(o.tris[e.second * 3 + k]);
            for (std::uint32_t t = 0; t < triTotal; t += clusterTris) {
                const std::uint32_t count = std::min(clusterTris, triTotal - t);
                next.push_back(addCluster(ordered, t * 3, count * 3, levelCount_, error, o.box));
            }
        }
        current = std::move(next);
        ++levelCount_;
    }
}

std::uint32_t VirtualMesh::selectOnce(
    const View& view, float threshold,
    std::vector<std::uint32_t>& out, SelectionStats* stats) const {
    out.clear();
    std::uint32_t triangles = 0, culled = 0;
    const auto projected = [&](float error, const Box& box) {
        if (error >= std::numeric_limits<float>::max()) return std::numeric_limits<float>::max();
        // Distance from the eye to the box. Inside the box it is clamped to the
        // near plane (largest projected error, still monotonic), so a
        // triangle budget can always be met.
        const float dx = std::max({box.lo.x - view.cameraPosition.x, 0.0f, view.cameraPosition.x - box.hi.x});
        const float dy = std::max({box.lo.y - view.cameraPosition.y, 0.0f, view.cameraPosition.y - box.hi.y});
        const float dz = std::max({box.lo.z - view.cameraPosition.z, 0.0f, view.cameraPosition.z - box.hi.z});
        const float distance = std::max(std::sqrt(dx * dx + dy * dy + dz * dz),
                                        std::max(view.nearPlane, 1e-4f));
        return error * view.focalPixels / distance;
    };
    for (std::uint32_t i = 0; i < clusters_.size(); ++i) {
        const Cluster& c = clusters_[i];
        if (projected(c.selfError, c.selfLod) > threshold) continue;
        if (projected(c.parentError, c.parentLod) <= threshold) continue;
        if (view.useFrustum) {
            bool visible = true;
            for (const auto& p : view.frustum) {
                // Most-inside corner of the box for this plane.
                const float px = p[0] >= 0 ? c.bounds.hi.x : c.bounds.lo.x;
                const float py = p[1] >= 0 ? c.bounds.hi.y : c.bounds.lo.y;
                const float pz = p[2] >= 0 ? c.bounds.hi.z : c.bounds.lo.z;
                if (p[0] * px + p[1] * py + p[2] * pz + p[3] < 0.0f) { visible = false; break; }
            }
            if (!visible) { ++culled; continue; }
        }
        out.push_back(i);
        triangles += c.indexCount / 3;
    }
    if (stats) stats->clustersCulled = culled;
    return triangles;
}

void VirtualMesh::select(
    const View& view, std::uint32_t triangleBudget,
    std::vector<std::uint32_t>& selected, SelectionStats& stats) const {
    stats = SelectionStats();
    stats.totalTriangles = sourceTriangles_;
    stats.clustersTested = static_cast<std::uint32_t>(clusters_.size());
    float threshold = std::max(view.pixelErrorThreshold, 0.0f);
    std::uint32_t triangles = selectOnce(view, threshold, selected, &stats);
    while (triangleBudget > 0 && triangles > triangleBudget && stats.budgetIterations < 40) {
        threshold = std::max(threshold * 1.6f, 0.05f);
        triangles = selectOnce(view, threshold, selected, &stats);
        ++stats.budgetIterations;
    }
    stats.thresholdUsed = threshold;
    stats.triangles = triangles;
    stats.clustersSelected = static_cast<std::uint32_t>(selected.size());
}

void VirtualMesh::appendIndices(
    const std::vector<std::uint32_t>& selected, std::vector<std::uint32_t>& out) const {
    for (std::uint32_t id : selected) {
        const Cluster& c = clusters_[id];
        out.insert(out.end(), indices_.begin() + c.indexOffset,
                   indices_.begin() + c.indexOffset + c.indexCount);
    }
}

}  // namespace vgeo
