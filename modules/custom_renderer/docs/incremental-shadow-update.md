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
| `Shadow: Candidate Pass` | 3.476 ms | 1.347 ms |
| `Shadow: GPU Setup` | 1.025 ms | 0.203 ms |
| Total CPU per frame | 10.88 ms | 7.65 ms |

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
| `CUSTOM_RENDERER_TEST_SKIP_TRANSFORM_STAMP=all` | treats the transform stamp as equal, the negative control of the self-test |

## What Is Still Open

- The release path of an entry is exercised by `shadow_invalidation_test.gd
  --release-event=1`: an instance that owns a UV bearing `ArrayMesh` clears its
  surface in frame 30 and adds it again in frame 35. The pool releases the range
  and exactly one entry is resolved with that reason (`release=1`, not the 2222 of
  the whole list), which is the count the task asks for.
- The remaining 1.35 ms of the candidate pass is the scattered read of the
  per-instance entry: about four to five cache lines for each of 2,222
  candidates. A separate change, `compact-shadow-heads`, addresses it by packing
  the head of the state into one cache line.
- The CPU reference path of the depth comparison differs from the GPU paths on
  the directional cascades, under both the incremental and the forced full
  resolution, so it is a property of the reference path.
