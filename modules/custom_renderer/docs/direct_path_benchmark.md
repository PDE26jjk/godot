# Direct Path Performance Benchmark

This benchmark measures the accepted custom base-color direct path before
pipeline caching, batching or warmup changes.

## Configuration

The default configuration is in
`benchmarks/direct_path_benchmark_config.json`:

- Vulkan with `custom_base_color`
- 1280x720
- MSAA 4x
- 300 warmup frames
- 120 measured frames
- Three repeated process runs
- 40 percent cross-process stability threshold
- Offscreen `SubViewport` rendering

The benchmark window is moved offscreen, marked non-focusable and set to pass
all mouse input through. It does not use editor or keyboard/mouse automation.

The current benchmark includes the `CR: Resolve Pipelines` stage and pipeline
cache identity, wait, eviction, failure, device-cache and draw-list violation
counters.

## Command

From the module directory:

```powershell
node .\benchmarks\run_direct_path_benchmark.mjs
```

Useful overrides:

```powershell
node .\benchmarks\run_direct_path_benchmark.mjs `
  --output R:\Temp\direct_path_run `
  --warmup 300 `
  --frames 120 `
  --runs 3
```

The runner exits non-zero when configuration validation, process execution,
image capture, JSON generation, structural-counter comparison or report
generation fails.

Observed failure exit codes:

- `2`: invalid configuration or unsupported renderer/backend
- `3`: image capture, image write or structural-comparison failure
- `4`: JSON or Markdown writer failure

Failure paths do not leave a summary report that could be mistaken for a
successful baseline.

## Artifacts

Per-run raw samples and images are written below the test project's
`renders/benchmarks` directory. The stable summary is committed here:

- `docs/benchmarks/direct_path_baseline_summary.json`
- `docs/benchmarks/direct_path_baseline.md`

The JSON schema is
`benchmarks/direct_path_benchmark_result.schema.json`.

## Accepted Baseline

The accepted baseline has comparable engine, GPU, driver, scene and
configuration signatures. Structural counters are identical across all three
runs:

| Counter | Value |
|---|---:|
| Visible surfaces | 1977 |
| Opaque draws | 1407 |
| Transparent draws | 570 |
| Skinned draws | 2 |
| Pipeline binds | 1977 |
| Material binds | 1977 |
| Vertex-array binds | 1977 |
| Direct fallback draws | 1977 |
| Active pipeline cache entries | 3 |

Measured stability:

- CPU median variation: 2.39 percent
- GPU median variation: 25.21 percent
- Dominant CPU stage: `Collect Draw Items`, 2.579 ms median
- Dominant GPU stage: `Record BaseColor Pass`, 0.746 ms median

The cold and warm direct path performs one pipeline bind, one material bind,
one vertex-array bind and one draw submission per visible surface. Pipeline
cache hits are 1977 per measured frame; misses and creation requests are zero
after warmup.

## Reference Image

MSAA 4x SubViewport readback is unavailable in the current engine build.
Timing remains measured at MSAA 4x. After measurement, the benchmark disables
MSAA, renders two reference frames and records the image as `capture_msaa=0`
with `measurement_msaa=4`.

The reference image is byte-identical to the same fixed scene captured without
benchmark mode at the same MSAA setting.

## RenderDoc Reference

The reference capture uses the benchmark scene after warmup:

```powershell
$env:CUSTOM_RENDERER_BENCHMARK = "1"
$env:CUSTOM_RENDERER_BENCHMARK_WARMUP = "300"
$env:CUSTOM_RENDERER_BENCHMARK_FRAMES = "120"
$env:CUSTOM_RENDERER_BENCHMARK_OUTPUT_JSON = "R:/Temp/renderdoc_run.json"
$env:CUSTOM_RENDERER_BENCHMARK_OUTPUT_REPORT = "R:/Temp/renderdoc_run.md"
$env:CUSTOM_RENDERER_BENCHMARK_OUTPUT_IMAGE = "R:/Temp/renderdoc_run.png"
$arguments = "--path R:\git\godot_projects\orthographic-1 --rendering-method custom_base_color --rendering-driver vulkan --resolution 1280x720 --position -32000,-32000 --disable-vsync --audio-driver Dummy res://tests/direct_path_benchmark.tscn"

R:\git\renderdoc-mcp\build\renderdoc-cli.exe capture `
  R:\git\godot\bin\godot.windows.editor.dev.x86_64.exe `
  -w R:\Temp\direct_path_renderdoc_work `
  -a $arguments `
  -d 350 `
  -o R:\Temp\direct_path_baseline.rdc
```

Accepted capture summary:

- Vulkan, not degraded
- 2083 events
- 1979 total draws
- Custom color pass: 1977 draws, 997256 triangles, 1280x720
- Tonemap: one draw
- Final presentation: one draw
- Custom color target: `R16G16B16A16_FLOAT`
- Depth target: `D32S8`
- Shaders: vertex `41329`, fragment `41330`

The exported custom color target at event 9959 is non-black and matches the
fixed scene reference. The `.rdc`, PNG exports and per-run samples remain
outside the repository.
