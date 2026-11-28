# Dynamic Shader-Grouped Batching

## Status and scope

This document summarizes the current batching design. The normative planning
artifacts are:

- `openspec/changes/custom-renderer-foundation`
- `openspec/changes/pipeline-identity-cache`
- `openspec/changes/dynamic-shader-grouped-batching`
- `openspec/changes/pipeline-warmup`

The high-level scene shading path is replaceable. Forward, deferred or another
strategy may change without changing the lower-layer geometry, instance,
material, pipeline-cache or indirect-command contracts.

The first batching milestone targets static opaque geometry in the
`orthographic-1/main.tscn` scene on Vulkan. Transparent materials, skinned
geometry, unsupported vertex layouts and material-page incompatibilities use a
direct per-surface path.

GI, SDFGI, VoxelGI, SSAO, shadows and forward/deferred parity are outside the
batching changes.

## Layer boundaries

```text
scene host and shading strategy
  forward, deferred or another replaceable high-level implementation
              |
              v
batch contract
  geometry pages, instance/material records, indirect commands
              |
              v
pipeline contract
  identity, readiness, fallback and cache lifecycle
```

The scene host owns drawing into render targets. The batching layer must not
depend on Forward+ instance buffers, cluster data, GI data or shadow-atlas
state. Pipeline identity and availability are inputs to batching rather than
properties of a material.

## Pipeline identity

`pipeline-identity-cache` owns the immediate pipeline work:

- Include shader variant, vertex format, framebuffer format, render-pass index,
  sample count, primitive, blend, depth, rasterization, specialization and
  multiview state.
- Keep process-local numeric IDs only in the runtime cache key.
- Use a semantic attachment and shader signature for persistent diagnostics.
- Preserve entries across framebuffer and MSAA changes.
- Resolve pipelines before draw-list recording.

The first base-color strategy does not have a representative set of depth,
alpha-mask or shadow variants. Project manifests, critical warmup, speculative
priority and general fallback-family selection are therefore deferred to the
later `pipeline-warmup` change.

## GPU records

The first instance, material, geometry-range and indirect-command ABI is frozen
in `gpu_batching_abi.h`. Version 1 has compile-time size, alignment and field
offset assertions.

```cpp
struct alignas(16) InstanceRecord {
    float transform[12];
    uint32_t material_index;
    uint32_t object_id;
    uint32_t flags;
    uint32_t padding;
};

struct alignas(16) MaterialRecord {
    float albedo[4];
    uint32_t albedo_page;
    uint32_t albedo_layer;
    uint32_t sampler_class;
    uint32_t flags;
};

struct alignas(16) GeometryRange {
    uint32_t vertex_offset;
    uint32_t vertex_count;
    uint32_t first_index;
    uint32_t index_count;
};
```

The ABI header includes only `<cstddef>` and `<cstdint>`. It does not depend on
Forward+, Deferred, GI, shading-strategy or rendering-server internals.

The shader first uses `gl_InstanceIndex` as the instance index source.
Godot's Vulkan driver disables `shaderDrawParameters`, and the engine does not
use `gl_BaseInstance`, `gl_BaseVertex` or `gl_DrawID`. An indirect-draw spike
verified `gl_InstanceIndex` for non-zero `firstInstance` before geometry-pool
implementation proceeded. Enabling Vulkan device features is not part of the
first milestone.

D3D12 instance-ID and start-instance semantics must be validated independently
before this ABI is enabled on that backend.

The page-shader direct path supplies a 4-byte `instance_index` push constant and
reads transforms and materials from storage buffers. The batching shader reads
the same storage record from the indirect command's `firstInstance` through
`gl_InstanceIndex`.

The final direct fallback shader is storage-buffer independent: it receives
transform, albedo, sampler class and flags through an 80-byte push constant.
This path is used when command capacity or instance/material record capacity is
exhausted.

## Geometry pool

Each eligible surface receives a persistent range in page-allocated global
vertex and index buffers. Object movement changes only its instance transform.

The first canonical layout is:

```text
float32 POSITION
float32 UV1
uint32 indices
```

The initial residency path uses background CPU conversion. Mesh storage retains
a copy-on-write CPU snapshot when a surface is created, so conversion no longer
performs synchronous GPU readback. Worker tasks expand positions and UVs and
write local LOD0 indices. The render thread finalizes a bounded amount of
completed ranges per frame and performs the GPU upload there.

Up to 64 conversion jobs may be in flight. A surface whose conversion is queued
or running remains on the direct path until its canonical range is ready. A GPU
conversion path is a separate optimization and must produce the same
destination layout before it can replace the CPU path.

The Bistro import enables generated LODs. The first batched milestone renders
LOD0 and reports the selected LOD. Per-frame LOD selection is deferred.

Unsupported source formats, skinned geometry, blend shapes and pool-budget
failures remain on the direct path.

The first pool implementation uses 4 MiB vertex and index pages, with new
pages created inside the frozen resource budgets. Mesh surface generation
invalidates replaced or updated ranges. Released ranges enter a delayed reuse
queue and are unavailable for at least two frames. Resident static ranges are
not evicted merely for being off-screen.

## Material pages

Albedo textures are placed in compatible texture-array pages. Compatibility
includes format, dimensions, mip behavior and sampler class.

On the current Bistro test scene, the 62 visible unique BaseColor textures have
three format-and-size groups:

- DXT1 2048 x 2048, 42 textures
- DXT5 2048 x 2048, 3 textures
- DXT5 16 x 16, 17 textures

The current custom path uses one fixed anisotropic repeat sampler class for all
textured materials. The scene resource probe reports 66 material resources and
63 textures when all scene nodes are included.

Material pages are bounded by a 1536 MiB source-plus-page aggregate budget,
four channel sub-budgets, and 16 pages. Diagnostics report
source texture memory, allocated page memory, duplicate residency and rejected
textures. Incompatible or over-budget materials use the direct path rather than
sampling the wrong layer.

The accepted scene run uses five pages including the white fallback page. It
assigns 62 material layers from 62 source textures, consumes 357,927,428 page
bytes and 134,224,624 source bytes, and rejects no texture at the default
budget. See `batching_material_pages.md` for compatibility and failure-test
details.

## Indirect commands

Each visible eligible surface contributes one indexed indirect command:

```cpp
struct alignas(4) IndirectIndexedCommand {
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t first_index;
    int32_t vertex_offset;
    uint32_t first_instance;
};
```

Compatible commands are contiguous within one pipeline group and ordering
boundary. The shading strategy supplies the pass index and optional order
priority; the batching layer does not introduce a depth-layer concept.

Vulkan uses `vkCmdDrawIndexedIndirect`, D3D12 uses `ExecuteIndirect` and Metal
loops internally. Diagnostics distinguish one `RenderingDevice` submission from
the number of native backend commands.

Vulkan enables `multiDrawIndirect` and `drawIndirectFirstInstance` when the
device exposes them. `RenderingDevice` exposes both through
`SUPPORTS_MULTI_DRAW_INDIRECT` and
`SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE`. If either capability is unavailable,
the renderer submits one indirect command per call and reports degraded
capability.

The command builder validates the complete range:

```text
command_offset + draw_count * stride <= command_buffer_size
```

`RenderingDevice` validates only that the first command fits in the buffer.

On the fixed Bistro scene, 1405 eligible static opaque surfaces produce 1405
commands in three pipeline/page groups. Vulkan receives three
`vkCmdDrawIndexedIndirect` submissions. The remaining 572 surfaces use direct
draws: 570 transparent surfaces and two skinned surfaces.

## Frame flow

```text
resolve pipelines before draw recording
  -> classify static opaque surfaces
  -> reserve or reuse geometry range
  -> append instance and material records
  -> append indexed indirect command
  -> bucket by pipeline, pass and order priority
  -> upload frame-ring buffers
  -> indirect submission per eligible group
  -> direct transparent and dynamic fallback draws
```

Instance, material and command buffers use a frame ring sized for the configured
number of frames in flight. Geometry ranges become reusable only after GPU work
that references them has completed.

`BatchingGPUStorage` maintains a last-uploaded copy for each ring slot. It
compares current records with that slot's copy and uploads only contiguous
dirty ranges. Stable instance keys consist of the object and surface; material
keys consist of the material resource and the per-instance alpha value.

The frozen geometry budgets are 256 MiB for vertices and 128 MiB for indices.
The frame ring uses two frames in flight.

## Direct fallbacks

The direct path remains first-class for:

- Transparent materials and required back-to-front ordering.
- Skinned or blend-shape geometry.
- Vertex layouts outside the canonical batch layout.
- Incompatible or over-budget texture pages.
- Pipeline identities that cannot be resolved for batching.
- First-instance capability is unavailable.
- Indirect command or storage-record capacity is exhausted.

The direct path must not record an indirect command with an incompatible vertex
array, index format or pipeline.

Runtime validation switches:

```text
CUSTOM_RENDERER_BATCHING=0|1
CUSTOM_RENDERER_FORCE_SINGLE_INDIRECT=1
CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE=1
CUSTOM_RENDERER_FORCE_BATCH_PIPELINE_FAILURE=1
CUSTOM_RENDERER_FORCE_ORDER_SPLIT=1
CUSTOM_RENDERER_BATCHING_INSTANCE_LIMIT
CUSTOM_RENDERER_BATCHING_MATERIAL_LIMIT
CUSTOM_RENDERER_BATCHING_COMMAND_LIMIT
CUSTOM_RENDERER_GEOMETRY_VERTEX_BUDGET_MIB
CUSTOM_RENDERER_GEOMETRY_INDEX_BUDGET_MIB
CUSTOM_RENDERER_MATERIAL_PAGE_BYTE_BUDGET_MIB
CUSTOM_RENDERER_MATERIAL_PAGE_LIMIT
```

The forced capability and failure switches are diagnostics. The budget limits
may only lower the frozen defaults for validation.

## Diagnostics

The renderer reports:

- Visible and batch-eligible surfaces.
- Pipeline groups and indirect commands.
- `RenderingDevice` submissions and native backend command counts.
- Direct fallback reasons and counts.
- Geometry-pool bytes, page count, conversion time and failed allocations.
- Material-page bytes, duplicate residency, layer assignment and failures.
- Pipeline cache hits, misses, creation requests and failures.
- Selected LOD and command-range validation failures.

Unsupported-feature diagnostics are rate-limited to one report per cause per
session.

Instance and material stable records carry a last-used frame. Records unused for
the frame-ring safety window are returned to free lists. Mesh structure revision
covers surface addition, removal and mesh clearing; stale ranges are pruned even
when no retention-based eviction is used.

## Measured validation

Three independent processes per mode produced stable structural counters. With
300 warmup and 120 measured frames at 1280 x 720 MSAA 4x:

| Metric | Direct | Batched |
|---|---:|---:|
| Collect Draw Items CPU median | 2.270 ms | 2.214 ms |
| Total CPU median | 5.199 ms | 4.522 ms |
| Record-pass CPU median | 1.529 ms | 0.644 ms |
| Pipeline/material/vertex binds | 1977 | 575 |
| Indirect submissions | 0 | 3 |

Per-frame material resolution is cached by material RID. The hot loop also
hoists instance- and mesh-level invariants and reads the feasibility-spike
switch once per frame instead of once per surface. Compared with the previous
accepted batching baseline, `Collect Draw Items` fell from 5.280 ms to
2.214 ms and total batched CPU time fell from 7.351 ms to 4.522 ms.

All three runs remained within the structural, CPU and GPU stability thresholds.
The primary comparison still focuses on CPU and submission-count improvements;
GPU timing is recorded as supporting data for this machine.

The asynchronous conversion fix was validated separately with an orthographic
wall-to-hall camera reveal. The previous synchronous implementation reached a
337.565 ms frame. The fixed implementation has a 19.118 ms maximum, with no
measured frame above 20 ms, reaches all 1405 geometry ranges, and reports no
pending or failed conversions.

The fixed-scene image differs by one pixel out of 921600. Fixed-frame-rate
animation and a material-mutation plus scene-reload capture also differ by one
pixel. The documented image tolerance is 0.001 percent of pixels and 128
per-channel error; each observed case is below 0.0002 percent.

The Vulkan RenderDoc after-capture contains 1405 indirect subcommands grouped
into three native indirect submissions and 572 direct fallback draws. The custom
color pass still covers 997256 triangles and no high-severity validation
messages are present.

Machine-readable results:

- `docs/benchmarks/batching_performance.json`
- `docs/benchmarks/batching_image_comparison.json`
- `docs/benchmarks/batching_renderdoc_before.json`
- `docs/benchmarks/batching_renderdoc_after.json`
- `docs/benchmarks/batching_failure_validation.json`

## Acceptance criteria

- Static opaque Bistro surfaces render through indirect grouping.
- Different materials with compatible pipelines share one group.
- Transparent and skinned surfaces remain correct through direct paths.
- Moving objects update transforms without rebuilding geometry.
- The orthographic camera, floor, Bistro environment and character match the
  documented base-color baseline.
- No pipeline is created while a draw list is recording.
- Command-buffer bounds are validated before submission.
- Material and geometry memory remain within configured budgets or fall back.
- RenderDoc shows the expected reduction in state-bound draw submissions.

## Required spikes

Before production batching code starts:

1. Verify `gl_InstanceIndex` with non-zero `firstInstance` on Vulkan.
2. Measure CPU conversion of compressed Bistro geometry.
3. Compare CPU and GPU conversion only after the destination layout is fixed.
4. Record Vulkan multi-draw capability and test the degraded submission path.
