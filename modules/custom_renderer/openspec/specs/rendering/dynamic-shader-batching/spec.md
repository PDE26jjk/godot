# dynamic-shader-batching Specification

## Purpose

Define dynamic batching behavior for heterogeneous 3D mesh surfaces so that
compatible draws can be submitted together without requiring shared mesh or
material resources.

## Requirements

### Requirement: Compatible surfaces are batched by compiled pipeline

The renderer SHALL group visible mesh surfaces by compiled graphics pipeline
compatibility. Material resource identity alone SHALL NOT prevent batching when
the material data can be represented per instance. Pipeline identity and
availability SHALL be supplied by the pipeline lifecycle layer.

#### Scenario: Different materials share one shader

- **WHEN** multiple visible surfaces use different material instances with the
  same compiled shader and compatible pipeline state
- **THEN** the surfaces SHALL be eligible for the same draw batch

#### Scenario: Pipeline features differ

- **WHEN** visible surfaces use different shader features, render passes,
  vertex layouts, blend states or depth states
- **THEN** the surfaces SHALL be split into separate compatible pipeline groups

### Requirement: Object transforms remain dynamic

Moving, rotating or scaling a batched object SHALL NOT require reconstruction of
its persistent vertex or index data.

#### Scenario: Batched object moves

- **WHEN** a batched object changes its `Transform3D`
- **THEN** only its per-instance transform data SHALL be updated
- **AND** its geometry data SHALL remain unchanged

### Requirement: Material variation is represented as indexed data

Material values that do not alter pipeline compilation SHALL be represented in
GPU-accessible material data and selected per instance.

#### Scenario: Material color changes

- **WHEN** a material's albedo color or other data-only parameter changes
- **THEN** the renderer SHALL update material data
- **AND** it SHALL NOT create a new pipeline solely for that change

#### Scenario: Material feature changes

- **WHEN** a material change enables a different shader feature or pipeline
  state
- **THEN** the renderer SHALL classify the surface into the corresponding
  pipeline group

### Requirement: Material pages preserve image correctness

Textures used through material pages SHALL have compatible type, format,
dimensions, mip behavior and sampler behavior, or SHALL use a documented
fallback path.

#### Scenario: Compatible albedo textures

- **WHEN** multiple materials have albedo textures compatible with one material
  page
- **THEN** the renderer SHALL resolve each material through the stored page and
  layer indices

#### Scenario: Incompatible texture

- **WHEN** a material texture cannot be represented in an available material
  page
- **THEN** the surface SHALL render through the direct fallback path and report
  the incompatibility

### Requirement: Compatible commands use indirect multi-draw

The renderer SHALL submit compatible indexed draw commands through indirect
submissions rather than issuing one state-bound draw per surface. Each pipeline
group SHALL use one `RenderingDevice` indirect submission; the number of native
backend commands may vary.

#### Scenario: Opaque pipeline group contains multiple meshes

- **WHEN** multiple visible surfaces have compatible pipelines
- **THEN** their indexed draw commands SHALL be submitted through one indirect
  group

#### Scenario: Strategy passes require different state

- **WHEN** the selected shading strategy assigns surfaces to different pass
  identifiers or ordering boundaries
- **THEN** each boundary SHALL use its own compatible pipeline groups and
  command ranges

### Requirement: Batching preserves rendering semantics

Batching SHALL preserve transforms, supported material appearance, supported
depth behavior and required pass ordering.

#### Scenario: Opaque rendering

- **WHEN** batched opaque objects are rendered
- **THEN** their color, visible material data and transforms SHALL match the
  non-batched path within documented tolerances

#### Scenario: Transparent ordering required

- **WHEN** objects require back-to-front blending
- **THEN** batching SHALL preserve their required ordering

### Requirement: Unsupported grouped submission degrades safely

The renderer SHALL detect when a backend cannot safely execute the requested
grouped indirect submission and SHALL retain rendering through a supported
submission path.

#### Scenario: Multi-draw capabilities are insufficient

- **WHEN** the active backend or device cannot execute the selected grouped
  submission
- **THEN** the renderer SHALL submit the compatible commands through a safe
  per-command indirect path and report the degraded capability

### Requirement: First batching milestone uses a defined LOD

The first geometry-pool milestone SHALL use LOD0 for each supported mesh surface
and SHALL report which LOD each geometry range represents.

#### Scenario: Source mesh has generated LODs

- **WHEN** a mesh surface contains multiple LOD index ranges
- **THEN** the first batched draw SHALL use the LOD0 range without changing the
  direct path's current selection behavior

### Requirement: Batch resource budgets are observable

Geometry and material page storage SHALL enforce configurable budgets and report
source, page and duplicate residency memory.

#### Scenario: Material page exceeds budget

- **WHEN** adding a texture page would exceed the configured material-page
  budget
- **THEN** the affected materials SHALL use the direct path and the renderer
  SHALL report the rejected memory requirement

### Requirement: Unsupported geometry uses a direct fallback

Surfaces that cannot participate in a batch SHALL remain renderable through the
direct path.

#### Scenario: Skinned surface

- **WHEN** a visible surface uses skinned or blend-shape geometry outside the
  supported batch layout
- **THEN** the renderer SHALL use the direct path

#### Scenario: Missing compatible pipeline

- **WHEN** no compatible ready or fallback pipeline can batch a surface
- **THEN** the renderer SHALL use the direct path without recording an invalid
  indirect command

### Requirement: Batched resources have deterministic lifetime

Geometry ranges, instance records, material records and command buffers SHALL
remain valid until any GPU work referencing them has completed.

#### Scenario: Surface removal

- **WHEN** a mesh or surface is removed
- **THEN** its geometry range SHALL become reusable only after in-flight GPU
  work no longer references it

#### Scenario: Frame buffer reuse

- **WHEN** a per-frame upload buffer is reused
- **THEN** the implementation SHALL honor the configured number of frames in
  flight

### Requirement: Indirect command ranges are validated

The batch builder SHALL validate every complete command range before submitting
an indirect draw and SHALL not rely on the first-command check performed by the
rendering device.

#### Scenario: Command count exceeds buffer capacity

- **WHEN** the requested command count and stride exceed the remaining command
  buffer
- **THEN** the batch builder SHALL reject the submission and report the range
  error

### Requirement: Batching behavior is observable

The renderer SHALL report batching diagnostics sufficient to diagnose grouping,
fallback behavior, material-page compatibility and resource updates.

#### Scenario: Batch statistics requested

- **WHEN** renderer diagnostics are enabled
- **THEN** the renderer SHALL report visible surfaces, pipeline groups,
  indirect command counts, direct fallback draws and material or instance
  buffer updates
