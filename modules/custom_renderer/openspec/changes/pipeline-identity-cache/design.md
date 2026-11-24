## Context

See `proposal.md` for motivation and the delta spec for requirements.

The current custom renderer caches pipelines by vertex format and primitive
only. A framebuffer-format or sample-count change clears every cached pipeline,
and missing pipelines are created while recording a draw list.

Godot already provides `PipelineHashMapRD` for background creation and
deduplication, and `RenderingDevice` owns the backend device pipeline cache.
Background pipeline creation is not blocked by a render-thread guard in
`render_pipeline_create`.

## Goals / Non-Goals

**Goals:**

- Resolve complete pipeline identities.
- Preserve cache entries across framebuffer and sample-count changes.
- Move creation requests outside draw-list recording.
- Reuse existing engine helpers and device cache.

**Non-Goals:**

- Add a project-specific pipeline manifest.
- Add critical or speculative warmup queues.
- Add universal fallback-pipeline selection.
- Claim build-time SPIR-V generation.
- Validate D3D12 semantics.

## Decisions

### Decision: Separate runtime and persistent identity

The runtime cache key contains the full `RD::FramebufferFormatID`,
`RD::VertexFormatID`, render-pass index, sample count and fixed-function state.
The persistent diagnostic or manifest representation hashes semantic
attachment formats and shader state with a schema version.

Alternative considered:

- Truncate runtime IDs into a compact struct. Rejected because
  `FramebufferFormatID` is a 64-bit runtime identifier and its value is not a
  stable cross-session representation.

### Decision: Scope cache invalidation to identity

A framebuffer or sample-count change selects a different key instead of
clearing all pipelines.

Alternative considered:

- Retain the current global clear-on-target-change behavior. Rejected because
  multiple viewport formats can otherwise rebuild pipelines repeatedly.

### Decision: Resolve pipelines before recording draws

The shading strategy requests all pipelines for its visible bucket before
opening the draw list. The draw loop only looks up resolved entries.

Alternative considered:

- Lazily create inside the per-surface draw loop. Rejected because it stalls
  frame recording and obscures misses.

### Decision: Use `PipelineHashMapRD` only as a creation primitive

The wrapper tracks state and diagnostics while delegating deduplicated
background creation to the existing helper. It does not add manifest or
priority semantics in this change.

Alternative considered:

- Build a new full pipeline scheduler immediately. Rejected because there are
  not yet enough real variants to validate manifest or priority behavior.

### Decision: Keep fallback policy out of this layer

This change records creation failure and allows the shading strategy to handle
an unavailable pipeline through its existing path. General fallback selection
belongs to the later `pipeline-warmup` change.

Alternative considered:

- Define fallback pipelines now. Rejected because fallback compatibility must be
  validated together with depth, alpha-mask and shadow variants.

## Risks / Trade-offs

- Cached entries can grow with many viewport formats → Bound the cache and
  report size and eviction.
- Background creation may not complete before first use → Resolve required
  pipelines before draw-list recording and measure any wait.
- Runtime IDs may leak into diagnostics → Provide a semantic identity string
  alongside runtime IDs.
- The existing helper does not expose every failure reason → Add wrapper state
  and preserve the helper's deduplication.
- Device caches can be ignored by drivers → Report cache requests and misses
  without assuming reuse.

## Migration Plan

1. Add complete identity and tests without changing pipeline creation.
2. Replace the current two-field cache with the scoped cache.
3. Move pipeline requests before draw-list recording.
4. Integrate the background creation helper.
5. Validate cache stability across viewport and MSAA changes.

Rollback:

- Retain the direct synchronous creation path behind a diagnostic switch while
  preserving complete identities.
