# Direct Path Performance Baseline

- Status: `success`
- Comparable runs: `true`
- Structural counters identical: `true`
- Stability: `stable`
- CPU variation: 2.39%
- GPU variation: 25.21%
- Dominant CPU stage: `Collect Draw Items` (2.579 ms median)
- Dominant GPU stage: `Record BaseColor Pass` (0.746 ms median)

## Runs

| Run | CPU median | CPU p95 | GPU median | GPU p95 |
|---:|---:|---:|---:|---:|
| 1 | 5.415 ms | 5.852 ms | 0.879 ms | 2.838 ms |
| 2 | 5.366 ms | 5.955 ms | 0.815 ms | 0.838 ms |
| 3 | 5.495 ms | 5.905 ms | 0.680 ms | 0.699 ms |

## Structural Counters

```json
{
  "active_pipeline_cache_size": 3,
  "direct_fallback_draws": 1977,
  "material_binds": 1977,
  "opaque_draws": 1407,
  "pipeline_binds": 1977,
  "skinned_draws": 2,
  "transparent_draws": 570,
  "vertex_array_binds": 1977,
  "visible_surfaces": 1977
}
```
