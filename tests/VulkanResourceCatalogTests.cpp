#include "render/VulkanResourceCatalog.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <stdexcept>
#include <string>

using namespace rpge::render;

int main() {
    VulkanResourceCatalog catalog;

    assert(!catalog.valid({}));
    assert(catalog.image({}) == VK_NULL_HANDLE);
    assert(catalog.imageView({}) == VK_NULL_HANDLE);
    assert(catalog.buffer({}) == VK_NULL_HANDLE);
    assert(catalog.residentBytes() == 0);
    assert(catalog.resourceCount() == 0);
    assert(catalog.materialCount() == 0);

    catalog.collect(0);
    catalog.shutdown();
    catalog.shutdown();

    MaterialHandle material;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    std::string error;
    assert(!catalog.acquireMaterial(
        {}, VK_NULL_HANDLE, VK_NULL_HANDLE, 0,
        material, descriptorSet, &error));
    assert(!error.empty());
    assert(!material);
    assert(descriptorSet == VK_NULL_HANDLE);

    bool rejectedNullDevice = false;
    try {
        catalog.initialize(VK_NULL_HANDLE, VK_NULL_HANDLE);
    } catch (const std::invalid_argument&) {
        rejectedNullDevice = true;
    }
    assert(rejectedNullDevice);

    // Repeated no-device lifecycle operations remain safe.
    catalog.collect(100);
    catalog.shutdown();
    assert(catalog.resourceCount() == 0);
    assert(catalog.materialCount() == 0);
    return 0;
}
