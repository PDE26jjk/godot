# Clustered Deferred Partial Acceptance Evidence

This document records measured evidence for the implemented paths. It is not a
claim that the complete change is accepted. Editor overlay compatibility,
skinned/blend-shape deformation-revision correctness, additive image tolerance,
surface-description independence, full lifecycle coverage, and a fresh
all-stage RenderDoc capture remain incomplete.

## Controlled Material Comparison

The fixed material fixture was rendered at 960 by 540 with Vulkan, a linear
tonemapper, one directional light, one Omni light, and the same camera in the
custom renderer and Forward+. Material pixels were compared inside circular
masks so that the differing viewport background clear did not affect the
measurement.

The four metallic spheres use white or yellow albedo with roughness 0.18 or
0.48. Mean absolute RGB error across all four sphere masks was 6.24 percent.
Per-sphere mean absolute errors were 4.28, 8.97, 4.69, and 7.03 percent. The
combined 95th percentile error was 28.63 percent. The Paris radiator material
had 6.09 percent mean absolute RGB error.

The provisional acceptance limit is 10 percent mean absolute RGB error per
material fixture and 30 percent at the 95th percentile. This limit accounts
for the different background and post-process clear paths while still
requiring correct metallic F0, highlights, roughness response, and textured
material color.

## Emission Material Comparison

The controlled emission fixture includes constant-color emission, texture
emission, and the Bistro Paris wall-light material. Godot StandardMaterial
defaults to the add operator:

```text
Emission = (emission_color + emission_texture) * emission_energy
```

The custom path previously treated every texture as multiplicative. Imported
texture-only materials commonly have a black emission color, so that mistake
reduced their complete emission contribution to zero.

A fixed close-up of
`BistroInterior/Model/Bistro_Research_Interior_Paris_Wall_Light_Interior_02_3268`
was compared against Forward+ after implementing both add and multiply
operators. Over the lamp-shade region, mean absolute RGB error was 0.52 out of
255 and the 95th percentile error was 2.0. Mean custom and Forward+ shade
brightness differed by less than 0.04 levels per channel.

The material-feature fixture retains emission and normal-map textures while
disabling their corresponding feature switches, both before renderer submission
and at runtime. Custom and Forward+ images matched after each toggle: disabled
emission became dark while retaining the texture, and disabled normal mapping
used geometric shading while retaining the texture. This verifies that material
version changes invalidate cached channel state.

## Persistent Light Shadow State

The mixed-shadow fixture starts with a directional light equivalent to editor
Preview Sunlight and a point light whose shadow is disabled. It enables the
point shadow at runtime, removes the directional contribution, and then rotates
the camera for 30 frames. This reproduces the editor case where the engine stops
listing a clean positional shadow in the per-frame redraw request.

Before the fix, Custom retained only the directional shadow records and emitted
`missing deferred shadow data lights=1/2`; the point shadow disappeared after
its initial update. The renderer now enumerates all active shadowed lights and
rebuilds each deferred record from current LightStorage cameras, transforms,
atlas allocation, bias, and filter state even when the shadow map is clean.

Across point-off, point-on, directional-off, and two camera-orbit captures,
mean absolute RGB error against Forward+ was between 0.06 and 0.21 out of 255;
the 95th percentile was at most 1.0.

A second fixture keeps one directional light instance alive while replacing
scene A with scene B and then scene A again. Uniform structures are deliberately
reused with different object transforms. Mean RGB error against Forward+ was
0.08, 0.07, and 0.09 out of 255 for the three captures, with P95 error at 1.0.
No shadow geometry from the previous scene remained.

A later editor reproduction exposed a stricter lifecycle case. Two scenes used
editor Preview Sunlight, the second scene also contained positional lights, and
the same directional light instance survived the scene switch. Reconstructing
every active directional record unconditionally allowed a new view matrix to
sample the previous scene's shadow atlas region, which could place the whole
visible surface in shadow and make the sun appear absent.

The fix keeps cached positional records but limits directional records to
cascades present in the current frame's `render_shadows` list. If the renderer
does not produce a directional shadow view for the current scene, the shader
uses the direct-light result without a stale shadow record. Final acceptance
requires switching back and forth between two Preview Sunlight editor scenes
and confirming that sunlight, shadows, and camera motion remain stable.

## Shadow Shape Comparison

Shadow masks were derived from shadowed divided by unshadowed luminance using
the same light, camera, and caster layout. The mask threshold was 0.85.

| Light representation | Forward+ area | Custom area | IoU | Pixel agreement |
| --- | ---: | ---: | ---: | ---: |
| Omni cube to dual paraboloid | 40,035 | 38,202 | 0.9355 | 98.87 percent |
| Omni direct dual paraboloid | 39,903 | 37,873 | 0.9378 | 98.92 percent |
| Spot | 92,335 | 89,355 | 0.9672 | 98.68 percent |
| Directional CSM | 5,882 | 6,170 | 0.8959 | 99.71 percent |

The provisional acceptance limit is an IoU of at least 0.89 for each
controlled light representation. This permits expected area differences from
PCF and bias while rejecting missing, displaced, or hemisphere-inverted
shadows.

## PCSS

PCSS is supported for directional and Spot lights. Omni uses PCF as the
documented fallback. Diagnostics report nine blocker samples and nine final
filter samples when PCSS is enabled.

At 640 by 360, the Spot fixture measured 0.036 ms in the deferred shadow
sampling GPU stage with PCF and 0.039 ms with PCSS. The measured fixture did
not produce an 8-bit-visible difference between the two filters, but the PCSS
branch executed and increased sampling cost. Disabling PCSS restores the PCF
image and PCF diagnostic path.

## Performance Matrix

All runs used a 640 by 360 viewport, MSAA disabled, 10 warmup frames, 30
measured frames, and a fixed camera. Values are median milliseconds. Cluster
memory is the persistent light and cluster allocation reported by the custom
renderer.

| Scenario | Profile | CPU | GPU | Frame interval | Cluster memory |
| --- | --- | ---: | ---: | ---: | ---: |
| one point light | custom deferred | 0.784 | 8.486 | 8.492 | 67,410,860 |
| one point light | custom base color | 0.283 | 0.029 | 0.796 | 0 |
| one point light | Forward+ | 0.295 | 0.124 | 0.883 | 0 |
| four point lights | custom deferred | 0.744 | 7.636 | 7.687 | 67,410,860 |
| four point lights | custom base color | 0.297 | 0.028 | 0.810 | 0 |
| four point lights | Forward+ | 0.287 | 0.172 | 0.839 | 0 |
| one Spot light | custom deferred | 0.516 | 0.110 | 1.165 | 67,410,860 |
| one Spot light | custom base color | 0.268 | 0.028 | 0.755 | 0 |
| one Spot light | Forward+ | 0.293 | 0.115 | 0.883 | 0 |
| four-cascade directional | custom deferred | 0.909 | 0.211 | 1.733 | 67,410,860 |
| four-cascade directional | custom base color | 0.565 | 0.104 | 1.149 | 0 |
| four-cascade directional | Forward+ | 0.424 | 0.196 | 1.012 | 0 |

The point-light cases remain substantially GPU-bound in the custom renderer.
That is recorded as a performance follow-up rather than hidden by the
functional acceptance result. Spot and directional lighting are within
approximately 0.1 ms GPU of Forward+ in this fixture.

## Editor-Attached CPU Profiling

The editor profiler bridge measured the active `orthographic-1` F5 session
without launching a separate performance test process. Before the hot-path
changes, eight `CR:` samples reported medians of 4.23 ms for
`CR: Collect Draw Items`, 2.13 ms for `CR: Build Shadow Views`, and 0.68 ms for
`CR: Filter Shadow Draws`, with 1,728 visible surfaces.

After the geometry-pool, frame-material-cache, and indexed-shadow-caster
changes, nine samples reported medians of 3.60 ms, 1.91 ms, and 0.67 ms,
respectively. That run had 1,582 visible surfaces, so the result establishes a
directional improvement but is not a fixed-camera acceptance comparison. Final
performance acceptance must use the same editor scene, camera, frame window,
warmup count, and surface count for before and after runs.

A second hot-path pass removes repeated cluster-scatter maximum atomics, hoists
shadow configuration and budget reads, retains a validated GPU-candidate table
on unchanged frames, removes caster-touch hash-map lookups, and avoids a
full-table scan for each shadow cache miss. The implementation passes the
cluster and shadow runtime self-tests. Fixed-camera editor-session performance
evidence remains pending until the editor reloads the updated binary.

Material and static-surface input caches reduce repeated collection work while
the 10 ms gameplay-logic budget remains an open acceptance item.

The editor main scene reports 1,136 mesh instances and 1,136 unique meshes.
Consequently, the frame-local mesh-descriptor cache had no reuse and was
removed together with the redundant frame-local instance-index table. In the
active editor F5 session, `CR: Collect Draw Items` changed from a 4.513 ms
median and 4.771 ms P95 to a 3.387 ms median and 4.224 ms P95.
`CR: Build Shadow Views` and `CR: Filter Shadow Draws` remained effectively
unchanged at 1.429 ms and 0.596 ms medians. These remain preliminary
editor-session observations with four sampled frames after warmup.

The first low-risk hot-path batch was then measured over 240 full editor frames
after a 60-frame warmup. `CR: Upload Light Records` decreased from a 0.241 ms
median to 0.031 ms, and `CR: Upload Batching Data` decreased from 0.256 ms to
0.058 ms. Their combined fixed CPU cost therefore fell from approximately
0.50 ms to 0.09 ms. `CR: Deferred Shadow Sampling` decreased from a 0.741 ms
median to 0.655 ms after visibility rejection moved ahead of shadow sampling.
`CR: Collect Draw Items` measured 3.346 ms and
`CR: Build Shadow Views` measured 1.414 ms, which is unchanged within normal
run-to-run variation.

A subsequent combined attempt at instance-level DrawItem caching, frame-cached
pipeline RIDs, index sorting, and flattened batch groups produced incorrect
static-scene rendering while the dynamic Player path remained visible. The
combined change was reverted in full. Those optimizations must be reintroduced
independently with an image check after each step; they are not accepted as a
single batch.

The isolated retry rejected three steps without committing them. Sorting a
lightweight index collection increased sort plus resolve cost by approximately
0.38 ms. A static instance SurfaceRecord increased collection cost by
approximately 0.5 ms. Per-surface pipeline generation caching increased resolve
cost by approximately 0.02 ms because only a few unique pipeline buckets exist.
Reusing batch-group and item-index capacity without flattening preserved the
correct image and reduced `CR: Build Indirect Groups` from 0.502 ms to 0.463 ms,
so only that step was retained.

The screen tile extent was evaluated independently at 16 and 32 pixels with 32
depth slices. In the same editor-main-scene F5 path, the 16 by 16 baseline
reported medians of 1.293 ms for `CR: Cluster Count` and 1.977 ms for
`CR: Cluster Scatter`. The 32 by 32 stage reported medians of 0.483 ms and
0.669 ms respectively. `CR: Deferred Shadow Sampling` increased from 0.636 ms
to 1.210 ms because the larger tiles retain more light overlap, leaving an
approximate net GPU reduction of 1.5 ms. The measurements use four sampled
frames after warmup and remain preliminary editor evidence rather than a
full acceptance benchmark. Count and scatter divide each light's footprint
across 16 worker lanes in the GPU shader. The orthographic, perspective,
resize, and overflow self-tests were updated for 32 by 32 tiles.

## Skinned Deformation Lifecycle

The fixed-phase skinned fixture was rendered before and after an animated-mesh
scene reload plus shadow-renderer deletion and recreation. Shadows remained
enabled. Both captures produced the same 1920 by 1080 image with SHA-256
`A0467D9884223AF6D8B876F8259A8C8A8680F5EE35D9A1A05F0A2BDF4688294C`.

The reloaded scene reported fresh deformation revisions for every skinned
surface instead of retaining the previous scene's state. After shadow renderer
recreation, visible and shadow submissions continued to report matching
revisions and frames, the shadow self-test passed, and no stale skeleton,
tangent, resource, or pipeline validation warning was emitted.

The direct-light Player yaw fixture additionally disables physics and
animation before capturing the front, both sides, and back. This verifies that
lighting follows the model's world normals rather than remaining attached to
the bind pose while the mesh rotates. Comparing foreground pixels against
Forward+ produced mean absolute RGB errors of 5.69, 6.47, 6.32, and 8.32 out of
255 for those four views. The custom image means differed from Forward+ by
less than 1.6 levels per channel. Converting authored albedo and emission
colors from sRGB to linear removed the previous roughly 33-level overbright
bias and the white/yellow exposure split.

## Partial Lifecycle Evidence

The lifecycle fixture passed the following transitions without stale-resource
or pipeline validation errors. This list does not cover a physical device
reset, a full Debug-build run, or an independently audited renderer restart:

- viewport resize from 640 by 360 to 960 by 540;
- 3D render scale change from 1.0 to 0.65 and back;
- FXAA, SMAA, and disabled screen-space AA;
- HDR 2D color-space enable and disable;
- Omni cube to direct dual-paraboloid mode switch;
- moving light and changed light range;
- shadow renderer reset and full shadow renderer recreation;
- scene reload;
- deferred strategy disable and re-enable without renderer restart;
- editor viewport startup and shutdown.

## RenderDoc Partial Evidence

The existing local Bistro capture contains 36,005 events and 35,684 draws. Its
pass inventory includes 24 custom shadow-depth passes, the six-attachment
G-buffer, deferred lighting, the ordered transparent pass, and tonemapping.
The resource inventory contains the BC1, BC3, and BC5 material pages, 4096 by
4096 D16 positional shadow atlases, a 512 by 512 D32 cube source, and the
compact deferred color attachments.

The RenderDoc CLI target-control connection timed out while creating a new
capture on this machine. The capture analysis therefore uses the existing
local capture and does not prove the final implementation state. A fresh capture
for every required stage remains incomplete.
