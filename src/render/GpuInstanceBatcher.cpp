#include "render/GpuInstanceBatcher.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace rpge::render {

namespace {
float instanceHashUnit(float x, float y, float z) noexcept {
    const float value =
        std::sin(x * 127.1f + y * 311.7f + z * 74.7f) * 43758.5453f;
    return value - std::floor(value);
}
}

GpuInstanceBatchKey GpuInstanceBatcher::makeKey(
    const RenderPropSnapshot& prop,
    std::uint64_t sourceOrder,
    std::uint64_t detailRevision) {
    GpuInstanceBatchKey key;
    key.primitive = prop.primitive;
    key.room = prop.room;
    key.translucent = prop.surfaceMaterial.opacity < 0.999f ||
        prop.surfaceMaterial.transmission > 0.0f;

    // Built-in box/sphere/cylinder/cone geometry is shared by primitive.
    // Triangle/polygon/custom meshes are grouped only when they share the
    // same immutable geometry object and revision.
    constexpr std::uint8_t FirstCustomPrimitive = 4;
    if (prop.primitive >= FirstCustomPrimitive) {
        key.geometryRevision = prop.geometryRevision;
        key.geometryIdentity = reinterpret_cast<std::uintptr_t>(
            prop.geometry.get());
        key.detailRevision = detailRevision;
        // Shared immutable geometry may batch across multiple objects. If the
        // snapshot has no immutable payload, isolate the object by stable ID.
        if (!prop.geometry) key.uniqueIdentity = prop.stableId;
    }

    // Transparent objects cannot be reordered or combined safely: preserve
    // source order and force one instance per draw batch.
    if (key.translucent) {
        key.translucentOrder = sourceOrder;
        key.uniqueIdentity = prop.stableId;
    }

    return key;
}

bool GpuInstanceBatcher::keyLess(
    const GpuInstanceBatchKey& a,
    const GpuInstanceBatchKey& b) noexcept {
    if (a.room != b.room) return a.room < b.room;
    if (a.translucent != b.translucent)
        return a.translucent < b.translucent;
    if (a.translucent) {
        if (a.translucentOrder != b.translucentOrder)
            return a.translucentOrder < b.translucentOrder;
        return a.uniqueIdentity < b.uniqueIdentity;
    }
    if (a.primitive != b.primitive) return a.primitive < b.primitive;
    if (a.geometryRevision != b.geometryRevision)
        return a.geometryRevision < b.geometryRevision;
    if (a.geometryIdentity != b.geometryIdentity)
        return a.geometryIdentity < b.geometryIdentity;
    if (a.detailRevision != b.detailRevision)
        return a.detailRevision < b.detailRevision;
    if (a.uniqueIdentity != b.uniqueIdentity)
        return a.uniqueIdentity < b.uniqueIdentity;
    return false;
}

void GpuInstanceBatcher::build(
    const RenderSnapshot& snapshot,
    InstanceTransformHistory& history,
    Frame& output,
    const std::array<Vec3, 10>* roomIndirectRadiance,
    bool includeTranslucent,
    std::uint32_t primitiveMask,
    const std::unordered_map<std::uint64_t, std::uint64_t>*
        meshSelectionRevisions) {
    output.instances.clear();
    output.instanceStableIds.clear();
    output.instanceRevisions.clear();
    output.batches.clear();
    output.geometryLeases.clear();
    pending_.clear();
    seenStableIds_.clear();
    retainedGeometry_.clear();
    output.frameId = snapshot.frameId;
    output.stats = {};
    output.stats.sourceProps = snapshot.props.size();

    history.beginFrame();
    pending_.reserve(snapshot.props.size());
    order_.reserve(snapshot.props.size());
    output.instances.reserve(snapshot.props.size());
    output.instanceStableIds.reserve(snapshot.props.size());
    output.instanceRevisions.reserve(snapshot.props.size());
    output.batches.reserve(snapshot.props.size());
    output.geometryLeases.reserve(snapshot.props.size());
    seenStableIds_.reserve(snapshot.props.size());
    retainedGeometry_.reserve(snapshot.props.size());

    std::uint64_t sourceOrder = 0;
    for (const RenderPropSnapshot& prop : snapshot.props) {
        const std::uint64_t currentOrder = sourceOrder++;
        if (prop.stableId == 0 ||
            prop.room < 0 || prop.room >= 10 ||
            pending_.size() >= UINT32_MAX) {
            ++output.stats.skippedInvalid;
            continue;
        }
        const bool translucent =
            prop.surfaceMaterial.opacity < 0.999f ||
            prop.surfaceMaterial.transmission > 0.0f;
        if ((translucent && !includeTranslucent) ||
            prop.primitive >= 32u ||
            (primitiveMask & (1u << prop.primitive)) == 0u) {
            ++output.stats.skippedUnsupported;
            continue;
        }
        // Dynamic Mesh instances are admitted only when the caller prepared
        // a valid immutable LOD selection for this stable object in this frame.
        if (prop.primitive == 6u &&
            (!meshSelectionRevisions ||
             meshSelectionRevisions->find(prop.stableId) ==
                 meshSelectionRevisions->end())) {
            ++output.stats.skippedUnsupported;
            continue;
        }
        if (!seenStableIds_.insert(prop.stableId).second) {
            ++output.stats.duplicateStableIds;
            continue;
        }

        InstanceMatrix current{};
        auto cachedTransform = transformCache_.find(prop.stableId);
        if (cachedTransform != transformCache_.end() &&
            cachedTransform->second.revision == prop.instanceRevision) {
            current = cachedTransform->second.worldFromLocal;
            cachedTransform->second.lastSeenFrame = snapshot.frameId;
            ++output.stats.transformCacheHits;
        } else {
            InstanceTransform transform;
            transform.position = prop.center;
            transform.orientation = prop.orientation;
            transform.scale = prop.size;
            switch (prop.primitive) {
            case 1: { // Sphere: previous renderer uses a uniform max-dimension radius.
                const double diameter = std::max({
                    std::abs(prop.size.x), std::abs(prop.size.y),
                    std::abs(prop.size.z)});
                transform.scale = Vec3(diameter, diameter, diameter);
                transform.orientation = Quat::identity();
                break;
            }
            case 2: // Cylinder
            case 3: { // Cone
                const double radial = std::max(
                    std::abs(prop.size.x), std::abs(prop.size.z));
                transform.scale = Vec3(radial, std::abs(prop.size.y), radial);
                transform.orientation = Quat::identity();
                break;
            }
            default:
                break;
            }
            current = makeInstanceMatrix(transform);
            CachedTransform entry;
            entry.revision = prop.instanceRevision;
            entry.lastSeenFrame = snapshot.frameId;
            entry.worldFromLocal = current;
            transformCache_[prop.stableId] = entry;
            ++output.stats.transformRebuilds;
        }
        const auto temporal = history.resolveMatrix(prop.stableId, current);
        history.stageMatrix(prop.stableId, current);

        Pending item;
        std::uint64_t detailRevision = 0;
        if (meshSelectionRevisions && prop.primitive == 6u) {
            const auto selection = meshSelectionRevisions->find(prop.stableId);
            if (selection != meshSelectionRevisions->end())
                detailRevision = selection->second;
        }
        item.key = makeKey(prop, currentOrder, detailRevision);
        item.stableId = prop.stableId;
        item.instanceRevision = prop.instanceRevision;
        if (prop.geometry &&
            retainedGeometry_.insert(prop.geometry.get()).second) {
            output.geometryLeases.push_back(prop.geometry);
        }
        auto& record = item.record;
        std::copy(current.begin(), current.end(), record.worldFromLocal);
        std::copy(temporal.previous.begin(), temporal.previous.end(),
                  record.previousWorldFromLocal);

        record.colorAlpha[0] = prop.color[0];
        record.colorAlpha[1] = prop.color[1];
        record.colorAlpha[2] = prop.color[2];
        // render.frag multiplies alpha by surfaceEffects.y; keep this factor
        // neutral to avoid applying opacity twice.
        record.colorAlpha[3] = 1.0f;

        // Vertex templates use roomId=-1; adding room+1 produces the actual
        // room ID in render_instanced.vert.
        record.indirectRoom[3] = static_cast<float>(prop.room + 1);
        if (roomIndirectRadiance) {
            constexpr float indirectGain = 3.0f;
            const Vec3& radiance = (*roomIndirectRadiance)[prop.room];
            record.indirectRoom[0] = indirectGain * prop.color[0] *
                static_cast<float>(radiance.x);
            record.indirectRoom[1] = indirectGain * prop.color[1] *
                static_cast<float>(radiance.y);
            record.indirectRoom[2] = indirectGain * prop.color[2] *
                static_cast<float>(radiance.z);
        }
        // MeshBuilder's neutral template defaults are roughness=0.82,
        // metallic=0 and AO=1.0. Store deltas because the shader adds the
        // instance data to template attributes.
        const float roughnessVariation = 0.72f + 0.28f * instanceHashUnit(
            static_cast<float>(prop.center.x),
            static_cast<float>(prop.center.y),
            static_cast<float>(prop.center.z));
        const float targetRoughness = std::clamp(
            static_cast<float>(prop.surfaceMaterial.roughness) *
                roughnessVariation,
            0.045f, 1.0f);
        record.pbrProperties[0] = targetRoughness - 0.82f;
        record.pbrProperties[1] = static_cast<float>(prop.surfaceMaterial.metallic);
        record.pbrProperties[2] = static_cast<float>(prop.surfaceMaterial.ambientOcclusion) - 1.0f;
        record.surfaceEffects[0] = static_cast<float>(prop.surfaceMaterial.heightScale);
        record.surfaceEffects[1] = static_cast<float>(prop.surfaceMaterial.opacity) - 1.0f;
        record.surfaceEffects[2] = static_cast<float>(prop.surfaceMaterial.transmission);
        record.surfaceEffects[3] = prop.surfaceMaterial.alphaMasked ? 1.0f : 0.0f;
        pending_.push_back(std::move(item));
    }

    // The pending sequence is stable for ordinary frames. Compare the full
    // layout (not a hash) so no collision can reuse an order for a different
    // set of batches. Instance transforms/materials may change without changing
    // this layout; room, primitive, geometry/LOD, transparency or transparent
    // source order changes invalidate it.
    bool orderCacheHit = sortCacheValid_ &&
        order_.size() == pending_.size() &&
        cachedLayoutStableIds_.size() == pending_.size() &&
        cachedLayoutKeys_.size() == pending_.size();
    if (orderCacheHit) {
        for (std::size_t i = 0; i < pending_.size(); ++i) {
            if (cachedLayoutStableIds_[i] != pending_[i].stableId ||
                !(cachedLayoutKeys_[i] == pending_[i].key)) {
                orderCacheHit = false;
                break;
            }
        }
    }

    if (orderCacheHit) {
        ++output.stats.sortCacheHits;
    } else {
        // Sort compact indices instead of Pending records: each Pending carries
        // a 208-byte GPU payload, so moving it repeatedly wastes CPU bandwidth.
        order_.resize(pending_.size());
        std::iota(order_.begin(), order_.end(), std::size_t{0});
        std::sort(order_.begin(), order_.end(),
            [this](std::size_t lhs, std::size_t rhs) {
                const Pending& a = pending_[lhs];
                const Pending& b = pending_[rhs];
                if (keyLess(a.key, b.key)) return true;
                if (keyLess(b.key, a.key)) return false;
                return a.stableId < b.stableId;
            });

        cachedLayoutStableIds_.resize(pending_.size());
        cachedLayoutKeys_.resize(pending_.size());
        for (std::size_t i = 0; i < pending_.size(); ++i) {
            cachedLayoutStableIds_[i] = pending_[i].stableId;
            cachedLayoutKeys_[i] = pending_[i].key;
        }
        sortCacheValid_ = true;
        ++output.stats.sortRebuilds;
    }

    for (const std::size_t pendingIndex : order_) {
        const Pending& item = pending_[pendingIndex];
        const std::uint32_t slot =
            static_cast<std::uint32_t>(output.instances.size());
        output.instances.push_back(item.record);
        output.instanceStableIds.push_back(item.stableId);
        output.instanceRevisions.push_back(item.instanceRevision);

        if (output.batches.empty() ||
            !(output.batches.back().key == item.key)) {
            GpuInstanceBatch batch;
            batch.key = item.key;
            batch.firstInstance = slot;
            batch.instanceCount = 1;
            output.batches.push_back(std::move(batch));
        } else {
            ++output.batches.back().instanceCount;
        }
    }

    output.stats.instances = output.instances.size();
    output.stats.batches = output.batches.size();

    // Prune stale entities only when the cache grows beyond the active scene
    // envelope, keeping the common stable-scene path free of a map-wide scan.
    const std::size_t cacheLimit = std::max<std::size_t>(
        256u, snapshot.props.size() * 2u);
    if (transformCache_.size() > cacheLimit) {
        for (auto it = transformCache_.begin(); it != transformCache_.end();) {
            if (it->second.lastSeenFrame != snapshot.frameId)
                it = transformCache_.erase(it);
            else
                ++it;
        }
    }
}

} // namespace rpge::render
