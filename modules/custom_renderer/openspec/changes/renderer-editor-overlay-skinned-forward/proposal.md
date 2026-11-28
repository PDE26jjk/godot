## Why

The current custom renderer drops editor gizmo overlay semantics after editor
surfaces are routed through the forward PBR path. For animated geometry, the
renderer uses MeshStorage-deformed mesh-instance buffers, but it validates
eligibility from source format metadata and does not prove that the active
normal/tangent version and deformation revision match the visible and shadow
draws. This makes selection indicators disappear and leaves animated shading
open to unstable normal, tangent, or shadow data.

## What Changes

- Add an editor-compatible overlay path for gizmos and selection indicators.
- Preserve `unshaded`, depth-test-disabled, on-top, transparent, render
  priority, point-size, billboard, and fixed-size behavior instead of treating
  editor overlays as opaque or lit PBR surfaces.
- Preserve or explicitly fall back from editor gizmo shader vertex behavior,
  including camera-facing rotation manipulators.
- Validate the active MeshStorage-produced skinned and blend-shape position,
  normal, and tangent attributes used by the visible forward draw.
- Identify dynamic geometry by a common monotonic deformation revision and
  animation frame across visible and shadow draws, without requiring identical
  vertex array RIDs or attribute layouts.
- Stop classifying dynamic geometry as forward PBR eligible unless its active
  vertex version supplies a complete and compatible material basis.
- Provide a visible, stable fallback for unsupported dynamic attribute and
  material combinations.
- Add controlled editor-overlay and animated-skeleton regression tests.

## Capabilities

### New Capabilities

- `rendering/editor-overlay-and-skinned-forward`: editor gizmo overlay
  compatibility and correct animated forward rendering, lighting, and shadows.

### Modified Capabilities

None in the archived main spec set. `rendering/clustered-deferred-lighting`
remains an unarchived delta and is treated as a dependency whose unfinished
animated-character and acceptance requirements are refined here.

## Impact

- Custom material resolution and transparent/overlay pipeline state.
- Editor gizmo and selection rendering.
- Forward PBR vertex inputs, skeleton resources, and blend-shape data.
- Skinned shadow-caster generation.
- Dynamic-geometry eligibility and fallback diagnostics.
- Editor viewport and animated-character validation scenes.

This change depends on the unarchived `clustered-deferred-lighting` change and
addresses acceptance gaps that currently prevent that change from being
archived. It refines the animated-character and transparent-overlay behavior
described there without redefining the archived capability paths.
