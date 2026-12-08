## Context

See `proposal.md` for the measured segments and the diagnostics line.

### What a shadow frame does today

The path below is the one the benchmark uses: the scene candidate handoff is
active and the GPU shadow path is selected.

1. `RendererSceneCull::_render_scene()` builds the scene shadow candidates
   (`servers/rendering/renderer_scene_cull.cpp:3530-3583`). A whole-scene AABB
   query fills `instance_shadow_cull_result`, a second loop filters that array,
   and each accepted instance is inserted into `scene_shadow_candidate_set`
   before it is pushed into `scene_shadow_candidates`. The list is handed to
   the module through `RendererSceneRenderShadowHandoff`.
2. `CustomShadowRenderer::render()` (`custom_shadow_renderer.cpp:2036`) runs
   three stages.
   - **Build Shadow Views** (`:2182`). `_build_view()` runs once per shadow pass
     (`:2183-2209`), then the target budget (`:2211-2328`) and the view
     signature (`:2335-2387`). Measured: 0.080 ms.
   - **Shadow: Candidate Pass** (`:2390`). The block computes a signature over
     all candidates (`:2400-2410`) and tests the reuse condition (`:2411-2416`).
     If the condition holds, every cached caster is checked and touched
     (`:2452-2477`) and the block writes `instances=reused` (`:2477`). If it
     does not hold, the rebuild branch (`:2478-2738`) visits every candidate: a
     hash lookup in `instance_shadow_cache`, and for a cached caster one hash
     insert into `frame_gpu_candidates` (`seed_frame_candidates`,
     `:2421-2431`), `touch_caster()` and two vector pushes (`:2506-2520`). A
     dirty instance also goes through the signature at `:2528-2609`. The branch
     ends with `hits=<n> misses=<n>` (`:2734`). Measured: 3.274 ms, with
     `hits=2222 misses=0`.
   - **Filter Shadow Draws** (`:2745`). For every view, every instance in
     `frame_cpu_fallback_instances` is resolved again by
     `_append_surface_draws(..., true)` (`:2752-2763`); the diagnostics report
     17 µs for the first view and 47 µs for the other 23 together.
   - **Shadow: GPU Setup** (`:2808`). The caster store is committed
     (`:2809-2815`), then a signature over every caster record with about 25
     hash mixes per caster (`:2853-2915`), the global revision in
     `gpu_input_signature` (`:2917-2921`), the metadata (`:2927-3004`) and the
     cull dispatch or the cached result (`:3086-3115`). Measured: 1.013 ms.
   - **Record Shadow Views** (`:3460`). Every view selects its CPU draws and
     builds its indirect draws (`:3468-3543`). When the GPU path is not
     selected for a view, the stage resolves every scene candidate again for
     that view (`:3544-3559`). Measured: 0.645 ms.

### How an instance reports a change

- `_mark_dirty()` raises `dirty_serial` and the global revision
  (`custom_geometry_instance.cpp:60-64`). It is called by `set_transform()`,
  `set_pivot_data()`, `set_lod_bias()`, `set_use_lightmap()`,
  `set_lightmap_capture()` and `set_softshadow_projector_pairing()`, by
  `geometry_instance_create()` and by the two dependency callbacks
  (`render_base_color.cpp:69-80`, `:766`). The engine reaches these setters
  through `RendererSceneCull::_update_dirty_instance()`, which runs for queued
  instances only.
- The two dependency callbacks are never called. `geometry_instance_create()`
  assigns them to the tracker of the geometry instance
  (`render_base_color.cpp:763-765`), and a tracker is notified only of a
  dependency that was registered on it (`servers/rendering/storage/utilities.h:89-92`).
  The engine registers the mesh and the materials on the tracker of the scene
  cull instance (`renderer_scene_cull.cpp:4314-4494`), and the forward
  renderers on the tracker of their own geometry instances
  (`render_forward_clustered.cpp:4501-4648`). Nothing registers on the tracker
  of a custom instance, so a serial raised in these callbacks never rises.
- The setters raise the serial whether or not the value changed. A serial
  therefore cannot tell a change from a repeated value.
- `set_skeleton()`, `set_material_override()`, `set_material_overlay()` and
  `set_surface_materials()` only set the scene change mask, which the
  main-camera registration consumes with `take_scene_change_mask()`.
- The engine reaches `layer_mask`, `mesh_instance` and the double-sided flag
  through setters as well: `set_layer_mask()` (`renderer_scene_cull.cpp:780`,
  `:993`), `set_mesh_instance()` (`:611`) and
  `set_cast_double_sided_shadows()` (`:788`, `:1392`). Every value the shadow
  pass compares is written through a virtual setter of the geometry instance
  or reported by a storage.
- The shadow path clears `dirty` itself (`custom_shadow_renderer.cpp:2651`,
  `:2700`). No other reader of `is_dirty()` exists in the module.
- The destructor raises the global revision
  (`custom_geometry_instance.cpp:56`).

### The caster store

`GPUShadowCasterStore` keeps records across frames and gives a stable index to
each caster key. `begin_frame()` recycles records that were not touched for
`frame_delay` frames (`gpu_shadow_caster_store.cpp:116-130`),
`write_caster()` writes a record and marks it used (`:132-168`), `commit()`
uploads the ranges whose content changed (`:180-231`).

### What the first task groups established

- Before the candidate pass, the rebuild branch ran on every measured frame of
  the benchmark. Its diagnostics string proved it, and no other block of the
  candidate pass did work per candidate.
- The reuse condition failed on the ordered signature of the candidate list.
  In the measured frames the global revision does not rise, no instance is
  marked dirty and no transform is written, the candidate count is the same
  and every caster record is current, so the ordered signature is the only
  term of the condition that can differ. The engine delivers the same
  instances in a different order on every frame.
- `instances=53328` in the diagnostics line is `stats.candidate_instances +=
  view.handoff.candidate_count` (`custom_shadow_renderer.cpp:2206`), summed
  over 24 views. It is a counter, not a loop.
- The scene has 2,222 candidates and 2,803 GPU casters for 24 omni cube views
  of 4 lights, and 48 CPU fallback draws.
- With the candidate pass, `Shadow: Candidate Pass` fell from 3.476 ms to
  1.228 ms and no entry is resolved again in a measured frame. The slot work
  of the pass, the record check, the touch and the pushes, costs 0.024 ms.
  The rest is the stamp comparison: about 0.54 us per instance, which is four
  to five dependent cache misses on the instance, its data, its slots and the
  store.
- `cached_gpu_caster_indices` was emitted in candidate order. Because that
  order changes on every frame, a revision of such a list would rise on every
  frame, and the GPU setup could never be reused.
- Reading the generation of a surface and the shadow info of a material for
  every slot of every candidate costs 0.97 ms on the benchmark scene, two
  dependent cache misses per slot. The pass has to work from what the entry
  owns and from what a storage reports.

### Constraints

- `FRAMES_IN_FLIGHT` is 2. The caster store already keeps one buffer copy per
  frame slot.
- `MeshStorage` notifies no dependency of a custom instance when the material of
  a surface is set on the mesh (`mesh_storage.cpp:710-716`). The mesh change
  window reports that mesh instead, and the shadow path needs no stamp for it.
- The path without the handoff (`CUSTOM_RENDERER_SCENE_SHADOW_COPY=1`, other
  renderers) resolves the instances of each pass per view. It stays as it is.
- The benchmark harness requires twelve CPU stage names
  (`benchmarks/run_direct_path_benchmark.mjs`). They stay.
- Adding a translation unit needs a full regeneration of the build graph
  (`godot-rider-debugging.md`). The change therefore adds none.

## Goals / Non-Goals

**Goals:**

- Make the CPU cost of a shadow frame proportional to the instances that
  changed, not to the number of candidates and casters.
- Remove the hash inserts of the candidate pass and the signature loop of the
  GPU setup that run over every caster on every frame.
- Reuse the GPU metadata and the cull result while the caster list and the
  caster store are unchanged.
- Build the scene shadow candidate list in one pass.
- Keep the shadow images equal to a full rebuild, and prove it with a
  self-test that runs both on every frame.

**Non-Goals:**

- Deriving the draw list of a view from stored draws. The per-view filter costs
  0.067 ms in the benchmark.
- Splitting static and dynamic casters on the GPU, or caching the cull result
  while one caster moves. The frame is bound by the CPU, and the GPU time of
  the shadow views is 1.27 ms.
- The per-pass resolution of the path without the handoff.
- Filling the per-pass instance arrays of the directional passes, which the
  engine still does and the module does not read.
- The geometry pool scan in `end_frame()` and the per-frame CPU draw items of
  the main camera. They are the next targets after this change.

## Decisions

### Each instance owns its shadow state

The entry replaces `instance_shadow_cache`, `frame_instance_candidates`, the
per-instance seeding of `frame_gpu_candidates`, `cached_candidate_count`,
`cached_candidate_signature`, `cached_instance_revision` and
`instance_candidates_valid`. It follows the pattern of `SceneRegistration`:
the state is a struct owned by `CustomGeometryInstance`, so its lifetime is the
lifetime of the instance and the candidate pass reaches it without a lookup.
Where a type of the shadow renderer would create an include cycle, the struct
moves to a header both files include.

The entry holds:

- the stamps: the transform and the transformed AABB of the instance, its layer
  mask, double-sided flag, mesh RID, mesh instance RID, skeleton RID, the RID
  of the material override, the RID of the material overlay and the count and
  fingerprint of the surface materials;
- the caster slots: store index, caster key, the eligibility values of each
  surface, which is what `GPUCandidateCache` holds today, and the RID of the
  material the resolution used;
- `requires_cpu`;
- the frame in which the instance was last a candidate.

`frame_gpu_candidates` is cleared at the start of every frame and holds only
the casters that were resolved in that frame. Its `written` and `eligible`
values describe one frame. An entry that survives the frame makes every later
resolution of that caster skip `ensure_surface()` and `write_caster()`: a
moved caster keeps the transform of its first resolution in the store, and
its record expires after the store delay, because a resolved instance is not
touched. The self-test cannot see this, because its fresh resolution uses the
same map.

### The candidate pass compares values

The pass replaces the reuse condition. For every candidate it compares the
stamps with the values of the instance and checks `is_record_current()` for
each caster slot. If all of them hold, the pass touches the casters and
continues. Otherwise it resolves the instance with the existing
`_append_surface_draws()`, which stays the only place that reads mesh,
geometry pool and material data.

The stamps are values and not the dirty serial, because the setters raise the
serial also for a repeated value. An instance that the engine sets again to the
state it already has is not a change.

| Change | How the pass detects it |
| --- | --- |
| Transform or transformed AABB | the twelve floats of the transform and the six of the AABB equal the stamps |
| Layer mask, double-sided flag, mesh, mesh instance, skeleton | the field equals the stamp |
| Material override, material overlay | the RID equals the stamp |
| Surface materials | the count and an order-sensitive 64-bit fingerprint of the RIDs equal the stamps; `set_surface_materials()` computes the fingerprint, so the comparison reads no heap array |
| Mesh data updated in place, a surface material replaced on the mesh, a surface added, removed or cleared in place | `MeshStorage` keeps a window of the meshes changed in one of these ways, and the shadow renderer reads it with a cursor and resolves the entries that use a mesh of the window. The engine reports none of these to a custom instance: a region update only raises the generation of the surface (`servers/rendering/renderer_rd/storage_rd/mesh_storage.cpp:602-680`), and the notifications of the other cases end at trackers that are never registered for a custom instance |
| A material changed in place: a parameter, its shader, its next pass or its render priority | the material registry of the next decision, through `material_get_version()` |
| The store recycled a caster record | `is_record_current()` fails for the slot |
| A pooled range of one of its surfaces was released | the shadow renderer reads the release window of the geometry pool with its own cursor, as `_consume_scene_releases()` does for the scene registration, and records the serial of each released mesh; an entry stores the serial of its mesh and the release epoch at its resolution, and the pass compares the epoch first, so an instance that was not a candidate when the release happened is resolved again on the frame it returns; a window that moved past the cursor resolves every entry |
| A conversion completed in the geometry pool | the entries that hold `pending` are resolved again in that frame, and an entry that is still pending while the pool is idle is resolved in the next frame. An entry holds `pending` when `ensure_surface()` reported one of its surfaces as converting, as waiting for a job slot, or as failing because the pool had no free range or page budget, which are states of the pool and not of the surface. The two `unsupported_*` reasons are properties of the mesh data and are not retried |

The comparison of one instance is bounded: twelve floats, six floats, a
handful of fields and two integers. It reads no heap array. The surface
materials are compared through the fingerprint and not through a sum of the
RIDs, because a sum does not change when two surfaces of one instance swap
their materials.

An instance with a mesh instance has no caster slot, and the filter stage
resolves its draws for every view as before, so its deformation buffer stays
current without a resolution in the pass.

A surface whose geometry is still converting at the resolution is not eligible
and stays on the CPU path. The entry then holds `pending`, and when a
conversion completes in the pool the entries with `pending` set are resolved
again. Before this change the completion cleared the whole cache for that
purpose (`custom_shadow_renderer.cpp:2142-2147`). `shadow_geometry_ready` is
never reset at run time, so without this mark an instance that appears after
the warm-up would stay on the CPU path for good. The mark is set when
`ensure_surface()` reports a surface of that instance as converting or as
failing for a reason of the pool, and not when any conversion is pending
anywhere. Marking every entry without a slot is wrong: a first attempt did that
and resolved 2,221 entries of the benchmark in one frame, because an instance
whose surfaces the pool cannot convert has no slot for good. The re-resolution
has its own reason in the diagnostics, so the frame after a completion proves
it without a probe.

A resolution that finds a surface still converting leaves the entry without a
slot and with `resolved` set. Its stamps then equal the values of the instance,
so no comparison resolves it again. Two marks cover it: `pending`, which a
frame with an idle pool turns into a resolution, and `conversion_invalidated`,
which the completion of a conversion sets on every candidate that holds
`pending`. A first version set the second mark and never read it, and an
instance created after the warm-up stayed without a slot.

The geometry pool serves the main pass too, so a conversion can complete in a
frame whose candidate list is empty. The engine hands over no list in that
frame (`servers/rendering/renderer_scene_cull.cpp:3858-3859`), so the walk that
sets the mark has to test the pointer first.

### Material shadow info is checked once per material per frame

`frame_material_info` is cleared in `_release()` only
(`custom_shadow_renderer.cpp:795-799`, twice), although its name says frame. The
shadow info of a material RID is therefore read once for the lifetime of the
renderer. A cull mode, transparency mode, albedo alpha, scissor threshold or
albedo texture that changes in place reaches no shadow draw, on the CPU path as
little as on the GPU path. This predates the change. It surfaced because the
negative control with a cull mode changed in place reported nothing: the fresh
resolution of the self-test read the same cache. No other property of the
material is a better control for that reason.

The map is cleared with the other per-frame containers of `render()`, so it
holds the values of one frame and every consumer reads the current ones,
including the CPU fallback surfaces that the filter stage resolves on every
frame. A first attempt put that clear into `_release()` a second time instead,
so the cache kept its lifetime.

The GPU-drawn surfaces are covered by a registry and not by a comparison per
slot. `RendererRD::MaterialStorage` already keeps a version per material. It
rises on every parameter that is set to another value, on a shader change, on
the next pass and on the render priority (`material_storage.h:538`,
`material_storage.cpp:2318`, `:2561`, `:2573`, `:2617`, `:2740`, `:2752`). The
shadow renderer keeps one registry entry per material RID that a caster slot
uses, with the version and the `MaterialShadowInfo` values the resolution read.
Once per frame it reads the version of every registered material, which is one
lookup per material and none per surface. For a material whose version rose it
computes the shadow info again and, when the values differ from the registered
ones, puts the RID on the list of the frame. The candidate pass resolves an
entry when one of its slots uses a material of that list, and skips the test
with one branch while the list is empty, which it is in every frame in which no
material changed. A parameter that the shadow pass does not read resolves
nothing, because the values are compared and not the version.

The material of a slot is resolved the way `_append_surface_draws()` resolves
it: the override, then the surface material of the instance, then the material
of the mesh surface. A first version of the helper left out the third, which is
the common case, and compared the default values with themselves.

### The pass does not poll state that lives in the engine

A slot cannot hold the generation of its surface or the values of its material:
they belong to the engine and change without the instance knowing. Reading them
for every slot on every frame was measured. The material lookup added 0.48 ms
and the surface lookup 0.49 ms to `Shadow: Candidate Pass` on the benchmark
scene, which is about 0.17 us for each of the 2,803 slots: two dependent cache
misses per slot, the hash table of the storage and the object behind it. The
pass went from 1.321 ms to 2.290 ms and reads 2,803 surfaces to find that none
changed. It also broke the rule that an unchanged instance costs no engine
call.

So the direction is the other way round. The storage that owns a value reports
what changed, and the pass reads a value only for an entry that the report
names:

- `MeshStorage` publishes a window of the meshes changed in a way a cached
  conversion or a cached material has to notice: the four region updates
  (`mesh_storage.cpp:602-680`), `mesh_surface_set_material()` (`:710`) and the
  three structure changes `mesh_add_surface()` (`:287`), `mesh_clear()` (`:955`)
  and `mesh_surface_remove()` (`:986`). The window has the form of the release
  window of the geometry pool: newest last, with a serial.
- `MaterialStorage` needs no change, because its material version exists.

The shadow renderer reads a window with a cursor, as it reads the release
window of the pool. The entries published since the previous shadow frame go on
the list of the frame, a window that moved past the cursor resolves every entry
in that frame, and a 64-bit filter of the listed ids lets an entry skip the
lookup into the list. The slot of an entry stores the RID of its material and
nothing that can go stale. This is the only engine change of this change, and
it touches no `RenderingServer` API. A global counter is not enough for that
window: with a snapshot of a counter in every slot, one region update anywhere
resolves every entry, which costs a 9.7 ms frame on the benchmark scene, and a
mesh that is updated on every frame costs it on every frame.

### The filter stage reads the eligibility from the entry

`_append_surface_draws(..., true)` decides `draw.gpu_eligible` from
`frame_gpu_candidates` (`custom_shadow_renderer.cpp:1278-1290`). With no
seeding of that map for unchanged instances, it reads the eligibility values
from the entry of the instance. The per-view resolution of the 48 CPU fallback
draws stays as it is.

The filter stage has to pass the entry to the call. With the frame map cleared
on every frame, a reused instance has no entry in that map, so without the
entry every one of its surfaces is `gpu_eligible = false`
(`custom_shadow_renderer.cpp:1292-1305`) and goes on the CPU draw list of every
view (`:3669`) next to its GPU indirect draw. An instance whose surfaces are
all drawn by the GPU path is not in the fallback list and is not affected.

### The caster list is emitted every frame in store index order

`cached_gpu_caster_indices` and `cached_gpu_caster_keys` are emitted from the
entries on every frame, in the order of the caster store index. The order of
the candidates is not used, because the engine delivers them in a different
order on every frame: a list in candidate order differs on every frame, its
revision would rise on every frame, and the GPU setup could never be reused.
The pass touches every caster of every candidate, so after the pass the used
records of the store are exactly the casters of the frame, and the store can
hand them out in index order with one sequential scan.

The emission performs no hash table operation and no allocation after its
first frame, because the vectors keep its capacity. The list is summarised in a
signature that is computed once per frame from the emitted indices
(`custom_shadow_renderer.cpp:3265-3271`). It differs exactly when the list
differs, which in a static scene it does not.

`cached_cpu_fallback_instances` keeps the candidate order. It only feeds the
per-view filter, and the order of the shadow draws in a view has no effect.

### The caster store carries a write revision

`GPUShadowCasterStore` gets a `write_revision` that `write_caster()` raises when
the content of the record differs from the stored content, and that
`_expire_unused_records()` raises when it recycles a record. The shadow
renderer adds the signature of the emitted caster list. `gpu_input_signature`
is built from the view signature, the list signature and the store revision.
The per-caster signature loop and the global revision are removed from it; the
walk over the records that remains rebuilds the metadata only when the
signature changed, and the diagnostics count those frames in `rebuilds`.

Without the content comparison, an instance that is resolved again with the
same result would raise the store revision, rebuild the metadata and dispatch
the cull on every frame.

### The engine builds the candidate list in one pass

The AABB query visits each instance once, so the callback can apply the
conditions of the filter and push into `scene_shadow_candidates` directly. The
paged array and the deduplication set are not needed for that. The equality of
the list with the previous method is verified before the old code is removed.
`instance_shadow_cull_result` stays for the path without the handoff, where
`light_culler` fills it per light (`renderer_scene_cull.cpp:2443-2447`).

### The path without the handoff is not changed

Its per-pass lists differ per view and are not candidates of the scene. It keeps
`_append_surface_draws()` per instance per view.

### A switch and a self-test guard the result

- `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0` resolves every entry again on every
  frame through the same code path. It gives the "before" number on the same
  binary and is the fallback.
- `CUSTOM_RENDERER_SHADOW_INCREMENTAL_SELFTEST=1` runs a full resolution of
  every candidate after the candidate pass. Before the resolution it copies
  the caster record of every slot of the entry, after the resolution it
  compares the slot set, the eligibility, `requires_cpu` and the semantic
  fields of the record: transform, bounds, layer mask, geometry page,
  geometry range, pipeline class, cull mode and flags. It does not compare
  `visibility_revision` and `transform_revision`, which change on every
  resolution. The store index alone is not a comparison, because it is stable
  for a caster key and does not change when the content of the record does.
  A difference is reported with the instance id and the differing field, and
  the statistics of the frame are restored after the resolution. Both are
  read only while diagnostics are enabled.

The fresh resolution of the self-test calls `ensure_surface()` and
`write_caster()` for every candidate. It rewrites the records of the frame it
checks and can queue a conversion, so it turns a stale entry into a current one
in the frame that would show it. Timings and image comparisons therefore run
with the self-test off. The main scene image comparison of
`docs/benchmarks/gpu_scene_validation.md` has no moving caster and cannot show
a stale caster; the reference for that is the shadow depth comparison of a
moving caster in `docs/benchmarks/gpu_shadow_validation.md`.

The self-test walks the candidate list, so it does not see the entry of an
instance that is not a candidate. Such an entry is checked by its stamps on
the frame the instance returns, and the acceptance covers that case.

### Segment markers are placed at the start of their segment

A row is measured from its marker to the next marker. The three `Collect:`
markers of `gpu-driven-scene-culling` were emitted one after another after the
instance loop, so their rows measured other intervals.

| Marker | Emitted before | Measured, GPU scene path |
| --- | --- | ---: |
| `Shadow: Candidate Pass` | the candidate block, `custom_shadow_renderer.cpp:2390` | 3.274 ms |
| `Shadow: GPU Setup` | the store commit, `:2808` | 1.013 ms |
| `Collect: Instance Loop` | the instance loop, `base_color_shading_strategy.cpp:3108` | 1.575 ms |
| `Collect: Material Refresh` | `_refresh_scene_materials()` | 0.052 ms |
| `Collect: Scene Commit` | `scene_store->commit()` | 0.143 ms |
| `Collect: Geometry Pool End` | `geometry_pool->end_frame()` | 0.647 ms |

The placement was verified by making one segment at a time about 1 ms slower
and checking that only its row grew.

The marker has to precede everything the candidate pass does. The material
registry and the mesh change window are read before the walk, and a first
version emitted `Shadow: Candidate Pass` after them, so their cost was
measured in `Build Shadow Views` and the row of the candidate pass was too
low by that amount.

## Data Flow

```
RendererSceneCull::_render_scene()
  AABB query callback  ->  scene_shadow_candidates        (one pass)
        |
        v
CustomShadowRenderer::render()
  MeshStorage change window, cursor  ->  list of the meshes changed
  material registry, once per frame  ->  list of the materials whose values differ
  for each candidate:                   entry = instance->shadow_entry
    stamps equal, mesh and materials not on the lists,
    casters current               ->  touch casters
    else                              ->  resolve: _append_surface_draws()
                                          caster slots, eligibility values,
                                          material RIDs, registry entries
  every frame: emit the caster list in store index order; the signature of
               the list differs only when the list differs
        |
        v
  for each view: resolve the CPU fallback instances (unchanged, 0.067 ms)
        |
        v
  store.write_revision, list signature, view signature
    unchanged -> reuse metadata and cull result
    changed   -> rebuild metadata, dispatch cull
        |
        v
  record shadow views
```

## Risks / Trade-offs

- **An instance that appears after the warm-up can stay on the CPU path.** Its
  geometry is still converting when it is first resolved. The entry mark for
  pending geometry and the re-resolution on conversion completion prevent
  this, and the self-test has to cover it.
- **A frame map that survives the frame.** The first incremental pass did not
  clear `frame_gpu_candidates`, and neither the self-test nor the comparison
  against the forced full resolution could see it, because both resolve
  through the same map. The reference for such an error is the shadow image
  of a moving caster against the CPU reference, taken with the self-test off.
- **A missed change source leaves a stale caster or eligibility.** The sources
  are listed in a table, the self-test compares against a full resolution on
  every frame, and the switch restores the full rebuild. The self-test has to
  prove that it detects a deliberately removed source.
- **The CPU reference path differs from the GPU paths.** The committed depth
  comparisons are byte identical between the incremental path and the forced
  full resolution, in all 72 files. The CPU reference
  (`CUSTOM_RENDERER_DISABLE_GPU_SHADOW_CULLING=1`) differs in 11 of the 12
  cases and in the dumps of the moving caster and of the static probe. That
  both GPU variants agree proves nothing about the reuse of the metadata and of
  the cull result, because the forced full resolution takes the same reuse: its
  records are written again with equal content, which leaves the write revision
  alone. The one dump that matches is the one of the moving light, where the
  view changes on every frame and nothing is reused. Two control runs settle
  the cause. With `CUSTOM_RENDERER_SHADOW_NO_REUSE=1`, which switches off
  both, the current tree produces the bytes of `ab2f43c44f`, the commit
  before this change, and that commit differs from the CPU reference by the
  same texels and the same maximum. The reuse does not change the result, and
  the difference is not a defect of this change. It belongs to the two shadow
  paths of the renderer on this scene and is to be investigated on its own;
  the record of 2026-11-27 (`docs/benchmarks/gpu_shadow_validation.md`) shows
  the two paths byte identical on a smaller scene.
- **Polling the engine per slot.** A first version read the generation of every
  surface and the shadow info of every material of every reused instance on
  every frame and cost 0.97 ms on the benchmark scene. The specification
  forbids an engine call for an unchanged instance for that reason.
- **The dependency callbacks of a custom instance never run.** The first design
  listed the dependency serial as the source for mesh and material changes. The
  serial is removed with the dead code, and the two lists above are the source.
- **Material changes now reach the shadow pass.** This is a behaviour change
  and an improvement, and it covers the CPU path too. A material that becomes
  alpha-scissor moves its caster to the CPU path in the next frame.
- **A conversion completes in a frame without candidates.** The geometry pool
  serves the main pass, so this is ordinary. The engine hands over no candidate
  list in such a frame, and the first incremental pass dereferenced it in the
  walk that marks the pending entries. Every walk over the scene candidates in
  `render()` has to test the pointer.
- **Mesh data updated in place is reported by nothing but the surface
  generation.** The first incremental pass compared no generation, so the shadow
  of such a surface kept the pooled range of the old data until something else
  resolved the instance. Before the change every caster called
  `ensure_surface()` on every frame, which saw the generation.
- **The frame map is cleared, the filter stage is not told.** The first fix of
  the surviving frame map cleared the map on every frame and left the filter
  stage reading it. A reused instance with one CPU surface then had every
  surface on the CPU draw list of every view.
- **Memory per instance.** An entry with stamps and caster slots is larger than
  the cache entry it replaces, and it exists for every candidate, also for one
  that is not a candidate any more, until the instance is freed.
- **Counter semantics change.** Counters that were raised inside
  `_append_surface_draws()` count resolutions, not draws per view.
- **A freed instance.** The entry dies with the instance. Nothing may keep a
  pointer to an entry after the candidate pass of the frame.
- **The engine change removes a deduplication set.** The AABB query visits each
  instance once, so the set had no effect. The equality of the lists is
  verified before the old code is removed.

## Migration Plan

- The incremental path is the default. `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0`
  restores the full rebuild on every frame through the same code.
- `docs/gpu_scene_performance.md` is corrected with the new Collect rows. The
  old rows measured other intervals than their names.
- One engine change: `MeshStorage` publishes a window of the meshes that
  changed in place. No translation unit is added, no `RenderingServer` API
  changes, and the shadow images of the earlier shadow changes have to pass
  unchanged.

## Open Questions

- The candidate pass stays at about 1.3 ms, 0.6 us per candidate, and that is
  the floor of this layout. A hit reads about a dozen cache lines that belong
  to three heap objects: the instance (`transform`, `transformed_aabb`,
  `layer_mask`, `mesh_instance`), its `data` object (mesh, skeleton, override,
  overlay, double-sided flag) and its entry (the stamps and three heap arrays
  for the slots). The store is not the cost: `is_record_current()` and
  `touch_caster()` read three compact arrays, and the slot work measures
  0.024 ms. A software prefetch reaches the first of these lines only, so the
  experiment of task 2.12 was dropped. A copy of the stamps in a contiguous
  array does not help either, because the comparison still reads the current
  values on the instances.

  The follow-up change `compact-shadow-heads` targets 0.2 ms in three steps
  and without an engine change:

  1. Each instance carries a head of at most 64 bytes: a 64-bit stamp that the
     setter overrides maintain (the transform and the AABB in
     `set_transform()`, the mesh, the mesh instance and the skeleton in
     `set_mesh_instance()` and `set_skeleton()`, the override, the overlay and
     the surface material fingerprint in the three material setters, the layer
     mask and the double-sided flag in `set_layer_mask()` and
     `set_cast_double_sided_shadows()`), the stamp of the last resolution, the
     caster store indices of up to four surfaces and `requires_cpu`. The engine
     calls all of these setters (`renderer_scene_cull.cpp:611`, `:775-788`).
  2. Reverse indices from mesh id and from material RID to the instances that
     hold an entry, so a mesh change, a pool release and a material change mark
     their entries directly and the candidate walk tests no list.
  3. A hit then reads one line of the instance and the three arrays of the
     store per slot. The misses of consecutive candidates are independent, so
     the processor overlaps them; the estimate is 0.05 to 0.15 ms.

  The entry stays owned by the instance, so the first decision holds. The
  self-test and the negative controls of this change are the guard against a
  setter that is missed.
- Should the engine keep a persistent pool of shadow casters instead of the
  AABB query? `Shadow Pool Query` costs 0.180 ms, so the gain is small. It is
  left for a later change.
- The rest of the frame is the next target: the collect loop costs 1.575 ms on
  the GPU scene path for 882 registered instances and 582 CPU draw items, and
  `Collect: Geometry Pool End` costs 0.647 ms, a scan of every pooled surface
  with one `mesh_get_structure_revision()` call per mesh on every frame.
