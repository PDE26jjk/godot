## Context

See `proposal.md` for motivation and the delta spec for behavioral
requirements.

`custom-renderer-foundation` owns scene integration, render targets and the
replaceable high-level shading boundary. `pipeline-identity-cache` owns runtime
pipeline identity and cache lookup. `pipeline-warmup` later extends that layer
with manifests, readiness and fallback families. This change owns the
lower-layer representation of geometry, instances, materials and batch
commands.

Godot's Vulkan driver disables `shaderDrawParameters`, and the engine does not
currently use `gl_BaseInstance`, `gl_BaseVertex` or `gl_DrawID`. The first
milestone therefore cannot depend on those built-ins. `gl_InstanceIndex` is the
candidate instance lookup source and requires a Vulkan indirect-draw spike to
verify its `firstInstance` behavior.

The implementation target is the static opaque content of the orthographic
Bistro test scene. Transparent surfaces and skinned character geometry remain
on direct fallback paths.

## Goals / Non-Goals

**Goals:**

- Batch heterogeneous static mesh surfaces with compatible pipelines.
- Keep transforms, visibility and material data dynamic.
- Add material pages with deterministic fallback.
- Submit grouped indexed commands through one indirect call per pipeline group.
- Preserve pass ordering and direct fallbacks.
- Keep memory and command-buffer usage bounded and observable.

**Non-Goals:**

- Choose forward or deferred shading.
- Implement GI, SSAO, VoxelGI, SDFGI or shadows.
- Define pipeline identities, manifests or asynchronous compilation.
- Batch skinned, blend-shape or transparent geometry in the first milestone.
- Implement virtual geometry, cluster LOD or GPU occlusion culling.
- Change Vulkan device features or enable `shaderDrawParameters`.
- Implement per-frame LOD selection in the first batching milestone.

## Decisions

### Decision: Use the ready pipeline identity as the batch boundary

Material instances and material values remain data. Shader variants and
fixed-function state remain batch boundaries and come from the pipeline
lifecycle layer.

Alternative considered:

- Group by material identity. Rejected because different materials with the same
  compiled pipeline should share a batch.

### Decision: Use `gl_InstanceIndex` for the first instance lookup path

The first shader reads instance data using `gl_InstanceIndex`. It does not use
`gl_BaseInstance`, `gl_BaseVertex` or `gl_DrawID`.

A mandatory feasibility spike renders an indirect command with non-zero
`firstInstance` on Vulkan and verifies that the shader reads the expected
instance record. If the result is incorrect, the change returns to design before
geometry-pool implementation. Changing engine Vulkan device features is not part
of this change.

D3D12 is deferred. Its `SV_InstanceID` and indirect-start-instance semantics
must be validated independently before this batch ABI is enabled on D3D12.

Alternative considered:

- Enable `shaderDrawParameters` and use `gl_BaseInstance`. Rejected for the first
  milestone because it adds an engine-core compatibility requirement before
  `gl_InstanceIndex` behavior is tested.

### Decision: Store static geometry in page-allocated buffers

Eligible surfaces receive persistent ranges in global vertex and index buffers.
Object movement updates only per-instance transforms.

Alternative considered:

- Rebuild transformed vertices each frame. Rejected because it scales poorly and
  prevents reuse across moving instances.

### Decision: Canonicalize the first batch layout

The first batching milestone supports interleaved `POSITION` and `UV1` with
32-bit indices. Surfaces outside this layout use the direct path until additional
layouts or conversion paths are validated.

The initial conversion runs on the CPU from `mesh_get_surface()` during an
explicit load or residency phase, after determining the source compression
flags. It expands positions and UVs to float32 and writes LOD0 indices. The
conversion reports source size, destination size and elapsed time. A GPU
conversion path is deferred until CPU and GPU variants can be compared with the
same destination layout.

`MeshStorage` already exposes vertex, attribute, skin and index buffer RD
handles, so batching does not require a new raw-buffer ownership transfer.
Canonical residency still requires source-format, compression, stride and
surface-change information.

Alternative considered:

- Support every source vertex layout immediately. Rejected because one indirect
  group can bind only compatible vertex and index formats.
- Convert compressed source attributes in place. Rejected because the canonical
  batch shader must not depend on Godot's mesh compression flags.

### Decision: Keep instance and material records in storage buffers

The first ABI uses fixed, padded records:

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

The vertex shader reads the instance record by instance index. The fragment
shader reads the material record by material index. Geometry ranges are encoded
directly in indirect commands and are not duplicated in the instance record.

Alternative considered:

- Store the geometry range in each instance. Rejected because indirect indexed
  commands already carry the index range and base vertex.

### Decision: Use material pages with explicit compatibility

Albedo textures are placed in compatible array pages. Compatibility includes
format, dimensions, mip behavior and sampler class. Unsupported textures use the
direct path rather than being silently substituted.

Alternative considered:

- Require bindless texture indexing in the first milestone. Rejected because
  backend and shader capability parity must be validated separately.

Material pages have a configurable memory budget. Diagnostics report source
texture memory, page memory, duplicate residency and rejected textures. The test
scene's source textures are not repacked unless they fit the configured budget.

### Decision: Build per-frame commands in a frame-ring buffer

Instance, material and indirect-command data use buffers that remain valid for
the configured frames in flight. Geometry buffers are persistent and versioned.

Alternative considered:

- Rewrite one persistent command buffer every frame. Rejected because it can
  race with in-flight GPU reads.

The command builder validates that the end of the complete command range,
including `draw_count * stride`, is inside the buffer. It does not rely on
`RenderingDevice` to validate every command entry.

### Decision: Preserve strategy-provided pass and ordering constraints

The shading strategy supplies an opaque pass index and optional order priority
to the batch builder. The builder groups only within that ordering boundary.
The custom renderer does not introduce a depth-layer concept until the shading
strategy defines one. Transparent surfaces use a sorted direct path.

Alternative considered:

- Sort only by pipeline hash. Rejected because it discards strategy-provided
  pass and order-priority boundaries.

### Decision: Record one `RenderingDevice` indirect submission per group

Vulkan and D3D12 execute multiple commands through one indirect call. Metal may
lower the submission to a loop internally. Diagnostics count submissions at the
`RenderingDevice` level and native backend behavior separately.

Vulkan enables `multiDrawIndirect` and `drawIndirectFirstInstance` when the
device exposes them, but there is no current renderer-level capability query
for those features. A startup spike records their availability. If a backend or
device cannot execute the selected grouped submission safely, the command
builder falls back to one indirect submission per command and reports degraded
multi-draw capability.

Alternative considered:

- Promise one native multi-draw command on every backend. Rejected because the
  backend implementations differ.

### Decision: Keep direct fallback as a first-class path

Skinned, blend-shape, transparent, pipeline-incompatible and geometry-
incompatible surfaces remain drawable by the shading strategy's direct path.

Alternative considered:

- Convert all surfaces into the canonical pool. Rejected because dynamic and
  ordering-sensitive geometry would require separate semantics before batching
  itself is validated.

### Decision: Use LOD0 for the first geometry pool

Each eligible mesh surface stores the LOD0 index range. The batch path does not
implement per-frame LOD selection in the first milestone and reports the chosen
LOD in diagnostics. LOD storage and switching are added after the first range
allocation and indirect draw are proven.

Alternative considered:

- Store every LOD immediately. Rejected because it complicates range allocation
  and memory accounting before LOD selection semantics exist.

## Frame Flow

```text
ready/fallback pipeline selected
  -> static opaque surface classification
  -> persist or reuse geometry range
  -> append instance record
  -> append indexed indirect command
  -> bucket by pipeline and ordering key
  -> upload frame-ring records
  -> one indirect submission per eligible group
  -> direct transparent and dynamic fallback draws
```

## Risks / Trade-offs

- Canonical geometry conversion increases import or first-use cost → Persist the
  range, report conversion cost and keep unsupported layouts on the direct path.
- Material page constraints reject many real textures → Report failed
  compatibility reasons and preserve the direct path.
- One command per surface still limits GPU-side batching → Validate reduced
  submission cost before adding GPU-driven compaction.
- Skinned and transparent draws dominate the test scene → Measure them
  separately and do not attribute all remaining submission cost to static
  batching.
- Mesh resources can change after upload → Version surface data and invalidate
  geometry ranges after GPU completion.
- Indirect command and bound vertex array formats can mismatch → Validate
  pipeline, vertex format, index format and command layout before submission.

## Migration Plan

1. Add batching diagnostics and a direct-path baseline.
2. Add instance/material buffers while retaining one draw per surface.
3. Add the canonical geometry pool and range lifetime.
4. Add opaque indirect grouping for one pipeline.
5. Add material pages and multi-pipeline grouping.
6. Measure and document the supported surface ratio and draw-submission change.

Rollback:

- Disable indirect grouping and use the direct path while keeping persistent
  geometry and material diagnostics available.
