## Why

The frame is bound by the CPU. On the GPU scene path of the benchmark scene
(Bistro orthographic view, 2,025 visible surfaces, MSAA off, 400 warm-up
frames) the renderer spends 10.44 to 11.27 ms of CPU time per frame in two
runs, and about 6 ms of it are the shadow path. The GPU needs 1.27 ms for the
same shadow views.

Task group 1 of this change split the shadow stages into correctly placed
segments and recorded a diagnostics line of a measured frame:

```
views=24 cube=24 instances=53328 draws=48 gpu_casters=2803
cache=hits=2222 misses=0 view_usec=3927 primary_view_usec=17
reuse_view_usec=47 gpu_setup_usec=1032
```

| CPU segment, GPU scene path | Time     |
| --------------------------- | -------- |
| Shadow: Candidate Pass      | 3.274 ms |
| Shadow: GPU Setup           | 1.013 ms |
| Shadow Pool Filter          | 0.924 ms |
| Record Shadow Views         | 0.645 ms |
| Shadow Pool Query           | 0.180 ms |
| Build Shadow Views          | 0.080 ms |
| Filter Shadow Draws         | 0.067 ms |

The cost is high because three parts of the shadow path do work for every
instance on every frame:

- **The candidate pass.** The reuse of the resolved candidates is keyed on the
  global instance revision (`custom_shadow_renderer.cpp:2411-2416`). The string
  `hits=... misses=...` is written only at the end of the rebuild branch
  (`:2734`); the reuse path writes `instances=reused` (`:2477`). So the rebuild
  branch ran on every measured frame, and all 2,222 candidates took its cached
  path (`:2506-2524`): one hash lookup per instance, and per caster one hash
  insert into `frame_gpu_candidates` (`:2421-2431`), one store touch and two
  vector pushes, for 2,803 casters. That is the 3.274 ms. The reuse condition
  failed on the ordered signature of the candidate list: the engine delivers
  the same 2,222 instances in a different order on every frame, while the
  global revision does not rise and no instance is marked dirty.
- **The GPU setup.** Every frame commits the caster store, computes a signature
  over every caster record with about 25 hash mixes per caster
  (`:2853-2915`), and, because the input signature contains the global
  revision again (`:2917-2921`), rebuilds the metadata (`:2927-3004`) and
  dispatches the cull again (`:3101`). That is the 1.013 ms.
- **The candidate list.** The engine builds it in three passes per frame: a
  whole-scene AABB query into a paged array, a filter loop over that array, and
  an insert into a deduplication set per accepted instance
  (`renderer_scene_cull.cpp:3530-3583`).

The per-view filter costs 0.067 ms for 24 views, because the scene has 48 CPU
fallback draws. It is not a target.

A static scene with one moving caster should cost the shadow of that caster and
nothing else. Today it costs hash table work for every caster in the scene.

## What Changes

- Each scene shadow candidate instance owns its shadow state across frames:
  the values the instance had when it was resolved, the caster store slots of
  its GPU-drawn surfaces and the eligibility of each surface. The state has the
  same role for the shadow path that `SceneRegistration` has for the main
  camera.
- An instance is resolved again only when its own state changed. The stamps are
  values, so a setter that the engine calls again with the same value is not a
  change. The sources are listed in `design.md`. An unchanged instance costs a
  bounded number of comparisons and the touch of its casters, without an engine
  call, a hash table insertion or an allocation.
- The global instance revision no longer decides whether shadow state is
  reused.
- The caster state signature is replaced by a write revision of the caster
  store and a revision of the caster list. The global revision leaves the GPU
  shadow input signature.
- The filter stage reads the eligibility of a surface from the entry of its
  instance. Its per-view resolution stays.
- The engine builds the scene shadow candidate list inside the AABB query
  callback, without the paged array and without the deduplication set.
- Segment markers are placed at the start of the segment they name, in the
  shadow stages and in the collect stage. The three `Collect:` rows of the
  previous change were measured against the wrong intervals and are replaced.
- A switch forces a full rebuild of every entry on every frame through the same
  code path, and a self-test compares the incremental result with a full
  resolution on every frame.

## Capabilities

### New Capabilities

- `rendering/incremental-shadow-update`: the CPU state of the shadow path is
  kept across frames and updated per instance, and the scene shadow candidate
  list is built in one pass.

### Modified Capabilities

- `rendering/gpu-shadow-caster-culling`: the requirement "Static caching cannot
  serve stale results" judges the state of a caster per instance instead of
  through a scene revision.
- `rendering/direct-path-performance-baseline`: the requirement "Stage timing
  capture" requires that a segment marker is emitted at the start of the
  segment it names and that the segments of a stage add up to the stage.

## Impact

- Code: `custom_shadow_renderer.{h,cpp}` (per-instance entries, caster list
  revision), `custom_geometry_instance.{h,cpp}` (shadow state and a dependency
  serial), `gpu_shadow_caster_store.{h,cpp}` (write revision),
  `base_color_shading_strategy.cpp` (collect segment markers only),
  `direct_path_statistics.h` (counters).
- Engine: `servers/rendering/renderer_scene_cull.cpp` (`_render_scene()`, the
  scene shadow candidate block) is the only code outside the module.
- Build: the change adds no translation unit, so the build graph is not
  regenerated.
- Docs: `README.md`, new `docs/incremental-shadow-update.md` and the benchmark
  record `docs/benchmarks/shadow_incremental_performance.md`.
- Performance: the candidate pass fell from 3.476 ms to 1.228 ms when the
  per-instance pass replaced the rebuild, measured on the same binary, and the
  whole frame fell from 10.74 ms to 8.59 ms. The remaining 1.2 ms is the walk
  over the scattered data of 2,222 instances, about five dependent cache
  misses per instance. The GPU setup and the candidate list are still
  estimates: about 0.85 ms of the 1.013 ms of the GPU setup, and part of the
  0.924 ms of the pool filter. The acceptance task measures both. The GPU time
  of the shadow views does not change. About 1.3 ms of the candidate pass is
  the floor of the instance-owned stamps: a reused candidate reads about a
  dozen cache lines across the instance, its data and its entry. The follow-up
  change `compact-shadow-heads` targets 0.2 ms (Open Questions in
  `design.md`).
- Behaviour: a material parameter change on a static caster now reaches the
  shadow views in the next frame. Today no surface picks it up, because the
  shadow info of a material RID is cached for the lifetime of the renderer
  (`frame_material_info`).
- The path without the scene candidate handoff keeps its per-view resolution.
