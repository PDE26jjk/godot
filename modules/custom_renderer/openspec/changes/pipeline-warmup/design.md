## Context

See `proposal.md` for motivation and the delta spec for behavioral
requirements.

Godot currently provides two relevant mechanisms:

- `ShaderRD` builds shader variants, can reuse shader-binary caches, and starts
  missing shader compilation through worker tasks.
- `PipelineHashMapRD` deduplicates background pipeline creation and merges
  completed pipelines when requested.

`RenderingDevice` also owns the backend device pipeline cache and serializes it
without requiring a second platform-specific cache implementation.

`pipeline-identity-cache` establishes complete identity and off-draw-list
creation before this change starts. This design adds project-level warmup policy
on top of that thinner layer.

## Goals / Non-Goals

**Goals:**

- Keep pipeline identity independent from batching and shading strategy.
- Make missing pipeline work visible, deduplicated and prioritized.
- Provide deterministic fallbacks.
- Use existing Godot shader and device-cache mechanisms.
- Activate only when real shading and pass variants exist.

**Non-Goals:**

- Define geometry residency, material ABI or indirect commands.
- Implement GI, lighting or a specific forward/deferred strategy.
- Ship device pipeline-cache blobs between GPUs or drivers.
- Build an automatic project-wide shader dependency scanner in the first
  milestone.
- Repeat the cache and identity work delivered by
  `pipeline-identity-cache`.

## Decisions

### Decision: Separate shader identity, pipeline identity and batch key

Shader-variant identity selects source or binary. Pipeline identity adds
fixed-function and attachment state. Batch key adds ordering constraints and
material-page compatibility.

Alternative considered:

- Use one hash for all three layers. Rejected because pipeline completion must
  not invalidate batch ordering policy and material page changes must not create
  new shader variants.

### Decision: Start with a compiled-in manifest

The initial manifest is derived from an explicit feature matrix owned by the
custom renderer. Export-time scene scanning is added only after the runtime
manifest contract is stable.

Alternative considered:

- Automatically scan every scene and material during export. Rejected for the
  first milestone because dependency discovery would add a separate tooling
  project before runtime behavior is validated.

### Decision: Reuse existing shader binary caching

The first implementation uses Godot's shader-version and binary-cache flow.
Build-time SPIR-V generation is not assumed; adding it would require a separate
shader toolchain.

Alternative considered:

- Precompile all SPIR-V during the engine build. Rejected initially because the
  current GLSL builder embeds source rather than SPIR-V.

### Decision: Wrap pipeline compilation in an explicit state machine

The custom renderer records Unknown, Queued, Compiling, Ready and Failed states
with the full identity. It may reuse `PipelineHashMapRD`, but completion and
failure must remain observable.

Alternative considered:

- Call pipeline creation directly from the visible draw loop. Rejected because
  it blocks rendering and hides deduplication and failure state.

### Decision: Fall back by pipeline-compatible behavior

Fallback pipelines must satisfy vertex layout, attachment formats, samples and
required depth behavior. A vertex-layout mismatch uses the direct surface path
rather than an incompatible fallback pipeline.

Alternative considered:

- One universal fallback pipeline. Rejected because pipeline compatibility
  depends on render-target and vertex-input state.

### Decision: Rely on RenderingDevice for device-cache storage

The custom renderer does not create a parallel cache file. It records hits,
misses and rebuilds around the cache exposed by `RenderingDevice`.

Alternative considered:

- Serialize custom platform cache blobs. Rejected because cache portability and
  backend behavior are already owned by `RenderingDevice`.

## Risks / Trade-offs

- Existing pipeline-cache helpers do not expose all requested failure and
  priority metrics → Add a narrow wrapper and record state transitions.
- Runtime shader compilation may still occur on first launch → Use critical
  warmup and shader-binary cache reuse; measure rather than assume cache hits.
- Variant combinations can grow unchecked → Validate the feature matrix and
  enforce a pipeline budget.
- Device caches may be ignored or invalidated by drivers → Report cache size,
  misses and compile events in validation.
- A fallback may be visually incomplete → Report fallback draws and verify
  manifest coverage in automated tests.

## Migration Plan

1. Confirm representative variants exist in the active shading strategy.
2. Add manifest loading and declared variant validation.
3. Add critical and speculative compilation priority.
4. Add compatible fallback-family selection.
5. Validate first-frame readiness and post-warmup traversal.

Rollback:

- Disable asynchronous compilation and resolve critical pipelines
  synchronously during loading while preserving identity and diagnostics.
