# GPU Shadow Lifecycle Validation

Lifecycle validation was run on 2026-11-28 with the Windows Vulkan editor
development build.

## Results

| Check | Result |
|---|---|
| Editor 3D viewport using `custom_base_color` | Pass |
| Scene reload while shadow work is active | Pass |
| `noop` strategy launch | Pass |
| In-place shadow renderer reset | Pass |
| Shadow renderer deletion and recreation | Pass |
| Post-reset and post-recreation runtime self-tests | Pass |

The editor viewport capture is 1698x1271. Its SHA-256 hash is
`90DC081820F923C37035C09A0884E051DD82D02DC0F472702D65C0B97E01C717`.
It contains the rendered Bistro scene rather than a blank viewport.

No script errors, access violations, heap errors, or Vulkan validation errors
were reported by these runs.
