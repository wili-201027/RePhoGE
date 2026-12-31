# Vulkan resource catalog

## Current integration

`VulkanResourceCatalog` is the renderer-thread owner for generation-checked
Vulkan resources and material descriptor sets. It uses the existing
`RenderResourceManager` for resident-byte accounting and `MaterialCache` for
material-key deduplication.

The current post-process integration covers:

- Vulkan-owned post-process color images, image views and device memory.
- Non-owning registration of TAAU history and depth image views.
- Per-pass descriptor sets and FXAA descriptors acquired through the shared
  material cache.
- Last-use serial propagation from command recording to material and texture
  records.
- Deferred descriptor/resource retirement after the corresponding frame
  fence has signalled.
- Device-idle shutdown that destroys the catalog descriptor pool before
  releasing catalog-owned images and buffers.

All catalog operations that touch Vulkan objects are renderer-thread
operations. The catalog is not a concurrent resource-loading service.

## Lifetime contract

The renderer reserves a monotonically increasing serial while recording a
frame and commits it only after `vkQueueSubmit` succeeds. The serial is stored
alongside the frame-slot fence. A successful wait of that fence advances the
completed serial; swapchain teardown additionally waits for all frame fences
and presentation idle before retiring its post-process resources.

Material records retain texture handles. Retiring a texture also retires
materials that reference it. Collection frees descriptor sets before
destroying image views, images, buffers or their memory. External image views
are registered as non-owning: the subsystem that created them remains
responsible for destroying them.

## Deliberate limitations

This is an incremental integration, not yet a full Vulkan asset system:

- The renderer's post-process targets and three static material textures
  (`wallNormalMap`, `wallAoMap`, and `cubeAlphaMask`) use the catalog.
  Scene color, velocity, depth, TAAU history creation, renderer pipelines still have their existing owners. GPU-culling section
  inputs and per-frame indirect-command buffers are now catalog-owned. Per-frame dynamic and translucent room
  buffers plus overlay buffers are now also adopted by the catalog. IBL irradiance and prefiltered cubemaps, the BRDF
  LUT, static portal/mirror/glass meshes and per-room static vertex buffers
  per-frame dynamic room/overlay vertex buffers, the GPU-culling section input
  buffer, and per-frame indirect-command buffers are adopted by the catalog.
- The catalog currently uses one ordinary combined-image-sampler descriptor
  pool. Bindless indexing and descriptor-buffer support are not enabled.
- Catalog images and buffers currently receive individual Vulkan memory
  allocations. Render-graph alias slots are not yet Vulkan memory aliases.
- Adopted static textures and geometry buffers account the actual
  `VkMemoryRequirements::size` allocation and transfer ownership of their
  Vulkan objects and memory to the catalog.
  External image byte estimates remain accounting metadata; external images
  are non-owning.
- The default resident budget is 512 MiB. Applications with unusually large
  post-process graphs should configure the catalog budget from their device
  memory policy before enabling more catalog-owned resources.
- `VulkanResourceCatalogTests` is registered with CTest. It covers no-device
  lifecycle, invalid-input behavior, and material-key separation by Vulkan
  descriptor-layout and sampler identities. GPU-backed descriptor allocation,
  descriptor reuse, and deferred-retirement still require device validation.

The next increment should move scene targets and remaining lighting resources
into the catalog, add explicit last-use serial tracking to non-descriptor
buffers, and migrate particle and skinning allocations. Replace
estimated external-resource byte counts with queried allocation metadata
where the owning subsystem exposes it, and add descriptor-indexing only when
device features and limits justify it.
