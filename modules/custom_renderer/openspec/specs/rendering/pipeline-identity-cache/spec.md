# pipeline-identity-cache Specification

## Purpose

Provide a deterministic pipeline identity and cache boundary that prevents
per-surface pipeline recreation and makes pipeline reuse observable without
requiring project-specific manifests or full warmup policy.

## Requirements

### Requirement: Pipeline identity includes compilation state

The pipeline identity SHALL include every runtime input that affects graphics
pipeline compilation.

#### Scenario: Equivalent pipelines

- **WHEN** shader variant, vertex layout, framebuffer format, render-pass
  index, sample count, primitive, blend, depth, rasterization, specialization
  and multiview state are equivalent
- **THEN** both requests SHALL resolve to the same cache identity

#### Scenario: State differs

- **WHEN** any compilation-relevant field differs
- **THEN** the requests SHALL resolve to different cache identities

### Requirement: Persistent identity uses semantic state

Any persisted pipeline identity SHALL use a versioned semantic representation
of shader and attachment state rather than runtime-only numerical IDs.

#### Scenario: New process starts

- **WHEN** a pipeline identity is loaded in a new renderer process
- **THEN** it SHALL not depend on the prior process's runtime framebuffer or
  vertex-format identifier values

### Requirement: Pipeline lookup is scoped independently of draw recording

Pipeline lookup and creation requests SHALL occur before draw-list recording
and SHALL preserve entries for multiple framebuffer formats and sample counts.

#### Scenario: Framebuffer changes

- **WHEN** the renderer encounters a different framebuffer format or sample
  count
- **THEN** existing compatible cache entries SHALL remain available

#### Scenario: Draw list active

- **WHEN** a draw list is recording
- **THEN** the renderer SHALL use an already resolved pipeline and SHALL not
  create a new pipeline inside the draw list

### Requirement: Existing device pipeline cache is reused

The renderer SHALL use Godot's device pipeline cache where the backend exposes
it and SHALL not create a parallel device-cache file format.

#### Scenario: Compatible second launch

- **WHEN** a compatible device pipeline cache is available
- **THEN** the renderer SHALL allow the backend to reuse it

### Requirement: Pipeline cache behavior is observable

The renderer SHALL expose identity, hit, miss, creation-request and failure
diagnostics.

#### Scenario: Cache miss

- **WHEN** a requested identity is absent
- **THEN** the renderer SHALL record a miss and issue one deduplicated creation
  request

#### Scenario: Pipeline creation fails

- **WHEN** pipeline creation fails
- **THEN** the renderer SHALL report the complete identity and continue without
  repeatedly requesting the same failed identity
