# custom-scene-foundation Specification

## Purpose

Provide an independent rendering-device scene host whose high-level shading
strategy can be replaced without changing the lower-level geometry, material,
batch, or pipeline contracts.

## Requirements

### Requirement: Custom rendering is independent from Forward+ scene state

The custom renderer SHALL produce its scene output without requiring
Forward+-specific cluster, SDFGI, VoxelGI, shadow-atlas, or surface-cache state.

#### Scenario: Rendering begins

- **WHEN** the custom rendering method is selected
- **THEN** scene rendering SHALL proceed without initializing Forward+-specific
  pass data or consuming Forward+-specific render lists

#### Scenario: Forward+ resources are absent

- **WHEN** Forward+ cluster and GI resources are unavailable
- **THEN** the custom renderer SHALL still initialize and render supported
  scene content

### Requirement: High-level shading strategy is replaceable

The custom renderer SHALL expose a scene-shading boundary that permits forward,
deferred, or another shading strategy to be selected without changing the
scene-host lifecycle, render-buffer ownership or pass-target contracts defined
by this foundation.

#### Scenario: Shading strategy changes

- **WHEN** a different supported shading strategy is selected
- **THEN** scene-host lifecycle, render buffers and pass-target ownership SHALL
  remain unchanged

#### Scenario: Base-color strategy runs

- **WHEN** the initial base-color strategy is selected
- **THEN** it SHALL render supported scene surfaces into the configured color
  and depth targets

### Requirement: Scene shading completes the presentation path

The selected shading strategy SHALL explicitly complete the required
post-processing, tonemap and final presentation handoff after scene drawing.

#### Scenario: Base-color strategy completes a frame

- **WHEN** the base-color strategy finishes recording scene draws
- **THEN** it SHALL invoke the configured post-processing and presentation path
  before the frame is considered complete

### Requirement: Test scene renders correctly for the foundation milestone

The foundation milestone SHALL render the main orthographic test scene with
correct camera projection, object transforms, opaque material color and albedo,
transparent visibility, and skinned character geometry.

#### Scenario: Orthographic main scene

- **WHEN** the main test scene is rendered with its orthographic camera forced
  active
- **THEN** static environment, floor, and character SHALL appear with correct
  placement and projection

#### Scenario: Unsupported advanced appearance

- **WHEN** the scene contains GI, normal mapping, metallic-roughness lighting,
  or shadow contributions that the selected strategy does not implement
- **THEN** the renderer SHALL produce deterministic supported output and report
  the unsupported features without crashing

### Requirement: Unsupported engine callbacks fail safely

Engine callbacks for effects outside the custom renderer scope SHALL return a
defined unsupported result rather than dereferencing unavailable Forward+
resources.

#### Scenario: Unsupported bake or effect callback

- **WHEN** the engine invokes a bake, GI, or specialized effect callback that
  the custom renderer does not support
- **THEN** the callback SHALL return safely and SHALL emit a diagnostic at most
  once per cause per session

### Requirement: Transparent and dynamic fallback paths preserve scene visibility

Transparent and dynamically transformed geometry SHALL remain renderable
through a direct per-surface path during the foundation milestone.

#### Scenario: Skinned character

- **WHEN** a visible surface uses dynamic skinned geometry
- **THEN** it SHALL render through the foundation's dynamic per-surface path

#### Scenario: Transparent material

- **WHEN** a visible surface requires transparency
- **THEN** it SHALL render through the foundation's ordered per-surface path

### Requirement: Unsupported advanced feature initialization is minimized

The custom renderer SHALL report unsupported dynamic-GI and volumetric
features through renderer capability queries and SHALL avoid initializing their
dedicated resources when those queries are honored.

#### Scenario: Dynamic GI and volumetric capabilities

- **WHEN** the renderer initializes
- **THEN** dynamic GI and volumetric support SHALL be reported as unavailable
- **AND** the renderer SHALL document any shared effect initialization that
  remains mandatory

### Requirement: Editor 3D viewport supports the custom renderer

The foundation milestone SHALL render the main test scene in the editor 3D
viewport when the custom rendering method is selected. Editor acceptance SHALL
not require switching the project back to Forward+.

#### Scenario: Open the main scene in the editor

- **WHEN** the project uses the custom rendering method and the editor opens the
  main test scene
- **THEN** the 3D viewport SHALL display the custom-rendered scene output

#### Scenario: Basic editor interaction

- **WHEN** the user selects objects, changes the viewport camera or resizes the
  editor viewport
- **THEN** the custom-rendered scene SHALL continue to update without requiring
  a renderer restart

#### Scenario: Reload the edited scene

- **WHEN** the user reloads or reopens the main test scene
- **THEN** the custom renderer SHALL recreate the required scene resources and
  render the scene again

### Requirement: First-backend delivery is explicit

The foundation milestone SHALL treat Vulkan as its required backend and SHALL
report D3D12 support as deferred.

#### Scenario: Vulkan validation run

- **WHEN** the validation matrix runs the foundation milestone
- **THEN** it SHALL execute on Vulkan and record the backend in renderer
  diagnostics

#### Scenario: Unsupported backend requested

- **WHEN** a backend outside the milestone support set is selected
- **THEN** the renderer SHALL report the unsupported backend explicitly
