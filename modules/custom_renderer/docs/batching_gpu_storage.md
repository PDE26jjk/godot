# Batching GPU Storage

The first GPU data-storage stage keeps the direct path at one draw per surface
while moving transforms and material values out of push constants.

## Frame Ring

`BatchingGPUStorage` owns two frame-ring slots, matching
`GPUBatching::Budgets::FRAMES_IN_FLIGHT`.

| Resource | Capacity |
|---|---:|
| Instance records | 4096 |
| Material records | 512 |

Each slot owns one instance storage buffer and one material storage buffer. The
renderer selects the slot at frame start and uses the same slot for all uniform
sets and draws in that frame.

The test scene uses 1977 instance records and 65 material records. The same
records remain readable across alternating slots and the 12-frame mutation
capture.

## Stable Record Indices

Instance identity is the visible geometry-instance address plus surface index.
Material identity is the material RID plus the per-instance alpha bits.

Stable CPU-side maps assign a persistent record index to each key. A
32-bit diagnostic object ID is stored in `InstanceRecord.object_id`; a stable
material ID is retained in draw diagnostics. Record indices are validated
before a draw item can enter the draw list.

Stable records also store their last-used frame. Keys inactive beyond the
two-frame GPU safety window return their indices to free lists, so removed
objects and alpha-animated material keys do not permanently consume capacity.
If storage allocation still fails, the item uses the storage-independent push
constant direct shader.

The runtime self-test verifies that invalid instance and material indices are
rejected.

## Dirty Updates

Each ring slot keeps its own last-uploaded CPU copy. At commit time the current
frame records are compared with that slot's copy, changed records are coalesced
into contiguous ranges and only those ranges are uploaded.

This is intentionally slot-local. A record changed one frame earlier must still
be uploaded when the other slot is reused.

Stable benchmark counters after warmup:

| Counter | Value |
|---|---:|
| Instance records | 1977 |
| Material records | 65 |
| Stable instance keys | 1977 |
| Stable material keys | 65 |
| Instance records updated | 0 |
| Material records updated | 0 |
| Instance update ranges | 0 |
| Material update ranges | 0 |
| Invalid indices | 0 |

## Shader Data Path

The vertex shader reads the instance record selected by the draw's transitional
4-byte `instance_index` push constant. The transform is stored as three
row-major `float4` values containing basis rows and translation, then converted
to the column-major GPU matrix.

The fragment shader resolves the material record through the instance's
`material_index`. The material record supplies albedo color and sampler class.
The current direct renderer selects among six sampler classes from the record,
although the current Bistro custom path uses the linear mipmap anisotropic
class for all textured materials.

No persistent vertex or index data is involved in this stage, so changing a
transform only changes the instance record.

## Verification

The mutation capture changes the floor albedo and translates the floor before
rendering twelve frames. Images from the old push-constant path and the new
record path are identical:

- Pixels differing: 0 of 921600
- SHA-256:
  `CFDC5F42BB51A2DEF4AA935133DB34D3393C4A183F9351A5E857A12199DE8E64`

Pipeline count remains three after the material color change.

The repeatable direct-path benchmark produces identical structural counters and
the same image MD5 `c51fc41af64962783759a2ef762777a8` as the previous accepted
baseline.

Run the storage self-test with:

```powershell
$env:CUSTOM_RENDERER_BATCHING_STORAGE_SELFTEST = "1"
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

The expected log contains:

```text
[BatchingGPUStorage] frame-ring and dirty-update self-test passed
```
