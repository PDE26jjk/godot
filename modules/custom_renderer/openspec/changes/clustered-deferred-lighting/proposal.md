## Why

The custom renderer currently produces only a direct base-color result and has
no dynamic local-lighting pipeline. Its canonical geometry contains only
position and UV1, and its material pages contain only albedo data, so the
existing batching input cannot produce a representative PBR deferred surface.

Performance validation is also fragmented. The initial benchmarks were run by
agent-launched instances, while the user observes the editor and its debugger
sessions interactively. That makes it difficult to correlate the exact editor
scene, frame range, and Visual Profiler stages without repeated manual
communication.

## What Changes

- Expand the deferred-compatible geometry contract to include position,
  geometric normal, UV1, and tangent data where normal mapping requires it,
  with explicit compressed and uncompressed layout variants.
- Expand material and texture data to support the required PBR channels,
  including base color, normal, roughness, metallic, ambient occlusion, and
  emission where the reference material enables them.
- Add versioned geometry, material, pipeline, and surface contracts with
  explicit fallback for unsupported or over-budget inputs.
- Add compact single-sample deferred surface attachments.
- Add a clustered light-index builder with 32 by 32 pixel screen tiles and 32
  view-depth slices; orthographic views use linear depth slicing and
  perspective views use logarithmic slicing.
- Assign each light only to cells covered by its screen-space and depth bounds;
  large-contribution and assignment-overflow lights use a bounded global list
  so correctness is retained at additional shading cost.
- Resolve dynamic directional, point, and spot lights in a deferred lighting
  pass.
- Consume runtime directional CSM and positional shadow data from the shared
  shadow manager with PCF/PCSS filtering; do not add VSM.
- Keep transparent surfaces on an ordered, dynamically lit forward path.
- Use single-sample deferred surfaces with FXAA or SMAA. TAA and hardware MSAA
  deferred support are separate changes.
- Add an editor-attached MCP profiler bridge for reading the active editor's F5
  Visual Profiler frames and editor scene statistics. The bridge must not
  launch a replacement editor or game for performance measurements.
- Introduce a surface-resolution boundary so a future visibility-buffer
  frontend can replace the G-buffer without changing lighting, shadows, or
  culling.
- Exclude GI, lightmaps, SDFGI, VoxelGI, and offline lighting caches.
- Leave rectangular area lights on an explicit unsupported or fallback path.
- Defer texture streaming, per-channel unique-texture memory inventory, and
  demand-sized material-page allocation to a follow-up change; the current
  change documents these gaps without treating them as completion criteria.

## Capabilities

### New Capabilities

- `rendering/clustered-deferred-lighting`: versioned deferred geometry and
  material inputs, compact surface data, clustered dynamic-light indexing,
  dynamic shadow sampling, transparent fallback, and replaceable opaque
  surface resolution.

### Modified Capabilities

None. The change extends the archived `dynamic-shader-grouped-batching`
contract and the archived `gpu-shadow-caster-culling` contract.

## Impact

- Custom-renderer geometry-pool layouts, source snapshots, ABI versions, and
  pipeline identities.
- Material parameters, texture-page pools, sampler bindings, memory budgets,
  and fallback classification.
- Deferred render buffers, shader sources, clustered light storage, and
  post-processing.
- Directional CSM and positional-shadow sampling from the shared shadow
  manager.
- Transparent forward material and lighting paths.
- GPU shadow-caster culling as the preferred dependency for supported shadow
  views.
- Fully dynamic lighting and shadow behavior without GI or baked data.
- Editor debugger profiling capture, bounded profiler-frame storage, and MCP
  performance report contracts.
