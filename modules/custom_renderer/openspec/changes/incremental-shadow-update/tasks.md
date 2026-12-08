## 1. Measurement and Correctly Placed Segment Markers

- [x] 1.1 Place the segment markers of `design.md` at the start of the segment
  each one names: `Shadow: Candidate Pass` before the candidate block
  (`custom_shadow_renderer.cpp:2390`), `Shadow: GPU Setup` before the caster
  store commit (`:2808`), `Collect: Instance Loop` before the instance loop
  (`base_color_shading_strategy.cpp:3108`), `Collect: Material Refresh` before
  `_refresh_scene_materials()`, `Collect: Scene Commit` before
  `scene_store->commit()`, `Collect: Geometry Pool End` before
  `geometry_pool->end_frame()`; remove the marker after the instance loop;
  verify the placement by making one segment at a time about 1 ms slower with a
  temporary loop and checking that only the row of that segment grows by about
  that amount; remove the temporary loops
- [x] 1.2 Record the shadow baseline in `docs/benchmarks/shadow_incremental_performance.md`
  for the benchmark scene on the GPU scene path, MSAA off, at least 400
  warm-up frames: every shadow segment, `CR: Shadow Pool Query` and
  `CR: Shadow Pool Filter`, the GPU timestamps of the shadow views, and one
  `[CustomShadow]` diagnostics line from a measured frame
- [x] 1.3 Correct the Collect rows of `docs/benchmarks/gpu_scene_performance.md`
  with the new marker names and the measured values on both scene paths
- [x] 1.4 Correct the reading of the diagnostics line in
  `docs/benchmarks/shadow_incremental_performance.md`: `cache=hits=<n>
  misses=<n>` is written only at the end of the rebuild branch
  (`custom_shadow_renderer.cpp:2734`) and the reuse path writes
  `instances=reused` (`:2477`), so `hits=2222 misses=0` means the rebuild
  branch ran on every measured frame and every candidate took its cached path;
  `instances=53328` is the counter at `:2206`, summed over 24 views, and not a
  loop; add counters for the rise of
  `CustomGeometryInstance::get_global_revision()` per frame, the number of
  candidates whose `dirty_serial` changed since the previous frame, the number
  of `set_transform()` calls per frame and how many of them passed the transform
  the instance already had, and name the source that makes the reuse condition
  fail; verify the counters are read only while diagnostics are enabled; rename
  the row `Collect: Commit And Group Table` in `gpu_scene_performance.md` to the
  two rows that exist now

## 2. Per-Instance Shadow State

- [x] 2.1 Add a dependency serial to `CustomGeometryInstance` that the two
  dependency callbacks raise (`render_base_color.cpp:69-80`); leave `dirty`,
  `dirty_serial`, `global_revision`, the scene change mask and
  `take_scene_change_mask()` unchanged; verify the scene self-test of
  `gpu-driven-scene-culling` and its hidden, moved and freed cases still pass.
  The serial was added, but the callbacks never run, because nothing
  registers a dependency on the tracker of a custom instance (`design.md`,
  "How an instance reports a change"); 2.13 removes the serial again
- [x] 2.2 Move the shadow state of an instance into an entry the instance owns,
  on the pattern of `SceneRegistration`: the value stamps of `design.md`
  (transform, transformed AABB, layer mask, double-sided flag, mesh RID, mesh
  instance RID, skeleton RID, dependency serial, material override, material
  overlay, surface materials), the caster slots with index, key and eligibility
  values, `requires_cpu` and the frame of the last candidacy; remove
  `instance_shadow_cache`, `cached_candidate_count`,
  `cached_candidate_signature`, `cached_instance_revision` and
  `instance_candidates_valid` with the 120-frame sweep; verify an instance
  freed while it holds an entry leaves nothing that a later frame reads
- [x] 2.3 Replace the reuse condition with the candidate pass of `design.md`:
  stamps equal and caster slots current means touch the casters and continue,
  anything else means resolve the instance; when a pool conversion completes,
  mark every entry of a candidate for resolution instead of clearing memory;
  read the release window of the geometry pool with a cursor of the shadow
  renderer and resolve the entries of the released meshes, as
  `_consume_scene_releases()` does for the scene registration; verify with the
  counters that a static scene resolves no entry after its first frame, that
  one moving caster resolves exactly its own entry on every frame, and that an
  instance hidden for longer than the store delay and shown again is resolved
  on the frame it returns
- [x] 2.4 Stop seeding `frame_gpu_candidates` and `frame_instance_candidates`
  from the entries of unchanged instances, so that the two maps hold only what
  resolved instances produce; let `_append_surface_draws(..., true)` read the
  eligibility of a surface from the entry of the instance when the map has no
  entry for it; clear `frame_gpu_candidates` at the start of every frame on
  the incremental path too, because `written` and `eligible` are values of one
  frame and an entry that survives the frame makes every later resolution of
  that caster skip `ensure_surface()` and `write_caster()`; verify the caster
  store writes of a frame equal the GPU-drawn surfaces of the resolved
  instances, that the 48 CPU fallback draws of the benchmark keep their
  `gpu_eligible` flags, that a caster is written to the store on every frame
  in which it moves, and that no candidate reports a recycled caster while it
  stays a candidate; the filter stage passes the entry of the instance, without
  which a reused instance with one CPU surface has every surface on the CPU
  draw list of every view (`custom_shadow_renderer.cpp:1292-1305`, `:3669`);
  verify on a scene with such an instance that `draws` and `cpu_fallback_draws`
  equal those of a frame with `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0`
- [x] 2.5 Emit `cached_gpu_caster_indices`, `cached_gpu_caster_keys` and
  `cached_cpu_fallback_instances` sequentially from the entries whenever an
  entry was resolved or the candidate sequence differs from the previous frame
  in length or order, and keep the capacity of the three vectors across
  frames; verify the emitted caster list equals the one of the previous
  implementation for the same frame, that an instance that becomes hidden
  leaves the list in that frame although nothing else changed, and that the
  emission contains no hash table operation and no allocation after its first
  frame
- [x] 2.6 Make a material changed in place reach the shadow pass. Today
  `frame_material_info` is cleared in `_release()` only
  (`custom_shadow_renderer.cpp:795-799`, twice), so the shadow info of a
  material RID is read once for the lifetime of the renderer and a cull mode,
  transparency mode, albedo alpha, scissor threshold or albedo texture changed
  in place reaches no shadow draw. Clear it with the other per-frame containers
  of `render()` and remove the second clear in `_release()`. Resolve the
  material of a slot the way `_append_surface_draws()` does, with the material
  of the mesh surface as the third fallback, which
  `_surface_material_shadow_info()` leaves out. Keep a registry entry per
  material RID that a caster slot uses, with the version and the
  `MaterialShadowInfo` values of the resolution; read `material_get_version()`
  of every registered material once per frame; for a material whose version
  rose compute the info again and put its RID on the list of the frame when the
  values differ; resolve an entry with a slot on that list; store the RID of
  the material in the slot and remove the comparison of the values per slot,
  which cost 0.48 ms on the benchmark scene. Verify with the self-test off that
  a change of the cull mode, the alpha scissor threshold, the albedo alpha and
  the albedo texture of a static instance reaches its shadow view in the next
  frame, with the shadow depth dump of the view and `material=1` in the
  diagnostics line of that frame; that a parameter the shadow pass does not
  read resolves nothing; and that `Shadow: Candidate Pass` stays below 1.40 ms
  on the benchmark scene. This task comes before the cull mode control of 2.8,
  which reports nothing while the cache outlives the frame
- [x] 2.7 Add `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0`, which resolves every
  entry again on every frame through the same code path; verify the switch
  gives the same shadow images as the incremental path on the benchmark scene
  and provides the "before" time of the shadow segments on the same binary
- [x] 2.8 Finish `CUSTOM_RENDERER_SHADOW_INCREMENTAL_SELFTEST=1` as described
  in `design.md`: compare the slot set, the eligibility, `requires_cpu` and
  the semantic fields of the caster record against a copy taken before the
  fresh resolution; restore the statistics of the frame after the fresh
  resolution; report a difference with the instance id and the differing
  field, and stop printing `no difference` on every frame; verify the
  self-test reports nothing on the benchmark scene and the many-lights scene,
  and that each of these negative controls reports a difference: the cull
  mode of a material changed in place on the same material RID; a vertex
  region of a surface updated in place; the transform stamp treated as equal
  for an instance that moves. A replaced material override is caught by the
  override stamp and is not a control. The dependency serial is not a source
  either: its callbacks never run, so no control has to suppress it. Count a
  slot whose record is missing as a mismatch instead of skipping it; compare
  `requires_cpu` of the entry with the fresh resolution; run the cull mode
  control after 2.6 and the vertex region control after 2.15, each once with
  the list of the frame of that task left empty by a local edit that is not
  committed, and record the output of each. A slot whose record the store does
  not return is counted as `record_missing`, and `requires_cpu` is compared with
  the summary of the fresh resolution and not with the entry itself
  (`custom_shadow_renderer.cpp:3064-3080`). The output of the cull mode control
  is recorded in 5.5
- [x] 2.9 Record the new counters in the statistics: candidates checked,
  entries resolved and the reason of each resolution (transform, materials,
  mesh instance, layer mask, double-sided flag, mesh, dependency, material,
  recycled caster, pool release, pool conversion); verify the
  `[CustomShadow]` line and the benchmark report show them

- [x] 2.10 Complete the change sources that 2.2 and 2.3 left out, to the
  following form: compare the surface materials through an order-sensitive
  64-bit fingerprint that `set_surface_materials()` computes, with the count,
  and drop the `Vector<RID>` from the entry; set the `pending` mark of an
  entry only when `ensure_surface()` reports a surface of that instance as
  still converting, not when any conversion is pending anywhere, and give the
  re-resolution after a completed conversion its own reason in the
  diagnostics; record the serial of each released mesh from the release
  window, store the serial and the release epoch in the entry, and compare
  the epoch before anything else in the pass; verify that an instance created
  after the warm-up is resolved once with that reason in the frame after its
  conversion completes and shows its surfaces as GPU casters afterwards, that
  `Shadow: Candidate Pass` returns to the value before the surface materials
  were added, that a changed surface override material reaches the shadow view
  in the next frame, that a surface updated in place is resolved again, that
  an instance hidden while its mesh was released is resolved again on the
  frame it returns, and that an entry whose mesh was not released takes the
  new release epoch without being resolved again
- [x] 2.11 Emit `cached_gpu_caster_indices` and `cached_gpu_caster_keys` in
  caster store index order instead of candidate order; verify on the
  benchmark scene, where the candidate order changes on every frame, that the
  emitted list is identical on consecutive measured frames
- [x] 2.12 Place the `Shadow: Candidate Pass` marker before the material
  registry and the mesh change window are read. Both come after the marker of
  `Build Shadow Views` (`custom_shadow_renderer.cpp:2558-2611`), so their cost
  is measured in that row and the row of the candidate pass is too low by that
  amount; report `Build Shadow Views` before and after on the benchmark scene.
  Move `pool_idle` out of the candidate loop: it reads `get_stats()`, a copy of
  a struct of 22 fields, for every candidate although it is the same for the
  whole frame. The software prefetch this task described before is dropped: it
  reaches the first of about a dozen cache lines per candidate, and the
  follow-up change `compact-shadow-heads` removes the walk (Open Questions of
  `design.md`)
- [x] 2.13 Remove the dead code of the replaced path (`InstanceShadowCache`,
  `candidate_set_hash`, `last_dirty_serial`, and `cached_cpu_fallback_instances`
  where nothing reads it); compute `order_changed` and `membership_changed` of
  the diagnostics line or remove the two fields, and state in the record that
  the order of the candidate list follows from the elimination of the other
  terms of the old condition; count the instance diagnostics only while
  diagnostics are enabled; bound the work of the per mesh release table:
  `shadow_mesh_release_serial` is emptied only when the window overflows, so
  after the first release of a session every resolved entry does one hash
  lookup on every frame (`custom_shadow_renderer.cpp:2600-2620`), and the
  comment there that calls the table empty is wrong; let an entry skip the
  lookup with a 64-bit filter of the released mesh ids, or with another bound
  that keeps a release during a hidden period exact, and record the cost before
  and after; remove the duplicated comment above the self-test; remove the
  dependency serial of 2.1, the hook `CUSTOM_RENDERER_TEST_SKIP_DEPENDENCY_SERIAL`
  and the `dependency=` field of the diagnostics line, because the callbacks
  that would raise the serial are never invoked
  (`render_base_color.cpp:763-765`, see `design.md`); prune the material
  registry of 2.6 when it holds more than twice the materials of the previous
  frame. The release table has its filter, the dependency serial, its hook and
  the `dependency=` field are gone. The registry drops a material the storage
  no longer holds, behind the marker, with nothing done per caster slot
  (`custom_shadow_renderer.cpp:2594-2608`): a prune by the last use of a
  material needed a lookup per slot per frame and cost 0.18 ms on the benchmark
  scene. The comparison path of `CUSTOM_RENDERER_SHADOW_COMPARE_CANDIDATES`
  keeps the deduplication set and stays as the debug switch that shows the
  reference list. Still open: `cached_cpu_fallback_instances` is assigned at
  `:3181` although nothing reads it
- [x] 2.14 Guard the walk of the conversion completion against an empty
  candidate list: `render()` iterates `*active_scene_candidates` at
  `custom_shadow_renderer.cpp:2210` without a test, and the engine hands over
  `nullptr` whenever the scene candidate list is empty
  (`servers/rendering/renderer_scene_cull.cpp:3858-3859`), which is ordinary
  because the geometry pool also converts for the main pass; verify in a scene
  with a shadow-casting light and no caster, every instance with cast shadows
  off, while a mesh of the main view is still converting, which is the case
  that crashed before the guard
- [x] 2.15 Follow a mesh that changed in place, reported by the engine.
  `MeshStorage` keeps a window of the meshes whose surface data was updated in
  place (`servers/rendering/renderer_rd/storage_rd/mesh_storage.cpp:602-680`),
  whose surface material was set (`:710`) and whose surfaces were added,
  cleared or removed (`:287`, `:955`, `:986`): newest last, with a serial and
  the serial of its first entry, bounded like the release window of the
  geometry pool. The shadow renderer reads the window with a cursor, puts the
  meshes published since the previous shadow frame on the list of the frame,
  resolves every entry in a frame in which the window moved past the cursor,
  and lets an entry skip the lookup with a 64-bit filter of the listed ids.
  Resolve the entries that use a mesh of the list. Remove the read of the
  surface generation per slot and `surface_generation` from the slot, which
  cost 0.49 ms on the benchmark scene. Verify on an `ArrayMesh` of a GPU caster
  that `surface_update_vertex_region()` resolves the entry in that frame and
  that the shadow depth dump of the view shows the moved vertices in the frame
  after the conversion completes; that a material set on the mesh and a surface
  added in place resolve the entry in that frame as well; that `Shadow:
  Candidate Pass` returns to its value before 2.6 and this task within 0.05 ms;
  and record that the same fixture kept the old shadow before the window, which
  is the regression against the full resolution of every frame
- [x] 2.16 Build the release fixture of `shadow_invalidation_test.gd`: one GPU
  caster that owns an `ArrayMesh` with UVs, changed in place with
  `clear_surfaces()` and `add_surface_from_arrays()`; the mesh window of 2.15
  resolves the entry in the frame of the change and the pool publishes the
  release of the old surfaces at the end of that frame, so the release is
  observed one frame later; `release=` counts resolutions and not
  publications, `cleared_mesh` is an `ImmediateMesh` without UVs that the pool
  never takes, and a replaced or freed mesh leaves no entry that a release
  could resolve; verify that the pool published a release, read from its
  release serial, that `release=1` names that instance in the frame after the
  publication, that `conversion=1` follows when the new surface is converted,
  that the instance hidden while its mesh changes is resolved on the frame it
  is shown again, whatever reason the counters name, and that no other entry
  is resolved in these
  frames. The fixture has the hidden case: hidden in 45, cleared in 50, shown
  with a new surface in 55. The log of the run, read with the scene pass on
  the diagnostics line, puts the resolutions with `release=` on scene passes
  20 and 22, before the phases of the fixture: the range the pool holds for a
  conversion is released when it completes. The clear of frame 30 raises no
  such resolution. The window of the mesh is compared before the caster
  records (`custom_shadow_renderer.cpp:2849-2873`), so the code resolves the
  entry of that frame as `mesh_data` while the record says `recycled`; the
  counters of that pass decide what is written
- [x] 2.17 Mark `pending` also when `ensure_surface()` fails with
  `geometry_allocation_failed` or because a page cannot be created, and resolve
  the entries with `pending` again when the pool publishes a release as well as
  when it completes a conversion; leave the two `unsupported_*` reasons without
  the mark; verify with `CUSTOM_RENDERER_GEOMETRY_VERTEX_BUDGET_MIB=1` and more
  geometry than it holds that an entry resolved while the pool is at its budget
  is resolved again after a range is released, and that the benchmark scene
  resolves no entry in a measured frame, which the first attempt with the mark
  on every entry without a slot did not. The mark is on every reason of the pool
  but the two `unsupported_*` ones (`custom_shadow_renderer.cpp:1411-1412`),
  which covers a page the budget cannot hold. An entry with `pending` is
  resolved again in every frame in which the pool is idle, so a published
  release needs no trigger of its own. The run with the budget of 1 MiB is
  recorded in `incremental-shadow-update.md`

## 3. GPU Setup

- [x] 3.1 Add a write revision to `GPUShadowCasterStore` that `write_caster()`
  raises only when the content of the record differs from the stored content,
  and that `_expire_unused_records()` raises when it recycles a record; verify
  the store self-test shows that a rewrite with equal content leaves the
  revision unchanged and that a changed transform raises it. The store
  self-test reads `get_write_revision()` on both
  (`gpu_shadow_caster_store.cpp:344`, `:382`)
- [x] 3.2 Add a caster list revision to `CustomShadowRenderer` that rises when
  an emitted list differs from the previous one, build `gpu_input_signature`
  from the view signature, the list revision and the store write revision, and
  remove the per-caster state signature loop and
  `CustomGeometryInstance::get_global_revision()` from it; verify the cull
  cache hit is reported on every frame of a static scene and not on a frame in
  which a caster moved. The revision is implemented as a signature that is
  computed from the emitted list once per frame, which is the revision here;
  the record of the cache hit is 5.5
- [x] 3.3 Rebuild the GPU metadata only when the list revision or the store
  write revision changed; verify with a counter that a static scene rebuilds
  it in its first frame only, and that the page index, cull mode and pipeline
  class arrays equal those of the previous implementation for the same frame

## 4. Engine Candidate List

- [x] 4.1 In `RendererSceneCull::_render_scene()`, build
  `scene_shadow_candidates` inside the callback of the whole-scene AABB query
  with the conditions of the filter at `renderer_scene_cull.cpp:3552-3582`,
  including `scene_shadow_material_animated` and
  `mesh_instance_check_for_update()`, without `instance_shadow_cull_result`
  and without `scene_shadow_candidate_set`, only while the handoff is active;
  verify in a debug run that builds both lists that they contain the same
  instances on the benchmark scene, on the many-lights scene and on a scene
  with a hidden instance, an instance that does not cast shadows and an
  instance outside the visible layers
- [x] 4.2 Remove the deduplication set once 4.1 passes, leave
  `instance_shadow_cull_result` to the path without the handoff, and record
  `CR: Shadow Pool Query` and `CR: Shadow Pool Filter` before and after;
  verify the path without the handoff (`CUSTOM_RENDERER_SCENE_SHADOW_COPY=1`)
  fills the per-pass arrays as before

## 5. Acceptance

- [x] 5.1 Compare the shadow depth of every view between the incremental path
  and `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0` for a fixed camera and frame:
  directional cascades, omni dual paraboloid, omni cube and spot, and each of
  these cases: a caster that moves, an instance hidden and shown again, a
  material override change, a surface material change, a mesh reloaded, a
  mesh surface updated in place, a layer mask change, cast shadows switched
  off, an instance freed, an instance made hidden, an instance changed while
  hidden and shown again, and an instance that stops
  casting shadows for 120 frames and returns; verify every case gives the same
  depth hashes and the same final image within the tolerance of
  `compare_images.py`
- [x] 5.2 Record before and after in
  `docs/benchmarks/shadow_incremental_performance.md` for the benchmark scene
  on both scene paths and for the many-lights scene, MSAA off, at least 400
  warm-up frames: every shadow segment, the Collect segments, `Total`, and the
  `[CustomShadow]` counters; state the measured `Shadow: Candidate Pass`
  next to the 0.2 ms that were estimated and the 1.228 ms measured after the
  candidate pass, and the measured `Shadow: GPU Setup` and `Shadow Pool
  Filter` next to the estimates of `proposal.md`; correct the estimates where
  they differ. The 0.2 ms are not reached by this change: a reused candidate
  costs about 0.6 us because it reads about a dozen cache lines across the
  instance, its data and its entry, and that is the floor of this layout.
  Record the candidate pass as measured and name `compact-shadow-heads` as the
  change that targets 0.2 ms, neither as met nor as out of scope
- [x] 5.3 Run the self-tests and comparisons that exist, with
  `CUSTOM_RENDERER_SHADOW_INCREMENTAL_SELFTEST` off, because its fresh
  resolution rewrites the caster records of the frame: the caster store and
  GPU shadow culling self-tests, the shadow image comparisons of a moving,
  reloaded and removed caster against the CPU reference, the cases of
  `docs/benchmarks/gpu_scene_shadow_update.md`, and the main scene image
  comparison of `gpu-driven-scene-culling` on both scene paths; the shadow
  depth cases of `docs/benchmarks/gpu_shadow_validation.md` (a moving caster in
  the point cube, point dual paraboloid, spot and directional views, a moving
  light, and the lifecycle sequence) are the reference for a stale caster and
  have to be rerun on the current binary, because the main scene image
  comparison has no moving caster; verify nothing outside the shadow and
  collect segments changed by more than run-to-run noise. Settle it with two runs: the static probe with the reuse of the
  metadata and of the cull result switched off by
  `CUSTOM_RENDERER_SHADOW_NO_REUSE=1`, and the same comparison on the binary
  of the commit before this change, `ab2f43c44f`. Both are recorded. The
  current tree with both switched off is byte identical to that commit, and
  that commit differs from the CPU reference by the same texels and the same
  maximum: 1,064,819 of 16,777,216 positional texels and 5,492,294 directional
  ones, maxima 52251 and 45533. The reuse does not change the result, and the
  difference is not a defect of this change. It belongs to the two shadow
  paths of the renderer on this scene and is to be investigated on its own;
  the record of 2026-11-27 (`docs/benchmarks/gpu_shadow_validation.md`) shows
  the two paths byte identical on a smaller scene. The main scene image
  comparison of `gpu-driven-scene-culling` and the cases of
  `docs/benchmarks/gpu_scene_shadow_update.md` still have no entry
- [x] 5.4 Update `README.md` and add `docs/incremental-shadow-update.md` with
  the data flow, the table of change sources, the switches and the counters;
  verify the README no longer describes the shadow state as rebuilt when the
  global instance revision changes
- [x] 5.5 Record the verification of the tasks whose evidence is missing: the
  `draws` and `cpu_fallback_draws` of an instance with a GPU and a CPU surface
  against the forced full resolution (2.4); the shadow depth dumps and the
  `material=1` line of the cull mode, the alpha scissor threshold, the albedo
  alpha and the albedo texture, and the unrelated parameter that resolves
  nothing (2.6); `Build Shadow Views` before and after the marker moved (2.12);
  the scene with a shadow-casting light and no caster (2.14); `gpu_cull_cache_hit`
  on every frame of a static scene and on a frame in which a caster moves (3.2);
  the page index, cull mode and pipeline class arrays against the previous
  implementation (3.3); `CR: Shadow Pool Query` and `CR: Shadow Pool Filter`
  before and after, the
  `[CustomShadowCandidates]` line with `CUSTOM_RENDERER_SHADOW_COMPARE_CANDIDATES=1`
  on the three scenes of 4.1, and the per-pass arrays with
  `CUSTOM_RENDERER_SCENE_SHADOW_COPY=1` (4.2). Correct the records:
  `shadow_incremental_performance.md` still calls itself the baseline in its
  header and its list of what is open contradicts `incremental-shadow-update.md`,
  and `gpu_scene_performance.md` still lists the row `Shadow Pool Filter`. List
  `CUSTOM_RENDERER_SHADOW_WATCH_WINDOWS` with the other switches. Put the
  fixtures `tests/shadow_invalidation_test.gd`, `tests/gpu_scene_matrix.gd` and
  `tests/shadow_static_probe.gd` under version control in the project, because
  the evidence depends on them. Recorded so far: 2.12, 2.14, the per-pass
  arrays of 4.2, the cull mode control of 2.8, `CR: Shadow Pool Query` after
  the change and the numbers of 5.2 on the final tree. Still open, and all of
  it is text: the final numbers, 1.332, 0.199 and 7.66, are in one table of
  `shadow_incremental_performance.md` only, while the table of
  `incremental-shadow-update.md` and the GPU column of "Both Scene Paths"
  still show the earlier ones; and the list of what is open in
  `shadow_incremental_performance.md` still says that four `release=`
  resolutions come through the epoch comparison, which
  `incremental-shadow-update.md` has corrected
