# Batching Material Pages

The batching path stores compatible albedo textures in sampled texture-array
pages. Materials select a page and layer through `MaterialRecord`; material
instances with different textures can therefore share one pipeline.

## Compatibility

A source texture is eligible only when all of the following match or can be
represented:

- Two-dimensional texture type
- One source array layer
- Single-sample source texture
- Copy-to-page support
- Sampled data format, including sRGB or linear interpretation
- Width and height
- Mip count
- Custom-renderer sampler class
- Logical texture revision

The implementation uses the source texture's sampled format instead of its
storage format. This distinction is required for BC1/BC3 sRGB textures: a page
created with a linear format samples different values from the source texture.

Each page has at most 32 array layers. A new page is created when a compatible
page is full. Pages are never reallocated or reordered, so an assigned layer
index remains stable as additional pages are added.

## Budgets and fallback

| Setting | Default |
|---|---:|
| Material source-plus-page aggregate budget | 1536 MiB |
| Albedo sub-budget | 512 MiB |
| Normal sub-budget | 768 MiB |
| Roughness/metallic/AO sub-budget | 64 MiB |
| Emission sub-budget | 192 MiB |
| Page limit including the fallback page | 16 |
| Layers per texture page | 32 |

The first page is a one-layer white fallback. Materials without an albedo
texture use it and multiply it by their stored albedo color.

If a source texture is incompatible, cannot be copied or cannot fit within the
configured budget, its surface disables page rendering for that item and uses
the direct per-surface material binding. Diagnostics count rejected textures
and retain the rejection reason in the material-page diagnostics.

Layer allocation is transactional: the layer counter advances only after every
mip copy succeeds. A texture whose logical revision changes after page
residency uses the direct path instead of sampling stale page content.

The limits can be lowered for failure validation:

```text
CUSTOM_RENDERER_MATERIAL_PAGE_BYTE_BUDGET_MIB
CUSTOM_RENDERER_MATERIAL_PAGE_LIMIT
```

## Bistro Results

The fixed orthographic Bistro scene produces:

| Measurement | Result |
|---|---:|
| Pages including fallback | 5 |
| Texture pages with data | 4 |
| Page growth events | 4 |
| Material layers | 62 |
| Unique source textures | 62 |
| Rejected textures at default budget | 0 |
| Source texture bytes | 134,224,624 |
| Page allocation bytes | 357,927,428 |
| Duplicate residency bytes | 357,927,428 |
| Initial upload time | 944 microseconds |

The source textures occupy three compatibility groups:

- DXT1 2048 x 2048
- DXT5 2048 x 2048
- DXT5 16 x 16

The 16 x 16 group contains more than 32 compatible textures, so it spans
multiple pages even though all textures in the group have the same format.

## Self-test

The runtime self-test verifies:

- Fallback page initialization
- Distinct layer assignment for distinct textures
- Growth into an additional page
- Stability of an existing page and layer after growth
- Rejection of an incompatible texture type
- Recovery after page exhaustion by direct fallback

Run it with:

```powershell
$env:CUSTOM_RENDERER_MATERIAL_PAGE_SELFTEST = "1"
& R:\git\godot\bin\godot.windows.editor.dev.x86_64.console.exe `
  --path R:\git\godot_projects\orthographic-1 `
  --rendering-method custom_base_color `
  --rendering-driver vulkan `
  --resolution 1280x720 `
  --position -32000,-32000 `
  --disable-vsync `
  --audio-driver Dummy `
  --quit-after 3 `
  res://main.tscn
```

Expected log:

```text
[BatchingMaterialPages] compatibility, layer assignment, growth and fallback self-test passed
```
