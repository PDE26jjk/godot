# Direct Path Performance Baseline

- Status: `success`
- Comparable runs: `true`
- Structural counters identical: `true`
- Stability: `stable`
- CPU variation: 1.68%
- GPU variation: 35.98%
- Dominant CPU stage: `Collect Draw Items` (2.316 ms median)
- Dominant GPU stage: `Record BaseColor Pass` (0.739 ms median)

## Runs

| Run | CPU median | CPU p95 | GPU median | GPU p95 |
|---:|---:|---:|---:|---:|
| 1 | 5.162 ms | 5.912 ms | 0.780 ms | 0.801 ms |
| 2 | 5.146 ms | 5.554 ms | 0.929 ms | 0.948 ms |
| 3 | 5.075 ms | 5.579 ms | 0.647 ms | 2.439 ms |

## Structural Counters

```json
{
  "active_pipeline_cache_size": 3,
  "device_pipeline_cache_enabled": true,
  "device_pipeline_cache_uuid": "a12e1222424436b1ea9f3748a65de4d2-driver-2605056000",
  "direct_fallback_draws": 1977,
  "material_binds": 1977,
  "opaque_draws": 1407,
  "pipeline_binds": 1977,
  "pipeline_cache_limit": 64,
  "pipeline_draw_list_violations": 0,
  "skinned_draws": 2,
  "transparent_draws": 570,
  "vertex_array_binds": 1977,
  "visible_surfaces": 1977
}
```
