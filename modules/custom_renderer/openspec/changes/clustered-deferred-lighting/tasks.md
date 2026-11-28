## 1. Reference and Input Inventory

- [ ] 1.1 Capture a controlled Forward+ reference with directional CSM, fixed
  point, spot, and directional illumination on the orthographic Bistro scene;
  verify image and stage references are retained outside the repository
- [x] 1.2 Inventory actual `texture_normal`, roughness, metallic, AO, emission,
  UV transform, alpha-scissor, cull mode, tangent, compression, and vertex
  layout usage instead of relying only on `normal_enabled`; verify counts are
  reproducible
- [ ] 1.3 Capture a shadowless dynamic-lighting reference and a single-sample
  reference for SMAA and FXAA; verify MSAA 4x fallback behavior is documented
  and does not reuse base-color data as a deferred performance baseline
- [ ] 1.4 Freeze the versioned geometry, material, light, cluster-header,
  surface-description, and large-light list contracts with compile-time size
  and alignment checks; verify no light-consuming binding depends on G-buffer
  texture layout
- [ ] 1.5 Define deferred capability checks and fallback reasons for device,
  vertex layout, tangent space, material channels, alpha mode, dynamic
  geometry, AA mode, missing shadow data, and memory budget; verify each emits
  one bounded diagnostic
- [ ] 1.6 Add profiling markers for surface input preparation, opaque capture,
  light upload, cluster count, prefix sum, scatter, deferred lighting, shadow
  sampling, transparent lighting, AA, and composite; verify all stages appear
  separately

## 2. Geometry Input Expansion

- [x] 2.1 Define canonical vertex layout version 2 with position, normal,
  tangent handedness, and UV1; verify expected 24-to-32-byte packing, sizes,
  alignments, and shader offsets
- [x] 2.2 Extend source-surface snapshots and conversion jobs to retain normal,
  tangent, and the selected source layout alongside position and UV1; verify
  the worker conversion output against source values
- [x] 2.3 Add compressed and uncompressed source-layout conversion paths;
  verify supported compressed attributes decode correctly and unsupported
  layouts route to fallback
- [x] 2.4 Update geometry pages, index ranges, vertex formats, pipeline
  identity, and ABI versions for the new layout; verify large pages and ranges
  remain valid after reload
- [x] 2.5 Add explicit missing-tangent and incompatible-tangent-space
  classification; verify those surfaces do not receive deferred normal mapping
  and instead use the documented fallback
- [x] 2.6 Extend revision and stale-job checks for the new vertex attributes;
  verify old conversion jobs cannot overwrite upgraded surface data

## 3. Material and Texture Expansion

- [ ] 3.1 Add material records for normal, roughness, metallic, AO, and
  emission channel enablement, UV transforms, sampler classes, and texture
  revisions; verify changing a channel updates the next frame
- [ ] 3.2 Implement compatible page residency for the required PBR texture
  channels; verify distinct textures, changed revisions, incompatible formats,
  and render targets receive the documented result
- [ ] 3.3 Define and report the initial 1.5 GiB source-plus-page aggregate
  budget and per-channel sub-budgets; verify over-budget materials fall back
  without stale pages
- [ ] 3.4 Add sampler and coordinate handling for normal, roughness, metallic,
  AO, and emission channels; verify filtered and repeated sampling matches the
  reference material within tolerance
- [ ] 3.5 Version material and pipeline identity for the new channels; verify
  different channel combinations do not reuse incompatible pipelines or
  uniform sets
- [ ] 3.6 Add unsupported custom-shader, area-light, and parameter
  classification; verify unsupported surfaces use a documented fallback

## 4. Deferred Surface Pass

- [ ] 4.1 Add compact deferred render targets and resize/recreate them with
  viewport, scale, color-space, and sample-mode changes; verify memory
  reporting and no stale attachments
- [ ] 4.2 Implement base-color, octahedral-normal, roughness, metallic, AO,
  emission, and material-flag capture for supported opaque surfaces; verify
  decoded values against a diagnostic reference
- [ ] 4.3 Preserve depth and alpha-scissor behavior; verify rejected fragments
  do not write surface data and masked edges match the reference tolerance
- [ ] 4.4 Correct shading normals for double-sided surfaces and verify tangent
  space against the reference on mirrored and curved geometry
- [x] 4.5 Route transparent, unsupported-material, blend-shape, unsupported
  skinned, and incompatible-tangent surfaces to the lit forward or direct
  fallback; verify no invalid deferred surface is sampled
- [ ] 4.6 Define the surface-description consumer boundary so future
  visibility-buffer data can provide equivalent values; verify the deferred
  and lighting layers contain no VisBuffer-specific storage
- [ ] 4.7 Add SMAA and FXAA selection for the single-sample deferred result;
  verify MSAA viewports use the documented base-color fallback and TAA is
  reported unavailable

## 5. Clustered Light Builder

- [ ] 5.1 Implement stable GPU light records with type, transform, color,
  energy, range, attenuation, spot parameters, shadow-view index, flags, and
  revision; verify all 16,384 record slots are addressable
- [ ] 5.2 Upload only changed light records and reclaim removed IDs after the
  device frame-delay window; verify repeated add/remove does not grow storage
- [ ] 5.3 Build 16 by 16 screen tiles and 32 depth slices; verify orthographic
  views use linear slicing and perspective views use logarithmic slicing
  consistent with the engine depth convention
- [ ] 5.4 Project each point and spot light footprint into conservative tile
  and depth bounds; verify deterministic points map to the expected covered
  cells
- [ ] 5.5 Implement device-side count, prefix sum, and compact index scatter;
  verify cluster lists match a brute-force CPU oracle on deterministic small
  scenes
- [ ] 5.6 Move directional and very large local lights into a bounded global
  list; verify they no longer fill every local cell
- [ ] 5.7 Enforce a 256-reference cell threshold and an 8,388,608-reference
  global index budget; verify affected lights enter the conservative global
  list rather than being dropped
- [ ] 5.8 Resize cluster offsets, counts, and list storage with the viewport;
  verify no stale headers remain after render-scale or resolution changes
- [ ] 5.9 Separate shadowed and unshadowed light membership and configure a
  shadow-light budget; verify unshadowed lights do not allocate directional or
  positional shadow targets
- [ ] 5.10 Report active, global-list, overflow, and maximum-cell counts plus
  assignment GPU time and memory; verify the same diagnostics are available
  without external tools
- [ ] 5.11 Add a ten-thousand-unshadowed-light stress scene; verify assignment
  visits only affected cells, correctness matches the oracle where feasible,
  and the CPU performs no light-by-cell nested loop

## 6. Deferred Lighting and Shadows

- [ ] 6.1 Implement physically based direct response for homogeneous point,
  spot, and directional lights without shadow sampling; verify a controlled
  material fixture matches the reference
- [ ] 6.2 Evaluate local and global light lists without duplicate
  contributions; verify shadowless output matches an all-light brute-force
  oracle on scenes below cluster capacity
- [ ] 6.3 Integrate directional CSM sampling from the shared shadow manager;
  verify cascade selection, transition behavior, and moving-light updates
  match the reference
- [ ] 6.4 Integrate point cube and dual-paraboloid shadow sampling with PCF;
  verify point shadows match the shared CPU reference and update with moving
  casters
- [ ] 6.5 Integrate spot-shadow sampling with PCF; verify the correct
  positional shadow view and shadow index are used
- [ ] 6.6 Add optional PCSS after PCF correctness; verify disabling it returns
  to PCF and diagnostics report blocker and filter costs separately
- [ ] 6.7 Verify the deferred path requires no lightmap, SDFGI, VoxelGI, GI
  buffer, or offline cache; run a scene with GI absent and verify dynamic
  illumination remains correct

## 7. Transparent and Dynamic Forward Path

- [ ] 7.1 Implement a lit forward material path using the same supported PBR
  channels, light records, cluster lists, directional CSM, and positional
  shadows; verify a controlled transparent fixture against the reference
- [ ] 7.2 Keep transparent Bistro materials back-to-front ordered while using
  clustered lighting; verify glass visibility and mix/additive blending within
  tolerance
- [ ] 7.3 Preserve mix and additive blend modes and verify ordered depth
  assumptions do not reuse deferred attachments
- [ ] 7.4 Render skinned and blend-shape geometry through the documented lit or
  direct dynamic path; verify animation, lighting, normals, and shadows
- [ ] 7.5 Verify transparent and dynamic paths use the same light and shadow
  IDs as deferred lighting; verify light updates affect both paths together

## 8. Integration and Lifecycle

- [ ] 8.1 Add a runtime-selectable clustered deferred strategy while retaining
  the current base-color strategy; verify switching works without renderer
  restart
- [ ] 8.2 Add resize, render-scale, color-space, shadow-atlas, editor reload,
  renderer recreation, and device-reset tests; verify no stale G-buffer,
  cluster, light, texture page, or shadow resource remains
- [ ] 8.3 Confirm deferred and lighting implementation has no dependency on
  Forward+ private classes, GI state, or one final shader permutation; verify
  the custom-renderer build remains independent
- [ ] 8.4 Document the existing batching-contract extension, material and
  geometry ABI version, future VisBuffer boundary, single-sample deferred
  behavior, MSAA fallback, TAA exclusion, VSM exclusion, and no-bake behavior
- [ ] 8.5 Report active surfaces, surface fallbacks, deferred and forward
  draws, active and shadowed lights, cluster and global-list pressure,
  light-record usage, texture memory, shadow-target pressure, and stage timings
  through runtime statistics

## 9. Validation

- [ ] 9.1 Compare opaque PBR surfaces with reference dynamic lighting at fixed
  camera and controlled lights; verify albedo, normal, roughness, metallic, AO,
  emission, depth, and material fallback results
- [ ] 9.2 Compare orthographic and perspective cluster maps with CPU oracles;
  verify seam, depth-slice, resize, and conservative-bound behavior
- [ ] 9.3 Compare directional CSM, point, and spot shadows against the shared
  reference; verify PCF and optional PCSS image tolerance
- [ ] 9.4 Validate transparent and skinned integration images at fixed camera
  and animation phase; verify order, normal handling, lighting, and shadows
- [ ] 9.5 Run the ten-thousand-light stress test with a configured shadow-light
  subset; verify global-list correctness, memory bounds, assignment time, and
  no unbounded CPU or GPU nested-loop path
- [ ] 9.6 Benchmark one and four point lights, one spot light, four CSM
  cascades, and the configured shadow budget; verify CPU, GPU, memory, and
  low-frame results against the base-color and reference baselines
- [ ] 9.7 Capture RenderDoc frames for geometry conversion, material pages,
  G-buffer, cluster count, prefix sum, scatter, deferred lighting, CSM,
  positional shadows, transparent lighting, and SMAA/FXAA; verify resource
  transitions and counts match diagnostics
- [ ] 9.8 Run editor viewport, scene reload, strategy switch, renderer restart,
  device-reset simulation, and Debug builds; verify unloading and no stale GPU
  validation messages
- [ ] 9.9 Run `openspec validate clustered-deferred-lighting --strict` and
  verify the change remains structurally valid
