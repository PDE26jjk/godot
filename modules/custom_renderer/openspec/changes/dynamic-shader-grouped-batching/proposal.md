## Why

Once an independent custom scene host and a pipeline lifecycle exist, the
remaining per-surface cost is geometry binding, material selection and one draw
submission per visible surface. Heterogeneous scenes therefore need a stable
lower-layer batching contract.

## What Changes

- Add a persistent GPU geometry pool for mesh surfaces.
- Add per-instance transform and material records in GPU storage buffers.
- Batch heterogeneous meshes by compiled pipeline instead of material identity.
- Submit compatible indexed commands through one `RenderingDevice` indirect
  submission per pipeline group.
- Use `gl_InstanceIndex` for instance-record lookup and validate non-zero
  `firstInstance` behavior before implementation.
- Validate complete command ranges and provide a safe per-command fallback when
  grouped indirect submission is unavailable.
- Pack compatible albedo textures into material pages and preserve a direct
  fallback for incompatible textures.
- Keep transparent, skinned and unsupported geometry on direct per-surface
  paths.
- Store and report LOD0 geometry ranges in the first milestone.
- Enforce observable geometry-pool and material-page memory budgets.
- Add diagnostics for geometry residency, pipeline groups, indirect commands,
  material-page failures and fallback draws.

This change consumes, but does not define, the shading strategy boundary from
`custom-renderer-foundation`, the pipeline identity and cache from
`pipeline-identity-cache`, and any later fallback state from
`pipeline-warmup`.

## Capabilities

### New Capabilities

- `rendering/dynamic-shader-batching`: Dynamic batching of heterogeneous mesh
  surfaces using pipeline groups, GPU instance/material records and indirect
  draw submission.

### Modified Capabilities

None.

## Impact

- `modules/custom_renderer` renderer orchestration and shader interfaces.
- Mesh surface GPU buffer introspection.
- Custom geometry pool, instance buffer, material buffer and command buffer
  ownership.
- Vulkan validation and backend-neutral indirect-submission contracts.
- RenderDoc and in-engine batching diagnostics.
- Direct per-surface paths remain as fallback for unsupported batching inputs.
- Feasibility spikes for Vulkan `gl_InstanceIndex`, indirect capability and
  geometry conversion cost.
