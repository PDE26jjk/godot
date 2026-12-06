# GPU Scene Performance

Measured on 2026-12-06 with the Windows editor development build, Vulkan,
`benchmarks/run_direct_path_benchmark.mjs --runs 1 --msaa 0`.

MSAA has to be off: `_ensure_deferred_targets()` accepts only
`TEXTURE_SAMPLES_1`, so the default configuration of the benchmark (`msaa: 4`)
runs the base-color path and fails the fixture check for `Build Light Clusters`
on both paths. That is not caused by this change.

## CPU Stage Times

Bistro orthogonal view, 1,280x720, 2,025 visible surfaces. Median of the measured
frames, one run per path.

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

- `Record Opaque Surface Pass` collapses because 1,441 per-surface submissions
  become 18 group submissions.
- The compute pass that writes the commands costs about 0.43 ms of GPU time
  (`Scene Commands GPU End` minus `Scene Commands GPU Begin`).
- `Collect Draw Items` falls by only 1.1 ms: the remaining time is the instance
  scan, the 583 transparent and ineligible draw items, and the material refresh.

## Counters

| Counter | Value |
|---|---:|
| `scene_registered_instances` | 882 |
| `scene_registered_records` | 1,439 |
| `scene_drawn_records` | 1,439 |
| `scene_group_count` | 18 |
| `scene_registrations` | 0 |
| `scene_overflows` | 0 |
| `visual surfaces` (`draw_items` + entry records) | 586 + 1,439 = 2,025 |

`scene_drawn_records` is read back asynchronously from the count buffer and only
while `CUSTOM_RENDERER_GPU_SCENE_STATISTICS=1`; it equals the registered records,
so every record produces exactly one command.

## Warm-up

The pool converts geometry with a per-frame completion budget. At startup the
whole scene is queued, which stretched the warm-up over hundreds of frames, and
the shadow views could not reuse anything while the caster set changed on every
frame: `Record Shadow Views` measured 131.8 ms against 0.68 ms in steady state.

| Measurement | Before | After |
|---|---:|---:|
| Warm-up frame, total CPU | 149.5 ms | 11.2 ms |
| 120 frames of the main scene | 23,742 ms | 10,736 ms |

Two changes, both covered in `docs/gpu-driven-scene-culling.md`:

- the pool uses 4 ms and 128 jobs for the first 240 frames;
- the shadow views update every 4th frame while the pool still converts.

The warm-up measurements have to be taken on the CPU stage timings, not on the
wall clock of a single run, because the first frames also pay for pipeline and
material page creation.
