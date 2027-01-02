#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace rpge::render {

enum class PortalRenderQuality : std::uint8_t {
    Quarter = 0,
    Half = 1,
    Native = 2
};

struct PortalRenderBudgetConfig {
    std::uint32_t maxRecursionDepth = 3;
    std::uint32_t minProjectedPixels = 64;
    std::uint32_t nativeTaauMinPixels = 256 * 256;
    std::uint32_t halfResolutionMinPixels = 96 * 96;
    std::uint64_t maxRenderedPixels = 4ull * 1024ull * 1024ull;
};

struct PortalProjectedRect {
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
};

struct PortalViewCandidate {
    std::uint64_t rootCameraId = 0;
    std::vector<std::uint64_t> portalPath;
    std::uint32_t recursionDepth = 0;
    PortalProjectedRect projectedBounds{};
    std::uint64_t transformRevision = 0;
    std::uint64_t contentRevision = 0;
    std::uint64_t lightingRevision = 0;
};

struct PortalTargetSignature {
    std::uint64_t viewPathId = 0;
    std::uint64_t transformRevision = 0;
    std::uint64_t contentRevision = 0;
    std::uint64_t lightingRevision = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    PortalRenderQuality quality = PortalRenderQuality::Quarter;

    bool operator==(const PortalTargetSignature& other) const noexcept {
        return viewPathId == other.viewPathId &&
            transformRevision == other.transformRevision &&
            contentRevision == other.contentRevision &&
            lightingRevision == other.lightingRevision &&
            width == other.width && height == other.height &&
            quality == other.quality;
    }
};

struct PortalRenderPlanEntry {
    std::uint64_t viewPathId = 0;
    std::uint64_t temporalHistoryId = 0;
    std::uint64_t projectedPixels = 0;
    std::uint64_t allocatedPixels = 0;
    std::uint32_t targetWidth = 0;
    std::uint32_t targetHeight = 0;
    std::uint32_t recursionDepth = 0;
    PortalRenderQuality quality = PortalRenderQuality::Quarter;
    bool useNativeTaau = false;
    bool reuseTarget = false;
    bool valid = false;
    PortalTargetSignature signature{};
};

struct PortalRenderBudgetStats {
    std::uint32_t acceptedViews = 0;
    std::uint32_t culledByRecursion = 0;
    std::uint32_t culledByArea = 0;
    std::uint32_t culledByBudget = 0;
    std::uint32_t reusedTargets = 0;
    std::uint64_t projectedPixels = 0;
    std::uint64_t allocatedPixels = 0;
};

struct PortalRenderBudgetResult {
    std::vector<PortalRenderPlanEntry> entries;
    PortalRenderBudgetStats stats;
};

class PortalRenderBudgetPlanner {
public:
    explicit PortalRenderBudgetPlanner(PortalRenderBudgetConfig config = {})
        : config_(sanitize(config)) {}

    void setConfig(PortalRenderBudgetConfig config) noexcept {
        config_ = sanitize(config);
    }

    const PortalRenderBudgetConfig& config() const noexcept { return config_; }

    PortalRenderBudgetResult build(
        const std::vector<PortalViewCandidate>& candidates,
        std::uint32_t parentWidth,
        std::uint32_t parentHeight,
        const std::unordered_map<std::uint64_t, PortalTargetSignature>& cachedTargets = {}) const {
        PortalRenderBudgetResult result;
        if (parentWidth == 0 || parentHeight == 0)
            return result;

        result.entries.reserve(candidates.size());
        // Spend the frame budget on the largest visible apertures first.
        // Stable path ordering breaks ties so allocation decisions do not
        // flicker when candidates originate from an unordered scene container.
        std::vector<const PortalViewCandidate*> priority;
        priority.reserve(candidates.size());
        for (const PortalViewCandidate& candidate : candidates)
            priority.push_back(&candidate);
        const auto projectedArea = [parentWidth, parentHeight](const PortalViewCandidate* c) {
            const PortalProjectedRect r = clip(c->projectedBounds);
            if (!(r.maxX > r.minX) || !(r.maxY > r.minY)) return std::uint64_t{0};
            return static_cast<std::uint64_t>(std::ceil(
                (r.maxX-r.minX)*(r.maxY-r.minY)*
                static_cast<double>(parentWidth)*parentHeight));
        };
        std::stable_sort(priority.begin(), priority.end(),
            [&projectedArea](const PortalViewCandidate* a, const PortalViewCandidate* b) {
                const auto areaA = projectedArea(a), areaB = projectedArea(b);
                if (areaA != areaB) return areaA > areaB;
                if (a->rootCameraId != b->rootCameraId)
                    return a->rootCameraId < b->rootCameraId;
                return a->portalPath < b->portalPath;
            });
        for (const PortalViewCandidate* candidatePtr : priority) {
            const PortalViewCandidate& candidate = *candidatePtr;
            PortalRenderPlanEntry entry;
            entry.recursionDepth = candidate.recursionDepth;
            if (candidate.rootCameraId == 0 || candidate.portalPath.empty() ||
                candidate.recursionDepth > config_.maxRecursionDepth ||
                candidate.recursionDepth != candidate.portalPath.size()) {
                ++result.stats.culledByRecursion;
                result.entries.push_back(entry);
                continue;
            }

            const PortalProjectedRect rect = clip(candidate.projectedBounds);
            if (!(rect.maxX > rect.minX) || !(rect.maxY > rect.minY)) {
                ++result.stats.culledByArea;
                result.entries.push_back(entry);
                continue;
            }

            const double area = (rect.maxX - rect.minX) *
                                (rect.maxY - rect.minY);
            const auto projected = static_cast<std::uint64_t>(
                std::ceil(area * static_cast<double>(parentWidth) * parentHeight));
            if (projected < config_.minProjectedPixels) {
                ++result.stats.culledByArea;
                result.entries.push_back(entry);
                continue;
            }

            entry.viewPathId = makePathId(candidate.rootCameraId, candidate.portalPath);
            entry.temporalHistoryId = entry.viewPathId;
            entry.projectedPixels = projected;

            if (projected >= config_.nativeTaauMinPixels) {
                entry.quality = PortalRenderQuality::Native;
                entry.useNativeTaau = true;
            } else if (projected >= config_.halfResolutionMinPixels) {
                entry.quality = PortalRenderQuality::Half;
            } else {
                entry.quality = PortalRenderQuality::Quarter;
            }

            const std::uint32_t scale = entry.quality == PortalRenderQuality::Native
                ? 1u : entry.quality == PortalRenderQuality::Half ? 2u : 4u;
            const double width = (rect.maxX - rect.minX) * parentWidth / scale;
            const double height = (rect.maxY - rect.minY) * parentHeight / scale;
            entry.targetWidth = std::max(1u, static_cast<std::uint32_t>(std::ceil(width)));
            entry.targetHeight = std::max(1u, static_cast<std::uint32_t>(std::ceil(height)));
            entry.allocatedPixels =
                static_cast<std::uint64_t>(entry.targetWidth) * entry.targetHeight;

            if (entry.allocatedPixels > config_.maxRenderedPixels -
                std::min(config_.maxRenderedPixels, result.stats.allocatedPixels)) {
                ++result.stats.culledByBudget;
                result.entries.push_back(entry);
                continue;
            }

            entry.signature = PortalTargetSignature{
                entry.viewPathId,
                candidate.transformRevision,
                candidate.contentRevision,
                candidate.lightingRevision,
                entry.targetWidth,
                entry.targetHeight,
                entry.quality
            };
            const auto cached = cachedTargets.find(entry.viewPathId);
            entry.reuseTarget = cached != cachedTargets.end() &&
                                cached->second == entry.signature;
            entry.valid = true;

            ++result.stats.acceptedViews;
            if (entry.reuseTarget)
                ++result.stats.reusedTargets;
            result.stats.projectedPixels += projected;
            result.stats.allocatedPixels += entry.allocatedPixels;
            result.entries.push_back(entry);
        }
        return result;
    }

    static std::uint64_t makePathId(
        std::uint64_t rootCameraId,
        const std::vector<std::uint64_t>& portalPath) noexcept {
        // FNV-1a over the root camera and ordered stable portal IDs. This is
        // independent of container iteration order and distinguishes A->B
        // from B->A as well as different roots.
        std::uint64_t hash = 14695981039346656037ull;
        const auto append = [&hash](std::uint64_t value) {
            for (unsigned int i = 0; i < 8; ++i) {
                hash ^= static_cast<std::uint8_t>(value & 0xffu);
                hash *= 1099511628211ull;
                value >>= 8u;
            }
        };
        append(rootCameraId);
        append(static_cast<std::uint64_t>(portalPath.size()));
        for (const auto portalId : portalPath)
            append(portalId);
        return hash == 0 ? 1 : hash;
    }

private:
    static PortalProjectedRect clip(PortalProjectedRect rect) noexcept {
        if (!std::isfinite(rect.minX) || !std::isfinite(rect.minY) ||
            !std::isfinite(rect.maxX) || !std::isfinite(rect.maxY))
            return {};
        rect.minX = std::clamp(rect.minX, 0.0, 1.0);
        rect.minY = std::clamp(rect.minY, 0.0, 1.0);
        rect.maxX = std::clamp(rect.maxX, 0.0, 1.0);
        rect.maxY = std::clamp(rect.maxY, 0.0, 1.0);
        return rect;
    }

    static PortalRenderBudgetConfig sanitize(PortalRenderBudgetConfig config) noexcept {
        config.maxRecursionDepth = std::min(config.maxRecursionDepth, 32u);
        config.minProjectedPixels = std::max(1u, config.minProjectedPixels);
        config.halfResolutionMinPixels = std::max(
            config.minProjectedPixels, config.halfResolutionMinPixels);
        config.nativeTaauMinPixels = std::max(
            config.halfResolutionMinPixels, config.nativeTaauMinPixels);
        config.maxRenderedPixels = std::max<std::uint64_t>(1, config.maxRenderedPixels);
        return config;
    }

    PortalRenderBudgetConfig config_;
};

} // namespace rpge::render
