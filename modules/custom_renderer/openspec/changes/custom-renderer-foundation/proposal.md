## Why

The current custom renderer inherits `RenderForwardClustered` only to reuse
scene and render-buffer plumbing. That coupling exposes Forward+-specific
cluster, GI, shadow and surface-cache state even though the custom renderer
does not implement those effects.

## What Changes

- Replace the `RenderForwardClustered` inheritance with a dedicated
  `RendererSceneRenderRD` subclass.
- Add custom render-buffer data and pass orchestration owned by the custom
  renderer.
- Introduce a replaceable high-level shading strategy boundary so forward,
  deferred or other scene shading paths can change without altering lower-layer
  geometry, material, batching or pipeline contracts.
- Provide one minimal base-color shading strategy that renders the
  `orthographic-1/main.tscn` test scene on Vulkan.
- Keep transparent and skinned surfaces on a direct per-surface path while the
  static opaque batching path is developed separately.
- Introduce a custom geometry-instance type that owns instance lifetime,
  material-change invalidation and the future batching hooks.
- Exclude GI, SDFGI, VoxelGI, SSAO and Forward+ pass parity from this milestone.
- Disable dynamic-GI and volumetric feature initialization where the base
  renderer exposes capability queries, and explicitly document any remaining
  shared effect initialization.
- Provide explicit unsupported stubs for engine callbacks that are outside the
  custom renderer's current scope.
- Rate-limit repeated unsupported-feature diagnostics to one report per cause
  per session.
- Make the post-processing and final tonemap handoff an explicit shading
  contract instead of relying on inherited behavior.
- Require the custom rendering method to render the main scene in the editor 3D
  viewport so the implementation can be visually accepted without switching
  renderers.
- Document custom rendering-method string side effects and current registration
  limitations.
- Document Vulkan as the first target and defer D3D12 validation.

## Capabilities

### New Capabilities

- `rendering/custom-scene-foundation`: Defines the independent custom scene
  renderer host, render-buffer ownership, replaceable shading strategy boundary
  and unsupported-effect behavior.

### Modified Capabilities

None.

## Impact

- `modules/custom_renderer/render_base_color.h/.cpp`
- `modules/custom_renderer/register_types.cpp`
- Custom render-buffer and pass-orchestration classes
- Custom geometry-instance implementation
- Renderer fallback behavior for transparent and skinned geometry
- `orthographic-1/main.tscn` baseline capture and Vulkan launch configuration
- Editor 3D viewport rendering and interaction validation
- Module architecture and validation documentation
- Engine integration changes in `main/main.cpp`,
  `servers/rendering/renderer_rd/renderer_compositor_rd.h` and
  `servers/rendering/renderer_rd/renderer_compositor_rd.cpp`
