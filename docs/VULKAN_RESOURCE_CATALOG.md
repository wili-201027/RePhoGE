# Vulkan resource catalog

## Current integration

`VulkanResourceCatalog` is the renderer-thread owner for generation-checked
Vulkan allocations and material descriptor sets. It uses
`RenderResourceManager` for resident-byte accounting and `MaterialCache` for
material-key deduplication.

Catalog-owned resources currently include:

- Post-process color images, image views and allocations.
- IBL irradiance and prefiltered cubemaps, plus the BRDF lookup texture.
- Static material textures: `wallNormalMap`, `wallAoMap` and
  `cubeAlphaMask`.
- Static portal, mirror and glass vertex buffers.
- Per-room static vertex buffers.
- Per-frame dynamic and translucent room vertex buffers and overlay buffers.
- GPU-culling section input and per-frame indirect-command buffers.
- Particle storage, free-list and indirect-command buffers.
- Per-frame skinning input, current/previous joint palettes, output and draw
  uniform buffers.

TAAU history, depth targets, scene color/velocity, pipelines, and some remaining
lighting resources retain their existing owners. Non-owning external image
views can still be registered for descriptor identity and generation checks.

## Lifetime and synchronization contract

The renderer reserves a monotonically increasing serial while recording a
frame and commits it only after `vkQueueSubmit` succeeds. The serial is stored
alongside the frame-slot fence. A successful wait of that fence advances the
completed serial.

Executors mark their catalog-owned buffers with the frame serial when recording
commands that consume them. Retirement uses the maximum of the requested safe
serial and the resource's last recorded use. Collection is allowed only after
the corresponding frame fences have signalled, or after device idle.

Descriptor pools are destroyed before buffers referenced by their descriptor
sets. Catalog collection frees descriptor sets before destroying image views,
images, buffers or their memory. External image views are non-owning: their
creating subsystem remains responsible for destroying them.

All catalog operations that touch Vulkan objects are renderer-thread
operations. The catalog is not a concurrent resource-loading service.

## Accounting and deliberate limitations

- Adopted buffers and images account the actual
  `VkMemoryRequirements::size` allocation and transfer ownership of their
  Vulkan objects and memory to the catalog.
- External image byte estimates are accounting metadata only; external images
  are non-owning.
- Compatible postprocess color images in the same Render Graph alias slot now
  use distinct VkImage/VkImageView objects bound to one shared VkDeviceMemory
  allocation per frame. The catalog accounts the shared allocation once and
  keeps generation-checked handles for each logical image.
- Other catalog images and buffers still use individual allocations; this
  alias path does not yet cover scene/depth/TAAU targets or buffers.
- The catalog currently uses one ordinary combined-image-sampler descriptor
  pool. Bindless indexing and descriptor-buffer support are not enabled.
- The default resident budget is 512 MiB. Applications with unusually large
  post-process graphs should configure the catalog budget from their device
  memory policy before enabling more catalog-owned resources.
- `VulkanResourceCatalogTests` is registered with CTest. It covers no-device
  lifecycle, invalid-input behavior and material-key separation by Vulkan
  descriptor-layout and sampler identities. GPU-backed descriptor allocation,
  descriptor reuse and deferred retirement still require device validation.

The next increment should extend physical aliasing to other transient image
classes once their real formats, extents and usage flags are represented,
then consider buffer aliasing. Multi-queue execution still needs semaphore
dependencies and queue-family release/acquire barriers before aliasing can
cross queue boundaries. Descriptor indexing should be added only when device features and
limits justify it.
