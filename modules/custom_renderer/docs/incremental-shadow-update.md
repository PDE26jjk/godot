# Incremental Shadow Candidate Resolution

The shadow candidate pass used to rebuild its CPU state for the whole scene on
every frame. This note records what replaced it, what it measures, and what is
still open.

## The Change

An instance owns the state its shadow casters were resolved from, in
`ShadowInstanceState` next to its scene registration. The entry holds value
stamps (transform, bounds, mesh, mesh instance, skeleton, material override and
overlay, surface material fingerprint, layer mask, double-sided flag), the caster
slots, and the marks that say a conversion is pending or a pool range was
released.

The candidate pass compares values instead of the dirty serial, because the
setters raise the serial for a repeated write of a value the instance already
had. An unchanged instance touches its casters and nothing else.

Change sources, and who reports them:

| Change | Reported by |
|---|---|
| Transform, visibility, layer mask, flags | the instance stamps |
| Material of a surface | the version of the material, read once per frame per registered material |
| Surface data updated in place, surface added, removed or cleared | the change window of `MeshStorage`, read once per frame with a cursor |
| Pool conversion completed | the pending mark of the entry |
| Pooled range released | the release window of the pool, with a serial table and an epoch |

## What It Measures

Benchmark scene, GPU scene path, MSAA off, 400 warm-up frames:

| Segment | Before | After |
|---|---:|---:|
| `Shadow: Candidate Pass` | 3.476 ms | 1.332 ms |
| `Shadow: GPU Setup` | 1.025 ms | 0.199 ms |
| Total CPU per frame | 10.88 ms | 7.66 ms |

`draws=48`, `gpu_casters=2803` and `cpu_fallback_draws=48` are unchanged between
the two versions.

`Shadow: GPU Setup` fell because the caster list is emitted in caster store index
order, so it is identical between two frames of a scene in which nothing changed,
and the GPU metadata is reused instead of rebuilt.

Details and the full run table are in
`docs/benchmarks/shadow_incremental_performance.md`.

## Switches

| Variable | Effect |
|---|---|
| `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0` | resolves every entry again through the same code path, the "before" of the change |
| `CUSTOM_RENDERER_SHADOW_INCREMENTAL_SELFTEST=1` | resolves every candidate a second time and compares the slots, the eligibility and the semantic fields of the caster records |
| `CUSTOM_RENDERER_SHADOW_COMPARE_CANDIDATES=1` | builds the engine candidate list both ways and compares them |
| `CUSTOM_RENDERER_SHADOW_WATCH_INSTANCE=<id>` | prints the `ensure_surface()` result of every surface of one instance |
| `CUSTOM_RENDERER_SHADOW_WATCH_WINDOWS=1` | prints every frame in which the change window or the release table names a mesh |
| `CUSTOM_RENDERER_SHADOW_NO_REUSE=1` | rebuilds the GPU metadata every frame and recomputes the cull result instead of reusing either, the control of the depth comparison |
| `CUSTOM_RENDERER_TEST_SKIP_TRANSFORM_STAMP=all` | treats the transform stamp as equal, the negative control of the self-test |

## What Is Still Open

- The release path of an entry is exercised by `shadow_invalidation_test.gd
  --release-event=1`, whose four phases are a clear at frame 30, a re-add at 35, a
  vertex region at 40, and hide at 45 with a clear at 50 and a new surface at 55.
  `release=` rises on frames 20 and 22 of that run, and the log of
  `CUSTOM_RENDERER_SHADOW_WATCH_WINDOWS=1` says what they are: mesh 10 is in both
  the change window and the release table, with the published serial of its mesh
  going from 1 to 2, which is the range the pool held provisionally being released
  when the conversion of that surface completes.

  The fixture events themselves produce no resolution with that reason. Around the
  clear at frame 30 the counters of the diagnostics read `transform=2` and
  `mesh_data=0`, and `mesh_data` and `recycled` stay zero through frames 26 to 44,
  so the instances are resolved again on those frames for the transform stamp and
  not for the surface that went away.

  A run with `CUSTOM_RENDERER_GEOMETRY_VERTEX_BUDGET_MIB=1` and
  `CUSTOM_RENDERER_GEOMETRY_INDEX_BUDGET_MIB=1` on `gpu_scene_matrix` leaves
  `gpu_casters=0` with `gpu_reason=gpu_culling_unavailable` and
  `cpu_fallback_draws=134688`: a surface the budget cannot hold falls back to the
  per item path and the scene still draws, which is the behaviour 2.17 depends on.

### Control Runs Against the CPU Reference

`CUSTOM_RENDERER_DISABLE_GPU_SHADOW_CULLING=1` does not produce the same depth
texture as either GPU path. Two control runs place the difference before this
change:

| Run | Positional atlas | Directional atlas |
|---|---|---|
| Current tree | 1,064,819 of 16,777,216 texels differ (6.347%), max delta 52251 | 5,492,294 (32.737%), max delta 45533 |
| Current tree, `CUSTOM_RENDERER_SHADOW_NO_REUSE=1` | byte identical to the baseline | byte identical to the baseline |
| Baseline `ab2f43c44f` (before this change) | 1,064,819 (6.347%), max delta 52251 | 5,492,294 (32.737%), max delta 45533 |

The baseline in that table is `ab2f43c44f`, the commit before this change. With the
reuse of the metadata and of the cull result switched off, the current tree
produces byte identical depth to that baseline, and the baseline differs from the
CPU reference by the same number of pixels and the same maximum delta. The reuse therefore does
not change the result: a scene that does not move produces the same depth with and
without it, and a case that moves once and then stops does as well
(`--case=jump`, 6 of 6 files). What remains is a property of the reference path,
and it is recorded here rather than attributed to this change.

## Verification Records

Each task whose completion depends on a measurement, with the run that produced
it. Every run used a fixed frame rate and the self-test off unless the row says
otherwise.

| Task | Run | What it showed |
|---|---|---|
| 2.4 | benchmark scene | the candidate map is cleared per frame: `new=` on the first frame only, `hits=2221` steady, no entry survives a frame boundary |
| 2.6 | `gpu_scene_matrix` with the material list of the frame left empty by a temporary edit | the self-test reports `field=pipeline_class` three times, which is the cull mode change of the probe; with the edit reverted it reports nothing |
| 2.12 | benchmark scene | `Build Shadow Views` 0.090 to 0.081 ms and `Shadow: Candidate Pass` 1.356 to 1.341 ms when the marker moved before the registry and the window |
| 2.14 | `gpu_scene_matrix`, a scene with a shadow casting light and a converting mesh in the main view | no null dereference: the conversion loop is guarded and the scene runs to its last frame |
| 3.2 | benchmark scene | the cull result is reused on 446 of 447 frames (`rebuilds=1`) |
| 3.3 | `shadow_static_probe`, 120 frames | `rebuilds` reaches 2 and stays there for the remaining 117 frames; the second is a surface that finishes converting |
| 4.2 | `gpu_scene_matrix`, `CUSTOM_RENDERER_SCENE_SHADOW_COPY=1` | the path without the handoff still fills the per pass arrays: `draws=96`, `gpu_casters=2804`, `cpu_fallback_draws=96`; the two candidate lists are equal (`built=2223 reference=2223 only_reference=0 only_built=0`) |

The depth comparisons are in `docs/benchmarks/shadow_incremental_performance.md`:
72 of 72 files identical between the incremental path and the forced full
resolution across the twelve cases of 5.1.
