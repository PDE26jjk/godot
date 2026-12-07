## Context

See `proposal.md` for the motivation and the measured cost.

The opaque path today. `BaseColorShadingStrategy::prepare()` builds one
`DrawItem` per visible surface. For each surface it looks up
`cached_surface_inputs`, calls `geometry_pool->ensure_surface()`, resolves the
material, evaluates the eligibility flags and fills the item. The items are
sorted, their pipelines are resolved through `PipelineBucketKey`, and
`render()` draws the deferred-eligible ones one by one, passing `instance_index`
in a push constant that addresses the per-frame instance buffer of
`BatchingGPUStorage`. A frame slot is limited to 4,096 instance records, 512
material records and 4,096 commands, and it is rebuilt on every frame.

The profiled scene has 1,977 visible surfaces: 1,405 static opaque, 570
transparent and 2 skinned. Only the static opaque ones can move to the GPU.

What exists and is reused:

- Pooled static geometry lives in per-page vertex and index buffers, so a draw
  needs only the page and a `GPUBatching::GeometryRange`.
- The deferred surface vertex shader reads the instance from a storage buffer
  at set 0, binding 17.
- Indirect-count drawing through `RenderingDevice`, with feature query and
  command range validation, was added for shadows
  (`docs/benchmarks/indirect_count_backends.md`).
- `GPUShadowCulling` shows the compute structure: a counter per group and
  command emission in one dispatch.
- `GPUShadowCasterStore` shows how a persistent record buffer is kept in sync
  with frames in flight.

Constraints:

- Godot has already applied layer mask, `visible`, visibility range, parent
  visibility and the frustum test to `(*p_render_data->instances)`, whose
  elements are `RenderGeometryInstance *`. Occlusion culling is disabled at
  build time in this tree.
- Visibility in Godot depends on the camera and on the frame. `VIS_RANGE_CHECK`
  and `VIS_PARENT_CHECK` are evaluated in the cull loop, and
  `RendererSceneCull::instance_set_visible()` does not notify the geometry
  instance. `RenderGeometryInstance` has no visibility callback.
- The box that Godot culled with is not always the box the module receives.
  For a moving instance Godot keeps a quantized, larger box in its spatial
  index (`RendererSceneCull::_update_instance()`), while `set_transform()`
  passes the exact `transformed_aabb`. A test on the exact box can reject an
  instance that Godot accepted.
- `RenderGeometryInstanceBase::set_skeleton()`, `set_material_override()`,
  `set_material_overlay()`, `set_surface_materials()`, `set_mesh_instance()`
  and `set_transform()` reach the module through `_mark_dirty()`.
  `set_transparency()` and `set_layer_mask()` do not. Replacing the mesh of an
  instance frees and recreates its geometry instance.
- `CustomGeometryInstance::dirty` is cleared by the shadow path
  (`custom_shadow_renderer.cpp:2639`, `:2688`). The main-camera path cannot use
  it to learn that an instance changed.
- `BatchingGeometryPool` keeps a range until the structure revision of its mesh
  changes or until `ensure_surface()` finds that the generation of the surface
  changed. `retention_frames` is `UINT32_MAX` everywhere except in the pool
  self-test. A finite retention would expire the ranges of registered surfaces,
  because nothing calls `ensure_surface()` for them on every frame.
- `BatchingGPUStorage` recycles a material index that was not written for
  `FRAMES_IN_FLIGHT` frames (`begin_frame()`).
- `BatchingGPUStorage::write_material()` returns the existing frame index
  without rewriting when the key is already present in the frame.
- `FRAMES_IN_FLIGHT` is 2. A buffer that the GPU reads may still be in use when
  the CPU prepares the next frame.
- The degradation chain rewrites `shader_mode`, `pipeline` and
  `material_uniform_set` inside a frame. State cached for the GPU path must be
  derived from the initial item state, never from the degraded one.
- The scene shadow candidates are collected once per frame and handed to the
  module through `RendererSceneRenderShadowHandoff`.
  `RendererSceneCull::_light_instance_update_shadow()` still copies the list
  into `RenderShadowData::instances` of every shadow pass of a positional light
  and emits a `Render Light3D <index>` interval per light. Only the custom
  renderer requires scene candidates.
- The benchmark harness (`benchmarks/run_direct_path_benchmark.mjs`) requires
  twelve CPU stage names, among them `Collect Draw Items`, `Sort Draw Items`,
  `Resolve Pipelines` and `Build Indirect Groups`. The stages stay and become
  lighter. The harness starts the game process, not the editor.
  `benchmarks/compare_images.py` passes only when at most 0.001 percent of the
  pixels differ and no channel differs by more than 128.
- Adding a translation unit needs a full regeneration of the build graph
  (`godot-rider-debugging.md`). The change therefore adds none.

## Goals / Non-Goals

**Goals:**

- Remove the per-surface CPU stages of the opaque path for static opaque
  surfaces: item construction, sorting, pipeline resolution and group
  building.
- Make the per-frame CPU cost for these surfaces proportional to the number of
  visible instances, with constant work per instance.
- Draw the same surfaces as the CPU path and prove it with a self-test that
  runs both paths in one process.
- Keep every draw that the GPU path cannot express on the existing CPU path in
  the same frame.
- Fail safely: a device, budget or capacity problem returns to the CPU path.
- Remove the per-pass candidate copies and the per-light profiler rows of the
  positional shadow update.
- Leave the profiler output and the behavior of renderers that do not use the
  scene candidate handoff unchanged.

**Non-Goals:**

- Replacing the Godot cull loop in `RendererSceneCull::_prepare_scene`, or
  removing the one pass over its result. Visibility is not reported to the
  renderer, so removing that pass needs engine-side changes. It is left to a
  later change.
- Rejecting surfaces on the GPU. The GPU pass draws every record of every
  visible instance.
- Occlusion culling, LOD and virtual geometry.
- GPU-driven transparent, skinned or `FORWARD_PBR` drawing, and the
  non-deferred mode.
- Rewriting the geometry pool or the material page pool into shared buffers.
- Reusing the shadow caster table as the scene table.
- Changing the caster lists of directional cascades or the view building of the
  shadow renderer.

## Decisions

### Keep one pass over the visible instance array and move all per-surface work to the GPU

The collect pass reads `(*p_render_data->instances)` once. For an instance
whose registration is valid it appends one visible-instance entry and
continues. Everything that scales with the number of surfaces moves out of the
frame: geometry and material resolution happen at registration, grouping and
command generation happen in the compute pass.

The pass stays because it is the only source of visibility that is correct for
every Godot feature. Hiding an instance, a visibility range or a visibility
parent removes the instance from the array without notifying the renderer. An
entry is 8 bytes and the array holds instance pointers directly, so the pass
costs a few microseconds for two thousand instances.

Alternative rejected: a fully event-driven table that holds every registered
surface and is never scanned. It needs engine hooks for `visible`, visibility
range and parent visibility, and a two-phase GPU pass for parent dependency.
Alternative rejected: reusing the list of the previous frame when nothing was
observed to change. A hidden instance does not report itself, so the condition
cannot be evaluated.

### Register per instance, allocate one contiguous record range per registration

A registration is owned by `CustomGeometryInstance` and holds one record for
each surface that the GPU path can draw. The records of a registration are
contiguous, so a visible-instance entry is `{ first_record, record_count }` and
the compute pass expands it without an index list. Record ranges come from a
first-fit free-range list over the record capacity. A registration that cannot
get a contiguous range fails and its instance stays on the CPU path for that
frame.

The routing is decided per surface. A registration covers only the surfaces
that are deferred-eligible and pooled. The other surfaces of the same instance,
for example the glass of a window mesh, are built into draw items on every
frame, and the per-surface loop of the scan skips the covered surfaces. An
instance whose surfaces are all covered leaves the loop before it starts.

Alternative rejected: registering an instance only when all of its surfaces
qualify. It keeps every opaque surface of a mixed mesh on the CPU path. In the
profiled scene that rule registered 823 surfaces against about 1,400 static
opaque ones.

Alternative rejected: single-index allocation with a per-instance index list.
It removes fragmentation risk at the price of an extra buffer and one
indirection per record. Registration sizes are small and registrations live as
long as their instances, so fragmentation is not the expected case.

### The GPU pass expands the entries and writes the commands in one dispatch

One thread handles one visible-instance entry. It walks the records of the
entry and writes one `IndirectIndexedCommand { index_count, 1, first_index,
vertex_offset, record_index }` per record into the command range of the group
of the record. Each record takes the next slot of its group with its own
atomic add on the counter of that group. The group index is
`page * cull_class_count + cull_class`, so it needs no per-frame remap. The
count buffer is cleared before the dispatch with the same sequence the shadow
pass uses.

The order of the commands inside a group is therefore undefined, also between
the records of one instance. Nothing in the renderer may depend on it.

The pass contains no frustum test in this version. Godot has already tested
every instance of the visible array, and the exact AABB of the module is not
the box Godot used for moving instances. Without a test the drawn set equals
the set of the CPU path by construction, which is what the self-test checks.
A test that rejects single surfaces needs per-surface AABBs (see Open
Questions).

Alternative rejected: an 8-corner clip-space test on the instance AABB, as in
the shadow pass. It rejects a record whose exact box lies outside the frustum
while its quantized box made Godot list the instance, so the GPU path would
draw a different set than the CPU path, without a visible gain.

### `first_instance` carries the record index

The command uses the stable record index as `first_instance`, so
`gl_InstanceIndex` in the vertex shader is the record index. No instance
compaction and no indirection buffer are needed. This is the dependency the
`BATCH` path already has, and `CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE=1`
therefore disables the GPU scene path as well.

### Scene instance data lives in its own buffer, materials stay in the frame slot

A scene record stores the transform, the material index and the geometry
fields. The scene record buffer is bound at set 0, binding 17 by a uniform set
variant that differs from `_get_deferred_page_uniform_set()` only in that
binding. The deferred surface vertex shader gets a variant that reads
`instances.records[gl_InstanceIndex]` instead of the push constant; the
fragment shader is unchanged.

Materials keep using the material buffer of `BatchingGPUStorage` at binding
18. The renderer keeps one material set entry per `MaterialKey` that a
registration uses. Once per frame, after the collect stage, it visits every
entry: it calls `_resolve_material()`, which short-circuits on an unchanged
material, compares a fingerprint made of the material revision, the texture
revisions and the page placements, and writes the frame record.

The visit covers instances that are not visible in the frame. `BatchingGPUStorage`
recycles a material index that was not written for `FRAMES_IN_FLIGHT` frames,
and a record would then point at the material of another surface. If the index
of an entry changes, the records that use the entry are rewritten. A forced
rewrite entry point is added to `BatchingGPUStorage` for an entry whose record
changed after its first write in the frame.

Eligibility is part of the refresh. A material can become transparent or lose
deferred compatibility or paged textures while its surfaces are registered.
Before the scan, the renderer resolves every material set entry and releases
each registration that uses a material that is no longer eligible, so the CPU
path of the same frame draws these surfaces. A record must never keep the
material index of a material that the refresh no longer writes.

Alternative rejected: writing the transforms of registered surfaces into the
per-frame instance buffer. It costs time proportional to the record count on
every frame and is limited to 4,096 records.

Alternative rejected: a persistent material buffer separate from the frame
slot. It duplicates the placement and invalidation logic of the material page
pool for no per-frame saving, because the number of materials is small.

### The scene store is synced per frame slot with usage-independent dirty tracking

`GPUSceneStore` follows `GPUShadowCasterStore`: a CPU master copy, one GPU
buffer per frame slot and a cached copy per slot. It differs in one point. A
write marks the record dirty for both slots, and `commit()` uploads the dirty
ranges of the current slot and clears the flag for that slot only. The shadow
store only re-syncs records that were used in the frame, which is wrong here:
a record can be invisible for many frames and must be current in both slots
when it reappears.

Records are never recycled by age. They are released only when their
registration is released, because an invisible instance must keep its records.
This matches the geometry pool, which keeps the pooled range of such an
instance as well.

### A registration keeps its own change state and is validated in constant time

`CustomGeometryInstance::dirty` cannot serve as the change signal because the
shadow path clears it. The registration keeps a change mask that the setters
update and only the registration clears. The scan validates a registration
with a fixed number of comparisons:

- the change mask, which covers the transform, the skeleton, the material
  override and overlay, and the surface material list;
- `data->base` (the mesh RID) and `force_alpha` against the values stored at
  registration;
- `mesh_get_structure_revision()` of the mesh against the stored revision;
- the material RIDs of the mesh surfaces, summed into one value, against the
  stored sum. `mesh_surface_set_material()` changes a surface material without
  notifying the instance;
- the frame-level gate and the editor overlay flag.

A transform change updates only the transform of the records. Any other
mismatch releases the registration and re-registers the instance with the
existing per-surface code. Registration happens in the scan, when the
instance is first seen or after a mismatch, so it only runs for visible
instances.

The geometry pool publishes the mesh and surface of each range it releases and
counts its releases. Before the scan, the renderer compares the counter with
the value of the previous frame. When it changed, it marks every registration
that refers to a released range for re-registration. Without this step a
registration keeps records that point into a range the pool has reused.

Comparing the mesh structure revision of the instance is not enough. The pool
releases a range in two cases: in `end_frame()`, when the structure revision of
the mesh changed, and in `invalidate_surface()`, when `ensure_surface()` finds
that the generation of a surface changed. The generation changes on every
in-place update of the vertex, attribute, skin or index data of a surface
(`mesh_surface_update_*_region()`), without a structure change. The shadow
path and the CPU path call `ensure_surface()` for such a surface, so the range
is released while the registration still passes its validation.

Alternative rejected: touching the pooled ranges of registered surfaces every
frame so that the pool never releases them. That is the per-surface hash lookup
this change removes.

Alternative rejected: comparing the surface generation of every surface every
frame. It makes the scan proportional to the surface count.

### The validation stays at constant cost per instance

Two checks were added after the first implementation. One withdraws a
registration whose material became transparent or lost deferred
compatibility. The other catches a material that is replaced on the mesh
itself. Both were first written as loops with one engine call or one hash
lookup per surface and per frame. Loops of that kind bring back the per-surface
work this change removes; in the profiled scene they are estimated at half a
millisecond to one millisecond per frame.

Both checks stay, at constant cost:

- The withdrawal raises a counter. A registration stores the counter value of
  its last validation and checks the ownership of its material indices only in
  a frame in which the counter changed.
- The material sum is computed from the surface material array that the scan
  already reads for the instance (`mesh_get_surface_count_and_materials()`)
  and from the override array of the instance, in one pass over contiguous
  memory and without an engine call per surface.

Alternative rejected: dropping both checks. A material that becomes
transparent would stay in the G-buffer pass and later use the material index
of another surface, and a material replaced on the mesh would never reach the
GPU path.

### The warm-up conversion budget and the shadow throttle are part of this change

The first frames of a scene convert most of its geometry. The pool completes
conversions under a per-frame time budget, so the conversion ran for hundreds
of frames, and the shadow views were rebuilt on every one of them because the
caster set changed on every frame. Two settings shorten this phase. Both are on
by default and both respond to environment variables.

| Setting | Default | Environment variable |
| --- | --- | --- |
| Frames with the wider conversion budget | 240 | `CUSTOM_RENDERER_GEOMETRY_WARMUP` |
| Conversion limit and completion budget in those frames | 128 jobs, 4 ms | fixed |
| Frames in which shadows may update less often | 240 | `CUSTOM_RENDERER_SHADOW_WARMUP_FRAMES` |
| Shadow update interval while the pool still converts | every 4th frame | `CUSTOM_RENDERER_SHADOW_WARMUP_THROTTLE` |

Outside these frames, and whenever the pool has nothing pending, shadows update
on every frame as before. A throttle of one or zero keeps the update on every
frame.

The settings change the first frames only: a shadow can lag up to three frames
behind a moving object while geometry is still converting. They are outside the
goals of the change and were added because the warm-up made every other
measurement unreadable. Performance figures are therefore taken after at least
400 warm-up frames.

### The GPU path is selected per frame and falls back as a whole

One gate runs at the start of `prepare()` and its result applies to the whole
frame. The GPU path is selected when `deferred_active` is true, the device
supports the features of the `BATCH` path, the editor flag is off, the buffers
exist, the geometry pool does not expire unused ranges and the working set
fits the budget. Otherwise the scan is skipped and every surface takes the CPU
path, as today. The gate result and its reason are reported in the statistics.

Every record belongs to exactly one group, so the pass can never write more
commands than there are records. The command buffer of a slot therefore holds
`MAX_SCENE_RECORDS` commands in total. The renderer keeps the registered
record count of each group and changes it when a registration adds or releases
records. After the scan the CPU partitions the command buffer with a prefix
sum over these counts, one pass over the groups, and uploads an
`(offset, capacity)` table per group. The maximum draw count of a group is its
capacity, so the pass cannot overrun a range.

The group table and the count buffer are sized by the number of geometry pages
and are recreated when the pool adds a page. The command buffer is not.

Initial values, all overridable by environment variables:

| Setting | Initial value |
| --- | --- |
| `MAX_SCENE_RECORDS` | 16,384 |
| Cull classes | 3 (`back`, `front`, `disabled`) |
| `SCENE_CULLING_WORKING_SET_BYTES` | 64 MiB |

The working set is `(2 slots) × (records × record size + records × command
stride) + entries + counts + group table`, about 5 MiB for 16,384 records. It
does not depend on the number of geometry pages. The budget stays as a guard
for configurations that raise the capacity.

A registration that fails because the record capacity is exhausted is an
overflow, not a gate failure. The registered surfaces stay on the GPU path and
the overflow is counted.

Alternative rejected: the full-capacity rule of the shadow change, one command
range of `MAX_SCENE_RECORDS` per group. A caster can be visible in many shadow
views, but a scene record is in one group only. With that rule 32 geometry
pages reserve 60 MiB where 320 KiB per slot are needed.

### The scene pass has its own shaders and record layout

`gpu_scene_culling.h` defines `GPUScene::SceneRecord`, `VisibleInstance`, the
compute shader and the record layouts, and declares `GPUSceneStore` and
`GPUSceneCulling`. It does not include or extend `gpu_shadow_abi.h`.

- `GPUSceneStore` and `GPUSceneCulling` are implemented in
  `batching_gpu_storage.cpp`, which owns the GPU record buffers of the
  batching path.
- The registration handle and its change mask live in
  `custom_geometry_instance.{h,cpp}`.
- The registration is built and validated in `base_color_shading_strategy.cpp`,
  because it needs the geometry pool and the material resolution of the
  strategy.

The change adds no translation unit.

### Counts are read back only while statistics are captured

Reading a count buffer stalls until the GPU has finished with it. The drawn
record counts are therefore read only while statistics are captured, with the
asynchronous readback and the frame delay that the shadow diagnostics use. A
frame outside of a capture reads nothing back.

The `visible_surfaces` statistic keeps its meaning: it reports the CPU draw
items plus the records of the visible-instance entries of the frame.

### Editor viewports stay on the CPU path

The gate is closed when `Engine::is_editor_hint()` is true. Editor viewports
change the scene continuously through selection, duplication and deletion, so
registrations would churn instead of saving work, and the editor overlay layer
must keep its existing path. Games started from the editor run in their own
process, as does the benchmark harness, and use the GPU path. The editor
viewport does not get faster with this change.

### Opaque order inside a group is undefined in this version

The order of the commands inside a group results from the atomic slot
allocation. It differs between frames and between runs. The CPU path sorts its
items, so the GPU path may draw more pixels in the G-buffer pass. The
acceptance run measures the GPU time of the `CR: Deferred Surface` pass for
both paths. If the GPU path is slower by more than the CPU time it saves, the
follow-up is to sort the visible-instance entries by instance distance on the
CPU before upload, which keeps the scan linear.

The order also decides which of two coplanar opaque surfaces wins a pixel.
`compare_images.py` passes at 0.001 percent of the pixels, so a few coplanar
surfaces can fail the comparison although both paths are correct, and two runs
of the GPU path can differ from each other on the same pixels. The self-test,
which compares the drawn sets, is the correctness criterion. The image
comparison is taken on a view without coplanar opaque surfaces, or it reports
every differing pixel as lying on coplanar surfaces with equal depth in both
paths. Sorting by instance distance does not remove these pixels, because it
does not restore the per-surface order.

### The positional shadow update hands over the candidates once and reports one interval

`RendererSceneCull::_light_instance_update_shadow()` fills one
`RenderShadowData` per shadow pass of a positional light: two for a
dual-paraboloid omni light, six for a cube and one for a spot light. With the
custom renderer, `fill_shadow_instances()` copies `scene_shadow_candidates`
into each of them with one `push_back` per candidate. The copy is never read.
`CustomShadowRenderer` takes its casters from
`RendererSceneRenderShadowHandoff::get_candidate_instances()` and reads the
per-pass arrays only when the handoff is absent.

While the scene candidate handoff is active (`are_scene_candidates_required()`
is true), `fill_shadow_instances()` only sets `animated_material_found` and the
per-pass arrays stay empty.

The profiler intervals follow the work, and only on that path. One
`> Render Light3D` interval and one `< Render Light3D` interval enclose the
positional loop of the frame. The per-light `Render Light3D <index>` intervals
and the per-pass `Cull ...` and `CR: Shadow Caster Filter` intervals are not
emitted. A renderer without the handoff keeps the intervals it has today.

Alternative rejected: per-light intervals behind a switch. After the copy is
gone every light costs the same few microseconds, so a per-light row carries no
information.

## Data Flow

Registration, in the scan, for an instance that is seen for the first time or
after a mismatch:

```
instance + mesh + materials
  -> cached_surface_inputs lookup, geometry_pool->ensure_surface(), _resolve_material()
  -> scene records [first_record, first_record + record_count)
  -> one entry in the material set per MaterialKey of the instance
```

Frame:

```
1. prepare()
   gate: deferred active, features, budget, not editor, pool keeps unused ranges
2. prepare(), collect stage
   apply released pool ranges to registrations
   for each visible instance:
     registration covers every surface -> append { first_record, record_count }
     registration covers some surfaces -> append the entry, CPU path for the rest
     no valid registration            -> existing CPU path, then register what qualifies
3. prepare(), after collect
   for each material set entry (visible or not):
     _resolve_material(), compare fingerprint, write or rewrite the frame record
   scene_store->commit(): upload dirty record ranges to the current slot
   upload visible-instance entries and the group table (offset, capacity)
4. render(), "CR: Scene Commands"
   clear group counts, barrier
   dispatch: entry -> records -> atomic slot -> command
5. render(), "CR: Deferred Surface"
   for each group with capacity > 0:
     bind pipeline, scene uniform set, page vertex array, page index array
     draw_list_draw_indirect_count(commands, count, max = group capacity, stride)
   then the CPU draw items, as today
```

The handoff from `prepare()` to `render()` carries:

- the scene record buffer of the current slot;
- the visible-instance entry buffer of the current slot and the entry count;
- the command buffer, the count buffer, the group table and the stride;
- per group: the page vertex array, the page index array and the pipeline;
- the scene uniform set of the current slot;
- the camera view-projection matrix for the push constant of the compute pass.

## Risks / Trade-offs

- **A record diverges from its instance** -> the change mask, the field
  comparisons and the mesh structure revision are checked in the scan; the
  pool reports released ranges; the self-test compares both paths on every
  frame while it is enabled.
- **A material index is recycled** -> the refresh visits every material set
  entry on every frame, including those of hidden instances; the self-test
  hides an instance for several frames.
- **Per-surface loops creep back into the scan** -> task 6.7 splits
  `Collect Draw Items` into timed segments so that the scan is visible on its
  own, and task 2.9 keeps the two checks that depend on materials at constant
  cost.
- **The material fingerprint misses a change** -> cover a parameter edit, a
  texture swap and a page eviction in the self-test scenes.
- **Overdraw in the G-buffer pass** -> measure `CR: Deferred Surface` for both
  paths; sort visible-instance entries by instance distance if the GPU loses
  more than the CPU saves.
- **Coplanar surfaces fail the image comparison** -> the self-test is the
  correctness criterion; the image comparison excludes or explains those
  pixels and never compares two runs of the GPU path.
- **Capacity exhaustion on large scenes** -> report overflows, keep the
  affected surfaces on the CPU path and make the capacity configurable.
- **A finite pool retention expires registered ranges** -> the gate requires
  the default retention and otherwise selects the CPU path.
- **A surface is updated in place and nothing asks the pool for it** -> known
  limitation: the GPU path draws the pooled copy until the shadow path or the
  CPU path calls `ensure_surface()` for the surface, which releases the range.
- **Frames in flight read a half-updated record** -> per-slot buffers with
  usage-independent dirty ranges; the self-test moves instances between
  frames.
- **Device reset or renderer recreation** -> `release()` frees every buffer
  and clears every registration, as the shadow pass does.
- **Editor rendering** -> the gate keeps editor viewports on the CPU path.
- **Dependency on `first_instance`** -> same as the `BATCH` path;
  `CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE=1` closes the gate.
- **A readback stalls a game frame** -> counts are read only while statistics
  are captured.
- **CPU timings of the scan hide behind the debug build** -> judge the change
  by draw item count and by the removed stages, not by the scan alone.
- **Another reader of the per-pass instance arrays** -> only the custom
  renderer requires scene candidates, and inside it only the fallback without a
  handoff reads them; task 7.2 searches for other readers.
- **The single interval hides a slow light** -> the shadow diagnostics still
  report the views and their cost per view type.

## Migration Plan

1. Add `gpu_scene_culling.h` with the record layout, the store and the compute
   shader, implemented in `batching_gpu_storage.cpp`,
   `custom_geometry_instance.cpp` and `base_color_shading_strategy.cpp`, and a
   structural self-test
   that runs without a scene.
2. Add registrations to `CustomGeometryInstance` and the validation in the
   collect pass, with the GPU path still disabled.
3. Add the vertex shader variant, the uniform set variant and the
   indirect-count draws in `render()`, behind the gate.
4. Enable the gate by default and run the self-test, the image comparison and
   the benchmark.
5. Remove the per-pass candidate copies and the per-light intervals of the
   positional shadow update.
6. Update `README.md` and add `docs/gpu-driven-scene-culling.md`.

The main-camera part is additive: `CUSTOM_RENDERER_GPU_SCENE=0` restores the
previous behavior. The shadow update change has no switch. No asset, scene or
API migration is needed.

## Open Questions

- Can a later change reject single surfaces on the GPU? It needs a local AABB
  per surface, which is static and lets the GPU derive the world box from the
  transform of the record, and the box that Godot culled with, including its
  quantization for moving instances. The record of this version stores no AABB,
  because nothing reads one.
- Should the Godot cull loop write the visible-instance entries into a buffer
  directly in a later change? That would remove the remaining pass and needs
  an engine-side change.
