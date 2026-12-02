#pragma once

// "Nanite-lite": virtualized geometry for the Vulkan renderer.
//
//  * A mesh is split into small clusters of triangles (128 by default).
//  * Clusters are grouped, merged and simplified (QEM edge collapse with the
//    group boundary locked) into a DAG of coarser clusters, level by level.
//  * Every frame we pick, per cluster, the coarsest level whose *projected
//    screen-space error* is under a pixel threshold. Siblings share the same
//    error/bounding box so neighbouring clusters never pick conflicting
//    levels -> no cracks. Clusters outside the frustum are culled.
//  * A triangle budget raises the threshold automatically when needed.
//
// The class is renderer-agnostic (no Vulkan); VulkanRenderer expands the
// selected clusters into its dynamic vertex stream.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vgeo {

struct V3 {
    float x = 0, y = 0, z = 0;
};

struct Box {
    V3 lo{1e30f, 1e30f, 1e30f};
    V3 hi{-1e30f, -1e30f, -1e30f};
};

struct Cluster {
    std::uint32_t indexOffset = 0;   // into VirtualMesh::indices()
    std::uint32_t indexCount = 0;
    Box bounds;                      // tight box of the cluster, used for frustum culling
    float selfError = 0;             // world-space error of this cluster vs. the original mesh
    Box selfLod;                     // LOD box of the group that produced it
    float parentError = 0;           // error of the cluster that would replace it
    Box parentLod;                   // shared by all siblings => consistent LOD choice, no cracks
    std::uint32_t level = 0;
};

struct BuildOptions {
    std::uint32_t clusterTriangles = 128;
    std::uint32_t groupSize = 8;
};

struct View {
    V3 cameraPosition;
    // Six inside-facing, normalized planes (nx, ny, nz, d): inside if dot(n,p)+d >= 0.
    std::array<std::array<float, 4>, 6> frustum{};
    bool useFrustum = true;
    float focalPixels = 1000.0f;       // 0.5 * viewportHeight / tan(fovY / 2)
    float pixelErrorThreshold = 1.0f;  // maximum tolerated error in pixels
    float nearPlane = 0.08f;
};

struct SelectionStats {
    std::uint32_t clustersTested = 0;
    std::uint32_t clustersSelected = 0;
    std::uint32_t clustersCulled = 0;
    std::uint32_t triangles = 0;
    std::uint32_t totalTriangles = 0;  // full-resolution triangle count
    float thresholdUsed = 0;           // may exceed the requested one when over budget
    std::uint32_t budgetIterations = 0;
};

// Extracts frustum planes from a column-major view-projection matrix whose
// clip-space depth range is [0, w] (Vulkan).
std::array<std::array<float, 4>, 6> extractFrustumPlanes(const float viewProjection[16]);

class VirtualMesh {
public:
    // positions: xyz triples. indices: triangle list.
    void build(const std::vector<V3>& positions,
               const std::vector<std::uint32_t>& indices,
               const BuildOptions& options = BuildOptions());

    // Picks the clusters to draw. If more than `triangleBudget` triangles
    // result (budget 0 = unlimited) the pixel threshold is raised until it fits.
    void select(const View& view,
                std::uint32_t triangleBudget,
                std::vector<std::uint32_t>& selectedClusters,
                SelectionStats& stats) const;

    // Appends the triangle indices (into positions()) of the selected clusters.
    void appendIndices(const std::vector<std::uint32_t>& selectedClusters,
                       std::vector<std::uint32_t>& out) const;

    const std::vector<V3>& positions() const { return positions_; }
    const std::vector<std::uint32_t>& indices() const { return indices_; }
    const std::vector<Cluster>& clusters() const { return clusters_; }
    std::uint32_t levelCount() const { return levelCount_; }
    std::uint32_t sourceTriangleCount() const { return sourceTriangles_; }

private:
    std::vector<V3> positions_;
    std::vector<std::uint32_t> indices_;
    std::vector<Cluster> clusters_;
    std::uint32_t levelCount_ = 0;
    std::uint32_t sourceTriangles_ = 0;

    std::uint32_t selectOnce(const View& view, float threshold,
                             std::vector<std::uint32_t>& out,
                             SelectionStats* stats) const;
};

}  // namespace vgeo
