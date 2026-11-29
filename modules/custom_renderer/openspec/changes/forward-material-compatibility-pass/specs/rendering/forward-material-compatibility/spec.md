## Purpose

Execute original spatial materials on editor overlay layers without coupling the
renderer to individual gizmos or emulating shader behavior from material
metadata.

## ADDED Requirements

### Requirement: Editor overlays execute original spatial materials

Editor-reserved overlay instances SHALL execute through their original compiled
spatial `ShaderMaterial` or `StandardMaterial3D` contract. The renderer MUST
preserve vertex displacement, fragment output, uniforms, vertex colors, point
size, billboard behavior, alpha, cull, depth, stencil, blend, and render
priority semantics.

#### Scenario: Arbitrary editor ShaderMaterial

- **WHEN** an editor-layer fixture uses a spatial shader with custom vertex
  displacement, fragment color, texture sampling, and uniforms
- **THEN** the custom renderer SHALL produce the same material behavior as
  Forward+

#### Scenario: Standard material selection overlay

- **WHEN** an editor selection box uses an unshaded transparent
  `StandardMaterial3D`
- **THEN** its color, alpha, depth test, and render priority SHALL match the
  Forward+ editor result

#### Scenario: Point and billboard handle

- **WHEN** an editor handle requests point size, billboard behavior, vertex
  color, or fixed-size presentation
- **THEN** those semantics SHALL be supplied by the compiled spatial material
  path rather than inferred from a separate overlay shader

#### Scenario: MultiMesh editor gizmo

- **WHEN** an editor gizmo uses a `MultiMesh` instance with per-instance
  transforms, colors, or custom data
- **THEN** the compatibility pass SHALL preserve the multimesh specialization,
  transform buffer, visible instance count, and instanced draw semantics

#### Scenario: Depth-disabled editor material

- **WHEN** an editor overlay material disables depth testing or depth writes
- **THEN** the compatibility pass SHALL use a pipeline with the corresponding
  state and SHALL NOT reuse a depth-tested pipeline

### Requirement: Compatibility uses shared spatial material execution

The compatibility path SHALL consume the same compiled spatial shader,
material data, pipeline specialization, vertex input masks, uniform layouts,
and push-constant contract used by Forward+. Shader source text MUST NOT be the
authority for reproducing material rendering behavior.

#### Scenario: Shader ABI consistency

- **WHEN** Forward+ spatial shader bindings or shader versions change
- **THEN** the compatibility pass SHALL consume the updated shared contract
  without requiring a copied overlay shader update

#### Scenario: Unsupported compiled feature

- **WHEN** an editor material requests a compiled feature unavailable to the
  compatibility framebuffer
- **THEN** the renderer SHALL report one bounded reason and use a deterministic
  fallback instead of silently replacing the material with a static unshaded
  shader

### Requirement: Gizmo implementation remains renderer-independent

The custom renderer MUST NOT add gizmo-specific material names, geometry
recognizers, editor callback changes, or one-off shader implementations. Editor
gizmos SHALL remain ordinary scene instances selected only by documented editor
layer and material contracts.

#### Scenario: New editor gizmo material

- **WHEN** an editor gizmo adds a new spatial material without changing the
  documented scene material ABI
- **THEN** it SHALL render through the compatibility pass without a renderer
  code change

#### Scenario: User-scene unshaded material

- **WHEN** a user scene contains a custom unshaded shader outside editor-reserved
  layers
- **THEN** it SHALL NOT be submitted through the editor compatibility pass

#### Scenario: Editor implementation boundary

- **WHEN** the compatibility change is inspected
- **THEN** editor gizmo implementation files SHALL remain unmodified by the
  renderer compatibility work

### Requirement: Overlay integration does not alter scene lighting

Compatibility overlay draws SHALL use the existing scene color and depth
attachments after the custom scene render. They MUST NOT write deferred
G-buffers, participate in clustered light assignment, alter shadow state, or
cast shadows.

#### Scenario: Overlay over deferred scene

- **WHEN** a selection box or manipulator is drawn over clustered deferred scene
  geometry
- **THEN** the overlay SHALL retain editor ordering without changing the
  underlying scene lighting result

#### Scenario: Overlay shadow exclusion

- **WHEN** an editor overlay instance is visible
- **THEN** it SHALL NOT appear in any shadow map

### Requirement: Compatibility survives renderer configurations

The editor material compatibility pass SHALL remain functional with clustered
deferred enabled and disabled, with the base-color fallback, and with supported
MSAA configurations.

#### Scenario: Deferred disabled

- **WHEN** clustered deferred is disabled
- **THEN** editor overlays SHALL still execute through the compatibility pass

#### Scenario: Base-color fallback

- **WHEN** the renderer uses a base-color direct fallback
- **THEN** editor overlays SHALL preserve material semantics and screen-space
  ordering

#### Scenario: MSAA viewport

- **WHEN** a viewport uses a supported MSAA framebuffer
- **THEN** the compatibility pipeline SHALL match the attachment layout and
  SHALL NOT reuse a pipeline created for the non-MSAA layout
