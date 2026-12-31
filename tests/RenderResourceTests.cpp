#include "render/RenderResourceManager.h"
#include "render/MaterialCache.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

using namespace rpge::render;

static void testResourceHandlesAndBudget() {
    RenderResourceManager resources(100, 1);
    ResourceDesc a{"mesh/A", ResourceKind::Mesh, 80, 2, false};
    ResourceDesc b{"texture/B", ResourceKind::Texture, 70, 1, false};
    ResourceHandle first = resources.registerResource(a);
    ResourceHandle duplicate = resources.registerResource(a);
    assert(first && first == duplicate && resources.resourceCount() == 1);

    assert(resources.markVisible(first, 1));
    assert(resources.markUsed(first, 1));
    auto committed = resources.commitResident(first, 80, 1);
    assert(committed.accepted && resources.residentBytes() == 80);

    ResourceHandle second = resources.registerResource(b);
    assert(resources.markVisible(second, 1));
    auto denied = resources.commitResident(second, 70, 1);
    assert(!denied.accepted && resources.residentBytes() == 80);

    // Once A has been outside its visibility grace period, B can evict it.
    assert(resources.markVisible(second, 4));
    auto accepted = resources.commitResident(second, 70, 4);
    assert(accepted.accepted && accepted.evicted.size() == 1);
    assert(accepted.evicted.front() == first);
    ResourceInfo info;
    assert(resources.get(first, info) && info.state == ResourceState::Evicted);
    assert(resources.residentBytes() == 70);

    assert(resources.unregisterResource(first));
    assert(!resources.valid(first));
    ResourceHandle replacement = resources.registerResource(a);
    assert(replacement && replacement.index == first.index);
    assert(replacement.generation != first.generation);
}

static void testSnapshotResourceLeases() {
    RenderResourceManager resources(64, 0);
    ResourceHandle handle = resources.registerResource(
        {"mesh/in-flight", ResourceKind::Mesh, 64, 1, false});
    assert(handle);
    assert(resources.commitResident(handle, 64, 1).accepted);
    {
        ResourceLease lease = resources.retain(handle);
        assert(lease && lease.handle() == handle);
        assert(!resources.markEvicted(handle));
        assert(!resources.unregisterResource(handle));
        assert(resources.valid(handle));
    }
    assert(resources.markEvicted(handle));
    assert(resources.unregisterResource(handle));
}

static void testPinnedResourcesAndTrim() {
    RenderResourceManager resources(128, 0);
    ResourceHandle pinned = resources.registerResource(
        {"builtin/shader", ResourceKind::Shader, 64, 100, true});
    ResourceHandle stream = resources.registerResource(
        {"world/stream", ResourceKind::Mesh, 64, 1, false});
    assert(resources.commitResident(pinned, 64, 1).accepted);
    assert(resources.commitResident(stream, 64, 1).accepted);
    auto evicted = resources.trim(64, 5);
    assert(evicted.size() == 1 && evicted[0] == stream);
    assert(resources.residentBytes() == 64);
}

static void testSnapshotMaterialLeases() {
    MaterialCache cache;
    MaterialKey key;
    key.shaderVariant = 77;
    MaterialHandle handle = cache.intern(key, 1);
    assert(handle);
    {
        MaterialLease lease = cache.retain(handle);
        assert(lease && lease.handle() == handle);
        assert(!cache.erase(handle));
        assert(cache.evictUnused(100, 1) == 0);
        MaterialInfo info;
        assert(cache.get(handle, info));
    }
    assert(cache.erase(handle));
}

static void testMaterialCacheGenerations() {
    MaterialCache cache;
    MaterialKey key;
    key.shaderVariant = 10;
    key.pipelineState = 20;
    key.layoutSignature = 30;
    key.featureFlags = 2;
    key.textures.push_back({3, 5});
    MaterialHandle a = cache.intern(key, 1);
    MaterialHandle same = cache.intern(key, 2);
    assert(a && a == same && cache.size() == 1);
    MaterialInfo info;
    assert(cache.get(a, info) && info.lastUsedFrame == 2);
    assert(cache.erase(a) && !cache.get(a, info));
    MaterialHandle b = cache.intern(key, 3);
    assert(b && b.index == a.index && b.generation != a.generation);
    assert(cache.evictUnused(20, 2) == 1 && cache.size() == 0);
}

int main() {
    testResourceHandlesAndBudget();
    testSnapshotResourceLeases();
    testPinnedResourcesAndTrim();
    testSnapshotMaterialLeases();
    testMaterialCacheGenerations();
    std::cout << "RenderResourceTests OK\n";
}
