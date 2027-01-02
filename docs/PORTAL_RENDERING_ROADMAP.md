# Portal rendering roadmap and budget policy

## Current renderer state

The current Vulkan renderer draws the two linked portal views with stencil masks
and scissor rectangles inside the main scene render pass. It rejects portal views
outside the viewport and clips remote geometry at the exit plane. The subviews
share the main scene colour/depth/velocity attachments, internal render extent,
and final TAAU resolve. This is not yet a recursive offscreen render-target system:
a scissor rectangle does not reduce shading resolution, and previous view matrices
are not independent temporal colour histories.

## Implemented planning policy

`render/PortalRenderBudget.h` adds a renderer-independent CPU planning layer.
It clips normalized projected bounds, rejects invalid/off-screen or sub-threshold
views, enforces recursion and total pixel budgets, and chooses quarter, half, or
native target quality from projected pixel area. Native TAAU is only requested for
the largest portal views. Each view receives a stable identity derived from the
root camera stable ID and the ordered portal stable-ID path. This makes A->B and
B->A distinct views and gives each view a separate temporal-history key.

The planner also compares a complete target signature (path, transform/content/
lighting revisions, extent, and quality) before reporting a cached target reusable.
It is a policy and testable contract, not yet connected to Vulkan allocation,
render-graph scheduling, or shader execution.

## Required Vulkan integration

1. Build a recursive portal-view tree from the main camera and map each camera
   through the ordered entry/exit portal transforms.
2. Use the planner before allocating or recording any portal pass. Enforce both
   recursion and a total pixel budget, and order accepted views deepest-first.
3. Allocate per-view colour/depth/velocity targets from a bounded pool. Keep
   target lifetime tied to the submitted frame fence; never recycle an image still
   referenced by in-flight command buffers.
4. Render small/distant views at quarter or half resolution. Large views may use
   native-resolution TAAU; smaller tiers should use a cheaper spatial resolve when
   temporal reconstruction would cost more than it saves.
5. Give every path its own ping-pong history colour, previous virtual camera,
   jitter sequence, motion-vector interpretation, and validity. Invalidate it on
   path, camera, transform, content, lighting, target extent, or quality changes.
6. Composite portal textures deepest-to-root, then run one final main-view
   post-processing, tone-map, and presentation chain wherever compatible with
   transparency and depth semantics.

## Cache invalidation

A target is reusable only when the complete signature remains equal. In the Vulkan
integration the content revision must include all visible dynamic geometry,
materials, lighting/shadows, environment and animation state that can change the
view. A revision mismatch invalidates that target; unrelated changes outside its
visible set should not. Cache hits must never reuse stale temporal history after
a target extent or quality transition.

## Metrics

Expose visible/culled views, recursion depth, projected and allocated pixels per
quality tier, cache hits/misses, history resets, and GPU time for portal rendering,
resolve, and composition. Tune thresholds using those measurements rather than
assuming the main-view TAAU cost predicts portal-view cost.
