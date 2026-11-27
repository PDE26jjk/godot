# GPU Shadow Performance

Current working-tree measurements were taken on 2026-11-28 using Windows
Vulkan and the editor development build.

## Environment

- GPU: NVIDIA GeForce RTX 3070 Laptop GPU
- Viewport: 320x180
- Stress scene: 12,000 mesh instances
- Timing units: microseconds
- GPU rows use the last warmed GPU-path frame.
- CPU-reference rows use the first complete fallback frame.

## GPU Path

| Scenario | Views | Accepted | Rejected | Working Set MiB | Primary CPU | CPU Shadow | GPU Cull | GPU Shadow | Submit | Target MiB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Directional, 4 cascades | 4 | 36,000 | 12,000 | 6.7 | 2 | 19,465 | 83 | 939 | 78 | 64.0 |
| Omni, 1 light | 6 | 12,369 | 59,631 | 7.3 | 2 | 16,146 | 39 | 203 | 120 | 70.0 |
| Omni, 4 lights | 24 | 49,347 | 238,653 | 12.2 | 1 | 17,267 | 161 | 2,118 | 292 | 70.0 |
| Omni, 32 lights | 192 | 393,839 | 1,910,161 | 58.4 | 3 | 26,081 | 860 | 11,677 | 2,291 | 71.9 |
| Spot, 1 light | 1 | 0 | 12,000 | 5.9 | 2 | 16,994 | 68 | 121 | 57 | 64.0 |

`Primary CPU` is the first-view CPU candidate work and remains below 1 ms in
all scenarios. The broader `CPU Shadow` column includes view construction,
shared candidate handling, GPU setup, and submission.

## CPU Reference

| Scenario | Fixed Total | Moving Total | Fixed Submit | Moving Submit |
|---|---:|---:|---:|---:|
| Directional, 4 cascades | 105,968 | 107,279 | 100,209 | 102,233 |
| Omni, 1 light | 163,466 | 147,652 | 158,512 | 142,063 |
| Omni, 4 lights | 628,726 | 596,983 | 622,712 | 592,353 |
| Omni, 32 lights | 4,759,286 | 4,839,602 | 4,752,537 | 4,834,152 |
| Spot, 1 light | 33,260 | 28,847 | 29,050 | 24,755 |

The complete CPU path renders every candidate surface for every face. The
32-light configuration remains a correctness fallback rather than a target
performance case.
