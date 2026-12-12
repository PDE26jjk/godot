# Clustered frame architecture integration report

This report records the first integration checkpoint. The subsequent
[device capability report](frame_engine_capabilities.md) supersedes the
engine scope and budget decisions below.

Tested on 2026-12-12 with the Windows x86-64 development editor, Vulkan,
RTX 3070 Laptop GPU, Ryzen 7 5800H, 1280 x 720 and MSAA disabled. The final
module sources correspond to `dca1d3e309`. The generated executable version
still identifies `ed75bf402`. Ninja rebuilt the affected module objects and
linked both binaries. All 46 module targets were present. Two subsequent
Rider wrapper runs compiled and linked nothing.

## Frame ownership and preparation

The renderer hands the adapter the host and a viewport-owned history and
graph. The registry collects frame inputs before camera and GPU uploads.
`prepare_resources` runs inside the view and outside graph declaration timing.
The dump reports `prepare_usec` separately. Features publish bindings before
declaring passes. Explicit edges and anchors determine execution order.

The GPU scene store owns registrations, visible entries, material maps and
release bookkeeping. The adapter composes the registry and owners. Draw,
lighting and surface resources are passed to built-in features by constructor.
Surface routing still needs the broadest resource interface. No feature holds
a strategy reference. Extension factories register at module startup.

The inspector reports CPU recording time. GPU timestamps mark list boundaries.
Adjacent passes may opt into merging compatible transient color targets.
Select each pipeline for the compiled framebuffer format and subpass index.
Separate recording is the default. Merging does not cross anchors or support
depth, mid-group clears or sampled attachment reads.

## Reproduction

Use [the Rider procedure](../frame_architecture_execution.md#2-build-procedure).
Run each configuration in a fresh shell. Leave diagnostics off for timing.

```powershell
Set-Location R:\git\godot\modules\custom_renderer
$exe = 'R:\git\godot\bin\godot.windows.editor.dev.x86_64.console.exe'
$project = 'R:\git\godot_projects\orthographic-1'
$out = Join-Path 'R:\Temp' ('frame_check_' + (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Path $out
node --test .\benchmarks\benchmark_runner.test.mjs
node .\benchmarks\run_direct_path_benchmark.mjs `
  --godot $exe --project $project --output "$out\bench" `
  --width 1280 --height 720 --msaa 0 --runs 3 --warmup 300 --frames 120
```

For diagnostic runs, set the same `$exe`, `$project` and `$out` variables.

```powershell
$env:CUSTOM_RENDERER_GRAPH_VALIDATE = '1'
$env:CUSTOM_RENDERER_GRAPH_DUMP = "$out\cpu"
$env:CUSTOM_RENDERER_GRAPH_DUMP_FRAMES = (1..90 -join ',')
$env:CUSTOM_RENDERER_GRAPH_SELFTEST = '1'
& $exe --headless --path $project --quit
$env:CUSTOM_RENDERER_GRAPH_SELFTEST = '0'
$env:CUSTOM_RENDERER_GRAPH_DEVICE_TEST = '1'
$env:CUSTOM_RENDERER_GRAPH_DUMP = "$out\device"
$env:CUSTOM_RENDERER_TEST_OUTPUT = "$out\material.png"
& $exe --path $project --rendering-method custom_clustered --rendering-driver vulkan `
  --resolution 1280x720 --disable-vsync --audio-driver Dummy `
  res://tests/forward_material_compatibility_fixture.tscn
```

Use `CUSTOM_RENDERER_TEMPORAL_STAND_IN=1` for the development-only test
feature. It publishes a sixth G-buffer output, updates two of 16 coefficients
per engine frame, alternates projection jitter and accumulates an RGBA16F
texture. Both lighting paths consume the published texture. A skipped writer
or resize invalidates the previous sample.

## Verification

- Two color subpasses produced the same bytes as two draw lists. Both
  produced a red left half and green right half. The validator intentionally
  lists both writers.
- The ray probe used one BLAS and two TLAS objects. The matching and
  excluded masks returned the expected hit and miss payloads, 42 and 17.
- Indirect computation dispatched four items. Snapshot checks covered three
  mip levels, an external RGBA16F image and a sized external buffer.
- Pool handover exercised A, B, B on one allocation and checked invalidation
  and reuse of actual descriptor sets and framebuffers. Negative probes
  intentionally request a stale handle and an undeclared binding.
- All 43 sampled normal fixture and Bistro dumps had empty reports, fully
  executed schedules and `scene_owners_closed=true` at Present.
- `CUSTOM_RENDERER_GRAPH_TEST_FAILURE` values `strategy`, `prepare`,
  `reflection_probe` and `backend` exercised early exits in the development
  build. The latter two simulate the condition. `cycle` reported both
  pass names with zero scheduled and executed passes.
- Bistro frame 350 had zero deferred draw items, 882 visible GPU instances,
  24 shadow views and 11 executed passes. Disabling shadows left ten passes
  and a reason for skipping Shadow Maps. Temporal mode added a compute pass.
- `CUSTOM_RENDERER_TEST_EDITOR_OVERLAYS=1` exercised compatibility after
  transparency. This does not cover interactive editor controls. Protect
  `res://renders/ts_capture.png` before running the transparent fixture,
  which uses a fixed output path.

| Fixture | SHA-256 with the temporal feature disabled |
| --- | --- |
| Skinned, frame 90 | `dbdf6bc4e7244376203e06df9ee37bd7e2413deb6ebc4beef50cd4ef7e374766` |
| Compatibility | `445a78a665fdc85223f07a16a9ada966f4c9bf8372754cd742d82fa66d903e20` |
| Transparent, frame 8 | `0a219633092d54e6d4657a561286affe747774dab7494f8f71f3acb9cd1fb51f` |

## RenderDoc cross-check

A development capture of the temporal material fixture had 75 events and
nine draws. Event 72 used six color targets and depth. The additional target,
`temporal_albedo`, had RID `000005470000003d`. The compute shader sampled it
and wrote `0000059600000041`. The fragment shader at event 91 consumed
the same RID through set 1, binding 0. The frame 153 dump recorded both
RIDs and the cache buffer `0000057800000028`. Replay reported no high-severity
messages. These identifiers are capture-specific.

## Performance

The runner kept exact structural equality. Six shadow timing fields remain
in samples and no longer participate in equality. An instance waits for its
pending conversions before persisting its GPU registration. This prevents
worker completion order from permanently selecting a partial set of surfaces.
The six final processes produced identical structural counters and matched the
second historical Bistro baseline image
(`f4dc79ca054edef85bef05d30c0df835ec9a040d15d73ee98888412aac235892`).

| Run | CPU median (ms) | CPU p95 (ms) | GPU median (ms) | GPU p95 (ms) |
| --- | ---: | ---: | ---: | ---: |
| A1 | 7.482 | 7.976 | 3.347 | 3.745 |
| A2 | 7.479 | 8.013 | 3.287 | 3.671 |
| A3 | 7.564 | 8.347 | 3.425 | 3.803 |
| B1 | 7.454 | 7.899 | 3.253 | 3.649 |
| B2 | 7.591 | 10.303 | 3.615 | 4.052 |
| B3 | 7.491 | 8.121 | 3.345 | 3.779 |

Graph declaration plus compilation across 720 samples measured 47 us median,
66 us p95, 89 us p99 and 148 us maximum. Five samples exceeded 100 us.
The exact per-frame requirement remains open. Earlier runs occasionally
logged a Jolt shutdown assertion. It was absent from the final six runs.
The local Vulkan loader reports missing layer manifests.

## Review items

- Validation covers graph lookups, generation-aware descriptors, attachments
  and explicit binding checks in built-in callbacks. A future callback could
  still invoke RenderingDevice directly. Comprehensive interception needs
  an engine-side observation boundary.
- The engine exposes `draw_list_switch_to_next_pass()`. Deprecated
  `draw_list_begin_split()` returns `ERR_UNAVAILABLE`. RenderingDevice
  initializes the graph with zero secondary command buffers and supplies
  the main family as the secondary family. An actual compute queue, submission
  dependencies and a thread-safe recording API require engine work.
- The original command-order language should account for UPDATE before shadows
  and cluster construction at PRE_OPAQUE. Simulation tests check fixed-size
  ticks with carried remainder across unequal frame durations.
- The execution plan defers placed resources, mesh shaders and bindless indexing.
