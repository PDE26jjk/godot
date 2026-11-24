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

The first instance and material ABI is:

```cpp
struct alignas(16) GPUInstance {
    float transform[12];
    uint32_t material_index;
    uint32_t object_id;
    uint32_t flags;
    uint32_t padding;
};

struct alignas(16) GPUMaterial {
    float albedo[4];
    uint32_t albedo_page;
    uint32_t albedo_layer;
    uint32_t sampler_class;
    uint32_t flags;
};
```

The geometry range is encoded in the indexed indirect command. It is not
duplicated in the instance record.

The shader first uses `gl_InstanceIndex` as the instance index source.
Godot's Vulkan driver disables `shaderDrawParameters`, and the engine does not
use `gl_BaseInstance`, `gl_BaseVertex` or `gl_DrawID`. An indirect-draw spike
must verify `gl_InstanceIndex` for a non-zero `firstInstance` before geometry
pool implementation proceeds. Enabling Vulkan device features is not part of
the first milestone.

D3D12 instance-ID and start-instance semantics must be validated independently
before this ABI is enabled on that backend.

## Geometry pool

Each eligible surface receives a persistent range in page-allocated global
vertex and index buffers. Object movement changes only its instance transform.

The first canonical layout is:

```text
float32 POSITION
float32 UV1
uint32 indices
```

The initial residency path uses CPU conversion from `mesh_get_surface()` during
an explicit load or residency phase. It records source format and compression
flags, expands positions and UVs and writes the LOD0 index range. A GPU
conversion path is a separate optimization and must produce the same
destination layout before it can replace the CPU path.

The Bistro import enables generated LODs. The first batched milestone renders
LOD0 and reports the selected LOD. Per-frame LOD selection is deferred.

Unsupported source formats, skinned geometry, blend shapes and pool-budget
failures remain on the direct path.

## Material pages

Albedo textures are placed in compatible texture-array pages. Compatibility
includes format, dimensions, mip behavior and sampler class.

On the current Bistro test scene, the 70 BaseColor textures have three
format-and-size groups:

- DXT1 2048 x 2048, 50 textures
- DXT5 2048 x 2048, 3 textures
- DXT5 16 x 16, 17 textures

All 70 materials use anisotropic texture filtering. These measurements show
that page compatibility is plausible for this scene, but not that arbitrary
project materials fit one page.

Material pages have a configurable budget. Diagnostics report source texture
memory, allocated page memory, duplicate residency and rejected textures.
Incompatible or over-budget materials use the direct path rather than sampling
the wrong layer.

## Indirect commands

Each visible eligible surface contributes one indexed indirect command:

```cpp
struct DrawIndexedIndirectCommand {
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
device exposes them. The engine currently has no renderer-level capability
query for those features. A startup spike records availability. If grouped
submission is unsafe, the renderer emits one indirect call per command and
reports degraded capability.

The command builder validates the complete range:

```text
command_offset + draw_count * stride <= command_buffer_size
```

`RenderingDevice` validates only that the first command fits in the buffer.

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

## Direct fallbacks

The direct path remains first-class for:

- Transparent materials and required back-to-front ordering.
- Skinned or blend-shape geometry.
- Vertex layouts outside the canonical batch layout.
- Incompatible or over-budget texture pages.
- Pipeline identities that cannot be resolved for batching.

The direct path must not record an indirect command with an incompatible vertex
array, index format or pipeline.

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
