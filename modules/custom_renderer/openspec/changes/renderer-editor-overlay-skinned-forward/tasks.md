## 1. Reproduction and Diagnostics

- [ ] 1.1 Add a controlled editor fixture with a selected MeshInstance3D and
  verify normal selection, x-ray selection, translate, rotate, and scale
  indicators are visible; retain Forward+ and custom-renderer captures
- [ ] 1.2 Inventory editor overlay materials and verify the inventory records
  unshaded mode, transparency, depth-test disabling, on-top behavior, render
  priority, point-size/billboard/fixed-size behavior, vertex-color usage,
  reserved layer mask, and custom shader usage
- [ ] 1.3 Add bounded diagnostics for editor overlays that are classified as
  unsupported or omitted; verify every failed gizmo reports one reason
- [ ] 1.4 Add a controlled skinned and blend-shape mesh with a small idle pose
  change; verify captured position, normal, tangent, and shadow states are
  reproducible at fixed animation phases
- [ ] 1.5 Instrument active mesh-instance vertex version, attribute locations,
  buffer slot, monotonic deformation revision, source format, and dynamic
  fallback reason; verify the data distinguishes source capabilities from
  actually bound attributes and does not treat the 0/1 buffer slot as a revision

## 2. Editor Overlay Compatibility

- [ ] 2.1 Classify editor selection, node-gizmo, and viewport-indexed transform
  manipulator instances using editor-hint mode and the documented reserved
  editor overlay layer mask before ordinary scene PBR material resolution;
  verify layer 26 and layers 27 through 30 follow the overlay path, gizmos no
  longer enter deferred or clustered shading, and user-scene unshaded materials
  remain user materials
- [ ] 2.2 Add an unshaded overlay pipeline with selectable depth testing; verify
  x-ray selection remains visible through geometry and solid selection remains
  depth-tested
- [ ] 2.3 Preserve transparent render priority and on-top alpha ordering for
  editor overlays; verify axes render above scene geometry in the editor-defined
  order
- [ ] 2.4 Add a dedicated overlay input mask, request `ARRAY_COLOR` and
  point-size emulation only where required, define the shader location, UNORM
  conversion, sRGB decode, and overlay shader ABI version; verify X, Y, Z axes,
  point handles, and active/inactive selection colors match the Forward+ editor
  captures
- [ ] 2.5 Support or explicitly fall back from editor gizmo custom vertex
  shaders, including camera-facing rotation handles; verify every required
  manipulator remains visible and interactive in the editor viewport
- [ ] 2.6 Submit overlays after deferred lighting, transparent scene surfaces,
  and shadow sampling; verify overlays do not cast shadows or alter clustered
  light state
- [ ] 2.7 Extend overlay pipeline/cache identity with depth test, depth write,
  depth compare, on-top blend state, cull mode, point-size/billboard/fixed-size
  shader semantics, vertex-color decode, and overlay shader semantic version;
  verify x-ray and depth-tested overlays never reuse the incompatible pipeline
- [ ] 2.8 Run overlay validation with deferred enabled, deferred disabled,
  base-color fallback, and MSAA fallback; verify all required handles remain
  visible without stale pipeline state

## 3. Animated Surface Correctness

- [ ] 3.1 Validate deformed position, normal, tangent, and handedness from the
  active mesh-instance vertex array; verify normal-mapped and non-normal-mapped
  skinned meshes separately
- [ ] 3.2 Replace source-format-only dynamic eligibility checks with validated
  active-version attribute checks; verify invalid normal or tangent versions
  choose a documented fallback without unstable shading
- [ ] 3.3 Correct the dynamic forward material basis and normal-map handling for
  the active deformed attributes; verify small idle pose changes do not produce
  black-white color jumps or bind-pose facets
- [ ] 3.4 Apply the same attribute validation to blend-shape surfaces; verify
  changed blend weights update positions and normals continuously
- [ ] 3.5 Add one bounded diagnostic per dynamic fallback reason; verify
  unsupported dynamic surfaces remain visible and do not silently switch paths
  between animation frames

## 4. Dynamic Shadows and Integration

- [ ] 4.1 Make the dynamic visible surface and shadow caster record and compare
  the same monotonic mesh-instance deformation revision and animation frame;
  verify they may use different vertex-array RIDs while reading the same
  revision and that a changed buffer slot or update serial invalidates stale
  comparisons
- [ ] 4.2 Keep skinned and blend-shape casters on the correctness path when GPU
  culling cannot reference their exact deformed buffer; verify no static-page
  shadow reuse occurs for animated surfaces
- [ ] 4.3 Exercise animated casters through direct, GPU-selected, and mixed
  shadow paths; verify each supported path asserts the matching deformation
  revision or chooses the explicit correctness fallback
- [ ] 4.4 Compare idle and locomotion animation against Forward+ at fixed camera
  and animation phases; verify per-frame color continuity rejects black-white
  shadow or normal flips
- [ ] 4.5 Run normal and x-ray Selection, all manipulator modes, editor scene
  reload, renderer recreation, and animated mesh reload; verify no stale
  overlay, skeleton, tangent, or shadow state remains
- [ ] 4.6 Run `git diff --check` and
  `openspec validate renderer-editor-overlay-skinned-forward --strict`; verify
  the change remains structurally valid
