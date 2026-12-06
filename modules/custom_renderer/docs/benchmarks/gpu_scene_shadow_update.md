# GPU Scene Shadow Update

The positional shadow update no longer fills `RenderShadowData::instances` per
pass and no longer emits one profiler row per light and per pass while the custom
renderer takes the candidates through the handoff.

## What Changed

- `RendererSceneCull::_light_instance_update_shadow()` returns early from
  `fill_shadow_instances()` without copying the candidate list.
- `CustomShadowRenderer::_build_view()` reads the handoff list through
  `RendererSceneRenderShadowHandoff::get_candidate_instances()` and only falls
  back to `RenderShadowData::instances` when no handoff is active.
- The per-light `> Render Light3D <n>` / `< Render Light3D <n>` rows collapse
  into one `> Render Light3D` / `< Render Light3D` pair around the positional
  shadow loop.
- The per-pass `Cull SpotLight3D Shadow`, `Cull OmniLight3D Shadow Cube`,
  `Cull OmniLight3D Shadow Paraboloid` and `CR: Shadow Caster Filter` intervals
  are not emitted while the handoff is active.

`CUSTOM_RENDERER_SCENE_SHADOW_COPY=1` restores the per-pass copy and the per-light
rows. It exists so both behaviours can be measured on the same scene and binary.

## Readers of `RenderShadowData::instances`

| Reader | Condition |
|---|---|
| `CustomShadowRenderer::_build_view()` | fallback only, no handoff |
| `CustomShadowRenderer` filter fallback | reads `handoff.cpu_instances`, which is the per-pass array only without a handoff |

No other reader exists in the module. The strategy builds `RenderShadowData`
entries with a light and a pass only and never reads `instances`.

## The Many-Light Scene

`tests/shadow_many_lights.tscn` builds 48 casters, a floor and 24 omni lights
with shadows, plus one directional light, and moves every omni light on a small
circle so all of them are dirty on every frame. A static light set does not
redraw: the first measurement with static lights differed only by run-to-run
noise, so the animation is what makes the scene measure anything.

Benchmark: `benchmarks/shadow_many_lights_config.json`, 1,280x720, MSAA off,
200 warm-up frames, 60 measured frames.

| Stage (cpu_msec, median) | No copy | Per-pass copy | Delta |
|---|---:|---:|---:|
| Build Shadow Views | 3.593 | 3.571 | +0.022 |
| Record Shadow Views | 0.661 | 0.652 | +0.009 |
| Filter Shadow Draws | 1.094 | 1.104 | -0.010 |
| **Shadow Pool Filter** | **0.961** | **1.426** | **-0.465** |
| Shadow Render | 0.170 | 0.171 | -0.001 |
| Sum of all stage medians | **11.31** | **11.72** | **-0.41** |

The saving lands in `Shadow Pool Filter`, the stage that walks the candidate
list: without the copy it walks the handoff vector, with the copy it walks a
per-pass array the cull filled first. Every other stage is within one percent, so
the difference is the copy and not a shift in shadow work.

## Profiler Rows

| Configuration | Rows in a measured frame |
|---|---:|
| No copy | 35 |
| Per-pass copy | 35 |

Neither configuration reports a per-light row in this scene: the harness frame
profile does not surface `Render Light3D` rows, because `RENDER_TIMESTAMP` only
records while `capturing_timestamps` is on and the harness does not keep it on
across the light loop. The row collapse is measured where it is observable
instead: on the orthographic scene the `Shadow Caster Filter` stage is present
with the copy and absent without it, 32 rows against 31 on the same binary.

Reading the row count from the editor Visual Profiler is the remaining way to
count `Render Light3D` rows directly.

## Row Count In The Editor

The per-light rows were counted where they are visible. In the editor Visual
Profiler the positional shadow update shows a single `Render Light3D` row on the
scene that previously showed one row per light, which is the behaviour 7.3
targets.

Remaining caveat: the benchmark harness cannot reproduce that count, because
`RENDER_TIMESTAMP` only records while `capturing_timestamps` is on and the
harness does not keep it on across the light loop. `repeat_count` is one for this
scene: three runs make the harness report `structural=false` because the animated
lights change the structural counters between runs.
