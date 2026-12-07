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
  `gpu-driven-scene-culling` and its hidden, moved and freed cases still pass
- [ ] 2.2 Move the shadow state of an instance into an entry the instance owns,
  on the pattern of `SceneRegistration`: the value stamps of `design.md`
  (transform, transformed AABB, layer mask, double-sided flag, mesh RID, mesh
  instance RID, skeleton RID, dependency serial, material override, material
  overlay, surface materials), the caster slots with index, key and eligibility
  values, `requires_cpu` and the frame of the last candidacy; remove
  `instance_shadow_cache`, `cached_candidate_count`,
  `cached_candidate_signature`, `cached_instance_revision` and
  `instance_candidates_valid` with the 120-frame sweep; verify an instance
  freed while it holds an entry leaves nothing that a later frame reads
- [ ] 2.3 Replace the reuse condition with the candidate pass of `design.md`:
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
- [ ] 2.4 Stop seeding `frame_gpu_candidates` and `frame_instance_candidates`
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
  stays a candidate
- [x] 2.5 Emit `cached_gpu_caster_indices`, `cached_gpu_caster_keys` and
  `cached_cpu_fallback_instances` sequentially from the entries whenever an
  entry was resolved or the candidate sequence differs from the previous frame
  in length or order, and keep the capacity of the three vectors across
  frames; verify the emitted caster list equals the one of the previous
  implementation for the same frame, that an instance that becomes hidden
  leaves the list in that frame although nothing else changed, and that the
  emission contains no hash table operation and no allocation after its first
  frame
- [ ] 2.6 Compute the shadow info once per material per frame for every
  material a stored entry refers to, and resolve the entries again whose
  stored `MaterialShadowInfo` values differ; verify that a change of the alpha
  scissor threshold, the albedo alpha, the albedo texture and the cull mode of
  a static instance reaches its shadow view in the next frame, with the shadow
  depth dump of the view
- [x] 2.7 Add `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0`, which resolves every
  entry again on every frame through the same code path; verify the switch
  gives the same shadow images as the incremental path on the benchmark scene
  and provides the "before" time of the shadow segments on the same binary
- [ ] 2.8 Finish `CUSTOM_RENDERER_SHADOW_INCREMENTAL_SELFTEST=1` as described
  in `design.md`: compare the slot set, the eligibility, `requires_cpu` and
  the semantic fields of the caster record against a copy taken before the
  fresh resolution; restore the statistics of the frame after the fresh
  resolution; report a difference with the instance id and the differing
  field, and stop printing `no difference` on every frame; verify the
  self-test reports nothing on the benchmark scene and the many-lights scene,
  and that each of these negative controls reports a difference: the cull
  mode of a material changed in place, with the same material RID, with the
  dependency serial not raised; a vertex region of a surface updated in place
  with the dependency serial not raised; the transform stamp treated as equal
  for an instance that moves. A replaced material override is caught by the
  override stamp and is not a control of the dependency serial. If the engine
  reports no dependency change for the vertex region update, record that,
  because no other source covers the change then
- [x] 2.9 Record the new counters in the statistics: candidates checked,
  entries resolved and the reason of each resolution (transform, materials,
  mesh instance, layer mask, double-sided flag, mesh, dependency, material,
  recycled caster, pool release, pool conversion); verify the
  `[CustomShadow]` line and the benchmark report show them

- [ ] 2.10 Complete the change sources that 2.2 and 2.3 left out, to the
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
- [ ] 2.11 Emit `cached_gpu_caster_indices` and `cached_gpu_caster_keys` in
  caster store index order instead of candidate order; verify on the
  benchmark scene, where the candidate order changes on every frame, that the
  emitted list is identical on consecutive measured frames
- [ ] 2.12 Try a software prefetch in the candidate pass: prefetch the first
  cache lines of the instance about eight candidates ahead, and its data and
  its slot arrays about four candidates ahead; measure `Shadow: Candidate
  Pass` with distances 4, 8 and 16; keep the prefetch only if it shortens the
  segment by at least a quarter, and record the numbers either way
- [ ] 2.13 Remove the dead code of the replaced path (`InstanceShadowCache`,
  `candidate_set_hash`, `last_dirty_serial`, and `cached_cpu_fallback_instances`
  where nothing reads it); compute `order_changed` and `membership_changed` of
  the diagnostics line or remove the two fields, and state in the record that
  the order of the candidate list follows from the elimination of the other
  terms of the old condition; count the instance diagnostics only while
  diagnostics are enabled

## 3. GPU Setup

- [ ] 3.1 Add a write revision to `GPUShadowCasterStore` that `write_caster()`
  raises only when the content of the record differs from the stored content,
  and that `_expire_unused_records()` raises when it recycles a record; verify
  the store self-test shows that a rewrite with equal content leaves the
  revision unchanged and that a changed transform raises it
- [ ] 3.2 Add a caster list revision to `CustomShadowRenderer` that rises when
  an emitted list differs from the previous one, build `gpu_input_signature`
  from the view signature, the list revision and the store write revision, and
  remove the per-caster state signature loop and
  `CustomGeometryInstance::get_global_revision()` from it; verify the cull
  cache hit is reported on every frame of a static scene and not on a frame in
  which a caster moved
- [ ] 3.3 Rebuild the GPU metadata only when the list revision or the store
  write revision changed; verify with a counter that a static scene rebuilds
  it in its first frame only, and that the page index, cull mode and pipeline
  class arrays equal those of the previous implementation for the same frame

## 4. Engine Candidate List

- [ ] 4.1 In `RendererSceneCull::_render_scene()`, build
  `scene_shadow_candidates` inside the callback of the whole-scene AABB query
  with the conditions of the filter at `renderer_scene_cull.cpp:3552-3582`,
  including `scene_shadow_material_animated` and
  `mesh_instance_check_for_update()`, without `instance_shadow_cull_result`
  and without `scene_shadow_candidate_set`, only while the handoff is active;
  verify in a debug run that builds both lists that they contain the same
  instances on the benchmark scene, on the many-lights scene and on a scene
  with a hidden instance, an instance that does not cast shadows and an
  instance outside the visible layers
- [ ] 4.2 Remove the deduplication set once 4.1 passes, leave
  `instance_shadow_cull_result` to the path without the handoff, and record
  `CR: Shadow Pool Query` and `CR: Shadow Pool Filter` before and after;
  verify the path without the handoff (`CUSTOM_RENDERER_SCENE_SHADOW_COPY=1`)
  fills the per-pass arrays as before

## 5. Acceptance

- [ ] 5.1 Compare the shadow depth of every view between the incremental path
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
- [ ] 5.2 Record before and after in
  `docs/benchmarks/shadow_incremental_performance.md` for the benchmark scene
  on both scene paths and for the many-lights scene, MSAA off, at least 400
  warm-up frames: every shadow segment, the Collect segments, `Total`, and the
  `[CustomShadow]` counters; state the measured `Shadow: Candidate Pass`
  next to the 0.2 ms that were estimated and the 1.228 ms measured after the
  candidate pass, and the measured `Shadow: GPU Setup` and `Shadow Pool
  Filter` next to the estimates of `proposal.md`; correct the estimates where
  they differ
- [ ] 5.3 Run the self-tests and comparisons that exist, with
  `CUSTOM_RENDERER_SHADOW_INCREMENTAL_SELFTEST` off, because its fresh
  resolution rewrites the caster records of the frame: the caster store and
  GPU shadow culling self-tests, the shadow image comparisons of a moving,
  reloaded and removed caster against the CPU reference, the cases of
  `docs/benchmarks/gpu_scene_shadow_update.md`, and the main scene image
  comparison of `gpu-driven-scene-culling` on both scene paths; verify nothing
  outside the shadow and collect segments changed by more than run-to-run
  noise
- [ ] 5.4 Update `README.md` and add `docs/incremental-shadow-update.md` with
  the data flow, the table of change sources, the switches and the counters;
  verify the README no longer describes the shadow state as rebuilt when the
  global instance revision changes
