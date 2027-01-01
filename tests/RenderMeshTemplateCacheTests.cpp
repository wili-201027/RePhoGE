#include "render/RenderMeshTemplateCache.h"

#include <cassert>
#include <cstdint>

using namespace rpge::render;

static VulkanRendererInternal::Vertex vertex(float x) {
    VulkanRendererInternal::Vertex v{};
    v.position[0] = x;
    return v;
}

int main() {
    RenderMeshTemplateCache cache(2 * sizeof(VulkanRendererInternal::Vertex));
    RenderMeshTemplateKey box;
    box.primitive = 1;

    int builds = 0;
    auto first = cache.getOrCreate(box, [&](auto& out) {
        ++builds;
        out.push_back(vertex(1.0f));
    });
    auto second = cache.getOrCreate(box, [&](auto& out) {
        ++builds;
        out.push_back(vertex(2.0f));
    });
    assert(first == second);
    assert(builds == 1);
    assert(cache.stats().hits == 1);
    assert(cache.stats().misses == 1);
    assert(cache.stats().residentBytes == sizeof(VulkanRendererInternal::Vertex));

    RenderMeshTemplateKey custom = box;
    custom.primitive = 7;
    custom.stableId = 42;
    custom.geometryRevision = 3;
    custom.geometryIdentity = static_cast<std::uintptr_t>(0x1234);
    custom.detailRevision = 8;
    auto mesh = cache.getOrCreate(custom, [&](auto& out) {
        ++builds;
        out.push_back(vertex(3.0f));
        out.push_back(vertex(4.0f));
    });
    assert(mesh->size() == 2);
    assert(cache.stats().evictions == 0);

    // Updating geometry revision creates a different template and LRU-evicts
    // the older built-in primitive when the explicit budget is exceeded.
    RenderMeshTemplateKey revised = custom;
    revised.geometryRevision = 4;
    auto revisedMesh = cache.getOrCreate(revised, [&](auto& out) {
        ++builds;
        out.push_back(vertex(5.0f));
        out.push_back(vertex(6.0f));
    });
    assert(revisedMesh->size() == 2);
    assert(cache.stats().evictions >= 1);
    assert(cache.stats().residentBytes <= cache.byteBudget());

    cache.setByteBudget(sizeof(VulkanRendererInternal::Vertex));
    assert(cache.stats().residentBytes <= cache.byteBudget());
    assert(cache.stats().entries <= 1);

    // A caller holding a shared template remains valid after cache eviction.
    assert(revisedMesh->size() == 2);
    cache.clear();
    assert(cache.stats().entries == 0);
    assert(cache.stats().residentBytes == 0);
    assert(revisedMesh->size() == 2);
    return 0;
}
