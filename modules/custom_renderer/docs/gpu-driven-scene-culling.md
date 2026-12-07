# GPU-Driven Scene Culling

The main-camera path no longer visits every eligible surface on the CPU. A
static opaque surface is resolved once, stored in a persistent scene record, and
drawn by one indexed indirect command that a compute pass writes. The CPU keeps
per-surface work only for the surfaces the GPU path cannot draw.

## Data Flow

1. `prepare()` evaluates the frame gate once; its result applies to the whole
   frame.
2. The collect scan visits the scene. An instance whose registration validates
   contributes one visible-instance entry `{ first_record, record_count }` and
   skips its covered surfaces. An instance without a valid registration resolves
   its surfaces as before and registers the ones that the GPU path can draw;
   their draw items are dropped.
3. After the collect stage the material set is refreshed, the records are
   uploaded and the group table is built: one entry per group with a base offset
   and a capacity that covers every record of that group.
4. `render()` records `CR: Scene Commands`: one dispatch expands the entries into
   `IndirectIndexedCommand { index_count, 1, first_index, 0, record_index }`.
5. `render()` records `CR: Deferred Surface`: one
   `draw_list_draw_indirect_count` per group, then the remaining draw items.

The vertex shader of the GPU path is a variant of the deferred surface shader
that reads the persistent record at `gl_InstanceIndex` and needs no push
constant. The variant is compiled from the same source with `GPU_SCENE_RECORDS`,
so the fragment stage cannot drift from the per-item path.

## Registration

- A registration is owned by `CustomGeometryInstance` and holds one record per
  covered surface. Records are contiguous, so an entry needs no index list.
- Routing is per surface. A mesh with one opaque and one transparent surface
  registers the opaque one and keeps a draw item for the other. Registering only
  when every surface qualifies kept 823 surfaces of about 1,400 static opaque
  ones on the CPU path.
- A record stores the mesh, the surface, the affine transform, the geometry
  range, the geometry page, the cull class and the material index.
- The group of a record is `page * 3 + cull_class`, so the command pass needs no
  per-frame remap.

## Budgets

| Item | Bound |
|---|---:|
| Scene records | 16,384 (`CUSTOM_RENDERER_GPU_SCENE_CAPACITY`) |
| Working set | 3.4 MiB at 16,384 records and 6 geometry pages, checked against a 64 MiB budget (`CUSTOM_RENDERER_GPU_SCENE_BUDGET`) |
| Cull classes per page | 3 (back, front, disabled) |
| Material set entries | one per `MaterialKey`, reference counted |
| Registration size | bounded by the surface count of one mesh |

A registration that cannot get a contiguous range fails and its instance stays on
the CPU path for that frame; the failure is counted, never silent.

## The Gate

One gate runs at the start of `prepare()` and reports the reason it closed:

| Reason | Condition |
|---|---|
| `switched off` | `CUSTOM_RENDERER_GPU_SCENE` is not `1` |
| `deferred path inactive` | deferred targets unavailable (for example MSAA on) |
| `first instance unsupported` | device lacks indirect first instance, or `CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE=1` |
| `editor viewport` | editor process |
| `buffers missing` | pool, storage, records or culling objects absent |
| `geometry pool retention is finite` | the pool may release a range nothing touches |
| `device features missing` | indirect count unsupported |
| `scene shader variant missing` | the `GPU_SCENE_RECORDS` variant did not compile |
| `record capacity is zero` | capacity overridden to 0 |
| `working set exceeds the budget` | projected buffers exceed the budget, checked before any buffer is created |

## Gate Reason Codes

`scene_gate_reason` in the statistics carries the code of the first condition
that closed the gate, so an editor session can tell why the path is idle without
a console.

| Code | Reason |
|---:|---|
| 0 | active |
| 1 | switched off |
| 2 | deferred path inactive |
| 3 | first instance unsupported |
| 4 | editor viewport |
| 5 | buffers missing |
| 6 | geometry pool retention is finite |
| 7 | device features missing |
| 8 | scene shader variant missing |
| 9 | record capacity is zero |
| 10 | working set exceeds the budget |
| 255 | not evaluated |

## Releases

The geometry pool publishes every range it releases with a monotonic serial and a
bounded window. The renderer compares the serial on every frame, whether the gate
is active or not, and drops the registrations of the meshes named in the window.
A release happens on a structure change and on an in-place update of the surface
data, which the mesh revision does not report. If the window overflows, every
registration is dropped at once through an epoch bump.

## Switches

| Variable | Default | Effect |
|---|---|---|
| `CUSTOM_RENDERER_GPU_SCENE` | on | `0` selects the CPU path |
| `CUSTOM_RENDERER_GPU_SCENE_CAPACITY` | `16384` | record capacity, `0` disables the path |
| `CUSTOM_RENDERER_GPU_SCENE_BUDGET` | `67108864` | working set budget in bytes, `0` disables the path |
| `CUSTOM_RENDERER_GPU_SCENE_STATISTICS` | `0` | reads the drawn counts back asynchronously |
| `CUSTOM_RENDERER_GPU_SCENE_DIAGNOSTICS` | `0` | prints the per-frame scene line with the gate reason |
| `CUSTOM_RENDERER_GPU_SCENE_SELFTEST` | `0` | compares the expected commands with the drawn counts on every frame |
| `CUSTOM_RENDERER_GPU_SCENE_SELFTEST_CORRUPT` | `0` | test hook that makes the comparison fail |
| `CUSTOM_RENDERER_GPU_SCENE_DIAGNOSTICS` | `0` | prints the per-frame scene line |
| `CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE` | `0` | forces the gate closed for testing |

## Measurements

Scene: Bistro orthogonal view, 1920x1080, 2,025 visible surfaces. Medians of the
measured frames of `benchmarks/run_direct_path_benchmark.mjs`, 1,280x720,
MSAA off (deferred needs MSAA off), one run per path.

| Stage (cpu_msec) | CPU path | GPU path | Delta |
|---|---:|---:|---:|
| Collect Draw Items | 3.863 | 2.717 | -1.146 |
| Sort Draw Items | 0.546 | 0.132 | -0.415 |
| Resolve Pipelines | 0.406 | 0.117 | -0.289 |
| Build Indirect Groups | 0.494 | 0.253 | -0.241 |
| Upload Batching Data | 0.065 | 0.044 | -0.021 |
| Record Scene Commands | - | 0.064 | +0.064 |
| Record Opaque Surface Pass | 1.192 | 0.006 | -1.186 |
| Total CPU | 16.285 | 12.494 | **-3.791** |

`Record Opaque Surface Pass` falls because 1,441 per-surface submissions become
18 group submissions. The compute pass costs about 0.43 ms of GPU time.

| Counter | Value |
|---|---:|
| Registered instances | 882 |
| Registered records | 1,443 |
| Drawn records | 1,443 |
| Group count | 18 |
| Draw items | 586 |
| Re-registrations per steady frame | 0 |
| Overflows | 0 |

## Warm-up

The completion budget of the geometry pool trickles the conversions in to keep
the frame time stable. At startup the whole scene is queued, so the same budget
stretched the warm-up over hundreds of frames and the shadow views could not
reuse anything while the caster set changed.

- The pool uses 4 ms and 128 jobs for the first 240 frames
  (`CUSTOM_RENDERER_GEOMETRY_WARMUP`, `0` disables).
- The shadow views update every 4th frame while the pool still converts, and
  every frame afterwards (`CUSTOM_RENDERER_SHADOW_WARMUP_THROTTLE`).

| Measurement | Before | After |
|---|---:|---:|
| Warm-up frame, total CPU | 149.5 ms | 11.2 ms |
| 120 frames of the main scene | 23,742 ms | 10,736 ms |

## Warm-up Behaviour

Two default-on changes accompany the gate. Both were measured with the profiler
of the module and both are not part of the draw path itself:

| Change | Scope | Effect |
|---|---|---|
| Geometry pool completion budget | 4 ms and 128 jobs for the first 240 frames, then 500 us and 64 jobs | the scene finishes converting in about a fifth of the frames; warm-up frame cost fell from 149.5 ms to 11.2 ms |
| Shadow view update | every 4th frame while the pool still converts, every frame afterwards, for at most 240 frames | the shadow views cannot reuse anything while the caster set changes, so recording them dominated the frame |

| Variable | Default | Effect |
|---|---|---|
| `CUSTOM_RENDERER_GEOMETRY_WARMUP` | `240` | frames with the wider conversion budget, `0` disables |
| `CUSTOM_RENDERER_SHADOW_WARMUP_THROTTLE` | `4` | frames between shadow view updates during warm-up, `1` disables |
| `CUSTOM_RENDERER_SHADOW_WARMUP_FRAMES` | `240` | upper bound of the shadow throttle |

Measured on the main scene: 120 frames took 23.7 s before and 10.7 s with both
changes. A steady-state capture taken after the warm-up differs by 123 pixels of
2,073,600 at most 29/255, which is the shadow phase of the capture frame.

## Known Limitations

- An in-place surface update that no shadow or CPU path requests keeps drawing
  the previous data until one of them touches the surface. The registration
  cannot observe the update without the per-surface hash lookup this change
  removes.
- A release marks the registrations of the whole mesh, not only the surface whose
  range was released. The extra re-registration is cheaper than a per-surface
  registry with lifetime hooks.
- Transparent surfaces are still collected per surface on every frame, so the
  collect stage is not yet independent of the surface count.
- Coplanar opaque surfaces may swap which one wins a pixel between the two paths.
  The comparison below reports them as such.
- The editor viewport keeps the CPU path.

## Verification

```bash
# structural self-tests
CUSTOM_RENDERER_GEOMETRY_POOL_SELFTEST=1 CUSTOM_RENDERER_SCENE_CULLING_SELFTEST=1 \
  ./bin/godot.windows.editor.dev.x86_64.exe --path <project> --quit-after 10

# per-frame comparison of the expected and the drawn commands
CUSTOM_RENDERER_GPU_SCENE=1 CUSTOM_RENDERER_GPU_SCENE_SELFTEST=1 \
  ./bin/godot.windows.editor.dev.x86_64.exe --path <project> \
  res://tests/gpu_scene_matrix.tscn --quit-after 120 -- --gpu-scene-matrix
```

`tests/gpu_scene_matrix.tscn` drives a static instance through hide, show, spawn,
material override, free and move. Each step changes the entry count or the record
count, and the self-test reports no difference across them.

The image comparison of the two paths is recorded in
`docs/benchmarks/gpu_scene_validation.md`.
