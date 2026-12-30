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
std::size_t queueIndex(GraphQueue q) noexcept { return static_cast<std::size_t>(q); }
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
    if (input.sizeBytes == 0 || input.alignment == 0 || input.memoryTypeBits == 0)
        throw std::invalid_argument("Invalid imported RenderGraph resource requirements: " + name);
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

    GraphPassId lastOnQueue[4] = {
        InvalidGraphId, InvalidGraphId, InvalidGraphId, InvalidGraphId};
    struct ReaderUse { GraphPassId pass; GraphUsage usage; GraphQueue queue; };
    struct HazardState {
        GraphPassId writer = InvalidGraphId;
        GraphUsage writerUsage = GraphUsage::Undefined;
        GraphQueue writerQueue = GraphQueue::Graphics;
        std::vector<ReaderUse> readers;
    };
    std::vector<HazardState> hazards(resourceCount);
    std::vector<std::vector<GraphPassId>> resourcePasses(resourceCount);

    for (GraphPassId id = 0; id < passCount; ++id) {
        const GraphPassDesc& current = passes_[id];
        const std::size_t qi = queueIndex(current.queue);
        if (qi >= 4) { out.error = "RenderGraph contains an invalid queue"; return out; }
        if (lastOnQueue[qi] != InvalidGraphId && !addEdge(lastOnQueue[qi], id)) return out;
        lastOnQueue[qi] = id;

        for (GraphPassId dependency : current.dependsOn)
            if (!addEdge(dependency, id)) return out;

        for (const GraphResourceUse& use : current.resources) {
            const GraphResourceId resource = use.resource;
            if (resource >= resourceCount) {
                out.error = "Invalid resource in pass " + current.name;
                return out;
            }
            resourcePasses[resource].push_back(id);
            HazardState& state = hazards[resource];
            const bool read = reads(use.access);
            const bool write = writes(use.access);
            const GraphResourceDesc& desc = resources_[resource].desc;

            if (read && state.writer == InvalidGraphId && !desc.imported) {
                out.error = "Transient resource read before first write: " +
                    resources_[resource].name + " in " + current.name;
                return out;
            }

            if (state.writer != InvalidGraphId && (read || write)) {
                if (!addEdge(state.writer, id)) return out;
                out.barriers.push_back({
                    resource, state.writer, id, state.writerUsage, use.usage,
                    state.writerQueue, current.queue,
                    !desc.concurrentQueueSharing &&
                        family(state.writerQueue, options.queueFamilies) !=
                            family(current.queue, options.queueFamilies),
                    state.writerQueue != current.queue, false
                });
            }

            if (write) {
                for (const ReaderUse& reader : state.readers) {
                    if (!addEdge(reader.pass, id)) return out;
                    out.barriers.push_back({
                        resource, reader.pass, id, reader.usage, use.usage,
                        reader.queue, current.queue,
                        !desc.concurrentQueueSharing &&
                            family(reader.queue, options.queueFamilies) !=
                                family(current.queue, options.queueFamilies),
                        reader.queue != current.queue, false
                    });
                }
                state.readers.clear();
                state.writer = id;
                state.writerUsage = use.usage;
                state.writerQueue = current.queue;
            } else if (read) {
                if (!state.readers.empty()) {
                    const ReaderUse& last = state.readers.back();
                    const bool familyChange =
                        family(last.queue, options.queueFamilies) !=
                        family(current.queue, options.queueFamilies);
                    const bool layoutChange = last.usage != use.usage;
                    const bool mustSerialize =
                        layoutChange || (familyChange && !desc.concurrentQueueSharing);
                    if (mustSerialize) {
                        // Retire every outstanding reader before changing the
                        // resource layout or transferring exclusive ownership.
                        for (const ReaderUse& reader : state.readers) {
                            if (!addEdge(reader.pass, id)) return out;
                            out.barriers.push_back({
                                resource, reader.pass, id, reader.usage, use.usage,
                                reader.queue, current.queue,
                                !desc.concurrentQueueSharing &&
                                    family(reader.queue, options.queueFamilies) !=
                                        family(current.queue, options.queueFamilies),
                                reader.queue != current.queue, false
                            });
                        }
                        state.readers.clear();
                    }
                }
                state.readers.push_back({id, use.usage, current.queue});
            }
        }
    }

    // Deterministic topological frontiers. The executor must synchronize at
    // wave boundaries; that is also what makes transient alias reuse safe.
    std::set<GraphPassId> ready;
    for (GraphPassId id = 0; id < passCount; ++id)
        if (indegree[id] == 0) ready.insert(id);
    std::vector<std::size_t> waveIndex(passCount, 0);
    while (!ready.empty()) {
        std::vector<GraphPassId> readyWave(ready.begin(), ready.end());
        ready.clear();
        const std::size_t waveNumber = out.parallelWaves.size();
        for (GraphPassId id : readyWave) {
            waveIndex[id] = waveNumber;
            out.passOrder.push_back(id);
        }
        out.parallelWaves.push_back(std::move(readyWave));
        for (GraphPassId id : out.parallelWaves.back()) {
            for (GraphPassId next : edges[id])
                if (--indegree[next] == 0) ready.insert(next);
        }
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
        for (GraphPassId pass : resourcePasses[resource]) {
            life.firstUse = std::min(life.firstUse, waveIndex[pass]);
            life.lastUse = std::max(life.lastUse, waveIndex[pass]);
        }
        if (life.firstUse == std::numeric_limits<std::size_t>::max())
            life.firstUse = 0;
    }

    std::vector<GraphResourceId> allocationOrder;
    for (GraphResourceId resource = 0; resource < resourceCount; ++resource) {
        const GraphResourceDesc& desc = resources_[resource].desc;
        if (!resourcePasses[resource].empty() && !desc.imported && desc.transient)
            allocationOrder.push_back(resource);
    }
    std::stable_sort(allocationOrder.begin(), allocationOrder.end(),
        [&out](GraphResourceId a, GraphResourceId b) {
            return out.lifetimes[a].firstUse < out.lifetimes[b].firstUse;
        });

    if (options.enableTransientAliasing) {
        for (GraphResourceId resource : allocationOrder) {
            const GraphResourceDesc& desc = resources_[resource].desc;
            const GraphResourceLifetime& life = out.lifetimes[resource];
            if (!desc.aliasable) {
                if (!addBytes(out.unaliasedBytes, desc.sizeBytes)) {
                    out.error = "RenderGraph memory accounting overflow"; return out;
                }
                GraphAliasSlot slot;
                slot.kind = desc.kind; slot.sizeBytes = desc.sizeBytes;
                slot.alignment = desc.alignment; slot.memoryTypeBits = desc.memoryTypeBits;
                slot.aliasClass = desc.aliasClass; slot.usageMask = desc.usageMask;
                slot.aliasable = false;
                slot.lastUse = life.lastUse; slot.resources.push_back(resource);
                out.aliasSlots.push_back(std::move(slot));
                out.resourceAliasSlots[resource] = out.aliasSlots.size() - 1;
                out.lifetimes[resource].aliasSlot = out.aliasSlots.size() - 1;
                continue;
            }

            if (!addBytes(out.unaliasedBytes, desc.sizeBytes)) {
                out.error = "RenderGraph memory accounting overflow"; return out;
            }
            std::size_t selected = static_cast<std::size_t>(-1);
            for (std::size_t i = 0; i < out.aliasSlots.size(); ++i) {
                const GraphAliasSlot& slot = out.aliasSlots[i];
                if (slot.aliasable && slot.lastUse < life.firstUse &&
                    slot.kind == desc.kind && slot.aliasClass == desc.aliasClass &&
                    (slot.memoryTypeBits & desc.memoryTypeBits) != 0) {
                    selected = i; break;
                }
            }
            if (selected == static_cast<std::size_t>(-1)) {
                GraphAliasSlot slot;
                slot.kind = desc.kind; slot.sizeBytes = desc.sizeBytes;
                slot.alignment = desc.alignment; slot.memoryTypeBits = desc.memoryTypeBits;
                slot.aliasClass = desc.aliasClass; slot.usageMask = desc.usageMask;
                slot.aliasable = true;
                slot.lastUse = life.lastUse; slot.resources.push_back(resource);
                out.aliasSlots.push_back(std::move(slot));
                selected = out.aliasSlots.size() - 1;
            } else {
                GraphAliasSlot& slot = out.aliasSlots[selected];
                const GraphResourceId previousResource = slot.resources.back();
                const GraphResourceLifetime previousLife = out.lifetimes[previousResource];
                slot.sizeBytes = std::max(slot.sizeBytes, desc.sizeBytes);
                slot.alignment = std::max(slot.alignment, desc.alignment);
                slot.memoryTypeBits &= desc.memoryTypeBits;
                slot.usageMask |= desc.usageMask;
                slot.lastUse = life.lastUse;
                slot.resources.push_back(resource);

                std::vector<std::pair<GraphPassId, GraphUsage>> firstPasses;
                for (GraphPassId p : resourcePasses[resource]) {
                    if (waveIndex[p] != life.firstUse) continue;
                    for (const GraphResourceUse& use : passes_[p].resources) {
                        if (use.resource == resource) {
                            firstPasses.emplace_back(p, use.usage);
                            break;
                        }
                    }
                }
                for (GraphPassId previousPass : resourcePasses[previousResource]) {
                    if (waveIndex[previousPass] != previousLife.lastUse) continue;
                    GraphUsage previousUsage = GraphUsage::Undefined;
                    for (const GraphResourceUse& use : passes_[previousPass].resources) {
                        if (use.resource == previousResource) {
                            previousUsage = use.usage;
                            break;
                        }
                    }
                    for (const auto& first : firstPasses) {
                        const GraphPassId firstPass = first.first;
                        out.barriers.push_back({
                            resource, previousPass, firstPass, previousUsage, first.second,
                            passes_[previousPass].queue, passes_[firstPass].queue,
                            !desc.concurrentQueueSharing &&
                                family(passes_[previousPass].queue, options.queueFamilies) !=
                                    family(passes_[firstPass].queue, options.queueFamilies),
                            passes_[previousPass].queue != passes_[firstPass].queue, true
                        });
                    }
                }
            }
            out.resourceAliasSlots[resource] = selected;
            out.lifetimes[resource].aliasSlot = selected;
        }
        for (const GraphAliasSlot& slot : out.aliasSlots) {
            std::uint64_t size = 0;
            if (!alignUp(slot.sizeBytes, slot.alignment, size) ||
                !addBytes(out.allocatedBytes, size)) {
                out.error = "RenderGraph aliased memory size overflow"; return out;
            }
        }
    } else {
        for (GraphResourceId resource : allocationOrder) {
            const GraphResourceDesc& desc = resources_[resource].desc;
            if (!addBytes(out.unaliasedBytes, desc.sizeBytes) ||
                !addBytes(out.allocatedBytes, desc.sizeBytes)) {
                out.error = "RenderGraph memory accounting overflow"; return out;
            }
            GraphAliasSlot slot;
            slot.kind = desc.kind; slot.sizeBytes = desc.sizeBytes;
            slot.alignment = desc.alignment; slot.memoryTypeBits = desc.memoryTypeBits;
            slot.aliasClass = desc.aliasClass; slot.usageMask = desc.usageMask;
            slot.lastUse = out.lifetimes[resource].lastUse; slot.resources.push_back(resource);
            out.aliasSlots.push_back(std::move(slot));
            out.resourceAliasSlots[resource] = out.aliasSlots.size() - 1;
            out.lifetimes[resource].aliasSlot = out.aliasSlots.size() - 1;
        }
    }

    out.valid = true;
    return out;
}
} // namespace rpge::render
