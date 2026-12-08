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

The `Shadow Pool Filter` segment no longer exists: the filter of the shadow
candidates runs inside the whole scene query, so the timestamp that used to
separate it was removed. `Shadow Pool Query` remains, and it measures the query
itself: 0.918 ms on the CPU path and 0.919 ms on the GPU path (benchmark scene,
MSAA off, 400 warm-up frames, 120 measured frames on the GPU path).

| Stage (cpu_msec) | CPU path | GPU path |
|---|---:|---:|
| Shadow Pool Query | 0.918 | 0.919 |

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

## Full Baseline After The Validation Rewrite

MSAA off, 400 warm-up frames, 120 measured frames, one run per path, 2,025
visible surfaces, 882 registered instances, 1,443 registered records, 18 groups.

A profile stage is timed from its own marker to the next marker, so a marker
names the segment that starts at it. The first version of these rows placed all
three markers after the instance loop, which shifted every label by one segment;
the numbers below come from markers at the head of their segments.

| Stage (cpu_msec) | CPU path | GPU path | Delta |
|---|---:|---:|---:|
| Collect: Instance Loop | 2.750 | 1.575 | **-1.175** |
| Build Shadow Views | 3.381 | 3.315 | -0.066 |
| Filter Shadow Draws | 1.097 | 1.108 | +0.011 |
| Record Opaque Surface Pass | 1.059 | 0.006 | **-1.053** |
| Record Shadow Views | 0.635 | 0.629 | -0.006 |
| Record Transparent Lighting | 0.567 | 0.540 | -0.027 |
| Sort Draw Items | 0.520 | 0.128 | -0.392 |
| Build Indirect Groups | 0.466 | 0.209 | -0.257 |
| Resolve Pipelines | 0.394 | 0.109 | -0.285 |
| Initialize Shading Strategy | 0.289 | 0.175 | -0.114 |
| Collect: Scene Commit | - | 0.143 | +0.143 |
| Collect: Geometry Pool End | 0.643 | 0.647 | +0.004 |
| Collect: Material Refresh | - | 0.052 | +0.052 |
| Collect Draw Items | 0.005 | 0.125 | +0.120 |
| Record Scene Commands | - | 0.053 | +0.053 |
| Everything else | 1.360 | 1.016 | -0.344 |
| **Total** | **13.58** | **10.44** | **-3.14** |

The three segments split what the earlier table reported as one
`Collect Draw Items` number:

| Segment | CPU path | GPU path |
|---|---:|---:|
| Instance loop | 2.750 | 1.575 |
| Material refresh | - | 0.052 |
| Scene commit | - | 0.143 |
| Geometry pool end | 0.643 | 0.647 |

The material refresh is 0.052 ms, not the 0.858 ms an earlier reading claimed.
That row covered the store commit, the group table rebuild and
`geometry_pool->end_frame()` together; split up they are 0.143 ms and 0.647 ms.
The pool end of frame is the third largest CPU block on the GPU path.

## GPU Timestamps

| Marker (gpu_msec) | GPU path |
|---|---:|
| Record Shadow Views | 1.705 |
| Deferred Shadow Sampling | 0.646 |
| Record Scene Commands | 0.463 |
| Cluster Scatter | 0.268 |
| Cluster Count | 0.232 |
| Record Transparent Lighting | 0.192 |
| Upload Deferred Shadows | 0.047 |
| Filter Shadow Draws | 0.039 |
| Post Process + Tonemap | 0.020 |

## What The Next Step Should Attack

1. The shadow path: 3.315 + 1.108 + 0.940 + 0.629 = 5.99 ms of CPU, the largest
   block on both paths.
2. `Collect: Scene Commit` 0.143 ms and `Collect: Geometry Pool End` 0.647 ms:
   the pool end of frame is the larger half and the fixed cost to attack first.
3. The 576 transparent draw items still cost CPU per surface.

## The Duplicated Building Is Not In These Numbers

`main.tscn` holds two instances of the Bistro interior, `BistroInterior` and
`BistroInterior2`, 2,022 surfaces each, 4,048 in total. The benchmark reports
2,025 visible surfaces, so the camera frustum of the benchmark view excludes the
second copy: these numbers describe one building. Widening the benchmark camera
is a separate step; until then this table must not be read as the doubled scene.

## Counters

| Counter | Value |
|---|---:|
| `scene_registered_instances` | 882 |
| `scene_registered_records` | 1,443 |
| `scene_drawn_records` | 1,443 |
| `scene_group_count` | 18 |
| `scene_registrations` | 0 |
| `scene_overflows` | 0 |
| `visual surfaces` (`draw_items` + entry records) | 582 + 1,443 = 2,025 |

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
