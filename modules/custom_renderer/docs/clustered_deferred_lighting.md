# Clustered Deferred Lighting

This document records the current clustered-deferred implementation. Remaining
limitations are called out explicitly and are not presented as completed
requirements.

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

Opaque lighting consumes a 32 by 32 pixel by 32 slice cluster grid. A compute
builder emits conservative light footprints, counts affected cells, performs a
hierarchical device-side prefix sum, and scatters compact stable light slots.
Directional and screen-filling local lights use a bounded global list. Cell
capacity overflow moves the affected light to the global list; global-budget
failure switches the view to the unclustered correctness path.

Transparent and dynamic geometry use a clustered lit forward PBR shader with
the same material pages, light records, cluster lists, and shadow records as
the deferred path. Static transparent geometry is pooled into canonical
geometry pages. Consecutive transparent surfaces with the same ordering-safe
pipeline and geometry page are submitted through indirect draws, preserving
back-to-front order while reducing descriptor and draw submission overhead.

The deferred strategy is enabled by default when the renderer method is
`custom_clustered`. Set `CUSTOM_RENDERER_DEFERRED=0` to retain the previous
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

Material record version 4 contains base color, emission, roughness, metallic,
AO, alpha-scissor threshold, UV1 scale and offset, channel-enable flags, the
emission add/multiply operator, and packed page/layer placements for albedo,
normal, roughness, metallic, AO, and emission. A page and its layer together
use nine bits; three placements fit in each 32-bit word.

All six material texture channels use the shared page pool. Compatible 2D,
single-layer textures with matching sampled format, dimensions, mip count, and
sampler class share a page. Distinct textures receive distinct layers.
Revision changes, unsupported formats, render targets, and page-budget
exhaustion reject the affected material from the deferred page path and retain
the documented direct fallback. Source textures and allocated page arrays share
one 1.5 GiB aggregate budget, divided into 512 MiB for albedo, 768 MiB for
normal, 64 MiB for roughness/metallic/AO, and 192 MiB for emission.

StandardMaterial feature switches are authoritative even when their texture
slots remain assigned. Disabling emission, normal mapping, or ambient occlusion
removes that channel from the material record and from subsequent surface
submission. Clearing the texture is not required.

The complete Bistro scene uses 1,152,105,684 aggregate bytes: 436,238,544 source
bytes and 715,867,140 page bytes. Class usage is 492,152,052 albedo bytes,
654,315,200 normal bytes, 46,000 PBR bytes, and 5,592,432 emission bytes. All
1,405 static opaque surfaces enter deferred lighting with no material-budget
fallback after geometry residency warms.

Shared source textures or pages are charged to the first budget class that
admits them. The per-class values therefore describe conservative accounting
ownership rather than exclusive physical allocations.

This 1.5 GiB aggregate is a provisional guardrail for the current allocator,
not a target footprint. The fixed 32-layer page allocation accounts for most of
the gap between the approximately 416 MiB of unique compressed source textures
and the approximately 1.07 GiB total.

The Bistro source textures use DXT1/BC1 or DXT5/BC3 with complete mip chains.
The allocator currently reserves 10 pages with 32 layers each, so 187 resident
textures occupy 187 of 320 layers (58.4 percent), leaving 133 empty layers.
Proportionally compacting only used layers would reduce the approximate
683 MiB page allocation to approximately 399 MiB, a roughly 284 MiB bound.
Actual demand-sized pages also need dimension, format, fragmentation, and
mip-tail planning, so this figure is not a claimed final allocator footprint.

The source inventory counts 1,083 surfaces at 2048 by 2048 and 912 surfaces at
16 by 16, but it does not yet provide unique-texture histograms per channel.
Texture streaming, eviction, residency planning, source-RID sharing analysis,
and mip-tail streaming remain explicitly deferred to the follow-up change.

Metallic and AO channel masks are decoded from material uniforms. The
roughness channel is recovered from the generated StandardMaterial3D texture
sampler hint because material shader data may not be initialized when the
surface pass first resolves it. Material revisions invalidate the resolved
material cache when parameters or generated shader code change.

Sampler classes cover all six StandardMaterial3D filter modes with repeat
enabled or disabled. UV1 scale and offset are stored in material records and
applied consistently by direct, page, batch, and deferred surface shaders.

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

The deferred normal attachment uses octahedral encoding in RG, roughness in B,
and a coverage-safe spare channel in A. Lighting decodes it through the
replaceable `load_surface` boundary.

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
- 570 transparent surfaces on the ordered clustered forward path;
- 2 skinned surfaces on the clustered forward path;
- 5 active supported lights;
- 0 invalid batching indices.

The five Bistro lights produce three global entries, two local light entries,
50,400 local references, and a maximum of two references in one cell. The
clustered and forced-unclustered captures differ by less than `0.000003` on
the mean RGB channel value at 1280 by 720, within floating-point loop-order
noise. The transparent path uses 186 indirect submissions instead of 570
per-surface submissions. A representative 1280 by 720 capture measured about
6.8 ms total CPU and 13.2 ms GPU with the deferred, clustered forward, and
shadow paths enabled.

Directional CSM, point dual-paraboloid/cube data copied into the shared atlas,
and spot shadows are sampled with a 3 by 3 PCF kernel by default. Set
`CUSTOM_RENDERER_PCSS=1` for optional blocker-search penumbra filtering;
disabling the variable returns to the PCF path. Shadow records are
cleared only when the shared shadow manager removes a shadowed light, so
positional maps without a redraw remain sampleable. Positional deferred
records are reconstructed from persisted LightStorage state because
`render_shadows` lists redraw requests rather than every still-valid atlas
entry. Directional records require the corresponding cascade to exist in the
current `render_shadows` request. A directional shadow map cannot be reused
after its view matrix changes in another editor scene, and its light-instance
RID may survive the switch.
The Bistro shadow on/off comparison changes the mean RGB by approximately
`(11.36, 8.07, 3.23)`.

The ten-thousand-unshadowed-light stress scene reports 10,000 active records,
9,990 global lights, 10 local lights, 685,819 compact references, a maximum
cell count of 15, and no global fallback at 640 by 360. Cluster assignment
visits only each light's affected cells; there is no CPU or GPU all-lights by
all-cells loop.

Hot-path submission avoids clearing every cached geometry entry each frame.
Entries retain their last-used frame, and end-frame invalidation caches mesh
structure revisions per mesh instead of querying them per surface. Material
records use a frame-local key-to-index cache before payload construction, and
shadow caster validation compares stable-key arrays at their record indices
instead of performing two hash-map lookups per caster.

Material resolution is reused for the rest of the frame after its first
surface, avoiding repeated material-version queries and large value copies.
Static mesh-instance surface inputs are cached per instance and validated with
mesh revision, material, and surface generation, so transform-only changes
reuse the existing vertex array, index range, and pooled page. The scene
inventory contains one unique mesh per mesh instance, so frame-local mesh
descriptors were removed rather than persistently caching data without reuse.
The redundant frame-local instance-index table was also removed. Skinned and
blend-shape surfaces continue to query their active deformed version every
frame.

Cluster scatter accumulates its maximum reference count per light invocation
and publishes one global maximum update after the affected-cell loop. The count
path also reuses its footprint cell count instead of evaluating it twice.
Count and scatter split each light's unchanged footprint into 16 parallel
worker lanes before touching cells, preserving the original tile and
global-routing semantics while increasing GPU occupancy. The tile extent was
subsequently raised from 16 to 32 pixels after editor-main-scene profiling
showed a net reduction in cluster construction and lighting cost.
The tile size is uploaded through the shared camera uniform buffer and used by
the deferred and transparent-PBR cluster lookups; no lighting shader contains a
hard-coded pixel divisor.
Shadow diagnostics and memory budgets are resolved when the shadow renderer is
constructed rather than inside surface and view loops.

When the complete shadow instance-candidate signature and caster-record keys
remain valid, the frame-local GPU candidate table is retained without clearing
and reseeding it. Cache misses collect their new caster keys while constructing
surface draws instead of scanning the complete candidate table for each missed
instance. Caster last-use tracking uses direct stable-index slots and no longer
performs a hash-map lookup for each touched caster.

Light presence clearing now touches only allocated light-record slots instead
of clearing all 16,384 entries every frame. Batching instance, material, and
command records are marked with a per-frame dirty serial when written, so
commit no longer compares every present record and uploads only changed ranges.
Cluster diagnostics are read asynchronously instead of synchronously stalling
the preparation frame. In deferred lighting, range, spot-cone, and normal
visibility tests reject a light before shadow-map sampling.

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
- Transparent surfaces do not write the opaque surface representation and use
  the ordered clustered forward path.
- Skinned and blend-shape geometry use the clustered forward path when their
  normal and tangent inputs are compatible; otherwise they use the documented
  direct fallback.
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
- `22`: surface emission before direct lighting.

The aggregate backend and cluster summaries are emitted once after the first
non-empty frame. Set `CUSTOM_RENDERER_FRAME_STATISTICS=1` to opt into change
updates; updates are rate-limited to at most once per second. Camera culling
changes do not enable this logging by default.

## Not Yet Implemented

- Editor selection-box and transform-gizmo compatibility is not complete.
  Editor overlays currently lose unshaded, depth-test-disabled, on-top,
  point-size, billboard, vertex-color, and render-priority semantics. This is
  tracked by `renderer-editor-overlay-skinned-forward`.
- Skinned and blend-shape forward surfaces use MeshStorage's active deformed
  buffers and decode its packed octahedral axis/tangent vertex attribute. The
  forward shader exists in two variants for this reason: the pool layout reads
  SNORM normals and tangents, the packed layout decodes the axis and the tangent,
  and a draw picks the variant by where its vertices come from. A surface that is
  both deformed and transparent therefore takes the packed variant and keeps the
  blend state of its pipeline. The
  custom PBR path also converts authored albedo and emission colors to linear
  before writing material records. The fixed-phase image path and shadow
  revision checks are covered by the `skinned-deformation-consistency` change.
  Physical device reset and a renderer-process restart remain outside the
  current automated lifecycle evidence.
- Additive and mix blend modes are represented separately, but the additive
  fixture still needs an explicit image-tolerance check.
- StandardMaterial support remains a defined subset rather than the complete
  BaseMaterial3D feature set. Emission add/multiply and feature enable states
  for emission, normal mapping, and AO are supported. Normal-map strength,
  UV2-based emission/AO, AO light affect, clearcoat, anisotropy, rim,
  backlight, subsurface scattering/transmittance, height mapping, detail
  mapping, refraction, bent normals, and multi-pass material chains still need
  explicit compatibility work.
- TAA remains unavailable because the custom renderer has no motion-vector and
  history contract. Single-sample deferred result uses the engine-selected
  FXAA or SMAA post process; MSAA viewports use the documented fallback.
- The surface-description boundary is not yet independent of the concrete
  G-buffer bindings.
- Renderer device-reset, Debug-build, and fresh-capture validation are not
  complete enough to support final lifecycle acceptance.
- Texture streaming, demand-sized page arrays, page-layer utilization
  reporting, and per-channel unique-texture memory inventory are deferred to a
  follow-up change.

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
  --rendering-method custom_clustered `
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
  --rendering-method custom_clustered `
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
