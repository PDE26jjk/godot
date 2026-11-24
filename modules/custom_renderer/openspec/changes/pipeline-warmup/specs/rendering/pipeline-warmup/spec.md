## Purpose

Define deterministic graphics-pipeline identity, shader-variant discovery,
asynchronous device compilation and fallback behavior so rendering does not
stall when new pipelines become visible.

## ADDED Requirements

### Requirement: Pipeline variants use deterministic identity

Every graphics pipeline SHALL have a versioned identity derived from all state
that affects compilation.

#### Scenario: Equivalent requests

- **WHEN** two surfaces request equivalent shader and fixed-function state
- **THEN** both SHALL resolve to the same pipeline identity

#### Scenario: Compilation state differs

- **WHEN** shader variant, vertex layout, framebuffer format, samples, blend,
  depth, rasterization, specialization or multiview state differs
- **THEN** the requests SHALL resolve to different pipeline identities

### Requirement: Pipeline manifest declares reusable variants

The renderer SHALL consume a versioned manifest describing declared variants,
fallback mappings and warmup priority.

#### Scenario: Valid manifest

- **WHEN** the renderer loads a compatible manifest
- **THEN** it SHALL validate schema and variant identifiers before using them

#### Scenario: Invalid manifest

- **WHEN** a manifest has an unsupported schema or inconsistent fallback
- **THEN** the renderer SHALL reject the manifest and report the validation
  failure

### Requirement: Shader and device-pipeline work is separated

Shader source or binary selection SHALL be separable from device-specific
pipeline creation.

#### Scenario: Shader cache hit

- **WHEN** a compatible shader cache entry exists
- **THEN** the renderer SHALL reuse the cached shader artifact and avoid
  rebuilding it from source

#### Scenario: Device differs

- **WHEN** the active device or driver differs from the one that produced a
  device pipeline cache
- **THEN** shader artifacts SHALL remain reusable where compatible and the
  device pipeline cache SHALL be regenerated

### Requirement: Device pipelines compile asynchronously

Pipeline creation for missing non-critical variants SHALL occur away from the
normal render-submission path.

#### Scenario: Missing visible pipeline

- **WHEN** a visible surface requests a non-critical missing pipeline
- **THEN** the renderer SHALL use a compatible fallback and queue compilation
  without blocking the frame

#### Scenario: Critical warmup

- **WHEN** a critical declared variant is required before interactive gameplay
- **THEN** the renderer SHALL expose its compilation progress and complete it
  before gameplay begins

### Requirement: Compilation is deduplicated and prioritized

Concurrent requests for the same pipeline identity SHALL share one compilation
request and pending work SHALL be processed by priority.

#### Scenario: Duplicate misses

- **WHEN** multiple surfaces request the same missing pipeline in one frame
- **THEN** the renderer SHALL enqueue at most one compilation request

#### Scenario: Mixed priorities

- **WHEN** critical, visible, shadow and speculative variants are pending
- **THEN** critical and currently visible work SHALL be scheduled before
  speculative warmup

### Requirement: Missing or failed pipelines use fallbacks

An unavailable or failed exact pipeline SHALL not terminate rendering.

#### Scenario: Exact pipeline becomes ready

- **WHEN** asynchronous compilation succeeds
- **THEN** subsequent compatible draws SHALL use the exact pipeline at a safe
  frame boundary

#### Scenario: Exact pipeline fails

- **WHEN** pipeline creation fails
- **THEN** compatible draws SHALL continue with the selected fallback and the
  renderer SHALL report the full pipeline identity

### Requirement: Device pipeline cache lifecycle is observable

The renderer SHALL reuse Godot's device-specific pipeline cache and expose
diagnostics for cache reuse, invalidation and failures.

#### Scenario: Compatible second launch

- **WHEN** the renderer starts with a compatible device pipeline cache
- **THEN** it SHALL reuse cached device pipelines where the backend supports it

#### Scenario: Corrupt cache

- **WHEN** device cache data is unusable
- **THEN** the renderer SHALL recover by rebuilding required pipelines

### Requirement: Pipeline compilation causes no steady-state stalls

After required warmup and cache loading, camera traversal SHALL not
synchronously wait for pipeline compilation on the visible render path.

#### Scenario: Warm scene traversal

- **WHEN** the camera traverses an already warmed scene
- **THEN** no repeated pipeline-compilation spike SHALL occur
