## Why

The custom renderer replaces Forward+ as the scene renderer, but it does not
provide an equivalent execution path for arbitrary `ShaderMaterial` instances
used by editor gizmos. Reimplementing each gizmo material inside the custom
renderer is brittle and unacceptable. The renderer needs one general
compatibility path that preserves the original scene material behavior while
the main scene continues to use the custom deferred renderer.

## What Changes

- Add a reusable forward scene-material compatibility pass for editor overlay
  layers.
- Reuse the existing spatial shader compiler, material data, pipeline,
  uniform-set, vertex-format, and push-constant contracts instead of emulating
  material properties from shader source text.
- Preserve arbitrary editor vertex and fragment shader behavior, uniforms,
  vertex colors, point sizing, billboarding, transparency, depth, cull, blend,
  and render-priority semantics.
- Remove the generic static editor overlay shader and material-text
  heuristics as the compatibility mechanism.
- Keep editor gizmos pipeline-agnostic. No gizmo-specific rendering code,
  material names, or shader identifiers will be added to the custom renderer.
- Render only editor-reserved layers through the compatibility pass without
  entering clustered lighting, deferred G-buffer generation, or shadow
  casting.

## Capabilities

### New Capabilities

- `rendering/forward-material-compatibility`: a renderer-independent
  compatibility path for executing original spatial materials on editor
  overlay layers.

### Modified Capabilities

None.

## Impact

- Renderer selection, spatial shader initialization, and material data
  ownership.
- Forward+ render-list extraction and reusable material draw descriptors.
- Custom renderer editor-overlay submission and framebuffer integration.
- Pipeline, uniform-set, and push-constant caching.
- Editor overlay fixtures and Forward+ comparison captures.

This change replaces the static editor-overlay shader approach. It does not
modify editor gizmo implementation files and does not depend on a particular
gizmo, handle, grid, or selection-box material.
