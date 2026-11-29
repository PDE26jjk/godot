## 1. Reproduction and Diagnostics

- [x] 1.1 Preserve a controlled skinned and blend-shape fixture with fixed
  animation phases; verify normal-map and non-normal-map variants are
  reproducible
- [x] 1.2 Instrument active vertex format, input mask, current buffer,
  deformation revision, and animation frame; verify source capabilities and
  bound attributes are reported separately
- [x] 1.3 Add one bounded diagnostic per dynamic fallback reason; verify
  repeated animation frames do not spam diagnostics

## 2. Active Deformation Inputs

- [x] 2.1 Validate active deformed position, normal, tangent, and handedness;
  verify skinned and non-normal-mapped variants separately
- [x] 2.2 Replace source-format-only eligibility checks with active-version
  validation; verify incomplete tangent data selects the fallback
- [x] 2.3 Correct dynamic material basis handling; verify small idle pose
  changes do not produce black-white color or normal jumps
- [x] 2.4 Apply active-version validation to blend shapes; verify changing
  weights update positions and normals continuously
- [x] 2.5 Decode MeshStorage's packed axis/tangent vertex attribute and
  octahedral normal basis in the lit forward path; verify compressed skinned
  surfaces shade like Forward+ under a fixed directional light
- [x] 2.6 Convert authored material albedo and emission colors to linear before
  writing custom PBR records; verify direct-light Player front, side, and back
  captures no longer split into white and yellow exposures

## 3. Visible and Shadow Consistency

- [x] 3.1 Record and compare the same monotonic deformation revision across
  visible and shadow draws; verify buffer slot changes do not act as revisions
- [x] 3.2 Keep animated casters on the correctness path when GPU selection
  cannot reference the exact deformed buffer
- [x] 3.3 Exercise direct, GPU-selected, and mixed shadow paths; verify each
  path asserts the matching revision or selects the explicit fallback
- [x] 3.4 Compare idle and locomotion captures against Forward+ at fixed camera
  and animation phases; verify shadow and normal continuity

## 4. Acceptance

- [x] 4.1 Run animated mesh reload and renderer recreation; verify no stale
  skeleton, tangent, or deformation revision state remains
- [x] 4.2 Run `git diff --check` and
  `openspec validate skinned-deformation-consistency --strict`; verify the
  change remains structurally valid
