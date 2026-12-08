## Why

The main-camera path is CPU-driven from beginning to end. Every frame
`ClusteredShadingStrategy::prepare()` walks each visible instance and each of
its surfaces, resolves the pooled geometry allocation and the material, builds
one `DrawItem` per surface, sorts the items, resolves pipelines, groups them
into indirect batches and uploads the commands. The GPU only executes what the
CPU decided. It never classifies visibility.

The profiled scene has roughly 1,600 to 2,000 visible surfaces, and the stages
that process them cost:

| CPU stage | Time     |
| --------- | -------- |
| Collect Draw Items | 3.2 ms |
| Sort Draw Items | 0.5 ms |
| Resolve Pipelines | 0.39 ms |
| Build Indirect Groups | 0.48 ms |

That is about 4.4 ms of CPU time per frame, and it is spent again on every
frame in which nothing in the scene changed. The profiled scene has 1,977
visible surfaces: 1,405 are static opaque, 570 are transparent and 2 are
skinned. Only the static opaque surfaces can leave these stages. The earlier
optimisation rounds showed that caching cannot remove this cost: it is
proportional to the number of surfaces, and each attempt to replace a lookup
with a cache paid the saving back in validation. The only remaining option is
to stop doing per-surface work on the CPU on every frame.

The shadow path already made this move in `gpu-shadow-caster-culling`. The CPU
submits candidates, a compute shader selects casters and writes commands, and
the GPU draws with device-side counts. Nothing equivalent exists for the main
camera. `README.md` states that the renderer "consumes the normal culled
scene instance list from `RendererSceneCull`", and the shadow change listed a
main-camera GPU culling system as a non-goal.

A second cost sits next to it in the engine.
`RendererSceneCull::_light_instance_update_shadow()` runs once per positional
light whose shadow is redrawn. It copies the whole scene candidate list into the
per-pass instance arrays, one copy per shadow pass, and it emits one
`Render Light3D <index>` profiler interval per light. The custom renderer never
reads these copies, because it takes its casters from the scene candidate
handoff. The interval costs about 0.1 ms per light per frame in the current
scene, and a scene with a thousand lights fills the profiler with one row per
light.

## What Changes

- Add a persistent GPU scene table for static opaque surfaces. A record holds
  the geometry range, the geometry page, the cull class, the material index,
  the object transform. The CPU writes a record when its
  surface is registered and when the state it mirrors changes.
- Add a compute pass that expands the visible-instance list into surface
  records and appends one indexed indirect command per record to the group
  given by geometry page and cull class. The draw counts are produced on the
  device. The pass does not reject any surface in this version, because Godot
  has already culled the instances.
- Submit the deferred G-buffer pass with one indirect-count draw per group,
  followed by the existing per-item draws for everything that stays on the
  CPU.
- Select the instance from `gl_InstanceIndex` in the deferred surface vertex
  shader when the draw comes from the GPU path.
- Reduce the per-frame CPU work for registered instances to one sequential
  pass over the visible instance array. Per instance the pass validates the
  registration in constant time and appends one visible-instance entry. It
  creates no draw item, sort key, pipeline lookup or batch group for their
  surfaces.
- Keep the CPU path for transparent, skinned, blend-shape and `FORWARD_PBR`
  draws, editor overlays, `DIRECT` fallbacks and the non-deferred mode.
- Fall back to the CPU path when device features are missing or the scene
  working set exceeds its budget.
- Add diagnostics, a self-test and an image comparison against the CPU path.
- Stop copying the scene candidate list into the per-pass instance arrays of
  every positional light shadow pass in `_light_instance_update_shadow()` while
  the scene candidate handoff is active.
- Report the positional shadow update of a frame with one `Render Light3D`
  profiler interval instead of one interval per light.

## Capabilities

### New Capabilities

- `rendering/gpu-driven-scene-culling`: a persistent GPU scene table, GPU
  visibility classification with device-side command generation, and
  indirect-count submission of the deferred opaque pass for static opaque
  surfaces.

### Modified Capabilities

- `rendering/dynamic-shader-batching`: the requirement "Indirect command
  ranges are validated" is extended to commands generated on the GPU, where a
  guaranteed capacity replaces the CPU range check.
- `rendering/gpu-shadow-caster-culling`: two requirements are added. The
  positional shadow update does not copy the scene candidates per pass, and it
  is reported with one profiler interval per frame.

## Impact

- Code: `base_color_shading_strategy.{h,cpp}` (collect fast path, new render
  stages, uniform set variant), `custom_geometry_instance.{h,cpp}`
  (registration lifetime), new `gpu_scene_culling.h` (records, store, compute
  shaders), `clustered_deferred_shaders.h` (instance-index variant of the
  deferred surface vertex shader), `direct_path_statistics.h` (new counters).
- Engine: `servers/rendering/renderer_scene_cull.cpp`
  (`_light_instance_update_shadow()` and the positional shadow loop) is the
  only code outside the module. The scene cull loop in
  `RendererSceneCull::_prepare_scene` stays as it is.
- Build: the change adds no translation unit, so the build graph is not
  regenerated.
- Docs: `README.md`, new `docs/gpu-driven-scene-culling.md` and benchmark
  records under `docs/benchmarks/`.
- Performance: removes the per-surface CPU stages listed above for registered
  surfaces, about 3 ms of the 4.4 ms in the profiled scene, and adds one small
  compute dispatch per frame. It gives no GPU time back, because nothing is
  culled on the GPU in this version. The draw order inside a group becomes
  undefined, so the GPU time of the G-buffer pass must be measured against
  the CPU path.
- Editor viewports stay on the CPU path. Only game processes, including the
  benchmark harness, use the GPU path.
- Shadow update: the positional shadow update no longer costs time proportional
  to the number of shadow passes times the number of scene candidates, about
  0.1 ms per light in the current scene, and its profiler rows no longer grow
  with the number of lights.
