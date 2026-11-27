# direct-path-performance-baseline Specification

## Purpose

Defines a deterministic and repeatable performance baseline for the custom
renderer's direct per-surface path so later pipeline and batching changes can
be evaluated against stable evidence.

## Requirements

### Requirement: Deterministic benchmark scenario

The renderer SHALL provide a benchmark mode that runs the orthographic Bistro
test scene with `custom_base_color` on Vulkan using a fixed camera, viewport,
MSAA level and steady-state frame window.

#### Scenario: Reproducible launch

- **WHEN** the benchmark runner starts the configured test scene
- **THEN** it SHALL use 1280x720, MSAA 4x, Vulkan, the forced orthographic
  overview camera and disabled animation dependency for deterministic geometry
  submission

#### Scenario: Unsupported environment

- **WHEN** the requested renderer method or Vulkan backend is unavailable
- **THEN** the benchmark SHALL fail with an explicit diagnostic instead of
  producing a baseline from a different renderer

### Requirement: Stage timing capture

The benchmark SHALL capture CPU and GPU timings for every `CR:` stage emitted
by the custom renderer during the measurement window.

#### Scenario: Complete stage set

- **WHEN** a measured frame completes
- **THEN** the result SHALL include timings for scene setup, strategy
  initialization, item collection, sorting, camera upload, base-color
  recording, post-processing/tonemap and completion

#### Scenario: Summary statistics

- **WHEN** the measurement window ends
- **THEN** the result SHALL report the mean, median and 95th percentile for
  each stage and for total measured frame time

### Requirement: Submission and pipeline diagnostics

The benchmark SHALL record structural workload and cache counters that explain
the measured timings.

#### Scenario: Per-frame workload counters

- **WHEN** a frame is measured
- **THEN** the result SHALL include visible surfaces, opaque draws, transparent
  draws, skinned draws, pipeline binds, material binds, vertex-array binds and
  direct fallback counts

#### Scenario: Pipeline lifecycle counters

- **WHEN** pipeline lookup or creation occurs
- **THEN** the result SHALL include cache hits, misses, creation requests,
  creation failures and active cache size

### Requirement: Versioned result artifacts

The benchmark SHALL emit both a machine-readable JSON result and a concise
human-readable report.

#### Scenario: JSON output

- **WHEN** a benchmark completes
- **THEN** it SHALL write a versioned JSON document containing the engine build,
  hardware, driver, scene identifier, benchmark configuration, per-frame
  samples, summaries and structural counters

#### Scenario: Human summary

- **WHEN** a benchmark completes
- **THEN** it SHALL write a report identifying the dominant custom-renderer
  stages, workload counts and any unstable or incomplete measurements

### Requirement: Repeatability assessment

The benchmark SHALL distinguish warmup frames from measured frames and verify
that repeated runs use comparable conditions.

#### Scenario: Warm and measured windows

- **WHEN** the benchmark runs
- **THEN** it SHALL discard a documented warmup window before collecting the
  measured frames

#### Scenario: Comparable runs

- **WHEN** results from multiple runs are compared
- **THEN** they SHALL be considered comparable only when engine build, GPU,
  driver, scene hash, viewport, MSAA and renderer configuration match

#### Scenario: Unstable timings

- **WHEN** measured stage timings exceed the configured repeatability
  tolerance
- **THEN** the report SHALL mark the result as unstable and retain all samples
  instead of silently selecting the fastest run

### Requirement: RenderDoc baseline

The change SHALL produce a reproducible Vulkan RenderDoc capture for the same
measured frame and record its workload summary.

#### Scenario: Capture verification

- **WHEN** the RenderDoc baseline is captured
- **THEN** the documented summary SHALL include draw calls, pipeline bound
  state and the custom-renderer stage structure, while large capture files
  remain outside the repository

#### Scenario: Benchmark equivalence

- **WHEN** benchmark mode is enabled or disabled
- **THEN** the rendered image and structural draw counts SHALL remain
  equivalent for the same fixed scene state
