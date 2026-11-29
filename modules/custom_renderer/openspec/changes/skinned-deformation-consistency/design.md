## Context

See `proposal.md` for motivation. Godot deforms skinned and blend-shape
attributes in MeshStorage before draw. The custom renderer consumes those
deformed mesh-instance vertex arrays but needs to prove that the bound version
contains the attributes required by the active material and that visible and
shadow draws reference the same animation update.

## Goals / Non-Goals

**Goals:**

- Validate the active deformed vertex version.
- Use the same deformation revision for visible and shadow draws.
- Provide stable fallbacks for incomplete tangent or normal data.
- Preserve current MeshStorage deformation compute.

**Non-Goals:**

- Read bone weights in the custom scene shader.
- Replace skeleton or blend-shape compute deformation.
- Define editor overlay rendering semantics.
- Add virtual shadow maps or dynamic GI.

## Decisions

### Treat the active mesh-instance version as authoritative

Dynamic eligibility and material input selection will use the active
mesh-instance version returned by MeshStorage. The renderer will validate the
actual input mask and vertex format used by the draw rather than inferring
capabilities from the source mesh.

### Track deformation with a monotonic revision

The revision will change when the current deformed buffer is produced. It will
not use the 0/1 buffer index alone. Visible and shadow draws may use different
vertex-array RIDs and input masks while referencing the same mesh-instance
deformation revision.

### Keep shadow correctness ahead of static GPU reuse

Dynamic casters that cannot reference the exact deformed buffer will remain on
the CPU-selected correctness path. Static geometry keeps the existing GPU path.

### Use visible deterministic fallbacks

Invalid tangent spaces or incomplete active attributes will select a documented
fallback and emit one bounded diagnostic. A surface will not be silently
dropped, nor will it sample an unvalidated tangent basis.

## Risks / Trade-offs

- **Frequent mesh-instance updates add comparison work** -> retain bounded
  per-instance revisions and measure dynamic-character submission cost.
- **Different input masks produce different vertex-array RIDs** -> compare the
  shared deformation revision, not the RID.
- **Fallback paths can temporarily reduce visual fidelity** -> keep the surface
  visible and report the exact missing capability.
- **Shadow paths may differ by platform** -> validate direct, GPU-selected, and
  mixed selection separately.

## Migration Plan

1. Preserve the controlled skinned and blend-shape fixtures.
2. Validate active vertex-version and deformation revision instrumentation.
3. Complete fallback diagnostics and path-stability checks.
4. Validate visible and shadow deformation alignment.
5. Run reload, recreation, and image-continuity acceptance.
