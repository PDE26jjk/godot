## Why

The custom renderer is now functionally accepted, but the direct per-surface
path has no repeatable quantitative baseline. Without stable CPU, GPU, draw
submission and pipeline-lifecycle measurements, later cache and batching work
cannot demonstrate whether performance improved or simply changed appearance.

## What Changes

- Add a deterministic benchmark configuration for the orthographic Bistro test
  scene using Vulkan, a fixed viewport, fixed MSAA and a fixed camera pose.
- Capture custom-renderer frame timings for every `CR:` Visual Profiler stage.
- Record visible surfaces, draw calls, pipeline binds, material binds,
  vertex-array binds and direct-fallback counts.
- Record pipeline cache hits, misses, creation requests, failures and active
  cache size.
- Emit a machine-readable JSON result and a compact human-readable baseline
  report.
- Capture a reproducible Vulkan RenderDoc baseline and retain its frame
  summary and artifact location without committing large capture files.
- Define repeatability checks and regression thresholds for later pipeline and
  batching changes.
- Keep this change measurement-only: it does not add pipeline caching,
  manifest warmup, batching or visual feature parity.

## Capabilities

### New Capabilities

- `rendering/direct-path-performance-baseline`: Defines deterministic
  measurement, reporting and repeatability requirements for the custom
  renderer's direct per-surface path.

### Modified Capabilities

None.

## Impact

- Custom renderer diagnostics and frame-stage measurement hooks
- Benchmark launch and result-collection tooling
- Pipeline cache diagnostic counters
- `orthographic-1` automated benchmark entry point and capture configuration
- RenderDoc validation workflow
- Performance baseline documentation and JSON result format
