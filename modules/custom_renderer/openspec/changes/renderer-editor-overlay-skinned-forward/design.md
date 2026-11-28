## Context

See `proposal.md` for motivation. Godot deforms skinned and blend-shape
positions, normals, and tangents in the MeshStorage compute path before draw.
The custom renderer therefore does not need to read bone weights in its main
scene shader. The current defect is instead in which mesh-instance vertex
version is bound, whether the active tangent/normal attributes are valid, and
how material semantics are translated.

Editor selection boxes and manipulators are ordinary scene instances on
editor-reserved high layers with special material and shader behavior. Node
gizmos and selection boxes use `GIZMO_EDIT_LAYER` (26), while viewport transform
manipulators use `GIZMO_BASE_LAYER + viewport_index` (27 through 30). Other
editor-only overlays occupy nearby reserved layers. These surfaces rely on
unshaded rendering, depth-test disabling, on-top alpha behavior, transparent
render priority, point size, billboard behavior, fixed-size behavior, and in
some cases dedicated vertex animation.

## Goals / Non-Goals

**Goals:**

- Restore editor selection boxes and transform manipulators.
- Keep editor overlay behavior separate from scene PBR lighting and clustering.
- Validate the actual mesh-instance attributes used by animated surfaces.
- Make dynamic surface and shadow deformation consistent.
- Add small reproducible editor and animated-mesh validation scenes.

**Non-Goals:**

- Add general support for arbitrary user ShaderMaterials.
- Add editor-only materials to deferred clustering.
- Replace MeshStorage skeleton or blend-shape compute deformation.
- Add virtual-shadow-map or GI behavior.

## Decisions

### Add a dedicated editor overlay compatibility path

Editor gizmos will be classified before ordinary scene materials and submitted
after scene lighting with their own pipeline state.

The stable first filter will be `Engine::is_editor_hint()` combined with the
editor-reserved overlay layer mask. That mask must include the
`GIZMO_EDIT_LAYER` bit used by node gizmos and selection boxes and the
`GIZMO_BASE_LAYER + viewport_index` bits used by viewport transform
manipulators; the implementation will inventory and document any additional
reserved editor-only layers it claims. Material-pattern inspection will then
classify the required overlay behavior. This avoids treating user-scene
transparent or unshaded materials as editor overlays while also avoiding the
incorrect assumption that every manipulator uses layer 26.

The overlay pipeline will preserve:

- unshaded response;
- alpha blending;
- optional depth-test disabling;
- on-top alpha behavior;
- render priority;
- editor-defined colors and vertex colors where present.
- point-size and point-size emulation behavior;
- billboard and fixed-size screen-facing behavior.

The overlay pipeline will be a separate render phase and will not enter
clustered light assignment or shadow-caster generation.

Alternative rejected: forcing gizmos through forward PBR. It makes overlays
light, shadow, and depth dependent and cannot preserve editor visibility.

### Preserve editor shader behavior through a compatibility boundary

Simple StandardMaterial3D gizmos can use a dedicated unshaded overlay shader.
Editor gizmos with custom vertex behavior, such as camera-facing rotation
handles, will either retain their compatible editor pipeline or use an explicit
fallback that preserves placement and visibility.

The first implementation will inventory editor overlay materials and record
which ones need custom shader behavior. A silent disappearance is not an
acceptable fallback.

Alternative rejected: treating all ShaderMaterials as ordinary scene custom
shaders. That loses editor semantics and expands scene shader support far
beyond this fix.

### Validate the active mesh-instance vertex version

Dynamic-path eligibility will be based on the attributes present in the active
mesh-instance vertex format and buffer, not only the source mesh format.
Position, normal, tangent, handedness, and UV bindings will be validated for
the version actually submitted.

The input contract also needs a dedicated overlay input mask rather than
changing the scene PBR input mask for every surface. It must provide an
explicit vertex-color path for editor overlays:

- request `ARRAY_COLOR` in the mesh-instance version;
- expose the color at the overlay shader's expected location;
- preserve the active version's UNORM representation;
- apply the editor-requested sRGB vertex-color conversion;
- include the color ABI in the overlay shader semantic identity.

When an editor material enables point-size emulation, the active mesh-instance
version must request that behavior instead of binding a version generated with
point-size emulation disabled.

The investigation must distinguish:

- valid MeshStorage compute deformation with invalid tangent data;
- valid deformation with an incorrect material basis;
- stale or mismatched surface and shadow buffers;
- shadow-only self-shadow instability.

Alternative rejected: assuming bones and weights must be read in the custom
shader. Godot already writes deformed attributes into the mesh-instance path.

### Use one deformation revision for surface and shadow

The visible surface and shadow caster will identify the same monotonic
mesh-instance deformation revision and animation frame. The revision token must
change whenever the current deformed buffer is produced; the `current_buffer`
field is only a 0/1 double-buffer index and must not be used as the revision by
itself. The token will include or hash the active buffer slot together with the
mesh-instance update serial and the skeleton or blend-shape inputs that produced
it. They may use different vertex-array RIDs because their input masks request
different attributes. GPU culling remains limited to eligible static geometry
unless it can reference the exact deformed buffer.

Skinned and blend-shape surfaces will remain CPU-shadow-selected when required
for correctness.

Alternative rejected: force all dynamic casters through the static geometry
page path. It cannot represent per-frame skin deformation safely.

### Extend overlay pipeline identity

Depth-test enable, depth-write enable, depth compare, depth-test-disabled
on-top behavior, blend mode, cull mode, point-size/billboard/fixed-size shader
semantics, vertex-color decoding, and overlay shader semantic version will
participate in the pipeline or physical-shader cache identity.

Alternative rejected: changing a global depth or blend state at draw time.
Depth-tested and x-ray overlays could reuse an incompatible cached pipeline.

### Keep fallback visible and explicit

Unsupported dynamic materials or invalid tangent spaces will use a documented
lit or direct fallback. The fallback must remain visible and stable and report
one bounded reason.

Alternative rejected: dropping the surface or sampling a zero/default tangent
basis. Both produce unstable shading and hide the capability gap.

## Risks / Trade-offs

- **Editor internals rely on non-StandardMaterial shaders** -> inventory gizmo
  material patterns and retain a compatibility path for each required class.
- **Overlay depth state differs by editor mode** -> test normal and x-ray
  selection states separately.
- **Dynamic vertex-version caching** -> validate format and buffer revision at
  draw preparation, not only when the source mesh changes.
- **Tangent defaults mask invalid data** -> test normal-mapped and
  non-normal-mapped animated materials separately.
- **Shadow fix affects performance** -> preserve the static GPU path for
  non-deforming geometry and measure animated-caster cost separately.
- **Editor layer classification is incomplete or too broad** -> use the full
  documented editor-reserved overlay mask, restrict it to editor hint mode,
  and keep a user-scene negative test.
- **Double-buffer index is mistaken for a revision** -> compare a monotonic
  update token and verify it changes across animation updates.
- **Overlay path availability changes** -> test deferred enabled, deferred
  disabled, base-color fallback, and MSAA fallback.

## Migration Plan

1. Add controlled editor and animated-mesh repro scenes.
2. Instrument actual mesh-instance attribute bindings and deformation-buffer
   revisions.
3. Implement the editor overlay path.
4. Correct dynamic attribute validation and fallback selection.
5. Align dynamic surface and shadow deformation.
6. Compare against Forward+ and retain an environment rollback to the existing
   direct path while validating.

The existing custom renderer method remains selectable throughout. No scene
data migration is required.
