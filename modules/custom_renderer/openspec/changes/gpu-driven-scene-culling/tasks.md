## 1. Records, Store and Structural Self-Test

- [x] 1.1 Define `GPUScene::SceneRecord` (geometry range, geometry page, cull
  class, material index, transform) and `VisibleInstance` and the compute
  shader in `gpu_scene_culling.h`; implement `GPUSceneStore` and
  `GPUSceneCulling` in `batching_gpu_storage.cpp` and put the registration
  handle and its change mask in `custom_geometry_instance.{h,cpp}`, without
  adding a translation unit; verify a static assertion or the self-test shows
  that the C++ layout and the GLSL layout have equal size and alignment
- [x] 1.2 Implement `GPUSceneStore` with a CPU master copy, one buffer per
  frame slot, usage-independent dirty ranges, a first-fit free-range allocator
  and `release()`; verify the structural self-test covers a record written
  while the other slot is current and a freed range that the next registration
  reuses
- [x] 1.3 Implement `GPUSceneCulling` with one command buffer of
  `MAX_SCENE_RECORDS` commands per frame slot, a count buffer and a per-group
  `(offset, capacity)` table, and a `cull()` entry point that clears the counts
  and dispatches; partition the command buffer with one pass over the
  registered record count of each group, and size the count buffer and the
  table by the number of geometry pages so that they are recreated when a page
  is added; verify the structural self-test shows that the group ranges never
  overlap and never exceed the command buffer, the command buffer keeps its
  size when a page is added, and `cull()` fails before any dispatch when a
  buffer or the table is missing
- [x] 1.4 Implement the compute shader without a frustum test: one thread per
  visible-instance entry, one command per record with one atomic add per
  record on the counter of its group, group index
  `page * cull_class_count + cull_class`; verify the structural self-test
  reports, as a set, one command per expanded record and none for an entry
  with zero records

## 2. Registration and Collect Fast Path

- [x] 2.1 Add a change mask to `CustomGeometryInstance` for the transform, the
  skeleton, the material override, the material overlay and the surface
  materials, set by the setters and cleared only by the registration; verify
  `dirty`, `dirty_serial` and `global_revision` keep their values and the
  shadow reuse path behaves as before
- [x] 2.2 Implement the registration with the existing per-surface resolution
  code, a contiguous record range for the surfaces that the GPU path can
  draw, one material set entry per `MaterialKey` and an increment of the
  registered record count of the group of each record; verify a registered
  instance produces one record per covered surface, that a mesh with one
  opaque and one transparent surface gets a record for the opaque surface and
  keeps a draw item for the transparent one, and that the group counts equal
  the number of records registered
- [x] 2.3 Implement the validation of the collect scan with the comparisons
  listed in `design.md`; verify the number of `ensure_surface()` calls per
  frame does not grow with the number of registered surfaces
- [x] 2.4 Decide the path per surface: transparent, skinned, blend-shape,
  `FORWARD_PBR`, `DIRECT`, editor-overlay, multimesh and non-deferred draws
  stay out of the registration and are built into draw items on every frame,
  also when other surfaces of the same instance are registered; verify each
  category appears in the CPU draw items and in none of the scene records, and
  that the scan of a partly registered instance processes only its uncovered
  surfaces
- [x] 2.5 Release the records of an instance in its destructor and on any
  validation mismatch, and decrement the registered record count of the group
  of each record; verify a freed instance leaves no record index allocated,
  its group counts drop by the number of its records and the next registration
  reuses its range
- [x] 2.6 Let `BatchingGeometryPool` publish the mesh and surface of each
  range it releases in `end_frame()` and `invalidate_surface()` and count its
  releases; before the scan, mark the registrations that refer to a released
  range when the counter changed; verify an instance whose mesh structure
  changes while it is hidden, and an instance whose surface data is updated in
  place and then requested through `ensure_surface()`, are both re-registered
  before they are drawn again
- [x] 2.7 Make `add_group_records()` extend the group storage instead of
  ignoring a group that does not exist yet, make `remove_group_records()`
  report a count that would drop below zero, and print the sum of the group
  counts next to the number of registered records in the diagnostics; verify
  the structural self-test registers records on a group beyond the current
  page count, and the two numbers are equal on every frame of the profiled
  scene
- [x] 2.8 Detect a surface material that is changed on the mesh itself
  (`mesh_surface_set_material()`), which does not notify the instance: keep
  the sum of the effective material RIDs of the covered surfaces in the
  registration and compare it in the scan; verify a mesh material swapped at
  runtime reaches the G-buffer on the next frame
- [x] 2.9 Keep the validation of a registered instance at constant cost: check
  the ownership of the material indices only in a frame in which a material was
  withdrawn, through a counter that the withdrawal raises, and compute the
  material sum from the surface material array that the scan already fetched
  for the instance, without one engine call per surface; verify with the
  segment timings of task 6.7 that the scan segment does not grow when the
  number of records per instance grows, and that the cases of 2.8 and 3.5
  still pass

## 3. Materials

- [x] 3.1 Add the material set with one entry per `MaterialKey` and a
  fingerprint of material revision, texture revisions and page placements;
  verify the set has one entry for a material that several registered surfaces
  share
- [x] 3.2 Add a forced rewrite entry point to `BatchingGPUStorage` for a
  material whose record changed after its first write in the frame; verify the
  batch builder still rejects an invalid command range and its storage
  self-test passes
- [x] 3.3 Visit every material set entry once per frame after the collect
  stage, including the entries of instances that are not visible in the
  frame; verify an instance hidden for more than `FRAMES_IN_FLIGHT` frames
  keeps a valid material index and shows its own material when it becomes
  visible again
- [x] 3.4 Rewrite the records that use a material when the index of its entry
  changes; verify an index change caused by a forced rewrite leaves no record
  with the previous index
- [x] 3.5 Withdraw every registration that uses a material before the scan of
  the frame in which the material becomes transparent or loses deferred
  compatibility or paged textures; verify a material whose albedo alpha drops
  below one is drawn through the CPU forward path in that same frame, is
  absent from the G-buffer pass, and that no record keeps its material index

## 4. Draw Path

- [x] 4.1 Add the `gl_InstanceIndex` variant of the deferred surface vertex
  shader and build its pipelines per cull class; verify the pipeline cache
  keeps the variant apart from the push-constant variant
- [x] 4.2 Add the scene uniform set variant per frame slot that differs from
  `_get_deferred_page_uniform_set()` only in binding 17; verify it is rebuilt
  when the material page count changes and freed in `release()`
- [x] 4.3 Record `CR: Scene Commands` before the G-buffer pass, with the count
  clear and the barrier that the shadow pass uses before its dispatch, after
  the group table is uploaded; verify a RenderDoc capture shows the compute
  pass before `CR: Deferred Surface` without a validation error
- [x] 4.4 Submit one `draw_list_draw_indirect_count` per group with a command
  range, with the maximum draw count equal to the capacity of the group in the
  table, followed by the CPU draw items; verify a group without a command
  range is skipped and the device accepts every submission

## 5. Gate, Budget and Fallback

- [x] 5.1 Implement the frame gate (`deferred_active`, the features of the
  `BATCH` path, not editor, buffers valid, infinite pool retention, budget);
  verify the gate closes with a reported reason for each condition, including
  `CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE=1`
- [x] 5.2 Compute the working set from record capacity, record size and
  command stride, compare it with the budget and make both overridable through
  `CUSTOM_RENDERER_GPU_SCENE_CAPACITY` and
  `CUSTOM_RENDERER_GPU_SCENE_BUDGET`; verify a budget of 0 selects the CPU
  path before any buffer is created
- [x] 5.3 Count a registration that cannot allocate a record range as an
  overflow and keep its surfaces on the CPU path; verify a capacity of 1 with
  a two-surface instance draws both surfaces without an error
- [x] 5.4 Free every buffer and clear every registration in `release()` and on
  a device reset; verify the GPU path is re-created and selected again on the
  frame after a device reset

- [x] 5.5 Add `SUPPORTS_MULTI_DRAW_INDIRECT` to the gate, because every group
  draws with a device-side count above one; verify the gate reports a reason
  when the feature is reported missing in the structural self-test

## 6. Diagnostics and Acceptance

- [x] 6.1 Add counters for registered instances, registered records, drawn
  records, re-registrations, overflows and CPU-path frames to
  `DirectPathStatistics`; read the drawn counts from the count buffer only
  while statistics are captured, with the asynchronous readback and the frame
  delay of the shadow diagnostics, and let `visible_surfaces` report the CPU
  draw items plus the records of the visible-instance entries; verify the
  statistics report contains them, the twelve required stage names of
  `benchmarks/run_direct_path_benchmark.mjs` still exist, and a frame outside
  of a capture reads no buffer back
- [x] 6.2 Capture a `CR: Scene Commands` GPU timestamp through the renderer
  diagnostics; verify the visual profiler shows it next to
  `CR: Deferred Surface`
- [x] 6.3 Add `CUSTOM_RENDERER_GPU_SCENE` to disable the GPU path and
  `CUSTOM_RENDERER_GPU_SCENE_SELFTEST` to compare the surface set of the CPU
  path with the records the GPU pass drew on every frame; verify the self-test
  reports a hidden instance, a moved instance and a freed instance as no
  difference and a missing or additional record as a difference
- [x] 6.4 Record the image comparison of both paths for a fixed camera and the
  benchmark with both paths in `docs/benchmarks/gpu_scene_validation.md` and
  `gpu_scene_performance.md`; take the image on a view without coplanar opaque
  surfaces or report every differing pixel as coplanar with equal depth, and
  compare the CPU path against the GPU path rather than two runs of the GPU
  path, whose draw order is not reproducible; verify the images pass
  `compare_images.py`, the draw item count dropped by
  the number of registered surfaces and the records list the CPU time of the
  removed stages and the GPU time of `CR: Deferred Surface`
- [x] 6.5 Cover a camera move and rotation, an orthographic camera, a viewport
  resize, instance add, remove and move, an instance hidden for several frames
  and shown again, a material override change and a scene reload; verify each
  case renders without an error and with the same drawn surface set on both
  paths
- [x] 6.6 Update `README.md` and add `docs/gpu-driven-scene-culling.md` with
  the data flow, the budgets, the gate and the switches; verify the README no
  longer describes the main-camera path as processing every surface on the CPU
- [x] 6.7 Split `Collect Draw Items` into three timed segments for the
  diagnostics, the instance scan, the CPU draw items and the material refresh,
  and record the medians of every CPU stage and every GPU timestamp for the CPU
  path and the GPU path of the current scene, after at least 400 warm-up frames
  with MSAA off, in `docs/benchmarks/gpu_scene_performance.md`; verify the
  record names the visible surface count of the scene and lists the shadow
  stages, so that the next bottleneck can be read from it

## 7. Positional Shadow Update

- [x] 7.1 Skip the copy of `scene_shadow_candidates` into
  `RenderShadowData::instances` in `fill_shadow_instances()` of
  `RendererSceneCull::_light_instance_update_shadow()` while the scene
  candidate handoff is active, and keep setting `animated_material_found`;
  verify the path without the handoff still fills the per-pass arrays and the
  shadow image comparison of the module is unchanged
- [x] 7.2 Check every reader of `RenderShadowData::instances` in the module,
  including `_build_view()` and the per-pass fallback of the filter stage in
  `custom_shadow_renderer.cpp`; verify the candidate path reads only the
  handoff list, the fallback is reached only without a handoff, and no other
  reader exists in the module or in the engine
- [x] 7.3 While the scene candidate handoff is active, replace the per-light
  `Render Light3D <index>` intervals with one `> Render Light3D` and one
  `< Render Light3D` interval around the positional shadow loop and stop
  emitting the per-pass `Cull ...` and `CR: Shadow Caster Filter` intervals;
  keep the intervals unchanged without the handoff; verify a frame of the
  custom renderer that updates many lights shows a single `Render Light3D`
  row and no row per light or per pass, and a project with another renderer
  shows its previous rows
- [x] 7.4 Record the CPU time of the positional shadow update and the number of
  its profiler rows before and after, for the profiled scene and for a scene
  with many lights, in `docs/benchmarks/gpu_scene_shadow_update.md`; verify
  the time no longer grows with the number of passes times the candidates and
  the rows no longer grow with the number of lights
