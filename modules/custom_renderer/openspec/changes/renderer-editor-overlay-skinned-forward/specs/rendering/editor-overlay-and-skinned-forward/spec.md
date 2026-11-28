## Purpose

Preserve editor interaction indicators and render animated dynamic geometry with
consistent normals, materials, lighting, and shadows in the custom renderer.

## ADDED Requirements

### Requirement: Editor overlay materials preserve visibility semantics

Editor selection boxes, handles, and transform axes SHALL preserve their
unshaded, blend, depth-test, on-top, render-priority, point-size, billboard,
and fixed-size semantics. They MUST remain visible with the same screen-space
layering as the editor reference renderer.

#### Scenario: Selected object x-ray box

- **WHEN** an object is selected in the 3D editor
- **THEN** its depth-test-disabled selection box SHALL remain visible through
  scene geometry

#### Scenario: Transform manipulator

- **WHEN** the move, rotate, or scale manipulator is visible
- **THEN** all axes and handles SHALL use unshaded colors and the editor-defined
  transparent ordering

#### Scenario: Viewport transform layers

- **WHEN** an editor viewport renders its viewport-indexed transform
  manipulators
- **THEN** instances on `GIZMO_BASE_LAYER + viewport_index` SHALL use the
  editor overlay path in editor builds rather than ordinary scene PBR

#### Scenario: Overlay render priority

- **WHEN** an editor overlay requests a transparent render priority
- **THEN** it SHALL be submitted in the corresponding overlay order instead of
  being treated as an ordinary depth-tested scene surface

#### Scenario: Point-sprite handle

- **WHEN** an editor handle requests point size, billboard behavior, a handle
  texture, and vertex color
- **THEN** it SHALL render as a stable editor handle sprite rather than a
  flickering or undersized circle

#### Scenario: Fixed-size handle

- **WHEN** an editor handle requests fixed-size presentation
- **THEN** its screen-space scale and billboard semantics SHALL remain stable
  at every camera distance

### Requirement: Editor gizmo shader behavior is preserved

Editor gizmos that rely on dedicated spatial shader vertex behavior SHALL
preserve that behavior, or SHALL use a documented compatibility fallback that
keeps the gizmo visible and interactive. The renderer MUST NOT silently drop a
gizmo because its material is not a supported scene PBR material.

#### Scenario: Camera-facing rotation gizmo

- **WHEN** a rotation manipulator uses a camera-facing vertex shader
- **THEN** its handles SHALL remain oriented and visible according to editor
  behavior

#### Scenario: Unsupported editor material

- **WHEN** an editor gizmo material cannot be represented by the scene PBR
  contract
- **THEN** the renderer SHALL use an editor overlay fallback and emit a bounded
  diagnostic rather than omitting the handle

#### Scenario: User-scene unshaded material

- **WHEN** a user scene contains a transparent or unshaded material outside the
  editor gizmo layer
- **THEN** it SHALL NOT be classified as an editor overlay

### Requirement: Animated dynamic geometry uses current deformed attributes

Skinned and blend-shape surfaces SHALL consume the current deformed positions,
normals, and tangents produced for the active animation frame. Source-layout
metadata alone MUST NOT be accepted as proof that the currently bound
mesh-instance attributes are complete.

#### Scenario: Idle skeletal animation

- **WHEN** a skeletal animation applies a small pose change
- **THEN** surface position, normal, tangent, and lighting response SHALL change
  continuously without large black-white flips or bind-pose shading

#### Scenario: Blend-shape animation

- **WHEN** a supported mesh changes blend-shape weights
- **THEN** its rendered surface and normals SHALL use the current blend-shape
  result

#### Scenario: Missing dynamic attributes

- **WHEN** the active mesh-instance version lacks a required normal or tangent
  attribute
- **THEN** the surface SHALL use the documented dynamic fallback instead of
  sampling an invalid tangent basis

#### Scenario: Normal-mapped and non-normal-mapped animation

- **WHEN** skinned and blend-shape meshes are tested with and without normal
  mapping
- **THEN** both sets SHALL maintain continuous shading without black-white
  flicker or invalid tangent-basis artifacts

### Requirement: Dynamic surfaces and shadows use the same deformation

The visible dynamic surface and its shadow-caster geometry SHALL reference the
same monotonic deformation revision and animation frame. The revision MUST NOT
be inferred from the `current_buffer` double-buffer index alone. They MAY use
different vertex-array RIDs and input masks while reading the same deformed
mesh-instance buffer.

#### Scenario: Moving skinned caster

- **WHEN** a skinned caster moves through idle or locomotion animation
- **THEN** its self-shadow and cast shadow SHALL follow the visible deformation
  without frame-to-frame shadow flips

#### Scenario: Moving blend-shape caster

- **WHEN** blend-shape weights deform a shadow caster
- **THEN** the shadow depth map SHALL use the same deformed positions as the
  visible surface

#### Scenario: Direct and GPU shadow paths

- **WHEN** animated casters are exercised through direct, GPU-selected, and
  mixed shadow paths
- **THEN** every supported path SHALL either use the matching deformation
  revision or select the correctness fallback

### Requirement: Dynamic-path eligibility requires validated inputs

Dynamic geometry SHALL enter the lit forward or deferred-facing integration
only when its bound attributes, material basis, and deformation data satisfy
the selected path. Unsupported combinations SHALL be reported and routed to a
visible documented fallback.

#### Scenario: Valid skinned StandardMaterial3D

- **WHEN** a skinned surface has complete deformed attributes and a supported
  StandardMaterial3D configuration
- **THEN** it SHALL render on the dynamically lit forward path

#### Scenario: Invalid tangent basis

- **WHEN** normal mapping is enabled but the active tangent basis is invalid
- **THEN** the surface SHALL avoid normal mapping and use the documented
  fallback without color or normal flicker

#### Scenario: Editor-only unsupported material

- **WHEN** an editor-only material is outside the user-scene PBR contract
- **THEN** the surface SHALL remain visible through the editor compatibility
  path and SHALL NOT change ordinary custom-shader scene fallback behavior

### Requirement: Overlay behavior survives renderer fallbacks

Editor overlay compatibility SHALL remain available when clustered deferred is
disabled, when the base-color fallback is selected, and when the viewport uses
the documented MSAA fallback.

#### Scenario: Deferred fallback selected

- **WHEN** clustered deferred is disabled or unavailable
- **THEN** editor selection boxes and manipulators SHALL still preserve overlay
  visibility and interaction

#### Scenario: MSAA fallback selected

- **WHEN** a viewport selects the base-color MSAA fallback
- **THEN** editor overlays SHALL remain visible and SHALL NOT inherit stale
  deferred or overlay pipeline state
