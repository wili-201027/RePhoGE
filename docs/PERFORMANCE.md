# Performance and visual-quality workflow

RePhoGE already exposes CPU timings and Vulkan timestamps for the major render
passes, and reuses post-process targets when their lifetimes and dimensions
match. Use those measurements before changing image quality or adding GPU work.

## Reproducible measurements

Record the GPU and driver, operating system, build configuration, resolution,
render scale, scene, and enabled effects. Warm up shader and pipeline creation
before collecting a capture. Compare frame-time percentiles (especially p50 and
p95) and individual pass timings rather than relying on average FPS alone.
Measure CPU submission time separately from GPU execution time.

Do not compare the Xvfb validation smoke test with a physical-GPU performance
run. The smoke test is for correctness and validation-layer errors, not for
benchmarking.

## Release build

Use the regular portable Release configuration first:

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel
ctest --test-dir build-release --output-on-failure
```

For toolchains with supported interprocedural optimization, enable LTO:

```bash
cmake -S . -B build-release-lto -DCMAKE_BUILD_TYPE=Release -DREPHOGE_ENABLE_LTO=ON
cmake --build build-release-lto --parallel
```

LTO is deliberately opt-in. It can improve cross-translation-unit inlining and
dead-code elimination, but it can also increase link time and peak memory. It
does not replace profiling, and it does not guarantee a frame-rate increase.
No `-march=native` or vendor-specific instruction set is enabled by default;
the shipped binary must preserve the engine's portable CPU fallbacks.

## HTML widget transport

The WPF host currently samples each visible WebView2 surface at 10 Hz. Before
creating the Base64 payload, it hashes the converted RGBA frame and skips the
bridge message when the image is byte-identical to the last successfully sent
frame. This avoids repeated Base64 allocations, JSON framing, local IPC traffic,
and runtime Base64 decoding for static widgets. The capture and PNG conversion
still happen, so this is a transport optimization rather than a GPU capture
optimization. A shared GPU texture / zero-copy path would require a separate
cross-process and cross-API resource-lifetime design.

## Optimization rules

- Keep expensive work out of the steady-state frame loop. Avoid device-wide
  idle waits and per-frame creation/destruction of Vulkan objects.
- Reuse transient render targets only when their resource lifetimes do not
  overlap and their formats, dimensions, and usage flags are compatible.
- Keep temporal history associated with stable object identity. A reorder or
  deletion must not transfer another object's history to the wrong surface.
- Preserve the current image-quality baseline while testing performance
  changes. Evaluate resolution scaling, sample counts, shadow quality, and
  temporal rejection against image-difference captures, not FPS alone.
- Keep CPU fallbacks for optional SIMD/compute paths and test both paths where
  practical.

## Work that needs an architectural decision

The largest remaining performance opportunities are not safe one-file tweaks:
a render graph with explicit transient-resource lifetimes and aliasing; GPU
visibility/cluster selection with indirect draws; a persistent bindless asset
and descriptor system; and a general mesh/material asset pipeline shared by
the runtime and editor. These changes affect synchronization, resource
ownership, project formats, and visual correctness. They should be designed
and benchmarked as staged migrations rather than merged as an unmeasured
rewrite.


## Incremental GPU instance preparation

The opaque instance batcher retains its sorted index order while the accepted
source sequence is unchanged. The cache compares each stable ID and the full
batch key, so changes to room, primitive, immutable geometry/revision, selected
virtual-geometry LOD, transparency, or transparent source order force a rebuild.
Transform and material updates alone do not invalidate batch ordering.

The render overlay exposes `SORT H` (order-cache hits) and `R` (order rebuilds).
In a stable scene, the expected steady-state result is one initial rebuild
followed by hits. This removes the per-frame `std::sort`; it does not remove
the required per-prop snapshot scan or GPU payload preparation.
