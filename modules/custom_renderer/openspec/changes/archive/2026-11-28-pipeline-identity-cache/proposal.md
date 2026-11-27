## Why

The current custom renderer creates pipelines inside the visible draw list and
uses a cache key that omits framebuffer, sample and fixed-function state. When
viewport state changes, it clears the entire cache and synchronously rebuilds
pipelines, which can cause repeated frame stalls.

## What Changes

- Define a versioned pipeline identity that includes all runtime state that
  affects compilation.
- Keep runtime-only identifiers in the cache key and use a semantic attachment
  signature for any persistent representation.
- Resolve and request pipelines before draw-list recording.
- Reuse the existing background pipeline-creation helper and Godot's device
  pipeline cache where compatible.
- Add diagnostics for cache identity, hits, misses, creation requests and
  failures.
- Defer manifests, critical warmup, speculative priority and automatic
  fallback-pipeline selection to the later `pipeline-warmup` change.

## Capabilities

### New Capabilities

- `rendering/pipeline-identity-cache`: Defines deterministic runtime pipeline
  identity, cache lookup, off-draw-list creation and cache diagnostics.

### Modified Capabilities

None.

## Impact

- `modules/custom_renderer/render_base_color.h/.cpp`
- Custom pipeline identity and cache wrapper
- `PipelineHashMapRD` integration and `RenderingDevice` device-cache use
- Renderer diagnostics and pipeline-cache tests
- No claim of project-specific variant manifests or first-launch warmup
