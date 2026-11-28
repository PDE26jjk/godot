# Clustered Deferred Lighting

This document records the first runnable clustered-deferred vertical slice. The
full change remains in progress; the limitations below are intentional and are
not presented as completed requirements.

## Current Pipeline

Opaque pooled geometry writes a single-sample surface representation and is
resolved by a full-screen physically based lighting pass. The color surface
uses 24 bytes per pixel:

| Attachment | Format | Contents |
|---|---|---|
| World position | `R16G16B16A16_SFLOAT` | World-space position |
| Normal and roughness | `R8G8B8A8_UNORM` | Encoded shading normal and roughness |
| Base color | `R8G8B8A8_UNORM` | Material base color |
| Material | `R8G8B8A8_UNORM` | Metallic response, AO, and surface coverage |
| Emission | `R8G8B8A8_UNORM` | Dynamic emission |

The surface framebuffer shares the engine scene depth attachment. This lets
the opaque surface pass establish depth for deferred lighting, transparent
forward fallback, and direct fallback without a depth copy.

The deferred strategy is enabled by default when the renderer method is
`custom_base_color`. Set `CUSTOM_RENDERER_DEFERRED=0` to retain the previous
base-color path for comparison.

## Input Contract

Canonical geometry version 2 uses a 32-byte vertex:

```text
float32x3 POSITION
int8x4    NORMAL
int8x4    TANGENT_AND_HANDEDNESS
float32x2 UV1
uint8x4   PADDING
```

Material record version 2 contains base color, emission, roughness, metallic,
AO, alpha-scissor threshold, sampler metadata, and channel-enable flags.
Albedo uses the existing texture-page pool. Normal, roughness, metallic, AO,
and emission textures are bound directly per material in this slice.

Pipeline identity includes the material cull mode. Back-face culling is the
default; front-face culling and disabled culling are separate pipeline and
batch-group keys. Only materials explicitly marked double-sided have culling
disabled.

## Lighting Conversion

Light records follow the Forward+ data path:

- light colors are converted from sRGB to linear;
- non-physical light units receive the Forward+ `pi` energy compensation;
- physical units apply light intensity and the same directional, omni, and
  spot normalization factors;
- camera exposure normalization is applied when camera attributes exist;
- omni and spot range attenuation use the Forward+ attenuation exponent;
- spot cone falloff uses the forward-renderer angle and attenuation model.

Normal maps reconstruct tangent-space Z from XY, matching the Forward+ material
path instead of sampling the texture's blue channel directly. Differential
surfaces remain direct-lit by the real-time light list; VoxelGI and other
global-illumination terms are intentionally absent from this slice.

Direct specular uses the Forward+ Schlick-GGX BRDF:

- dielectric or metallic `F0`;
- the same `D_GGX` and `V_GGX` implementations;
- Filament-style Fresnel with the `f90` term;
- a 128 by 128 DFG integration texture for multiscatter energy compensation;
- the material `specular` parameter and per-light `specular_amount`;
- the material-selected metallic, roughness, and AO texture channels;
- Burley diffuse response before metallic and AO attenuation.

The DFG texture is generated at renderer initialization with the same
importance-sampled integration used by Forward+.

The controlled fixture `res://tests/pbr_metal_validation.tscn` renders four
fully metallic spheres with roughness values `0.08`, `0.22`, `0.45`, and
`0.72`. It uses a black environment and only real-time directional and omni
lights, allowing Forward+ and deferred direct-specular results to be compared
without indirect-light differences.

## Bistro Result

The reproducible scene inventory is in
`docs/benchmarks/clustered_deferred_scene_inventory.json`.

The fixed orthographic Bistro scene resolves:

- 1405 deferred opaque surfaces;
- 570 transparent surfaces on the ordered direct fallback;
- 2 skinned surfaces on the direct fallback;
- 5 active supported lights;
- 0 invalid batching indices.

Geometry conversion is asynchronous and continues through the direct fallback
until each canonical range is ready. Continuous editor redraw therefore warms
the scene over successive frames.

At 960 by 540, the corrected deferred capture has mean RGB
`(139.81, 120.26, 99.14)`. The same-camera Forward+ reference has mean RGB
`(149.94, 130.48, 113.62)`. The remaining difference is primarily the
VoxelGI/environment indirect contribution intentionally excluded from this
slice.

## Fallbacks

- Hardware MSAA viewports use the base-color path and emit a bounded
  diagnostic.
- Transparent surfaces do not write the opaque surface representation.
- Skinned and blend-shape geometry remain on the direct path.
- Unsupported source layouts remain on the direct path.
- Normal-mapped geometry without compatible normal and tangent data does not
  enter the deferred path.
- Device allocation or shader initialization failure disables deferred
  rendering and keeps the base-color strategy available.

Set `CUSTOM_RENDERER_DEFERRED_DEBUG` to inspect the shared surface description:

- `1`: albedo;
- `2`: shading normal;
- `3`: roughness, metallic, and AO;
- `4`: world position.
- `5`: final `F0`, including metallic albedo tint.

## Not Yet Implemented

- The light assignment stage is still an unclustered linear list. The
  16-by-16-by-32 tile builder, prefix sum, compact scatter, and global overflow
  lists remain pending.
- Deferred directional, point, and spot shadows are not sampled yet.
- Transparent and dynamic fallback surfaces do not yet receive the deferred
  light list.
- SMAA/FXAA selection and TAA diagnostics remain pending.
- Channel-page residency and the 1.5 GiB aggregate material budget remain
  pending.
- The surface-description boundary is not yet independent of the concrete
  G-buffer bindings.

## Verification

Incremental build:

```powershell
# Working directory: R:\git\godot
& R:\Tools\godot-ninja-rider-build.bat -j 16
```

Geometry and compressed-source self-test:

```powershell
$env:CUSTOM_RENDERER_GEOMETRY_POOL_SELFTEST = "1"
& R:\git\godot\bin\godot.windows.editor.dev.x86_64.console.exe `
  --path R:\git\godot_projects\orthographic-1 `
  --rendering-method custom_base_color `
  --rendering-driver vulkan `
  --resolution 320x180 `
  --position -32000,-32000 `
  --disable-vsync `
  --audio-driver Dummy `
  --quit-after 3 `
  res://main.tscn
```

Expected log:

```text
[BatchingGeometryPool] allocation, growth and delayed reuse self-test passed
```

The game capture can exercise deferred rendering and a mid-run viewport resize:

```powershell
& R:\git\godot\bin\godot.windows.editor.dev.x86_64.console.exe `
  --path R:\git\godot_projects\orthographic-1 `
  --rendering-method custom_base_color `
  --rendering-driver vulkan `
  --resolution 320x180 `
  --position -32000,-32000 `
  --disable-vsync `
  --audio-driver Dummy `
  res://tests/main_capture.tscn `
  -- --custom-renderer-main-capture `
  --capture-frames=60 `
  --capture-resize=640x360 `
  --capture-output=res://renders/clustered_deferred_capture.png
```
