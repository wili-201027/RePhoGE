#include "render/VulkanResourceCatalog.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <stdexcept>
#include <string>

using namespace rpge::render;

int main() {
    // Vulkan descriptor layout and sampler identities must be part of the
    // material key: otherwise equal shader/material data could reuse a set
    // allocated against an incompatible descriptor layout or sampler.
    MaterialCache cache;
    MaterialKey baseKey;
    baseKey.shaderVariant = 7;
    baseKey.layoutSignature = 11;
    MaterialKey differentLayout = baseKey;
    differentLayout.descriptorLayoutIdentity = 101;
    MaterialKey differentSampler = differentLayout;
    differentSampler.samplerIdentity = 202;
    const MaterialHandle baseMaterial = cache.intern(baseKey, 1);
    const MaterialHandle layoutMaterial = cache.intern(differentLayout, 1);
    const MaterialHandle samplerMaterial = cache.intern(differentSampler, 1);
    assert(baseMaterial && layoutMaterial && samplerMaterial);
    assert(!(baseMaterial == layoutMaterial));
    assert(!(layoutMaterial == samplerMaterial));
    assert(cache.intern(differentLayout, 2) == layoutMaterial);

    VulkanResourceCatalog catalog;

    assert(!catalog.valid({}));
    assert(catalog.image({}) == VK_NULL_HANDLE);
    assert(catalog.imageView({}) == VK_NULL_HANDLE);
    assert(catalog.buffer({}) == VK_NULL_HANDLE);
    assert(!catalog.adoptBuffer(
        "invalid/null-buffer", VK_NULL_HANDLE, VK_NULL_HANDLE, 256));
    assert(!catalog.adoptImage(
        "invalid/null-image", VK_NULL_HANDLE, VK_NULL_HANDLE,
        VK_NULL_HANDLE, 256));
    const auto unavailableAliases = catalog.createAliasedImages(
        "test/no-device",
        {
            {"test/alias-a", {64, 64}, VK_FORMAT_R8G8B8A8_UNORM,
             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT},
            {"test/alias-b", {64, 64}, VK_FORMAT_R8G8B8A8_UNORM,
             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT}
        },
        1);
    assert(unavailableAliases.empty());
    assert(catalog.createAliasedImages(
        "",
        {
            {"test/alias-empty-a", {64, 64}, VK_FORMAT_R8G8B8A8_UNORM,
             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT},
            {"test/alias-empty-b", {64, 64}, VK_FORMAT_R8G8B8A8_UNORM,
             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT}
        },
        1).empty());
    assert(catalog.createAliasedImages(
        "test/one-image",
        {
            {"test/alias-only", {64, 64}, VK_FORMAT_R8G8B8A8_UNORM,
             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT}
        },
        1).empty());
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
