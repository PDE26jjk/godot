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
