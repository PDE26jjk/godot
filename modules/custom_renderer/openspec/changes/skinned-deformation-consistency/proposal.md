## Why

Skinned and blend-shape surfaces must use the active MeshStorage deformation for
visible shading and shadow rendering. Source mesh metadata alone does not prove
that the currently bound normal, tangent, and deformation revision match the
animation frame. Without a shared correctness contract, small pose changes can
produce unstable shading or shadows that use a different deformation state.

## What Changes

- Validate active mesh-instance vertex attributes rather than source-format
  metadata alone.
- Record and compare a monotonic deformation revision across visible and shadow
  draws.
- Require a valid material basis before a dynamic surface enters the lit forward
  path.
- Keep dynamic casters on the correctness path when GPU shadow selection cannot
  reference the exact deformation.
- Add bounded fallback diagnostics and fixed-phase skinned and blend-shape
  regression coverage.

## Capabilities

### New Capabilities

- `rendering/skinned-deformation-consistency`: consistent active deformation
  inputs for dynamic visible surfaces, lighting, normals, tangents, and shadows.

### Modified Capabilities

None.

## Impact

- MeshStorage mesh-instance vertex-version access.
- Dynamic forward material eligibility and fallback selection.
- Skinned and blend-shape shadow caster selection.
- Deformation revision diagnostics and controlled animated fixtures.

This change is independent of the editor overlay compatibility architecture.
