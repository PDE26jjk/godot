# GPU Shadow CPU/GPU Validation

Validation was run on 2026-11-27 with the Windows Vulkan custom renderer.
The source tree contains the GPU visibility changes after revision
`c5e2783af4`.

## Method

- Viewport: 160x90.
- Fixed frame rate: 60 FPS.
- CPU and GPU runs use the same deterministic test scene and dump frame.
- The comparison covers the complete D32 positional or directional shadow
  texture, not only sampled pixels.
- Acceptance requires exact byte equality and therefore uses zero tolerance.

## Results

| Case | View | CPU hash | GPU hash | Result |
|---|---|---|---|---|
| Moving caster | Point cube | `c8d5f6a76df64ef3` | `c8d5f6a76df64ef3` | Pass |
| Moving caster | Point dual paraboloid | `c059e0ba23e62d6d` | `c059e0ba23e62d6d` | Pass |
| Moving caster | Spot | `87db1878656ff67e` | `87db1878656ff67e` | Pass |
| Moving caster | Directional CSM | `af8464ccb2f93dfd` | `af8464ccb2f93dfd` | Pass |
| Moving light | Point cube | `e2675982e6ea11b5` | `e2675982e6ea11b5` | Pass |
| Moving light | Spot | `2b92b1e7c5c9983a` | `2b92b1e7c5c9983a` | Pass |
| Moving light | Directional CSM | `6271498994bc3081` | `6271498994bc3081` | Pass |
| Lifecycle sequence | Point cube | `638e3d6945e4cc13` | `638e3d6945e4cc13` | Pass |

The lifecycle sequence covers mesh replacement, caster removal, caster
addition, material change, surface clear and rebuild, and visibility change.

These are CPU/GPU shadow-depth validation results. RenderDoc command-stream
inspection remains a separate acceptance step.
