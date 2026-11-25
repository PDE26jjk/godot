# Custom Pipeline Identity Cache

## Scope

`CustomPipelineCache` provides a deterministic runtime identity and scoped
cache for custom base-color graphics pipelines. It replaces the former cache
that only considered vertex format and primitive and cleared every pipeline
when the framebuffer changed.

## Identity Version 1

The runtime identity includes:

- Custom shader RID and semantic shader hash
- Full 64-bit framebuffer and vertex-format IDs
- Render-pass index
- Primitive type
- Complete rasterization state
- Complete multisample state
- Complete depth/stencil state
- Complete color-blend state
- Dynamic-state flags
- Multiview count
- Semantic vertex input mask
- Color, depth and VRS attachment state
- Specialization constants

Runtime shader, framebuffer and vertex-format IDs participate in equality and
hashing but are excluded from the persistent semantic representation.

The stable diagnostic representation has `schema=1` and contains the shader
source hash, semantic attachment formats, sample/view counts, render pass,
vertex layout, primitive, fixed-function state hashes, specialization hash and
dynamic-state flags. Its hash is deterministic across processes.

Identity self-test:

```powershell
$env:CUSTOM_RENDERER_PIPELINE_IDENTITY_SELFTEST = "1"
node .\benchmarks\run_direct_path_benchmark.mjs `
  --output R:\Temp\pipeline_identity_selftest `
  --runs 1 `
  --warmup 2 `
  --frames 5
```

The self-test verifies every semantic field changes the identity and stable
diagnostic, and every runtime-only field changes the identity without leaking
into the stable diagnostic.

## Creation Modes

Background creation is the default:

```powershell
$env:CUSTOM_RENDERER_PIPELINE_CREATION = "background"
```

It uses `PipelineHashMapRD` to deduplicate and execute pipeline creation on
`WorkerThreadPool`. Rendering resolves unique pipelines before opening the draw
list and records pre-draw wait separately from draw-list recording.

The synchronous diagnostic rollback is:

```powershell
$env:CUSTOM_RENDERER_PIPELINE_CREATION = "direct"
```

Both modes produce byte-identical reference images and identical structural
counts.

## Cache Bounds

The default cache limit is 64 identities. It can be diagnosed with:

```powershell
$env:CUSTOM_RENDERER_PIPELINE_CACHE_LIMIT = "2"
```

Eviction occurs at the frame boundary after `draw_list_end()`, so a pipeline
cannot be freed while the current frame still references it. The benchmark
reports the temporary frame size and the eviction count.

## Failure Tracking

Failed identities are recorded and are not submitted again in the same process.
The diagnostic failure switch is:

```powershell
$env:CUSTOM_RENDERER_PIPELINE_FORCE_FAILURE = "1"
```

In this mode the first failed requests occur during warmup. Measured frames
report zero cache misses and zero creation requests, with only failed-identity
reuse counters increasing.

## Draw-List Assertion

The strategy marks a draw list active from `draw_list_begin()` until
`draw_list_end()`. Any pipeline lookup or creation request during that interval
increments `pipeline_draw_list_violations` and emits an error. The accepted run
reports zero violations.

## Accepted Comparison

The post-cache benchmark uses the same 1280x720, MSAA 4x, 300 warmup, 120
measured, three-process configuration as the direct-path baseline.

| Metric | P0 direct baseline | Identity cache |
|---|---:|---:|
| CPU median run range | 5.366–5.495 ms | 5.075–5.162 ms |
| Dominant CPU stage | 2.579 ms | 2.316 ms |
| GPU median run range | 0.680–0.879 ms | 0.647–0.929 ms |
| Pipeline binds | 1977 | 1977 |
| Pipeline cache lookups | 1977 | 3 |
| Stable-frame cache hits | 1977 surface hits | 3 unique identity hits |
| Stable-frame misses | 0 | 0 |
| Draw-list violations | not tracked | 0 |
| Active pipelines | 3 | 3 |

The reference image hash remains:

```text
840D03EE3A6BBC6DEF2B52D83871C8C7EEFFEA0CD0D112D70A41A2461A8E6F08
```

Committed evidence:

- `docs/benchmarks/pipeline_identity_cache_summary.json`
- `docs/benchmarks/pipeline_identity_cache_report.md`

## Framebuffer and MSAA Reuse

After measurement, the benchmark switches the offscreen viewport from MSAA 4x
to no MSAA to capture its reference image. This creates three new identities
for the new framebuffer/sample combination while retaining the original three.
The post-capture cache size is 6 with zero evictions.

## Device Pipeline Cache

Godot's backend device pipeline cache remains enabled:

```text
enabled: true
uuid: a12e1222424436b1ea9f3748a65de4d2-driver-2605056000
```

Two independent Vulkan launches loaded the existing 1.4 MiB PSO cache. No
parallel device-cache file format is introduced. Vulkan does not expose
per-pipeline backend cache hit/miss counters through the current Godot API, so
those values are reported as unavailable rather than inferred.
