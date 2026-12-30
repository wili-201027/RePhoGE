#include "render/RenderGraph.h"

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <unordered_set>

namespace rpge::render {
namespace {
bool reads(GraphAccess a) noexcept { return a == GraphAccess::Read || a == GraphAccess::ReadWrite; }
bool writes(GraphAccess a) noexcept { return a == GraphAccess::Write || a == GraphAccess::ReadWrite; }
std::uint32_t family(GraphQueue q, const GraphQueueFamilies& f) noexcept {
    switch (q) {
    case GraphQueue::Graphics: return f.graphics;
    case GraphQueue::Compute: return f.compute;
    case GraphQueue::Transfer: return f.transfer;
    case GraphQueue::Host: return f.host;
    }
    return f.graphics;
}
bool addBytes(std::uint64_t& total, std::uint64_t amount) noexcept {
    if (amount > std::numeric_limits<std::uint64_t>::max() - total) return false;
    total += amount;
    return true;
}
bool alignUp(std::uint64_t value, std::uint64_t alignment, std::uint64_t& out) noexcept {
    if (alignment == 0) return false;
    const std::uint64_t remainder = value % alignment;
    const std::uint64_t padding = remainder == 0 ? 0 : alignment - remainder;
    if (padding > std::numeric_limits<std::uint64_t>::max() - value) return false;
    out = value + padding;
    return true;
}
}

GraphResourceId RenderGraph::createResource(std::string name, const GraphResourceDesc& input) {
    if (name.empty()) throw std::invalid_argument("RenderGraph resource name is empty");
    if (resources_.size() >= InvalidGraphId) throw std::length_error("RenderGraph resource ID space exhausted");
    if (std::any_of(resources_.begin(), resources_.end(),
        [&name](const Resource& r) { return r.name == name; }))
        throw std::invalid_argument("Duplicate RenderGraph resource: " + name);
    GraphResourceDesc desc = input;
    desc.imported = false;
    if (!desc.sizeBytes || !desc.alignment || !desc.memoryTypeBits)
        throw std::invalid_argument("Invalid RenderGraph resource memory requirements: " + name);
    if (!desc.transient) desc.aliasable = false;
    const auto id = static_cast<GraphResourceId>(resources_.size());
    resources_.push_back({std::move(name), desc});
    return id;
}

GraphResourceId RenderGraph::importResource(std::string name, const GraphResourceDesc& input) {
    if (name.empty()) throw std::invalid_argument("RenderGraph imported resource name is empty");
    if (resources_.size() >= InvalidGraphId) throw std::length_error("RenderGraph resource ID space exhausted");
    if (std::any_of(resources_.begin(), resources_.end(),
        [&name](const Resource& r) { return r.name == name; }))
        throw std::invalid_argument("Duplicate RenderGraph resource: " + name);
    GraphResourceDesc desc = input;
    desc.imported = true;
    desc.transient = false;
    desc.aliasable = false;
    const auto id = static_cast<GraphResourceId>(resources_.size());
    resources_.push_back({std::move(name), desc});
    return id;
}

GraphPassId RenderGraph::addPass(const GraphPassDesc& desc) {
    if (desc.name.empty()) throw std::invalid_argument("RenderGraph pass name is empty");
    if (passes_.size() >= InvalidGraphId) throw std::length_error("RenderGraph pass ID space exhausted");
    std::unordered_set<GraphResourceId> seen;
    for (const GraphResourceUse& use : desc.resources) {
        if (use.resource >= resources_.size()) throw std::out_of_range("RenderGraph pass references an unknown resource");
        if (use.usage == GraphUsage::Undefined) throw std::invalid_argument("RenderGraph use has undefined state");
        if (!seen.insert(use.resource).second)
            throw std::invalid_argument("RenderGraph pass uses a resource more than once: " + desc.name);
    }
    const auto id = static_cast<GraphPassId>(passes_.size());
    passes_.push_back(desc);
    return id;
}

void RenderGraph::clear() noexcept { resources_.clear(); passes_.clear(); }

const std::string& RenderGraph::resourceName(GraphResourceId id) const {
    if (id >= resources_.size()) throw std::out_of_range("Invalid RenderGraph resource ID");
    return resources_[id].name;
}
const GraphPassDesc& RenderGraph::pass(GraphPassId id) const {
    if (id >= passes_.size()) throw std::out_of_range("Invalid RenderGraph pass ID");
    return passes_[id];
}

CompiledRenderGraph RenderGraph::compile(const GraphCompileOptions& options) const {
    CompiledRenderGraph out;
    const std::size_t passCount = passes_.size();
    const std::size_t resourceCount = resources_.size();
    out.resourceAliasSlots.assign(resourceCount, static_cast<std::size_t>(-1));
    if (passCount == 0) { out.valid = true; return out; }

    std::vector<std::unordered_set<GraphPassId>> edges(passCount);
    std::vector<std::size_t> indegree(passCount, 0);
    const auto addEdge = [&](GraphPassId from, GraphPassId to) {
        if (from >= passCount || to >= passCount) {
            out.error = "RenderGraph dependency references an unknown pass";
            return false;
        }
        if (from == to) {
            out.error = "RenderGraph pass depends on itself: " + passes_[to].name;
            return false;
        }
        if (edges[from].insert(to).second) ++indegree[to];
        return true;
    };

    // Preserve command order within each queue. Independent queues can still
    // form concurrent waves; same-queue command buffers must not be reordered.
    GraphPassId lastOnQueue[4] = {InvalidGraphId, InvalidGraphId, InvalidGraphId, InvalidGraphId};
    const auto queueIndex = [](GraphQueue q) -> std::size_t { return static_cast<std::size_t>(q); };

    struct HazardState {
        GraphPassId writer = InvalidGraphId;
        GraphUsage lastUsage = GraphUsage::Undefined;
        GraphQueue lastQueue = GraphQueue::Graphics;
        GraphPassId lastAccess = InvalidGraphId;
        std::vector<GraphPassId> readers;
    };
    std::vector<HazardState> hazards(resourceCount);
    std::vector<std::vector<GraphPassId>> resourcePasses(resourceCount);

    for (GraphPassId id = 0; id < passCount; ++id) {
        const GraphPassDesc& passDesc = passes_[id];
        const std::size_t qi = queueIndex(passDesc.queue);
        if (qi >= 4) { out.error = "RenderGraph contains an invalid queue"; return out; }
        if (lastOnQueue[qi] != InvalidGraphId && !addEdge(lastOnQueue[qi], id)) return out;
        lastOnQueue[qi] = id;

        for (GraphPassId dep : passDesc.dependsOn)
            if (!addEdge(dep, id)) return out;

        for (const GraphResourceUse& use : passDesc.resources) {
            const GraphResourceId resource = use.resource;
            if (resource >= resourceCount) { out.error = "Invalid resource in pass " + passDesc.name; return out; }
            resourcePasses[resource].push_back(id);
            HazardState& state = hazards[resource];
            const bool read = reads(use.access);
            const bool write = writes(use.access);
            if (read && state.writer == InvalidGraphId && !resources_[resource].desc.imported) {
                out.error = "Transient resource read before first write: " +
                    resources_[resource].name + " in " + passDesc.name;
                return out;
            }

            if (state.writer != InvalidGraphId && (read || write)) {
                if (!addEdge(state.writer, id)) return out;
                out.barriers.push_back({
                    resource, state.writer, id, state.lastUsage, use.usage,
                    state.lastQueue, passDesc.queue,
                    family(state.lastQueue, options.queueFamilies) != family(passDesc.queue, options.queueFamilies),
                    false
                });
            }

            if (write) {
                for (GraphPassId reader : state.readers) {
                    if (!addEdge(reader, id)) return out;
                    // WAR dependency: the next write cannot start until every
                    // reader of the previous version has finished.
                    out.barriers.push_back({
                        resource, reader, id, use.usage, use.usage,
                        passes_[reader].queue, passDesc.queue,
                        family(passes_[reader].queue, options.queueFamilies) != family(passDesc.queue, options.queueFamilies),
                        false
                    });
                }
                state.readers.clear();
                state.writer = id;
                state.lastUsage = use.usage;
                state.lastQueue = passDesc.queue;
                state.lastAccess = id;
            } else if (read) {
                if (state.lastAccess != InvalidGraphId &&
                    (state.lastUsage != use.usage ||
                     family(state.lastQueue, options.queueFamilies) != family(passDesc.queue, options.queueFamilies))) {
                    if (!addEdge(state.lastAccess, id)) return out;
                    out.barriers.push_back({
                        resource, state.lastAccess, id, state.lastUsage, use.usage,
                        state.lastQueue, passDesc.queue,
                        family(state.lastQueue, options.queueFamilies) != family(passDesc.queue, options.queueFamilies),
                        false
                    });
                }
                state.readers.push_back(id);
                state.lastUsage = use.usage;
                state.lastQueue = passDesc.queue;
                state.lastAccess = id;
            }
        }
    }

    std::set<GraphPassId> ready;
    for (GraphPassId id = 0; id < passCount; ++id) if (indegree[id] == 0) ready.insert(id);
    std::vector<std::size_t> waveIndex(passCount, 0);
    while (!ready.empty()) {
        std::vector<GraphPassId> wave(ready.begin(), ready.end());
        ready.clear();
        const std::size_t wave = out.parallelWaves.size();
        for (GraphPassId id : wave) {
            waveIndex[id] = wave;
            out.passOrder.push_back(id);
        }
        out.parallelWaves.push_back(std::move(wave));
        for (GraphPassId id : out.parallelWaves.back())
            for (GraphPassId next : edges[id])
                if (--indegree[next] == 0) ready.insert(next);
    }
    if (out.passOrder.size() != passCount) {
        out.error = "RenderGraph contains a dependency cycle";
        return out;
    }

    out.lifetimes.resize(resourceCount);
    for (GraphResourceId resource = 0; resource < resourceCount; ++resource) {
        GraphResourceLifetime& life = out.lifetimes[resource];
        life.resource = resource;
        life.firstUse = std::numeric_limits<std::size_t>::max();
        life.lastUse = 0;
        for (GraphPassId passId : resourcePasses[resource]) {
            const std::size_t wave = waveIndex[passId];
            life.firstUse = std::min(life.firstUse, wave);
            life.lastUse = std::max(life.lastUse, wave);
        }
        if (life.firstUse == std::numeric_limits<std::size_t>::max()) life.firstUse = 0;
    }

    if (options.enableTransientAliasing) {
        std::vector<GraphResourceId> order;
        for (GraphResourceId r = 0; r < resourceCount; ++r) {
            const auto& d = resources_[r].desc;
            if (!resourcePasses[r].empty() && !d.imported && d.transient && d.aliasable)
                order.push_back(r);
        }
        std::stable_sort(order.begin(), order.end(), [&](GraphResourceId a, GraphResourceId b) {
            return out.lifetimes[a].firstUse < out.lifetimes[b].firstUse;
        });
        for (GraphResourceId resource : order) {
            const GraphResourceDesc& desc = resources_[resource].desc;
            const GraphResourceLifetime& life = out.lifetimes[resource];
            if (!addBytes(out.unaliasedBytes, desc.sizeBytes)) {
                out.error = "RenderGraph memory accounting overflow"; return out;
            }
            std::size_t slotIndex = static_cast<std::size_t>(-1);
            for (std::size_t i = 0; i < out.aliasSlots.size(); ++i) {
                const GraphAliasSlot& slot = out.aliasSlots[i];
                if (slot.lastUse < life.firstUse &&
                    slot.kind == desc.kind &&
                    slot.aliasClass == desc.aliasClass &&
                    (slot.memoryTypeBits & desc.memoryTypeBits) != 0) {
                    slotIndex = i;
                    break;
                }
            }
            if (slotIndex == static_cast<std::size_t>(-1)) {
                GraphAliasSlot slot;
                slot.kind = desc.kind;
                slot.sizeBytes = desc.sizeBytes;
                slot.alignment = desc.alignment;
                slot.memoryTypeBits = desc.memoryTypeBits;
                slot.aliasClass = desc.aliasClass;
                slot.usageMask = desc.usageMask;
                slot.lastUse = life.lastUse;
                slot.resources.push_back(resource);
                out.aliasSlots.push_back(std::move(slot));
                slotIndex = out.aliasSlots.size() - 1;
            } else {
                GraphAliasSlot& slot = out.aliasSlots[slotIndex];
                const GraphResourceId previousResource = slot.resources.back();
                const GraphResourceLifetime& previousLife = out.lifetimes[previousResource];
                slot.sizeBytes = std::max(slot.sizeBytes, desc.sizeBytes);
                slot.alignment = std::max(slot.alignment, desc.alignment);
                slot.memoryTypeBits &= desc.memoryTypeBits;
                slot.usageMask |= desc.usageMask;
                slot.lastUse = life.lastUse;
                slot.resources.push_back(resource);

                // Insert one alias barrier per terminal pass in the previous
                // resource's last wave. Wave boundaries are synchronization
                // boundaries, so all readers are retired before reuse.
                GraphPassId firstPass = InvalidGraphId;
                GraphUsage firstUsage = GraphUsage::Undefined;
                for (GraphPassId p : resourcePasses[resource]) {
                    if (waveIndex[p] == life.firstUse) {
                        firstPass = p;
                        for (const auto& use : passes_[p].resources)
                            if (use.resource == resource) { firstUsage = use.usage; break; }
                        break;
                    }
                }
                for (GraphPassId previousPass : resourcePasses[previousResource]) {
                    if (waveIndex[previousPass] != previousLife.lastUse || firstPass == InvalidGraphId)
                        continue;
                    GraphUsage before = GraphUsage::Undefined;
                    for (const auto& use : passes_[previousPass].resources)
                        if (use.resource == previousResource) { before = use.usage; break; }
                    out.barriers.push_back({
                        resource, previousPass, firstPass, before, firstUsage,
                        passes_[previousPass].queue, passes_[firstPass].queue,
                        family(passes_[previousPass].queue, options.queueFamilies) !=
                            family(passes_[firstPass].queue, options.queueFamilies),
                        true
                    });
                }
            }
            out.resourceAliasSlots[resource] = slotIndex;
            out.lifetimes[resource].aliasSlot = slotIndex;
        }
        for (const GraphAliasSlot& slot : out.aliasSlots) {
            std::uint64_t size = 0;
            if (!alignUp(slot.sizeBytes, slot.alignment, size) ||
                !addBytes(out.allocatedBytes, size)) {
                out.error = "RenderGraph aliased memory size overflow"; return out;
            }
        }
    } else {
        for (GraphResourceId r = 0; r < resourceCount; ++r) {
            const auto& desc = resources_[r].desc;
            if (resourcePasses[r].empty() || desc.imported || !desc.transient) continue;
            if (!addBytes(out.unaliasedBytes, desc.sizeBytes) ||
                !addBytes(out.allocatedBytes, desc.sizeBytes)) {
                out.error = "RenderGraph memory accounting overflow"; return out;
            }
        }
    }

    out.valid = true;
    return out;
}
} // namespace rpge::render
