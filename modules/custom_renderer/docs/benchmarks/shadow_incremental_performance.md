# Shadow Incremental Baseline

Measured before the `incremental-shadow-update` change, so the numbers below are
the state the change would have to improve.

Scene: Bistro orthographic view, GPU scene path, 1,280x720, MSAA off, 400
warm-up frames, 120 measured frames, one run. 2,025 visible surface instances,
882 registered instances, 1,443 records.

## Segments

Markers sit at the head of the segment they name, so a row covers from its own
marker to the next one.

| Segment (cpu_msec) | Value | Covers |
|---|---:|---|
| `Shadow: Candidate Pass` | **3.274** | candidate block up to `Filter Shadow Draws` |
| `Shadow: GPU Setup` | **1.013** | caster store commit up to `Record Shadow Views` |
| `Filter Shadow Draws` | 0.067 | the filter stage only |
| `Build Shadow Views` | 0.080 | the head of the view build |
| `Shadow Pool Filter` | 0.924 | pool filter |
| `Shadow Pool Query` | 0.180 | pool query |
| `Shadow Render` | 0.175 | recording the shadow views |
| `Record Shadow Views` | 0.645 | scene shadow passthrough |

| GPU timestamp (gpu_msec) | Value |
|---|---:|
| `Record Shadow Views` | 1.267 |
| `Deferred Shadow Sampling` | 0.595 |
| `Upload Deferred Shadows` | 0.042 |
| `Shadow: GPU Setup` | 0.033 |

## Marker Placement Is Verified

Each segment was made about a millisecond slower through
`CUSTOM_RENDERER_PROFILE_SPIN=<segment>` and only its own row grew:

| Spun segment | Row that grew | Delta |
|---|---|---:|
| `InstanceLoop` | `Collect: Instance Loop` | +1.00 |
| `MaterialRefresh` | `Collect: Material Refresh` | +1.01 |
| `SceneCommit` | `Collect: Scene Commit` | +1.00 |
| `GeometryPoolEnd` | `Collect: Geometry Pool End` | +1.16 |
| `CandidatePass` | `Shadow: Candidate Pass` | +1.13 |

The first attempt put the `CandidatePass` spin before `Shadow: GPU Setup`, which
made `Filter Shadow Draws` grow instead: the candidate block ends at the
`Filter Shadow Draws` marker, not at the GPU setup marker. That is the reason
this check exists.

## A Diagnostics Line From A Measured Frame

```
[CustomShadow] views=24 directional=0 cube=24 dual_paraboloid=0 spot=0
instances=53328 draws=48 skipped=0 opaque=48 ... gpu_path=1 gpu_casters=2803
gpu_accepted=12154 gpu_rejected=55118 gpu_cull_usec=32 gpu_shadow_usec=1246
positional_lights=4 faces=24 rendered_faces=24 ... cache=hits=2222 misses=0
caster_active=2803 caster_free=13581 caster_stale=0
view_usec=3927 primary_view_usec=17 reuse_view_usec=47
gpu_setup_usec=1032 submit_usec=665 cpu_usec=5624
```

## Why The List Cache Is Not Reused

`cache=hits=<n> misses=<n>` is written at the end of the rebuild branch, and the
reuse path writes `instances=reused`. `hits=2222 misses=0` therefore means the
rebuild branch ran on every measured frame and every candidate took its cached
path inside it.

`instances=53328` is a counter summed over the 24 views, not a loop count.

| Counter (per frame) | Value |
|---|---:|
| `revision_rise` | 0 |
| `dirty_marks` | 0 |
| `transform_calls` | 0 |
| `transform_unchanged` | 0 |
| `order_changed` | **1** |
| `membership_changed` | **0** |
| `reuse` | `hits=2222 misses=0` |

The global revision does not move, no instance is marked dirty and no transform
is written, so the reuse condition does not fail on the revision, the candidate
count or the membership of the list: an order independent hash of the candidate
set matches the cached one.

It fails on the ordered signature. The shadow candidate list is a paged array,
and its order differs between frames even when the set is identical, so
`candidate_signature` changes every frame and the whole-list reuse is never
taken.

**The source is the order of the candidate list, not a dirty instance.**

## What This Means For The Change

The proposal expected a dirty instance to invalidate the list. No instance is
dirty: the list is rebuilt because its order is not stable. Per-instance state
still fits, because the candidate pass of `design.md` compares stamps per
instance and never hashes the list, so it is insensitive to the order. The cost
to remove is the 2,222 per-instance checks of the rebuild branch plus the 2,222
hash mixes of the signature loop, not a re-resolution of anything.

## Not Measured

- How many candidates the rebuild branch resolved rather than took from cache:
  `misses=0` says none, so the branch only walks.
- The share of `Shadow: Candidate Pass` that is the signature loop and the share
  that is the per-instance check. Splitting the segment is part of task 2.9.

## After The Candidate Pass

Same scene and settings, one run each.

| Configuration | `Shadow: Candidate Pass` | `Shadow: GPU Setup` | Total CPU |
|---|---:|---:|---:|
| Before, per-instance cache and seeding | 3.476 | 1.025 | 10.74 |
| `CUSTOM_RENDERER_SHADOW_INCREMENTAL=0`, full resolve | 9.703 | 0.985 | 18.5 |
| Incremental candidate pass | **1.228** | 1.008 | **8.59** |

`draws=48`, `gpu_casters=2803` and `cpu_fallback_draws=48` are unchanged between
all three, and `hits=2222 misses=0 new=0 transform=0 mesh=0 mesh_instance=0
material=0 flags=0 dependency=0 slots=0 recycled=0 forced=0` on the incremental
path: nothing was resolved again in the measured frames.

## Where The Remaining 1.2 ms Is

| Probe | `Shadow: Candidate Pass` |
|---|---:|
| Full pass | 1.208 |
| Slot validation, `is_record_current`, `touch_caster` and the two pushes skipped | 1.184 |

The slot work is 0.024 ms. The rest is the stamp comparison over 2,222
candidates, 0.54 us each. That is a cache miss figure, not an arithmetic one: a
candidate touches the instance, its transform, its AABB, its RIDs and its three
vectors, which land on four to five cache lines each.

The acceptance target of 0.2 ms is 90 ns per candidate, which the scattered entry
cannot reach. Reaching it needs the stamps of all candidates in one contiguous
array that the pass walks in order, while the entry stays owned by the instance
for the resolve path.

## Final Segment Values

| Segment | Before | After |
|---|---:|---:|
| `Shadow: Candidate Pass` | 3.476 | 1.332 |
| `Shadow: GPU Setup` | 1.025 | 0.199 |
| `Record Shadow Views` | 0.640 | 0.656 |
| Total CPU per frame | 10.88 | 7.66 |

The caster list is emitted in caster store index order, which keeps the list equal
between two frames of a scene in which nothing changed: the hash of the list was
`1a68231061886a72` on all 447 measured frames of the benchmark scene. That is what
lets the GPU metadata be reused instead of rebuilt, which is where the 0.82 ms of
`Shadow: GPU Setup` went.

## What Is Still Open

- The release path of an entry is exercised by `shadow_invalidation_test.gd
  --release-event=1`, whose four phases are a clear at frame 30, a re-add at 35, a
  vertex region at 40, and hide at 45 with a clear at 50 and a new surface at 55.
  `release=` rises on frames 20 and 22, which the window log identifies as the
  range the pool held provisionally being released when the conversion of that
  surface completes. The fixture events themselves produce no resolution with
  that reason: around the clear the counters read `transform=2` and
  `mesh_data=0`, and `mesh_data` and `recycled` stay zero from frame 26 to 44.
- The remaining 1.35 ms of the candidate pass is the scattered read of the
  per-instance entry, which the separate `compact-shadow-heads` change addresses.

## Shadow Depth Comparison

One run per configuration with `CUSTOM_RENDERER_SHADOW_DEPTH_DUMP`, dump frame 100,
fixed 60 FPS, self-test off.

| Case | Files | Incremental == full | CPU reference == incremental |
|---|---|---|---|
| Moving caster, directional CSM | 6 | 6 / 6 | 0 / 6 |
| Moving light | 2 | 2 / 2 | 2 / 2 |
| Static probe, positional atlas | 1 | 1 / 1 | 0 / 1 |

The incremental path and the forced full resolution produce byte identical depth
textures, which is the property this change has to hold.

The CPU reference path (`CUSTOM_RENDERER_DISABLE_GPU_SHADOW_CULLING=1`) differs on
the directional cascade textures only, and it differs the same way under the
forced full resolution, so the difference is in the reference path and not in the
incremental one.

The dual paraboloid and spot cases produce no dump: the dump returns when the
frame has no directional shadow texture, and those modes run without one.

## GPU Metadata Reuse

`rebuilds` in the diagnostics line counts the frames that built the GPU metadata
instead of reusing it.

| Scene | Frames | `rebuilds` |
|---|---|---|
| Benchmark | 447 | 1 (the first frame) |
| `shadow_static_probe` | 120 | 2 (the second when a surface finishes converting) |
| `gpu_scene_matrix` | 120 | 13 (each one a lifecycle event of the fixture) |

The first row is the acceptance of 3.3: a scene in which nothing changes builds
the metadata once and reuses it afterwards.

## Both Scene Paths

MSAA off, benchmark scene, 400 warm-up frames.

| Segment | GPU path | CPU path |
|---|---:|---:|
| `Shadow: Candidate Pass` | 1.332 | 1.331 |
| `Collect: Instance Loop` | 1.716 | 2.990 |
| `Record Shadow Views` | 0.630 | 0.639 |
| `Shadow Pool Query` | 0.923 | 0.918 |
| Total CPU per frame | 7.66 | 10.70 |

The candidate pass is the same work on both paths: the entry and the caster
store do not depend on which path feeds the geometry. The CPU path keeps its own
cost in the collect segments, which this change does not touch.

The rows for the CPU path are measured on the current tree only. The change
targets the GPU path, and the CPU path was not rebuilt from the parent commit to
record a before number.

## The 0.2 ms Target

The proposal estimated 0.2 ms for the candidate pass. The measured value is
1.332 ms. A reused candidate costs about 0.6 us because it reads about a dozen
cache lines across the instance, its data and its entry, and that is the floor of
this layout, not a regression. `compact-shadow-heads` is the change that targets
0.2 ms by packing the head of the entry into one cache line.

## 5.1 Case Coverage

One run per configuration with `CUSTOM_RENDERER_SHADOW_DEPTH_DUMP`, dump frame 45
(145 for `long_hidden`), fixed frame rate, self-test off. The scene holds the
directional cascades, an omni light in dual paraboloid mode, an omni light in cube
mode and a spot light, so each hash compares every view type of that case. The
pool converts the surfaces of the scene in frame 2, so the mutation at frame 20 and
the dump at frame 45 sit well inside the settled state.

| Case | Files | Incremental == full |
|---|---|---|
| Caster moves | 6 | 6 / 6 |
| Instance hidden and shown again | 6 | 6 / 6 |
| Material override changed | 6 | 6 / 6 |
| Surface material changed | 6 | 6 / 6 |
| Mesh reloaded | 6 | 6 / 6 |
| Mesh surface updated in place | 6 | 6 / 6 |
| Layer mask changed | 6 | 6 / 6 |
| Cast shadows switched off | 6 | 6 / 6 |
| Instance freed | 6 | 6 / 6 |
| Instance made hidden | 6 | 6 / 6 |
| Instance changed while hidden, then shown | 6 | 6 / 6 |
| Stops casting shadows for 120 frames and returns | 6 | 6 / 6 |

72 of 72 depth files are byte identical between the incremental path and the
forced full resolution, which is stronger than the image tolerance the task asks
for.

The CPU reference path (`CUSTOM_RENDERER_DISABLE_GPU_SHADOW_CULLING=1`) matches the
incremental hash in one case of twelve (the surface material change). Its
difference in the other cases is the one recorded above: the reference path
differs from both GPU paths, under the incremental and the forced full resolution
alike, so it is a property of the reference path.

`shadow_static_probe` creates its nodes in `_ready()`; the pool converts them in
the frame they first become candidates, so from frame 2 the scene reports
`gpu_casters=6` and `gpu_reason=selected`. A snapshot of the first frame shows
`no_gpu_casters`, which is only the state before that conversion.
