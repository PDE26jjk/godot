## Why

The custom renderer has no complete shadow-depth baseline, while its current
positional-light culling runs on the CPU through per-face convex queries and
linear filtering. Four point lights already cost about 5 ms. The renderer needs
runtime directional cascades and positional shadows before GPU caster
selection can be optimized safely.

## What Changes

- Add a shared runtime shadow manager for directional cascades and positional
  cube, dual-paraboloid, and spot views.
- Implement dynamic CPU reference shadow-depth rendering for directional CSM
  and positional lights, including atlas or cube target ownership, shadow
  pipelines, CPU caster lists, and image references.
- Preserve the existing renderer-independent shadow data flow while extending
  it with GPU view, command, count, and mixed CPU/GPU caster information.
- Add persistent GPU caster input at surface and pipeline granularity,
  including bounds, transform, masks, geometry and material identity, cull
  mode, and revision.
- GPU-cull GPU-eligible static opaque indexed triangle casters into per-view
  compact lists and indirect commands.
- Keep unsupported casters, including alpha-mask, skinned, blend-shape, and
  incompatible geometry in the first vertical slice on the CPU path within the
  same shadow view. Canonical non-indexed triangle surfaces may be converted to
  indexed geometry by the existing page converter; non-canonical layouts remain
  on the CPU path.
- Expose indirect-count drawing through `RenderingDevice` and its graph,
  including the required Vulkan feature query, limits, alignment, full command
  range validation, and synchronization.
- Guarantee that when the GPU path is selected, per-view storage can hold every
  candidate, so GPU work cannot discover a capacity overflow after submission.
- Split static and dynamic caster work. Only fully unchanged static scene and
  light inputs may reuse runtime caches; dynamic casters are tested every
  frame.
- Establish a shared shadow-view and shadow-frame contract that can later
  manage depth, CSM, cube, virtual, or other shadow storage through one
  ownership model.
- Preserve runtime invalidation for lights, transforms, visibility, geometry,
  material pipelines, and mesh lifetime changes without offline baking.

## Capabilities

### New Capabilities

- `rendering/gpu-shadow-caster-culling`: dynamic shadow-depth baselines,
  directional CSM and positional shadow views, GPU caster visibility,
  mixed-path composition, command compaction, diagnostics, and fallbacks.

### Modified Capabilities

None. The change extends the still-active dynamic batching implementation
contracts, but there is not yet an archived batching capability in
`openspec/specs/`.

## Impact

- `CustomSceneRenderer`, `RenderDataRD`, scene shadow-data handoff, and custom
  shadow-pass ownership.
- `RendererSceneCull`, directional CSM setup, positional-light shadow setup,
  and custom shadow rendering.
- `LightStorage` shadow atlas, cube, and directional texture usage.
- New custom-renderer shadow view, caster, command, and count storage.
- `RenderingDevice`, `RenderingDeviceGraph`, feature reporting, and Vulkan
  feature enablement.
- Vulkan implementation first; D3D12 support follows the existing
  indirect-count driver path.
- Benchmark and image-validation tooling for directional CSM, point, and spot
  shadows.
