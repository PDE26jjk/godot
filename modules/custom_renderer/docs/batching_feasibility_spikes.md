# Dynamic Batching Feasibility Spikes

This document records the mandatory spikes before the dynamic-shader batching
implementation. The accepted run used Vulkan 1.4.357 on an NVIDIA GeForce RTX
3070 Laptop GPU with the orthographic Bistro test scene.

The spike is opt-in and does not affect normal rendering:

```powershell
node .\benchmarks\run_batching_feasibility_spike.mjs
```

The runner launches three offscreen processes, validates every result and writes
`batching_feasibility_spike_summary.json` under the project's
`renders/benchmarks` directory. The stable summary is committed as
`docs/benchmarks/batching_feasibility_spike_summary.json`.

## Instance Index With Non-Zero First Instance

The self-test creates a shader that indexes a storage buffer with
`gl_InstanceIndex`, submits one indexed indirect command with
`firstInstance = 2`, and reads back a one-pixel target. The instance records
encode channel values 32, 128, 224 and 255. All three runs returned 224, which
proves that `gl_InstanceIndex` includes the indirect command's start instance.

The test does not use `gl_BaseInstance`, `gl_BaseVertex` or `gl_DrawID`.
Godot's Vulkan driver still leaves `shaderDrawParameters` disabled.

Decision: the batching ABI can use `gl_InstanceIndex` as the instance-record
index. No Vulkan device-feature change is required.

## CPU Geometry Conversion

The Bistro scene contains 1114 unique meshes and 1977 visible surfaces. All
surfaces
support LOD0 `POSITION + UV1` with indices. Contrary to the earlier format
assumption, none of the loaded Bistro surfaces use compressed attributes.

Median measured costs across three runs:

| Measurement | Result |
|---|---:|
| Source GPU buffers | 34,011,024 bytes |
| Canonical destination | 27,461,952 bytes |
| Converted vertices | 774,744 |
| Converted indices | 2,991,768 |
| GPU-to-CPU readback | 1,319.153 ms |
| Compressed-data decode | 201.575 ms |
| Interleaved canonical write | 32.188 ms |
| Total conversion | 1,597.189 ms |

The actual scene conversion therefore comes from GPU-resident source buffers,
not a compressed-source path. To validate that path separately, the spike also
creates a synthetic 128 by 128 compressed grid:

| Measurement | Result |
|---|---:|
| Compressed source | 390,156 bytes |
| Canonical destination | 714,776 bytes |
| Converted vertices | 16,384 |
| Converted indices | 96,774 |
| GPU-to-CPU readback | 0.769 ms |
| Compressed-data decode | 1.076 ms |
| Interleaved canonical write | 0.929 ms |
| Total conversion | 2.736 ms |

The Bistro result is dominated by synchronous per-mesh readback. CPU conversion
remains the supported first-milestone path because it runs only during explicit
geometry residency, does not add per-frame cost, and provides the canonical
layout needed to validate the batching ABI.

The trade-off is a qualified acceptance decision. A 1.60-second residency cost is
acceptable for the current acceptance scene, but it is not a general startup
budget. A GPU conversion prototype becomes required if a supported scene needs
less than 500 ms residency time or if the synchronous readback grows
proportionally with a larger content set.

## Vulkan Capability And Degraded Submission

The Vulkan backend reports both `multiDrawIndirect` and
`drawIndirectFirstInstance` as enabled on the target device.

`RenderingDevice::has_feature()` now exposes:

- `SUPPORTS_MULTI_DRAW_INDIRECT`
- `SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE`

The supported submission modes are:

| Capabilities | Submission mode |
|---|---|
| Both commands available | One grouped indirect submission per pipeline group |
| Either command unavailable | One indirect submission per command with a capability diagnostic |

The degraded path still uses indirect drawing for every command. It must not
submit a command count greater than one when the required capabilities are
missing. D3D12 and Metal intentionally report both capabilities as unavailable
until their first-instance semantics and native multi-draw behavior are
validated.

## Validation Summary

- Three of three runs reported `status = success`.
- Three of three runs observed instance record 224 for `firstInstance = 2`.
- Both required Vulkan capabilities were available.
- All tested Bistro surfaces converted to the first canonical layout.
- The synthetic compressed surface exercised the compressed decode path.
- The runner uses an offscreen window position, no focus, dummy audio and a
  bounded five-frame lifetime.
