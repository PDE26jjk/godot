## 1. Pipeline Identity

- [ ] 1.1 Define the versioned runtime pipeline identity with full 64-bit
  framebuffer and vertex-format identifiers and verify equality tests
- [ ] 1.2 Add shader, render-pass, sample, primitive, blend, depth,
  rasterization, specialization and multiview fields and verify each field
  changes the identity
- [ ] 1.3 Add a semantic attachment and shader signature for persistent
  diagnostics and verify it does not contain process-local IDs
- [ ] 1.4 Add a stable diagnostic string and hash and verify deterministic
  output across repeated runs

## 2. Scoped Cache

- [ ] 2.1 Replace the two-field pipeline cache with the complete identity key
  and verify entries survive framebuffer and sample-count changes
- [ ] 2.2 Add bounded cache growth and eviction diagnostics and verify a
  multi-viewport test does not rebuild unchanged pipelines
- [ ] 2.3 Add hit, miss, creation and failure counters and verify diagnostics
  identify the full pipeline state
- [ ] 2.4 Add failed-identity tracking and verify a failed pipeline is not
  requested repeatedly every frame

## 3. Creation Placement

- [ ] 3.1 Resolve strategy pipelines before opening the draw list and verify no
  pipeline creation call occurs while a draw list is active
- [ ] 3.2 Integrate the existing background pipeline-creation helper and verify
  duplicate identities share one creation request
- [ ] 3.3 Measure any pre-draw wait and verify it is reported separately from
  draw-list recording time
- [ ] 3.4 Retain the current direct creation path behind a diagnostic switch
  and verify it produces identical rendering

## 4. Device Cache

- [ ] 4.1 Verify a compatible second launch allows the backend to reuse its
  device pipeline cache
- [ ] 4.2 Verify the implementation does not introduce a parallel device-cache
  file format
- [ ] 4.3 Record device-cache availability, hits and misses where the backend
  exposes observable information

## 5. Validation

- [ ] 5.1 Run the orthographic Bistro scene on Vulkan and verify it matches the
  direct creation baseline
- [ ] 5.2 Switch framebuffer format and MSAA in one session and verify unrelated
  cached pipelines remain valid
- [ ] 5.3 Verify no pipeline creation occurs inside draw-list recording in
  RenderDoc or a diagnostic assertion
- [ ] 5.4 Run `openspec validate pipeline-identity-cache --strict` and verify the
  change remains structurally valid
