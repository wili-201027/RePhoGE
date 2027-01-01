#pragma once

#include "render/VirtualGeometry.h"
#include "math/Quat.h"
#include "render/RenderGeometry.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <cmath>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rpge::render {

struct DynamicMeshSource {
    std::uint64_t stableId=0;
    std::uint64_t geometryRevision=0;
    Vec3 position;
    Vec3 scale{1.0,1.0,1.0};
    Quat orientation;
    std::shared_ptr<const RenderGeometrySnapshot> geometry;
};

struct DynamicMeshSelection {
    std::uint64_t stableId=0;
    std::uint64_t geometryRevision=0;
    std::uint64_t selectionRevision=0;
    std::vector<std::uint32_t> selectedClusters;
    std::vector<std::uint32_t> sourceIndices;
    vgeo::SelectionStats stats;
    bool valid=false;
};

struct DynamicGeometryStats {
    std::size_t cachedMeshes=0;
    std::size_t rebuiltMeshes=0;
    std::uint64_t sourceTriangles=0;
    std::uint64_t selectedTriangles=0;
};

class DynamicVirtualGeometry {
    struct SharedMeshKey {
        const RenderGeometrySnapshot* geometry = nullptr;
        std::uint64_t revision = 0;
        std::uint32_t clusterTriangles = 0;
        std::uint32_t groupSize = 0;

        friend bool operator==(const SharedMeshKey& a,
                               const SharedMeshKey& b) noexcept {
            return a.geometry == b.geometry &&
                a.revision == b.revision &&
                a.clusterTriangles == b.clusterTriangles &&
                a.groupSize == b.groupSize;
        }
    };

    struct SharedMeshKeyHash {
        std::size_t operator()(const SharedMeshKey& key) const noexcept {
            std::uint64_t hash = 0xD1A6C0DE9B137A51ull;
            const auto mixValue = [&hash](std::uint64_t value) {
                value ^= value >> 30;
                value *= 0xBF58476D1CE4E5B9ull;
                value ^= value >> 27;
                value *= 0x94D049BB133111EBull;
                value ^= value >> 31;
                hash ^= value + 0x9E3779B97F4A7C15ull +
                    (hash << 6) + (hash >> 2);
            };
            mixValue(static_cast<std::uint64_t>(
                reinterpret_cast<std::uintptr_t>(key.geometry)));
            mixValue(key.revision);
            mixValue(key.clusterTriangles);
            mixValue(key.groupSize);
            return static_cast<std::size_t>(hash);
        }
    };

    struct Entry {
        std::uint64_t revision=0;
        std::shared_ptr<const RenderGeometrySnapshot> geometry;
        std::shared_ptr<const vgeo::VirtualMesh> mesh;
        vgeo::BuildOptions options;
        bool valid=false;
        std::uint64_t lastSelectionKey=0;
        std::vector<std::uint32_t> selectedClusters;
        vgeo::SelectionStats selectionStats;
        std::uint64_t selectionRevision=0;
        mutable std::uint64_t expandedKey=0;
        mutable bool expandedValid=false;
        mutable std::vector<Vec3> expandedPositions;
        mutable std::vector<std::uint32_t> expandedIndices;
    };
public:
    bool buildOrUpdate(const DynamicMeshSource& source,
                       const vgeo::BuildOptions& options={}) {
        if(source.stableId==0 || !source.geometry ||
           source.geometry->vertices.size()<3 ||
           source.geometry->indices.size()<3 ||
           source.geometry->indices.size()%3!=0 ||
           source.geometry->revision!=source.geometryRevision) return false;

        Entry& entry=entries_[source.stableId];
        if(entry.valid&&entry.revision==source.geometryRevision&&
           entry.geometry.get()==source.geometry.get()&&
           entry.options.clusterTriangles==options.clusterTriangles&&
           entry.options.groupSize==options.groupSize) return false;

        // Multiple scene objects may share the same immutable geometry
        // snapshot. Build its virtual hierarchy once and let each object keep
        // independent camera selection/history state around the shared mesh.
        const SharedMeshKey sharedKey{
            source.geometry.get(), source.geometryRevision,
            options.clusterTriangles, options.groupSize};
        std::shared_ptr<const vgeo::VirtualMesh> sharedMesh;
        auto shared=sharedMeshes_.find(sharedKey);
        if(shared!=sharedMeshes_.end())
            sharedMesh=shared->second.lock();

        if(!sharedMesh) {
            for(std::uint32_t index:source.geometry->indices)
                if(index>=source.geometry->vertices.size()) return false;
            std::vector<vgeo::V3> converted;
            converted.reserve(source.geometry->vertices.size());
            for(const Vec3& vertex : source.geometry->vertices)
                converted.push_back({static_cast<float>(vertex.x),
                                     static_cast<float>(vertex.y),
                                     static_cast<float>(vertex.z)});
            auto mesh=std::make_shared<vgeo::VirtualMesh>();
            mesh->build(converted,source.geometry->indices,options);
            if(mesh->clusters().empty()) return false;
            sharedMesh=std::move(mesh);
            sharedMeshes_[sharedKey]=sharedMesh;
            ++rebuiltMeshes_;
        }

        entry.mesh=std::move(sharedMesh);
        entry.geometry=source.geometry;
        entry.revision=source.geometryRevision;
        entry.options=options;
        entry.valid=true;
        entry.lastSelectionKey=0;
        entry.selectedClusters.clear();
        entry.selectionStats={};
        ++entry.selectionRevision;
        entry.expandedValid=false;
        entry.expandedPositions.clear();
        entry.expandedIndices.clear();

        // Weak entries cost only key storage. Prune expired keys periodically
        // so pointer reuse cannot grow the lookup table without bound.
        if(sharedMeshes_.size()>entries_.size()*2u+64u) {
            for(auto it=sharedMeshes_.begin();it!=sharedMeshes_.end();) {
                if(it->second.expired()) it=sharedMeshes_.erase(it);
                else ++it;
            }
        }
        return true;
    }

    bool select(const DynamicMeshSource& source,const vgeo::View& view,
                std::uint32_t triangleBudget,DynamicMeshSelection& out,
                bool includeSourceIndices=true) {
        auto found=entries_.find(source.stableId);
        if(!source.geometry || found==entries_.end()||!found->second.valid||
           found->second.revision!=source.geometryRevision ||
           found->second.geometry.get()!=source.geometry.get() ||
           source.geometry->revision!=source.geometryRevision)return false;
        Entry& entry=found->second;
        vgeo::View localView;
        if (!makeLocalView(source, view, localView)) return false;
        const std::uint64_t key=selectionKey(localView,triangleBudget);
        if(entry.lastSelectionKey!=key){
            entry.mesh->select(localView,triangleBudget,entry.selectedClusters,
                               entry.selectionStats);
            entry.lastSelectionKey=key;
            ++entry.selectionRevision;
        }
        out.stableId=source.stableId;
        out.geometryRevision=source.geometryRevision;
        out.selectionRevision=entry.selectionRevision;
        out.selectedClusters=entry.selectedClusters;
        out.sourceIndices.clear();
        if (includeSourceIndices) {
            entry.mesh->appendIndices(entry.selectedClusters,out.sourceIndices);
        }
        out.stats=entry.selectionStats;
        out.valid=!out.selectedClusters.empty() &&
            (!includeSourceIndices || !out.sourceIndices.empty());
        return out.valid;
    }

    bool extractSelectedLocalGeometry(
        const DynamicMeshSource& source,
        const DynamicMeshSelection& selection,
        std::vector<Vec3>& positions,
        std::vector<std::uint32_t>& indices) const {
        auto found = entries_.find(source.stableId);
        if (!selection.valid || !source.geometry || found == entries_.end() ||
            !found->second.valid ||
            found->second.revision != source.geometryRevision ||
            found->second.geometry.get() != source.geometry.get() ||
            selection.stableId != source.stableId ||
            selection.geometryRevision != source.geometryRevision ||
            selection.selectionRevision != found->second.selectionRevision ||
            selection.selectedClusters != found->second.selectedClusters) {
            return false;
        }

        const Entry& entry = found->second;
        std::vector<std::uint32_t> selectedSourceIndices;
        if (!selection.sourceIndices.empty()) {
            selectedSourceIndices = selection.sourceIndices;
        } else {
            entry.mesh->appendIndices(selection.selectedClusters,
                                      selectedSourceIndices);
        }
        if (selectedSourceIndices.size() < 3 ||
            selectedSourceIndices.size() % 3 != 0) {
            return false;
        }
        const auto& baseVertices = entry.mesh->positions();

        // Reuse a generation-stamped remap table. A cache miss for a new LOD
        // should touch only selected source vertices, not zero the entire
        // source-mesh-sized table on every extraction.
        remapScratch_.resize(baseVertices.size());
        remapStamps_.resize(baseVertices.size(), 0u);
        ++remapGeneration_;
        if (remapGeneration_ == 0) {
            std::fill(remapStamps_.begin(), remapStamps_.end(), 0u);
            remapGeneration_ = 1u;
        }

        positions.clear();
        indices.clear();
        positions.reserve(std::min(baseVertices.size(),
                                    selectedSourceIndices.size()));
        indices.reserve(selectedSourceIndices.size());
        for (const std::uint32_t sourceIndex : selectedSourceIndices) {
            if (sourceIndex >= baseVertices.size()) return false;
            if (remapStamps_[sourceIndex] != remapGeneration_) {
                if (positions.size() >= std::numeric_limits<std::uint32_t>::max())
                    return false;
                const auto& vertex = baseVertices[sourceIndex];
                remapScratch_[sourceIndex] =
                    static_cast<std::uint32_t>(positions.size());
                remapStamps_[sourceIndex] = remapGeneration_;
                positions.emplace_back(vertex.x, vertex.y, vertex.z);
            }
            indices.push_back(remapScratch_[sourceIndex]);
        }
        return !positions.empty() && !indices.empty();
    }

    bool expandWorld(const DynamicMeshSource& source,
                     const DynamicMeshSelection& selection,
                     std::vector<Vec3>& positions,
                     std::vector<std::uint32_t>& indices) const {
        auto found=entries_.find(source.stableId);
        if(!selection.valid||!source.geometry||found==entries_.end()||
           !found->second.valid||found->second.revision!=source.geometryRevision||
           found->second.geometry.get()!=source.geometry.get()||
           selection.stableId!=source.stableId||
           selection.geometryRevision!=source.geometryRevision||
           selection.selectionRevision!=found->second.selectionRevision||
           selection.sourceIndices.size()%3!=0)return false;
        const Entry& entry=found->second;
        std::uint64_t key=0x455850414E444544ull;
        const auto addDouble=[&](double value) {
            std::uint64_t bits=0;
            static_assert(sizeof(bits)==sizeof(value));
            std::memcpy(&bits,&value,sizeof(bits));
            key=mix(key,bits);
        };
        addDouble(source.position.x);addDouble(source.position.y);addDouble(source.position.z);
        addDouble(source.scale.x);addDouble(source.scale.y);addDouble(source.scale.z);
        const Quat rotation=source.orientation.normalized();
        addDouble(rotation.w);addDouble(rotation.x);addDouble(rotation.y);addDouble(rotation.z);
        key=mix(key,selection.selectionRevision);
        if(!entry.expandedValid || entry.expandedKey!=key) {
            const auto& baseVertices=entry.mesh->positions();
            std::vector<std::uint32_t> remap(baseVertices.size(),
                std::numeric_limits<std::uint32_t>::max());
            std::vector<Vec3> expandedPositions;
            std::vector<std::uint32_t> expandedIndices;
            expandedIndices.reserve(selection.sourceIndices.size());
            for(std::uint32_t original:selection.sourceIndices) {
                if(original>=baseVertices.size()) return false;
                if(remap[original]==std::numeric_limits<std::uint32_t>::max()) {
                    const auto& p=baseVertices[original];
                    const Vec3 local(p.x*source.scale.x,p.y*source.scale.y,p.z*source.scale.z);
                    const Vec3 rotated=rotation.rotate(local);
                    remap[original]=static_cast<std::uint32_t>(expandedPositions.size());
                    expandedPositions.emplace_back(source.position.x+rotated.x,
                        source.position.y+rotated.y,source.position.z+rotated.z);
                }
                expandedIndices.push_back(remap[original]);
            }
            entry.expandedPositions=std::move(expandedPositions);
            entry.expandedIndices=std::move(expandedIndices);
            entry.expandedKey=key;
            entry.expandedValid=true;
        }
        if(positions.size()>std::numeric_limits<std::uint32_t>::max()-
            entry.expandedPositions.size()) return false;
        const std::uint32_t base=static_cast<std::uint32_t>(positions.size());
        positions.insert(positions.end(),entry.expandedPositions.begin(),entry.expandedPositions.end());
        indices.reserve(indices.size()+entry.expandedIndices.size());
        for(std::uint32_t index:entry.expandedIndices) indices.push_back(base+index);
        return true;
    }

    bool erase(std::uint64_t stableId){
        const bool erased=entries_.erase(stableId)!=0;
        if(sharedMeshes_.size()>entries_.size()*2u+64u) {
            for(auto it=sharedMeshes_.begin();it!=sharedMeshes_.end();) {
                if(it->second.expired()) it=sharedMeshes_.erase(it);
                else ++it;
            }
        }
        return erased;
    }
    void clear(){entries_.clear();sharedMeshes_.clear();}
    std::size_t size()const noexcept{return entries_.size();}
    DynamicGeometryStats stats() const noexcept {
        DynamicGeometryStats result;
        result.cachedMeshes = entries_.size();
        result.rebuiltMeshes = rebuiltMeshes_;
        // The weak shared-mesh table contains one key per geometry revision
        // and build-options tuple, so it already enumerates unique hierarchies.
        // Locking weak_ptrs avoids allocating a temporary set every frame.
        for (const auto& shared : sharedMeshes_) {
            if (const auto mesh = shared.second.lock())
                result.sourceTriangles += mesh->sourceTriangleCount();
        }
        for (const auto& item : entries_) {
            if (item.second.valid)
                result.selectedTriangles += item.second.selectionStats.triangles;
        }
        return result;
    }

private:
    static bool makeLocalView(
        const DynamicMeshSource& source,
        const vgeo::View& worldView,
        vgeo::View& localView) noexcept {
        const double sx = source.scale.x;
        const double sy = source.scale.y;
        const double sz = source.scale.z;
        const double minScale = std::min({std::abs(sx), std::abs(sy), std::abs(sz)});
        const double maxScale = std::max({std::abs(sx), std::abs(sy), std::abs(sz)});
        if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz) ||
            !std::isfinite(minScale) || !std::isfinite(maxScale) ||
            minScale <= 1e-8 || maxScale <= 1e-8) {
            return false;
        }

        const Quat inverseRotation = source.orientation.normalized().inverse();
        const Vec3 cameraDelta(
            static_cast<double>(worldView.cameraPosition.x) - source.position.x,
            static_cast<double>(worldView.cameraPosition.y) - source.position.y,
            static_cast<double>(worldView.cameraPosition.z) - source.position.z);
        const Vec3 cameraRotated = inverseRotation.rotate(cameraDelta);
        const double focalScale = maxScale / minScale;

        localView = worldView;
        localView.cameraPosition = {
            static_cast<float>(cameraRotated.x / sx),
            static_cast<float>(cameraRotated.y / sy),
            static_cast<float>(cameraRotated.z / sz)};
        // A non-uniform transform can enlarge geometry and reduce local
        // camera distance in different directions. The condition-number
        // factor is conservative; uniform scaling remains exact.
        localView.focalPixels = static_cast<float>(
            static_cast<double>(worldView.focalPixels) * focalScale);
        // World-space depth can contract by minScale along the most
        // compressed axis. Increase the local near plane conservatively.
        localView.nearPlane = static_cast<float>(
            static_cast<double>(worldView.nearPlane) / minScale);

        if (worldView.useFrustum) {
            for (std::size_t index = 0; index < worldView.frustum.size(); ++index) {
                const auto& plane = worldView.frustum[index];
                const Vec3 worldNormal(plane[0], plane[1], plane[2]);
                const Vec3 rotatedNormal = inverseRotation.rotate(worldNormal);
                const Vec3 localNormal(
                    rotatedNormal.x * sx,
                    rotatedNormal.y * sy,
                    rotatedNormal.z * sz);
                const double localD =
                    static_cast<double>(plane[3]) +
                    worldNormal.x * source.position.x +
                    worldNormal.y * source.position.y +
                    worldNormal.z * source.position.z;
                const double normalLength = std::sqrt(
                    localNormal.x * localNormal.x +
                    localNormal.y * localNormal.y +
                    localNormal.z * localNormal.z);
                if (!std::isfinite(normalLength) || normalLength <= 1e-12 ||
                    !std::isfinite(localD)) {
                    return false;
                }
                localView.frustum[index] = {
                    static_cast<float>(localNormal.x / normalLength),
                    static_cast<float>(localNormal.y / normalLength),
                    static_cast<float>(localNormal.z / normalLength),
                    static_cast<float>(localD / normalLength)};
            }
        }
        return std::isfinite(localView.cameraPosition.x) &&
            std::isfinite(localView.cameraPosition.y) &&
            std::isfinite(localView.cameraPosition.z) &&
            std::isfinite(localView.focalPixels) &&
            std::isfinite(localView.nearPlane) &&
            localView.focalPixels >= 0.0f &&
            localView.nearPlane > 0.0f;
    }

    static std::uint64_t mix(std::uint64_t h,std::uint64_t v)noexcept{
        v^=v>>30;v*=0xBF58476D1CE4E5B9ull;v^=v>>27;
        v*=0x94D049BB133111EBull;v^=v>>31;
        return h^(v+0x9E3779B97F4A7C15ull+(h<<6)+(h>>2));
    }
    static std::uint64_t selectionKey(const vgeo::View& view,
                                      std::uint32_t budget)noexcept{
        std::uint64_t h=0x44594E5647454F31ull;
        const auto addFloat=[&](float f){
            std::uint32_t bits=0;static_assert(sizeof(bits)==sizeof(f));
            std::memcpy(&bits,&f,sizeof(bits));h=mix(h,bits);
        };
        addFloat(view.cameraPosition.x);addFloat(view.cameraPosition.y);
        addFloat(view.cameraPosition.z);addFloat(view.focalPixels);
        addFloat(view.pixelErrorThreshold);addFloat(view.nearPlane);
        for(const auto& plane:view.frustum)for(float v:plane)addFloat(v);
        h=mix(h,view.useFrustum?1:0);h=mix(h,budget);return h;
    }
    std::unordered_map<std::uint64_t,Entry> entries_;
    std::unordered_map<SharedMeshKey,
        std::weak_ptr<const vgeo::VirtualMesh>,SharedMeshKeyHash> sharedMeshes_;
    mutable std::vector<std::uint32_t> remapScratch_;
    mutable std::vector<std::uint32_t> remapStamps_;
    mutable std::uint32_t remapGeneration_=0;
    std::size_t rebuiltMeshes_=0;
};

} // namespace rpge::render
