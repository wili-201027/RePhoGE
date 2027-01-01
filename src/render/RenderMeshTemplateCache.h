#pragma once

#include "render/VulkanRendererTypes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <iterator>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rpge::render {

// A mesh template is local-space vertex data, independent of object transform,
// color and material. Built-in primitive keys can be shared by every object;
// custom mesh keys include stable identity, geometry revision and LOD revision.
struct RenderMeshTemplateKey {
    std::uint8_t primitive = 0;
    std::uint64_t stableId = 0;
    std::uint64_t geometryRevision = 0;
    std::uintptr_t geometryIdentity = 0;
    std::uint64_t detailRevision = 0;

    friend bool operator==(const RenderMeshTemplateKey& a,
                           const RenderMeshTemplateKey& b) noexcept {
        return a.primitive == b.primitive &&
               a.stableId == b.stableId &&
               a.geometryRevision == b.geometryRevision &&
               a.geometryIdentity == b.geometryIdentity &&
               a.detailRevision == b.detailRevision;
    }
};

struct RenderMeshTemplateKeyHash {
    std::size_t operator()(const RenderMeshTemplateKey& key) const noexcept {
        std::uint64_t h = 0x524D544341434845ull;
        const auto mix = [](std::uint64_t x) {
            x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
            x ^= x >> 27; x *= 0x94D049BB133111EBull;
            return x ^ (x >> 31);
        };
        const auto add = [&](std::uint64_t value) {
            h ^= mix(value + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2));
        };
        add(key.primitive);
        add(key.stableId);
        add(key.geometryRevision);
        add(static_cast<std::uint64_t>(key.geometryIdentity));
        add(key.detailRevision);
        return static_cast<std::size_t>(h);
    }
};

struct RenderMeshTemplateStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t builds = 0;
    std::uint64_t evictions = 0;
    std::size_t entries = 0;
    std::size_t residentBytes = 0;
};

class RenderMeshTemplateCache {
public:
    using VertexArray = std::vector<VulkanRendererInternal::Vertex>;

    explicit RenderMeshTemplateCache(std::size_t byteBudget = 32u * 1024u * 1024u)
        : byteBudget_(byteBudget) {}

    template <class Factory>
    std::shared_ptr<const VertexArray> getOrCreate(
        const RenderMeshTemplateKey& key, Factory&& factory) {
        auto found = entries_.find(key);
        if (found != entries_.end()) {
            found->second.lastUse = ++clock_;
            ++stats_.hits;
            return found->second.vertices;
        }

        ++stats_.misses;
        auto vertices = std::make_shared<VertexArray>();
        std::forward<Factory>(factory)(*vertices);
        ++stats_.builds;

        const std::size_t bytes = vertices->size() * sizeof(VertexArray::value_type);
        if (byteBudget_ == 0 || bytes > byteBudget_) return vertices;

        while (!entries_.empty() && residentBytes_ > byteBudget_ - bytes) {
            auto oldest = entries_.begin();
            for (auto it = std::next(entries_.begin()); it != entries_.end(); ++it) {
                if (it->second.lastUse < oldest->second.lastUse) oldest = it;
            }
            residentBytes_ -= oldest->second.bytes;
            entries_.erase(oldest);
            ++stats_.evictions;
        }

        Entry entry;
        entry.vertices = vertices;
        entry.bytes = bytes;
        entry.lastUse = ++clock_;
        entries_.emplace(key, std::move(entry));
        residentBytes_ += bytes;
        return vertices;
    }

    void clear() noexcept {
        entries_.clear();
        residentBytes_ = 0;
        clock_ = 0;
        stats_ = {};
    }

    void setByteBudget(std::size_t bytes) {
        byteBudget_ = bytes;
        while (!entries_.empty() && residentBytes_ > byteBudget_) {
            auto oldest = entries_.begin();
            for (auto it = std::next(entries_.begin()); it != entries_.end(); ++it) {
                if (it->second.lastUse < oldest->second.lastUse) oldest = it;
            }
            residentBytes_ -= oldest->second.bytes;
            entries_.erase(oldest);
            ++stats_.evictions;
        }
    }

    std::size_t byteBudget() const noexcept { return byteBudget_; }

    // Reset per-frame counters without evicting templates or resetting LRU age.
    void resetFrameCounters() noexcept {
        stats_.hits = 0;
        stats_.misses = 0;
        stats_.builds = 0;
        stats_.evictions = 0;
    }

    RenderMeshTemplateStats stats() const noexcept {
        RenderMeshTemplateStats result = stats_;
        result.entries = entries_.size();
        result.residentBytes = residentBytes_;
        return result;
    }

private:
    struct Entry {
        std::shared_ptr<const VertexArray> vertices;
        std::size_t bytes = 0;
        std::uint64_t lastUse = 0;
    };

    std::unordered_map<RenderMeshTemplateKey, Entry, RenderMeshTemplateKeyHash>
        entries_;
    std::size_t byteBudget_ = 0;
    std::size_t residentBytes_ = 0;
    std::uint64_t clock_ = 0;
    RenderMeshTemplateStats stats_;
};

} // namespace rpge::render
