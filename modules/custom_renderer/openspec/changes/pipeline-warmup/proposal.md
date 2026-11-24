## Why

The current base-color strategy has too few real variants to validate a
project manifest, speculative priority or fallback families. Full warmup
policy becomes meaningful only after a shading strategy introduces depth,
alpha-mask, shadow or additional material variants.

This is the deferred second pipeline layer. The immediate cache and
off-draw-list creation work is owned by `pipeline-identity-cache`.

## What Changes

- Extend the identity and cache from `pipeline-identity-cache` with expected
  project variants.
- Define a versioned manifest of expected shader variants, fallback selection
  and warmup priority.
- Reuse Godot shader compilation and shader-binary caching for source variants
  where available.
- Compile device pipelines off the visible render-submission path.
- Deduplicate concurrent requests and process critical, visible and
  speculative work by priority.
- Retain compatible fallback pipelines while exact pipelines are unavailable
  or have failed.
- Reuse Godot's device pipeline cache and expose explicit cache diagnostics.
- Add tests for cache reuse, invalidation, corrupt-cache recovery and
  compilation failure.

This change SHALL remain deferred until the shading strategy and batching
layers produce a representative set of real pipeline variants.

## Capabilities

### New Capabilities

- `rendering/pipeline-warmup`: Defines pipeline-variant identity, manifest
  loading, asynchronous compilation, fallback behavior, cache lifecycle and
  diagnostics.

### Modified Capabilities

None.

## Impact

- Custom renderer pipeline cache and variant manifest
- Shader source and variant generation
- `RenderingDevice` pipeline creation and device-cache integration
- Project settings and export metadata for warmup policy
- Renderer diagnostics and automated pipeline lifecycle tests
