# Persistent Geometry Pool

The first geometry-pool milestone converts supported static opaque surfaces to
one canonical layout and retains those ranges across frames. Conversion runs on
worker threads. A surface that is still converting keeps the engine arrays of
that surface alone: it forms a geometry group of its own, so it can never share
the vertex and index arrays of another surface.

## Canonical Layout

```text
float32 POSITION
int8x4  NORMAL
int8x4  TANGENT_AND_HANDEDNESS
float32 UV1
uint8x4 PADDING
uint32 indices
```

Vertex stride is 32 bytes. Normal and tangent basis vectors use signed
normalized 8-bit components. Index buffers always use 32-bit indices.

Mesh storage retains a copy-on-write CPU snapshot of each source surface. This
avoids the synchronous GPU readback and full-frame stall previously caused by
`mesh_get_surface()`. Worker tasks decode positions, normals, tangents, and
UV1 and rebase LOD0 indices before the render thread uploads the completed
range. A normal-mapped surface without compatible tangent data remains on the
forward or direct path.

## Page Allocation

The pool starts new pages at 4 MiB for each vertex and index storage. A request
that does not fit an existing page creates a new page large enough for the
surface while remaining inside the frozen budgets.

| Setting | Value |
|---|---:|
| Vertex budget | 256 MiB |
| Index budget | 128 MiB |
| Frame-ring reuse delay | 2 frames |
| Maximum conversion jobs in flight | 64 |
| Completion upload budget | 500 microseconds per frame |

Ranges released by replacement, surface removal or reload invalidation are not
reusable until the configured frame-ring delay has elapsed.

Resident ranges are retained for the lifetime of the scene. The former
120-frame idle eviction caused visible geometry to be decoded again after a
camera looked away and is disabled by default.

The allocation self-test covers:

- Initial page allocation
- Page growth
- Full-page fragmentation
- Delayed reuse
- Shared range reuse
- Asynchronous conversion and pending direct fallback
- Mesh generation invalidation
- Blend-shape rejection
- Unsupported layout rejection

Run it with:

```powershell
$env:CUSTOM_RENDERER_GEOMETRY_POOL_SELFTEST = "1"
& R:\git\godot\bin\godot.windows.editor.dev.x86_64.console.exe `
  --path R:\git\godot_projects\orthographic-1 `
  --rendering-method custom_base_color `
  --rendering-driver vulkan `
  --resolution 1280x720 `
  --position -32000,-32000 `
  --disable-vsync `
  --audio-driver Dummy `
  --quit-after 4 `
  res://main.tscn
```

Expected log:

```text
[BatchingGeometryPool] allocation, growth and delayed reuse self-test passed
```

## Surface Cache And Lifetime

The cache key is mesh RID plus surface index. The stored mesh generation is
compared on every lookup. Vertex, attribute, skin and index region updates
increment this generation and also update the retained CPU source snapshot,
which invalidates the old range and queues a new conversion.

Mesh structure revision is also part of the cache key. Surface addition,
surface removal and `mesh_clear()` invalidate older ranges, including the case
where a moved surface reuses an index or a replacement surface restarts at
generation 1.

Multiple instances of one mesh surface share one cached geometry range. The
Bistro scene has no additional eligible instance sharing after transparent and
skinned surfaces are excluded, so shared reuse is exercised by the self-test.

## Bistro Results

The test scene has 1405 static opaque candidate surfaces:

- 1405 surfaces converted and rendered from canonical pool ranges
- 570 transparent surfaces on the direct path
- 2 skinned surfaces on the direct path
- 0 blend-shape surfaces
- 0 unsupported layout surfaces

Memory and conversion:

| Measurement | Result |
|---|---:|
| Geometry pages | 3 |
| Source geometry | 25,639,540 bytes |
| Canonical destination | 20,608,556 bytes |
| Reserved vertex bytes | 12,582,960 |
| Reserved index bytes | 12,582,912 |
| Worker conversion time for all ranges | 188.440 ms |
| Render-thread upload time for all ranges | 10.952 ms |
| Steady-state upload stage median | 0.133 ms |

The worker conversion time is aggregate CPU work across background tasks and
does not occur inside a single render frame.

## LOD0

Every pooled range stores the LOD0 first-index and index-count range. Diagnostics
report `selected_lod = 0`, the pooled range count and how many source surfaces
contain generated LODs.

Bistro results:

- 1405 LOD0 ranges
- 1170 pooled surfaces with generated LOD data
- Direct-path LOD selection remains unchanged

## Visual Verification

The mutation capture translates the floor and changes its albedo before rendering
twelve frames. The pooled path is byte-identical to the source-geometry path:

- Pixels differing: 0 of 921600
- SHA-256:
  `CFDC5F42BB51A2DEF4AA935133DB34D3393C4A183F9351A5E857A12199DE8E64`

The direct benchmark completes with stable timing, identical structural counters
and the accepted image MD5 `c51fc41af64962783759a2ef762777a8`.
