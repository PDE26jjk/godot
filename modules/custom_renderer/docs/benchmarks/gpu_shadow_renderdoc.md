# GPU Shadow RenderDoc Validation

The current working tree was captured on 2026-11-28 using Vulkan and the
Windows editor development build. All five captures completed without
degraded replay and passed `assert-clean --min-severity high`.

## Capture Setup

- Viewport: 320x180.
- Shadow views remain dynamic during capture.
- RenderDoc capture delay: 300 frames.
- Each injected Godot process was closed by PID difference after capture.
- The lightweight test scene was run as the main scene of an isolated
  temporary Godot project.

## Captures

| Scenario | Events | Draws | Passes | Shadow Passes | Result |
|---|---:|---:|---:|---:|---|
| Directional, 4 cascades | 126 | 43 | 7 | 4 | pass |
| Omni cube | 142 | 41 | 10 | 6 | pass |
| Omni dual paraboloid | 94 | 23 | 5 | 2 | pass |
| Spot | 77 | 16 | 4 | 1 | pass |
| Mixed CPU/GPU | 103 | 25 | 12 | 6 | pass |
| Material matrix, GPU | 112 | 32 | 12 | 6 | pass |
| Material matrix, CPU reference | 91 | 32 | 10 | 6 | pass |

## Findings

- CSM renders four `CR: Shadow Depth` passes into a 4096x4096 D16 atlas with
  2048x2048 cascade viewports.
- Cube shadows render six passes into 512x512 D32 targets.
- Dual-paraboloid shadows render two passes into the shared positional atlas.
  The captured face viewport is `3071,1 1022x1022`.
- Spot shadows render one atlas pass with the `2048,0 1024x1024` viewport.
- Mixed capture contains CPU direct shadow draws and GPU indirect shadow draws
  in the same 512x512 D32 target. Direct shader IDs are `1454/1455` and
  indirect shader IDs are `1462/1463`.
- Material-matrix captures contain four shadow draws per face for opaque,
  alpha-scissor, alpha-hash, and alpha-depth-prepass surfaces. The instance
  uses double-sided shadow casting and the light uses reverse culling.
- The material-matrix CPU reference submits four direct draws per face. The GPU
  capture combines the opaque surface through indirect count with the three
  alpha variants through direct draws. Current direct shader IDs are
  `1457/1458`; indirect shader IDs are `1465/1466`.
- Indirect-count commands are present in every GPU shadow capture. The mixed
  capture contains direct draws without indirect-count submission in addition
  to the GPU indirect-count draws.
- No high-severity validation messages were reported.

Machine-readable capture details are in `gpu_shadow_renderdoc.json`.
