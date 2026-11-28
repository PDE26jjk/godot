# Dynamic Batching Baseline And Contract

This document freezes the direct-path workload, RenderDoc reference, scene
inventory, GPU ABI and resource budgets used by the dynamic batching change.

## Direct-Path Counts

Three fresh benchmark processes produced identical structural counters. GPU
timing was unstable across the three runs, so this baseline uses the counters
only and does not establish a new timing target.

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

The complete machine-readable record is
`docs/benchmarks/batching_direct_path_baseline.json`.

## RenderDoc Baseline

Two independent engine restarts captured frame 350 of the fixed benchmark
scene. Both captures reported:

- Vulkan, not degraded
- 2085 events and 1979 draws
- 1977 custom-color draws covering 997256 triangles
- One tonemap draw and one presentation draw
- `R16G16B16A16_FLOAT` custom-color target and `D32S8` depth target
- Vertex shader `41329` and fragment shader `41330`

The exported tonemap target at event 9972 is exactly identical across the two
captures: zero differing pixels out of 921600 and SHA-256
`CE774AD4CDA16D7BA40EE0C7510252DF99CDA50ADFF44F64338D568F78352687`.

The dual-capture replay mode could not open both Vulkan captures in one
RenderDoc process because of opaque capture addresses. Reproducibility was
therefore checked through independent per-capture `info`, `pass-stats`,
`pipeline`, render-target export and exact image comparison.

The `.rdc` files and exported PNGs remain under `R:\Temp` and are not
committed. The stable summary is
`docs/benchmarks/batching_renderdoc_baseline.json`.

## Visible Scene Inventory

The custom renderer sees 1977 surfaces. All 1977 are triangle surfaces using
16-bit indices. Their vertex formats are:

| Format | Surfaces |
|---|---:|
| `0x800001037` | 1974 |
| `0x800001c37` | 2 |
| `0x800001017` | 1 |

All surfaces contain position, normal, tangent, UV1, and indices. No visible
surface uses compressed attributes. LOD presence is:

| LOD count | Surfaces |
|---|---:|
| None | 241 |
| 1 | 294 |
| 2 | 306 |
| 3 | 432 |
| 4 | 387 |
| 5 | 293 |
| 6 | 15 |
| 7 | 8 |
| 8 | 1 |

Visible classification:

- 1407 opaque surfaces
- 570 transparent surfaces
- 2 skinned surfaces
- 1405 static opaque candidate surfaces across 854 meshes

The full scene resource probe includes 1136 mesh instances, 1999 surfaces,
66 material resources and 63 albedo textures. It reports:

- 1995 surfaces use an albedo texture; 3 are color-only.
- 1995 textures are compressed and mipmapped: DXT1 and DXT5.
- 1995 surfaces use anisotropic mipmap filtering; 3 color-only surfaces use
  linear mipmap filtering.
- 264 surfaces use disabled culling.
- 1995 surfaces enable normal mapping, which the current BaseColor custom path
  does not implement.
- 570 surfaces use alpha transparency.

The complete scene probe is
`docs/benchmarks/batching_scene_inventory.json`.

First-milestone batching supports only static opaque surfaces with position,
UV1 and indices. Transparent, skinned, color-only and pipeline-incompatible
surfaces remain on the direct path.

## Frozen GPU ABI

`gpu_batching_abi.h` is version 4 and includes only `<cstddef>` and
`<cstdint>`. It has no Forward+, Deferred, GI, strategy or rendering-server
headers.

| Structure | Size | Alignment |
|---|---:|---:|
| `InstanceRecord` | 64 | 16 |
| `MaterialRecord` | 96 | 16 |
| `GeometryRange` | 16 | 16 |
| `IndirectIndexedCommand` | 20 | 4 |

Compile-time assertions freeze every size, alignment and key field offset.
Canonical vertex layout version 2 uses a 32-byte stride containing position,
packed normal, packed tangent with handedness, and UV1.
Material layout version 4 packs six texture page/layer placements into two
32-bit words and appends UV1 scale and offset.
The spike runner also rejects unexpected ABI summaries and rejects any new
header dependency outside the two C++ standard headers.

Geometry ranges contain the vertex offset, vertex count, first index and index
count. Indexed indirect commands use the five 32-bit fields required by
`RenderingDevice`.

## Frozen Budgets

| Setting | Value |
|---|---:|
| Material source-plus-page aggregate budget | 1536 MiB |
| Albedo sub-budget | 512 MiB |
| Normal sub-budget | 768 MiB |
| Roughness/metallic/AO sub-budget | 64 MiB |
| Emission sub-budget | 192 MiB |
| Maximum material pages | 16 |
| Geometry vertex-byte budget | 256 MiB |
| Geometry index-byte budget | 128 MiB |
| Frames in flight | 2 |

Bistro residency results:

| Resource | Bytes |
|---|---:|
| Unique visible texture source | 134224624 |
| Material pages including fallback | 357927428 |
| Duplicate texture residency | 357927428 |
| Source plus page residency | 492152052 |
| Canonical vertex buffer | 15494880 |
| Canonical index buffer | 11967072 |

The 62 visible textures occupy three compatibility groups by format,
dimensions, mip count, layer count and the custom renderer's fixed anisotropic
repeat sampler. They require four texture pages plus the white fallback page.
Material-page, vertex and index budgets all pass.

The lower runtime budget and record limits are documented in
`batching_material_pages.md` and `dynamic_shader_batching.md`. They are used to
verify deterministic direct fallback and do not change the frozen defaults.

The repeatable batching spike validates these counts, ABI sizes and budget
results:

```powershell
node .\benchmarks\run_batching_feasibility_spike.mjs
```
