# RePhoGE runtime foundation

## Engine and project boundaries
The C++ runtime owns the Scene, physics, TFF+SEL, Vulkan renderer, input event
pump and IGameLayer lifecycle. Existing legacy EntityID calls remain source
compatible; new project code should use EntityHandle (index + generation) and
the packed sparse-set registry. The WPF .NET editor remains a separate C#
process; this change does not migrate it to C++.

## Project interface documents
Widgets are UTF-8 HTML/CSS/JavaScript documents using the versioned
RePhoGE-Widget 1 container. WidgetRuntime owns generation-safe handles and
uses IWidgetBackend to isolate browser providers. A platform provider is
injected before Engine::init; the editor's visual authoring tool uses
WebView2. WebView2 is not linked into the native engine, and the engine does
not embed the WPF process.

Important current boundary: this patch supplies the runtime contract and
document codec, plus the WPF designer/preview. It does not ship a concrete
off-screen WebView2/WebKitGTK/CEF provider or a Vulkan UI texture-composition
pass yet. A project that does not supply IWidgetBackend has widgets disabled
with a clear initialization message; the legacy bitmap overlay remains only
for engine diagnostics, not the intended project HUD.

## CPU/GPU scheduling
TFF+SEL, physics, entity logic, virtual-geometry build/selection and mesh
preparation retain deterministic CPU reference paths. The selected Vulkan
device is scored by queue capabilities, memory and image limits. Optional
GPU compute is selected only when device capabilities and memory permit.
Existing particle/skinning/post-process executors keep their CPU or non-compute
fallbacks. A Vulkan CPU ICD (for example a software rasterizer) can be selected
by Vulkan enumeration; there is not yet a standalone CPU rasterizer for
machines with no Vulkan ICD at all. The execution policy does not lower
sampling quality to hide hardware limits.

## Geometry and temporal history
Moving props now support oriented boxes, spheres, cylinders, cones, triangles,
simple concave planar polygons (ear clipping), and indexed triangle meshes.
Indexed meshes must be triangle lists. Polygon inputs that cannot be
triangulated are rejected. Temporal object positions are keyed by stable
prop/light IDs rather than vector indices. Frame capture is opt-in and copies
the presented swapchain image only when requested.

The existing virtual-geometry selector provides cluster LOD for the current
terrain path. This patch does not yet stream or cluster arbitrary dynamic
player/game meshes; that remains a separate integration task rather than
claiming a complete Nanite implementation.

## Known integration work
A production browser backend must render widget surfaces to GPU/CPU-backed
RGBA and feed an asynchronous Vulkan upload queue; the C# designer does not
by itself satisfy runtime rendering. A full no-Vulkan software rasterizer,
spatial acceleration structure for CollisionWorld overlaps, dynamic-mesh
cluster LOD integration, glyph/font shaping for legacy diagnostic overlay,
and real build/test execution remain follow-up work.
