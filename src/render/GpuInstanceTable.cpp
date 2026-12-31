#include "render/GpuInstanceTable.h"
#include "render/RenderSnapshot.h"

#include <algorithm>

namespace rpge::render {

GpuInstanceTable::SyncStats GpuInstanceTable::syncFromSnapshot(
    const RenderSnapshot& snapshot,
    InstanceTransformHistory& history) {
    history.beginFrame();
    if (++syncEpoch_ == 0) {
        std::fill(seenEpochs_.begin(), seenEpochs_.end(), 0);
        syncEpoch_ = 1;
    }

    SyncStats stats;
    for (const RenderPropSnapshot& prop : snapshot.props) {
        if (prop.stableId == 0) continue;
        const auto prior = slots_.find(prop.stableId);
        if (prior != slots_.end() &&
            seenEpochs_[prior->second] == syncEpoch_) {
            ++stats.duplicates;
            continue;
        }

        // Stationary-object fast path: preserve the packed current matrix and
        // advance previousWorldFromLocal exactly once after a successful frame.
        // This prevents stale motion vectors when an object stops moving.
        if (prior != slots_.end() &&
            sourceInstanceRevisions_[prior->second] == prop.instanceRevision) {
            const std::uint32_t slot = prior->second;
            auto& packed = gpu_[slot];
            InstanceMatrix current{};
            std::copy(std::begin(packed.worldFromLocal),
                      std::end(packed.worldFromLocal), current.begin());
            if (std::memcmp(packed.previousWorldFromLocal, current.data(),
                            sizeof(packed.previousWorldFromLocal)) != 0) {
                std::copy(current.begin(), current.end(),
                          packed.previousWorldFromLocal);
                markSlotChanged(slot);
            }
            seenEpochs_[slot] = syncEpoch_;
            history.stageMatrix(prop.stableId, current);
            ++stats.unchanged;
            continue;
        }

        Record record;
        record.stableId = prop.stableId;
        record.transform.position = prop.center;
        record.transform.orientation = prop.orientation;
        record.transform.scale = prop.size;
        record.colorAlpha[0] = prop.color[0];
        record.colorAlpha[1] = prop.color[1];
        record.colorAlpha[2] = prop.color[2];
        record.colorAlpha[3] = prop.surfaceMaterial.opacity;
        record.indirectRoom[3] = static_cast<float>(prop.room);
        record.pbrProperties[0] = prop.surfaceMaterial.roughness;
        record.pbrProperties[1] = prop.surfaceMaterial.metallic;
        record.pbrProperties[2] = prop.surfaceMaterial.ambientOcclusion;
        record.surfaceEffects[0] = prop.surfaceMaterial.heightScale;
        record.surfaceEffects[1] = prop.surfaceMaterial.opacity;
        record.surfaceEffects[2] = prop.surfaceMaterial.transmission;
        record.surfaceEffects[3] =
            prop.surfaceMaterial.alphaMasked ? 1.0f : 0.0f;

        const InstanceMatrix current = makeInstanceMatrix(record.transform);
        const auto temporal = history.resolveMatrix(prop.stableId, current);
        history.stageMatrix(prop.stableId, current);
        record.previous = temporal.previous;
        const UpsertResult result = upsert(record);
        if (result.firstInstance == InvalidSlot) continue;
        seenEpochs_[result.firstInstance] = syncEpoch_;
        sourceInstanceRevisions_[result.firstInstance] = prop.instanceRevision;
        if (result.inserted) ++stats.inserted;
        else if (result.changed) ++stats.updated;
        else ++stats.unchanged;
    }

    // Swap-remove unseen entries without allocating a temporary set/vector.
    // Do not advance i after erasure: the former tail now occupies this slot.
    std::size_t i = 0;
    while (i < gpu_.size()) {
        if (seenEpochs_[i] == syncEpoch_) {
            ++i;
            continue;
        }
        erase(stableIds_[i]);
        ++stats.removed;
    }
    stats.instanceCount = gpu_.size();
    return stats;
}

} // namespace rpge::render
