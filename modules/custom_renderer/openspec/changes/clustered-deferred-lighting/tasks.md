## 1. Reference and Input Inventory

- [x] 1.1 Capture a controlled Forward+ reference with directional CSM, fixed
  point, spot, and directional illumination on the orthographic Bistro scene;
  verify image and stage references are retained outside the repository
- [x] 1.2 Inventory actual `texture_normal`, roughness, metallic, AO, emission,
  UV transform, alpha-scissor, cull mode, tangent, compression, and vertex
  layout usage instead of relying only on `normal_enabled`; verify counts are
  reproducible
- [x] 1.3 Capture a shadowless dynamic-lighting reference and a single-sample
  reference for SMAA and FXAA; verify MSAA 4x fallback behavior is documented
  and does not reuse base-color data as a deferred performance baseline
- [ ] 1.4 Freeze the versioned geometry, material, light, cluster-header,
  surface-description, and large-light list contracts with compile-time size
  and alignment checks; verify no light-consuming binding depends on G-buffer
  texture layout
- [x] 1.5 Define deferred capability checks and fallback reasons for device,
  vertex layout, tangent space, material channels, alpha mode, dynamic
  geometry, AA mode, missing shadow data, and memory budget; verify each emits
  one bounded diagnostic
- [x] 1.6 Add profiling markers for surface input preparation, opaque capture,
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

- [x] 3.1 Add material records for normal, roughness, metallic, AO, and
  emission channel enablement, UV transforms, sampler classes, and texture
  revisions; verify changing a channel updates the next frame
- [x] 3.2 Implement compatible page residency for the required PBR texture
  channels; verify distinct textures, changed revisions, incompatible formats,
  and render targets receive the documented result
- [x] 3.3 Define and report the initial 1.5 GiB source-plus-page aggregate
  budget and per-channel sub-budgets; verify over-budget materials fall back
  without stale pages
- [x] 3.4 Add sampler and coordinate handling for normal, roughness, metallic,
  AO, and emission channels; verify filtered and repeated sampling matches the
  reference material within tolerance
- [x] 3.5 Version material and pipeline identity for the new channels; verify
  different channel combinations do not reuse incompatible pipelines or
  uniform sets
- [x] 3.6 Add unsupported custom-shader, area-light, and parameter
  classification; verify unsupported surfaces use a documented fallback

### Deferred Texture Memory Follow-ups

These items are outside this change's completion criteria and are deferred to a
follow-up change after `clustered-deferred-lighting` is complete.

- Inventory unique textures per PBR channel by dimensions, sampled format,
  mip count, compression, source allocation, source-RID sharing, and
  render-target status.
- Measure page-layer utilization, empty reserved layers, fragmentation, and
  allocation overhead for every material page.
- Compare demand-sized page arrays, fixed-size overflow pages, mip-tail
  streaming, and backend-specific bindless source views.
- Re-evaluate the provisional 1.5 GiB aggregate ceiling and all channel
  sub-budgets from measured unique payload plus explicit headroom.
- Require zero Bistro material-budget fallbacks, a reported utilization target,
  and a documented streaming/eviction lifecycle before replacing the current
  allocator.

## 4. Deferred Surface Pass

- [x] 4.1 Add compact deferred render targets and resize/recreate them with
  viewport, scale, color-space, and sample-mode changes; verify memory
  reporting and no stale attachments
- [x] 4.2 Implement base-color, octahedral-normal, roughness, metallic, AO,
  emission, and material-flag capture for supported opaque surfaces; verify
  decoded values against a diagnostic reference
- [x] 4.3 Preserve depth and alpha-scissor behavior; verify rejected fragments
  do not write surface data and masked edges match the reference tolerance
- [x] 4.4 Correct shading normals for double-sided surfaces and verify tangent
  space against the reference on mirrored and curved geometry
- [x] 4.5 Route transparent, unsupported-material, blend-shape, unsupported
  skinned, and incompatible-tangent surfaces to the lit forward or direct
  fallback; verify no invalid deferred surface is sampled
- [ ] 4.6 Define the surface-description consumer boundary so future
  visibility-buffer data can provide equivalent values; verify the deferred
  and lighting layers contain no VisBuffer-specific storage
- [x] 4.7 Add SMAA and FXAA selection for the single-sample deferred result;
  verify MSAA viewports use the documented base-color fallback and TAA is
  reported unavailable

## 5. Clustered Light Builder

- [x] 5.1 Implement stable GPU light records with type, transform, color,
  energy, range, attenuation, spot parameters, shadow-view index, flags, and
  revision; verify all 16,384 record slots are addressable
- [x] 5.2 Upload only changed light records and reclaim removed IDs after the
  device frame-delay window; verify repeated add/remove does not grow storage
- [x] 5.3 Build 32 by 32 screen tiles and 32 depth slices; verify orthographic
  views use linear slicing and perspective views use logarithmic slicing
  consistent with the engine depth convention
- [x] 5.4 Project each point and spot light footprint into conservative tile
  and depth bounds; verify deterministic points map to the expected covered
  cells
- [x] 5.5 Implement device-side count, prefix sum, and compact index scatter;
  verify cluster lists match a brute-force CPU oracle on deterministic small
  scenes
- [x] 5.6 Move directional and very large local lights into a bounded global
  list; verify they no longer fill every local cell
- [x] 5.7 Enforce a 256-reference cell threshold and an 8,388,608-reference
  global index budget; verify affected lights enter the conservative global
  list rather than being dropped
- [x] 5.8 Resize cluster offsets, counts, and list storage with the viewport;
  verify no stale headers remain after render-scale or resolution changes
- [x] 5.9 Separate shadowed and unshadowed light membership and configure a
  shadow-light budget; verify unshadowed lights do not allocate directional or
  positional shadow targets
- [x] 5.10 Report active, global-list, overflow, and maximum-cell counts plus
  assignment GPU time and memory; verify the same diagnostics are available
  without external tools
- [x] 5.11 Add a ten-thousand-unshadowed-light stress scene; verify assignment
  visits only affected cells, correctness matches the oracle where feasible,
  and the CPU performs no light-by-cell nested loop

## 6. Deferred Lighting and Shadows

- [x] 6.1 Implement physically based direct response for homogeneous point,
  spot, and directional lights without shadow sampling; verify a controlled
  material fixture matches the reference
- [x] 6.2 Evaluate local and global light lists without duplicate
  contributions; verify shadowless output matches an all-light brute-force
  oracle on scenes below cluster capacity
- [x] 6.3 Integrate directional CSM sampling from the shared shadow manager;
  verify cascade selection, transition behavior, and moving-light updates
  match the reference
- [x] 6.4 Integrate point cube and dual-paraboloid shadow sampling with PCF;
  verify point shadows match the shared CPU reference and update with moving
  casters
- [x] 6.5 Integrate spot-shadow sampling with PCF; verify the correct
  positional shadow view and shadow index are used
- [x] 6.6 Add optional PCSS after PCF correctness; verify disabling it returns
  to PCF and diagnostics report blocker and filter costs separately
- [x] 6.7 Verify the deferred path requires no lightmap, SDFGI, VoxelGI, GI
  buffer, or offline cache; run a scene with GI absent and verify dynamic
  illumination remains correct

## 7. Transparent and Dynamic Forward Path

- [x] 7.1 Implement a lit forward material path using the same supported PBR
  channels, light records, cluster lists, directional CSM, and positional
  shadows; verify a controlled transparent fixture against the reference
- [ ] 7.2 Keep transparent Bistro materials back-to-front ordered while using
  clustered lighting; verify glass visibility and mix/additive blending within
  tolerance
- [ ] 7.3 Preserve mix and additive blend modes and verify ordered depth
  assumptions do not reuse deferred attachments
- [ ] 7.4 Render skinned and blend-shape geometry through the documented lit or
  direct dynamic path; verify animation, lighting, normals, and shadows
- [x] 7.5 Verify transparent and dynamic paths use the same light and shadow
  IDs as deferred lighting; verify light updates affect both paths together

## 8. Integration and Lifecycle

- [x] 8.1 Add a runtime-selectable clustered deferred strategy while retaining
  the current base-color strategy; verify switching works without renderer
  restart
- [ ] 8.2 Add resize, render-scale, color-space, shadow-atlas, editor reload,
  renderer recreation, and device-reset tests; verify no stale G-buffer,
  cluster, light, texture page, or shadow resource remains
- [x] 8.3 Confirm deferred and lighting implementation has no dependency on
  Forward+ private classes, GI state, or one final shader permutation; verify
  the custom-renderer build remains independent
- [x] 8.4 Document the existing batching-contract extension, material and
  geometry ABI version, future VisBuffer boundary, single-sample deferred
  behavior, MSAA fallback, TAA exclusion, VSM exclusion, and no-bake behavior
- [x] 8.5 Report active surfaces, surface fallbacks, deferred and forward
  draws, active and shadowed lights, cluster and global-list pressure,
  light-record usage, texture memory, shadow-target pressure, and stage timings
  through runtime statistics

## 9. Validation

- [x] 9.1 Compare opaque PBR surfaces with reference dynamic lighting at fixed
  camera and controlled lights; verify albedo, normal, roughness, metallic, AO,
  emission, depth, and material fallback results
- [x] 9.2 Compare orthographic and perspective cluster maps with CPU oracles;
  verify seam, depth-slice, resize, and conservative-bound behavior
- [x] 9.3 Compare directional CSM, point, and spot shadows against the shared
  reference; verify PCF and optional PCSS image tolerance
- [ ] 9.4 Validate transparent and skinned integration images at fixed camera
  and animation phase; verify order, normal handling, lighting, and shadows
- [x] 9.5 Run the ten-thousand-light stress test with a configured shadow-light
  subset; verify global-list correctness, memory bounds, assignment time, and
  no unbounded CPU or GPU nested-loop path
- [x] 9.6 Benchmark one and four point lights, one spot light, four CSM
  cascades, and the configured shadow budget; verify CPU, GPU, memory, and
  low-frame results against the base-color and reference baselines
- [ ] 9.7 Capture RenderDoc frames for geometry conversion, material pages,
  G-buffer, cluster count, prefix sum, scatter, deferred lighting, CSM,
  positional shadows, transparent lighting, and SMAA/FXAA; verify resource
  transitions and counts match diagnostics
- [ ] 9.8 Run editor viewport, scene reload, strategy switch, renderer restart,
  device-reset simulation, and Debug builds; verify unloading and no stale GPU
  validation messages
- [x] 9.9 Run `openspec validate clustered-deferred-lighting --strict` and
  verify the change remains structurally valid

## 10. Editor Performance Observation

- [x] 10.1 Add debugger-message fan-out so registered `EditorDebuggerPlugin`
  captures can observe known `visual` messages while the built-in Visual
  Profiler parser still receives them unchanged
- [x] 10.2 Add a reusable editor bridge plugin that discovers an already-open
  editor, reports its active debugger sessions, and starts or stops Visual
  Profiler collection without requiring the profiler panel to be visible
- [x] 10.3 Add project-local loopback discovery and JSON transport with request
  tokens, stale-session rejection, bounded payloads, and deterministic cleanup
- [x] 10.4 Store profiler frames in a bounded ring buffer, reconstruct nested
  marker paths, and preserve raw frame numbers plus separately labeled CPU and
  GPU times
- [x] 10.5 Add MCP controls for start, stop, clear, and status plus a compact
  report containing frame range, hardware, sample count, minimum, mean, median,
  P95, P99, maximum, and total sampled time per marker
- [x] 10.6 Add an editor statistics source equivalent to the F10 overlay and
  label it separately from Visual Profiler data
- [x] 10.7 Verify MCP attaches to an existing editor process, never launches a
  replacement editor or game for profiling, survives debugger stop and editor
  shutdown, handles multiple sessions, and produces repeatable reports for
  `CR: Collect Draw Items`, pipeline resolution, shadow views, deferred
  lighting, shadow sampling, and composite stages

## 11. Hot-Path CPU Optimization

- [x] 11.1 Remove the geometry pool's full per-frame used-bit reset, track
  last-use frame per surface, and cache mesh-structure revisions during
  end-frame invalidation
- [x] 11.2 Reuse a frame-local material-record index before rebuilding and
  rewriting duplicate material payloads for repeated surfaces
- [x] 11.3 Replace per-caster shadow-cache HashMaps with indexed key arrays for
  current-record validation while retaining stable allocation lookup
- [x] 11.4 Measure the active editor F5 session through MCP and compare
  `CR: Collect Draw Items`, `CR: Build Shadow Views`, and shadow filtering
  against the pre-optimization baseline; record scene-count differences and
  retain fixed-camera final acceptance as a separate requirement
- [x] 11.5 Reduce cluster scatter's per-cell global maximum update to one local
  maximum update per light invocation and cache the count-path footprint size;
  verify the orthographic, perspective, resize, and overflow cluster self-tests
- [x] 11.6 Cache shadow diagnostic switches and culling, target, and
  shadowed-light budget values outside per-surface and per-view hot paths;
  verify each setting still takes effect after renderer recreation
- [x] 11.7 Retain the validated frame GPU-candidate table on unchanged
  instance-candidate frames instead of clearing and reseeding it; verify the
  cache is invalidated when the GPU path is unavailable or candidates change
- [x] 11.8 Replace caster-touch HashMap lookups with direct last-use slots and
  collect new caster keys during cache-miss construction instead of scanning
  the frame candidate table per miss; verify caster reclamation and camera
  movement cache misses
- [ ] 11.9 Re-measure the active editor session at a fixed camera after the
  hot-path changes; record CPU and GPU medians, P95, visible surfaces, views,
  casters, and cluster cells. Add a 10 ms simulated gameplay workload and
  verify the 60 FPS frame budget retains enough headroom for that logic work
- [x] 11.10 Reuse per-material frame resolution and static surface input caches
  keyed by mesh and surface revisions; verify transform-only changes do not
  invalidate the cache and dynamic or updated geometry keeps using current
  active inputs
- [x] 11.11 Parallelize each light's unchanged footprint across worker lanes
  for cluster count and scatter; verify orthographic, perspective, resize, and
  overflow self-tests, then measure fullscreen cluster count and scatter cost
- [x] 11.12 Drive deferred and transparent-PBR cluster tile lookup from the
  shared camera uniform instead of a hard-coded pixel divisor; verify shader
  compilation and cluster self-tests
- [x] 11.13 Evaluate keyless frame-local mesh and instance caches; remove
  caches with zero reuse in the editor main scene while retaining the
  cross-frame static-surface cache, then measure collection CPU cost
- [x] 11.14 Evaluate 32 by 32 screen tiles; compare cluster and deferred-lighting
  GPU cost in the same editor F5 path and update the cluster contract when the
  complete path is cheaper
- [x] 11.15 Remove fixed per-frame upload overhead by clearing only used light
  slots, marking batching records dirty at write time, making cluster
  diagnostics asynchronous, and rejecting invisible deferred lights before
  shadow sampling; verify the combined path in one editor-main-scene run
- [x] 11.16 Isolate the proposed draw-item batching optimizations; reject index
  sorting, cross-frame surface templates, and per-surface pipeline caching,
  while retaining batch-group and item-index capacity reuse after image and
  timing verification
