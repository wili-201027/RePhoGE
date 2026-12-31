# Render architecture and threading contract

## Current frame ownership

The runtime currently executes the following sequence on the thread that owns
GLFW and the renderer:

1. `Engine::processInput` polls GLFW, the editor pipe and the local bridge.
2. `Engine::update` runs game-layer callbacks, visual scripts, fixed-step
   simulation and scene updates.
3. `Engine::render` composes widget surfaces and calls
   `VulkanRenderer::draw`.

This is a deliberate single-owner boundary, not a fully split GameThread /
RenderThread architecture. GLFW polling, mutable `Scene` state, game-layer
callbacks, widget composition and Vulkan frame submission are not currently
safe to run concurrently.

The Vulkan renderer owns its device, queues, command pools, per-frame command
buffers, frame fences and swapchain resources. Do not call Vulkan command
recording or queue submission from WorkerPool tasks. Do not submit to the same
`VkQueue` concurrently without external synchronization.

## CPU parallelism

`engine::WorkerPool` provides independent task groups over a bounded worker
set. The calling thread participates in each group, nested parallel loops fall
back to serial execution, and exceptions are returned to the caller after all
workers in the group have completed. A machine with one logical CPU core or
one where thread creation fails remains functional in serial mode.

The TFF/SEL and virtual-geometry preparation paths already use
`engine::parallelFor`. Static render-section visibility tests now use the same
pool to calculate a read-only visibility array; the render thread then records
Vulkan draw commands in deterministic section order.

## GPU culling fallback policy

Static render sections may use a compute shader to write per-section
`VkDrawIndirectCommand` records. The path is enabled only when the graphics
queue supports compute, storage-buffer and dispatch limits are sufficient,
indirect draw limits are valid, and the planned GPU memory budget can hold the
input plus all in-flight output buffers.

When `multiDrawIndirect` is unavailable, the renderer emits one indirect draw
per section. When compute or allocation is unavailable, it uses CPU frustum
culling and direct draws. Dynamic and translucent geometry remain on their
existing CPU submission paths.

The current culling inputs describe static sections created during renderer
initialization. A later scene/asset reload must rebuild or version these inputs
before GPU culling can be used for that new geometry.

## Render Graph scope

The Render Graph compiles pass/resource declarations into deterministic
topological order, synchronized dependency waves, logical transitions,
queue-family transfer requirements and transient alias slots. The Vulkan
post-process target allocator now consumes its alias-slot plan.

The post-process executor now compiles the graph into per-destination
Vulkan memory-barrier batches and records them immediately before each
post-process render pass. It also records the graph dependency from the final
postColor write to the FXAA sampled read. These barriers provide memory
visibility and execution ordering; attachment layout transitions continue to
be performed by the render-pass declarations.

This first Vulkan translation is intentionally restricted to the current
single graphics-queue post-process path. It rejects cross-queue dependencies
instead of pretending a pipeline barrier can synchronize different queues.
Separate queues still require semaphore submission dependencies and, for
exclusive resources, matching queue-family release/acquire barriers. The
For compatible postprocess color targets, the executor now creates a
distinct VkImage/VkImageView per logical target and binds images in the same
Render Graph alias slot to one shared VkDeviceMemory allocation per frame.
The allocator intersects actual memoryTypeBits, queries VkMemoryRequirements2,
uses the largest allocation size, binds at offset zero (satisfying each
resource's alignment), and rejects images requiring dedicated allocations.
The graph's alias-transition dependency is recorded before the next logical
image is used; render-pass declarations continue to own image-layout
transitions. This is currently restricted to same-format, same-extent
postprocess color images on the single graphics queue. Other transient image
classes, buffers and multi-queue aliasing are not yet supported.

## Resource and material catalogues

`RenderResourceManager` provides generation-checked resource handles,
resident-byte accounting, visibility/use tracking and safe budget eviction
metadata. `MaterialCache` deduplicates immutable material keys that include
shader/pipeline/layout features and texture-handle generations.

These are CPU-side ownership/catalogue primitives. Vulkan image/buffer
allocation, descriptor writes, material hot-reload retirement and bindless
descriptor indexing are not yet wired to these catalogues. The capability
policy selects bindless only if its prerequisites are reported, but the
current renderer deliberately keeps its existing descriptor-set path.

## Safe next step for a true RenderThread

A real game/render split requires an immutable, versioned `RenderSnapshot`
built after simulation. It must own or reference stable render handles rather
than mutable `Scene` containers, and it must retain GPU resource generations
until the corresponding frame fence completes. A bounded frame queue should
allow one or two snapshots in flight and apply back-pressure rather than
dropping resource lifetimes.

Only after that contract exists should command recording be moved to a
dedicated render thread. A separate submission thread is unnecessary unless
profiling shows that queue submission itself is the bottleneck.

## Adaptive internal resolution

The Vulkan renderer collects timestamp queries per frame slot and only reads
them after the corresponding frame fence has signaled. The interval from the
first to the final frame timestamp is used as the GPU frame-time sample; CPU
frame time and FPS are not substituted for unavailable GPU samples.

AdaptiveRenderQualityController applies an exponential moving average,
separate sustained-over-budget and sustained-headroom thresholds, and a
cooldown after each quality change. Its discrete levels map to the renderer's
50%, 75%, and 100% internal render scales. Missing, zero, or non-finite timing
samples do not affect the controller. A scale change occurs on the renderer
owner thread, recreates size-dependent swapchain resources, and invalidates
the TAAU history so samples from different render extents are never mixed.

This first controller is intentionally limited to internal resolution. It
does not yet use memory-pressure telemetry, dynamic geometry budgets, or
per-pass quality policies.
