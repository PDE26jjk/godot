## 0. Feasibility Spikes

- [x] 0.1 Submit a Vulkan indirect indexed command with non-zero
  `firstInstance` and verify the vertex shader's `gl_InstanceIndex` selects the
  expected instance record without enabling `shaderDrawParameters`
- [x] 0.2 Measure CPU conversion from source compressed surface data to
  interleaved `POSITION + UV1` and record source size, destination size and
  elapsed time
- [x] 0.3 Prototype the corresponding GPU conversion or document why CPU
  conversion remains the supported first-milestone path
- [x] 0.4 Record Vulkan `multiDrawIndirect` and `drawIndirectFirstInstance`
  availability and define the degraded one-command-per-submission path

## 1. Baseline and Contract

- [x] 1.1 Record current direct-path surface, draw, pipeline-bind, material-bind
  and vertex-array-bind counts on the orthographic Bistro scene
- [x] 1.2 Record a Vulkan RenderDoc baseline and verify it reproduces after a
  clean project restart
- [x] 1.3 Inventory Bistro surface formats, primitive types, index formats,
  LOD presence, compressed attributes, material features and transparency and
  document the supported static subset
- [x] 1.4 Freeze the instance, material, geometry-range and indirect-command ABI
  with compile-time size and alignment assertions
- [x] 1.5 Verify the ABI does not depend on Forward/Deferred strategy internals
  or GI data
- [x] 1.6 Freeze the material-page budget and geometry-pool budget settings and
  verify source, page and duplicate residency are reported

## 2. GPU Data Storage

- [x] 2.1 Add frame-ring instance and material buffers and verify they remain
  valid for the configured frames in flight
- [x] 2.2 Add dirty-range updates and verify unchanged records are not rewritten
  every frame
- [x] 2.3 Move model transforms from push constants to indexed instance records
  and verify moving objects render at the correct position
- [x] 2.4 Move albedo color, sampler selection and material flags to indexed
  material records and verify data changes do not create new pipelines
- [x] 2.5 Add stable object and material identities to diagnostics and verify
  invalid indices are rejected before draw recording

## 3. Persistent Geometry Pool

- [x] 3.1 Implement page allocation for vertex and index buffers and verify
  allocation, growth and free reuse with unit tests
- [x] 3.2 Convert supported static surfaces to interleaved `POSITION + UV1`
  with 32-bit indices and verify visual geometry matches the source surface
- [x] 3.3 Add a surface-to-geometry-range table and verify range reuse across
  multiple instances of one mesh
- [x] 3.4 Add mesh replacement, surface removal and reload invalidation and
  verify ranges are not reused before GPU completion
- [x] 3.5 Verify unsupported vertex formats, skinned surfaces and blend-shape
  surfaces remain on the direct path and are counted in diagnostics
- [x] 3.6 Measure geometry-pool memory, conversion time and upload cost on the
  Bistro scene and record the results
- [x] 3.7 Store and report the LOD0 index range and verify meshes with generated
  LODs render the expected base geometry

## 4. Material Pages

- [x] 4.1 Define texture compatibility for format, dimensions, mip behavior and
  sampler class and verify incompatible textures are rejected
- [x] 4.2 Implement albedo page allocation and layer assignment and verify
  multiple materials resolve distinct textures
- [x] 4.3 Add page growth or additional-page selection and verify existing layer
  indices remain valid
- [x] 4.4 Add white/default fallback for materials without albedo texture and
  verify color-only materials render correctly
- [x] 4.5 Verify incompatible textures use the direct path and emit a diagnostic
  instead of sampling the wrong layer
- [x] 4.6 Verify the test scene's DDS BaseColor combinations fit the configured
  page budget or produce the documented direct-path fallback

## 5. Indirect Batching

- [x] 5.1 Build indexed indirect commands from eligible static opaque surfaces
  and verify each command references the correct range and instance
- [x] 5.2 Group commands by ready compatible pipeline and verify different
  materials with the same pipeline share one group
- [x] 5.3 Submit one `RenderingDevice` indirect call per group and verify
  RenderDoc shows the expected command count
- [x] 5.4 Preserve the pass and optional order priority supplied by the shading
  strategy and verify the indirect path does not cross defined ordering
  boundaries
- [x] 5.5 Add per-frame diagnostics for visible surfaces, eligible surfaces,
  groups, indirect commands, indirect submissions and direct fallbacks
- [x] 5.6 Verify an unresolved compatible pipeline returns the surface to the
  direct path until the deferred fallback layer supplies a compatible pipeline
- [x] 5.7 Validate `offset + draw_count * stride` against the command-buffer
  allocation and verify oversized ranges are rejected
- [x] 5.8 Verify unsupported grouped submission degrades to one indirect call
  per command and reports the capability limitation

## 6. Scene Integration

- [x] 6.1 Integrate static opaque batching with the replaceable shading strategy
  and verify no forward/deferred-specific data is required
- [x] 6.2 Keep transparent Bistro materials on the ordered direct path and verify
  glass visibility and ordering remain correct
- [x] 6.3 Keep the skinned character on the direct dynamic path and verify the
  animation renders correctly while static geometry is batched
- [x] 6.4 Verify the orthographic camera, Bistro environment and floor remain
  correct with batching enabled
- [x] 6.5 Add a runtime switch between direct and batched paths and verify both
  render the same supported scene content

## 7. Validation

- [x] 7.1 Compare direct and batched opaque outputs with image-difference tests
  and verify differences remain within the documented tolerance
- [x] 7.2 Measure CPU submission cost and GPU time for direct and batched paths
  and record the results in the batching document
- [x] 7.3 Verify material changes, moving objects and mesh reloads do not leak
  geometry ranges or stale command records
- [x] 7.4 Verify geometry-pool exhaustion, material-data overflow and pipeline
  fallback produce diagnostics without crashing
- [x] 7.5 Produce before-and-after Vulkan RenderDoc captures and identify the
  reduction attributable to static opaque batching
- [x] 7.6 Update the module batching documentation with supported inputs,
  measured limits, backend notes and known visual exclusions
- [x] 7.7 Run `openspec validate dynamic-shader-grouped-batching --strict` and
  verify the change remains structurally valid
