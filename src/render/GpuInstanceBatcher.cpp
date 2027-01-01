#include "render/GpuInstanceBatcher.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace rpge::render {

GpuInstanceBatchKey GpuInstanceBatcher::makeKey(
    const RenderPropSnapshot& prop) noexcept {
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
        if (!prop.geometry) key.uniqueIdentity = prop.stableId;
    }
    return key;
}

bool GpuInstanceBatcher::keyLess(
    const GpuInstanceBatchKey& a,
    const GpuInstanceBatchKey& b) noexcept {
    if (a.primitive != b.primitive) return a.primitive < b.primitive;
    if (a.room != b.room) return a.room < b.room;
    if (a.translucent != b.translucent)
        return a.translucent < b.translucent;
    if (a.geometryRevision != b.geometryRevision)
        return a.geometryRevision < b.geometryRevision;
    if (a.geometryIdentity != b.geometryIdentity)
        return a.geometryIdentity < b.geometryIdentity;
    return a.uniqueIdentity < b.uniqueIdentity;
}

const GpuInstanceBatcher::Frame& GpuInstanceBatcher::build(
    const RenderSnapshot& snapshot,
    InstanceTransformHistory& history) {
    frame_.instances.clear();
    frame_.batches.clear();
    pending_.clear();
    frame_.frameId = snapshot.frameId;
    frame_.stats = {};
    frame_.stats.sourceProps = snapshot.props.size();

    history.beginFrame();
    pending_.reserve(snapshot.props.size());
    frame_.instances.reserve(snapshot.props.size());
    frame_.batches.reserve(snapshot.props.size());

    std::unordered_set<std::uint64_t> seen;
    seen.reserve(snapshot.props.size());

    for (const RenderPropSnapshot& prop : snapshot.props) {
        if (prop.stableId == 0 ||
            prop.room < 0 || prop.room >= 32) {
            ++frame_.stats.skippedInvalid;
            continue;
        }
        if (!seen.insert(prop.stableId).second) {
            ++frame_.stats.duplicateStableIds;
            continue;
        }

        InstanceTransform transform;
        transform.position = prop.center;
        transform.orientation = prop.orientation;
        transform.scale = prop.size;
        const InstanceMatrix current = makeInstanceMatrix(transform);
        const auto temporal = history.resolveMatrix(prop.stableId, current);
        history.stageMatrix(prop.stableId, current);

        Pending item;
        item.key = makeKey(prop);
        item.stableId = prop.stableId;
        auto& record = item.record;
        std::copy(current.begin(), current.end(), record.worldFromLocal);
        std::copy(temporal.previous.begin(), temporal.previous.end(),
                  record.previousWorldFromLocal);

        record.colorAlpha[0] = prop.color[0];
        record.colorAlpha[1] = prop.color[1];
        record.colorAlpha[2] = prop.color[2];
        record.colorAlpha[3] = prop.surfaceMaterial.opacity;

        // Vertex templates use roomId=-1; adding room+1 produces the actual
        // room ID in render_instanced.vert.
        record.indirectRoom[3] = static_cast<float>(prop.room + 1);
        record.pbrProperties[0] = static_cast<float>(prop.surfaceMaterial.roughness);
        record.pbrProperties[1] = static_cast<float>(prop.surfaceMaterial.metallic);
        record.pbrProperties[2] = static_cast<float>(prop.surfaceMaterial.ambientOcclusion);
        record.surfaceEffects[0] = static_cast<float>(prop.surfaceMaterial.heightScale);
        record.surfaceEffects[1] = static_cast<float>(prop.surfaceMaterial.opacity);
        record.surfaceEffects[2] = static_cast<float>(prop.surfaceMaterial.transmission);
        record.surfaceEffects[3] = prop.surfaceMaterial.alphaMasked ? 1.0f : 0.0f;
        pending_.push_back(std::move(item));
    }

    std::sort(pending_.begin(), pending_.end(),
        [](const Pending& a, const Pending& b) {
            if (keyLess(a.key, b.key)) return true;
            if (keyLess(b.key, a.key)) return false;
            return a.stableId < b.stableId;
        });

    for (const Pending& item : pending_) {
        const std::uint32_t slot =
            static_cast<std::uint32_t>(frame_.instances.size());
        frame_.instances.push_back(item.record);

        if (frame_.batches.empty() ||
            !(frame_.batches.back().key == item.key)) {
            GpuInstanceBatch batch;
            batch.key = item.key;
            batch.firstInstance = slot;
            batch.instanceCount = 1;
            frame_.batches.push_back(batch);
        } else {
            ++frame_.batches.back().instanceCount;
        }
    }

    frame_.stats.instances = frame_.instances.size();
    frame_.stats.batches = frame_.batches.size();
    return frame_;
}

} // namespace rpge::render
