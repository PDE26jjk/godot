## 1. Identity and Manifest

- [ ] 1.1 Inventory representative real variants produced by the active
  shading strategy and verify at least one manifest fallback family is testable
- [ ] 1.2 Extend the identity from `pipeline-identity-cache` with shader-variant
  identity and verify equal and differing inputs with unit tests
- [ ] 1.3 Define a compiled-in pipeline manifest and verify declared variants,
  fallback mappings and priorities validate against the feature matrix
- [ ] 1.4 Add manifest schema rejection tests for unknown versions, missing
  fallbacks and incompatible pipeline identities
- [ ] 1.5 Add a deterministic serialization and diagnostic representation for
  the full pipeline identity

## 2. Shader Artifact Reuse

- [ ] 2.1 Integrate the existing shader-version and shader-binary cache flow and
  verify a warm shader cache avoids source recompilation
- [ ] 2.2 Add shader cache invalidation based on source, custom defines and
  engine shader-cache version and verify stale entries are rejected
- [ ] 2.3 Verify the implementation does not claim build-time SPIR-V generation
  unless a dedicated precompiled artifact exists
- [ ] 2.4 Add diagnostics for shader cache hits, misses and rebuilds

## 3. Pipeline Compilation

- [ ] 3.1 Implement Unknown, Queued, Compiling, Ready and Failed pipeline states
  and verify all transitions with unit tests
- [ ] 3.2 Deduplicate concurrent requests by pipeline identity and verify
  multiple requesting surfaces create one compilation task
- [ ] 3.3 Implement priority ordering for critical, visible, shadow and
  speculative variants and verify deterministic queue order
- [ ] 3.4 Move non-critical pipeline creation off the visible render path and
  verify frame submission never waits for those tasks
- [ ] 3.5 Merge completed pipelines at a safe frame boundary and verify newly
  ready variants begin use on the following frame
- [ ] 3.6 Record failed variants with full identity and verify affected draws
  continue through a compatible fallback

## 4. Fallback Behavior

- [ ] 4.1 Define compatible fallback selection per vertex layout, framebuffer
  format and sample count and verify incompatible fallbacks are rejected
- [ ] 4.2 Add fallback counters and per-draw fallback identity and verify
  diagnostics distinguish missing, compiling and failed exact pipelines
- [ ] 4.3 Verify a layout-incompatible fallback returns to the direct surface
  path instead of recording an invalid draw
- [ ] 4.4 Add tests that assert declared scene variants exercise exact
  pipelines rather than silently using fallbacks after warmup

## 5. Startup and Cache Lifecycle

- [ ] 5.1 Add critical warmup before interactive gameplay and verify loading
  progress is observable
- [ ] 5.2 Add background warmup during approved loading or idle periods and
  verify speculative work yields to visible requests
- [ ] 5.3 Integrate with Godot's device pipeline cache and verify a compatible
  second launch reuses cached pipelines where supported
- [ ] 5.4 Add cache invalidation and corrupt-cache recovery tests and verify
  rendering continues after rebuilding
- [ ] 5.5 Add bounded shutdown handling and verify outstanding compile tasks do
  not access freed shader or framebuffer resources

## 6. Validation

- [ ] 6.1 Verify a ten-minute warm camera traversal contains no synchronous
  pipeline creation on the render path
- [ ] 6.2 Verify critical variants are ready on the first interactive frame
- [ ] 6.3 Verify missing, failed and successful asynchronous variants produce
  the documented diagnostics
- [ ] 6.4 Document measured cache reuse and remaining first-launch compilation
  costs in the pipeline lifecycle documentation
- [ ] 6.5 Run `openspec validate pipeline-warmup --strict` and verify the change
  remains structurally valid
