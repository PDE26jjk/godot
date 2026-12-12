# Frame graph device capabilities

## Choosing a path

The 2026-12-12 integration keeps the original renderer as the default. Set
the following process variables before launching the development editor or
the benchmark. Run each comparison in a fresh process. No project setting or
scene conversion is needed.

| Variable set to 1 | Scope and behavior |
| --- | --- |
| `GODOT_RD_PARALLEL_RECORDING` | Allocate up to eight secondary draw lists per frame slot on the main Vulkan device. Only explicitly requested single-subpass lists with actual draws participate. |
| `GODOT_RD_ASYNC_COMPUTE` | Enable a separate compute family when available and create storage and uniform buffers with concurrent sharing. |
| `CUSTOM_RENDERER_ASYNC_CLUSTERS` | Request overlap of the cluster build and opaque rasterization. With no dedicated compute queue the build stays on graphics. |
| `CUSTOM_RENDERER_ALIAS_STORAGE` | Permit a smaller ordinary transient storage buffer to occupy an expired larger allocation. Indirect, exported and overlapping ranges cannot be overwritten. |
| `CUSTOM_RENDERER_INDEXED_MATERIALS` | Select one non-uniform sampled descriptor array for the existing 16 material pages. It uses set zero and preserves the original page and layer encoding. |
| `GODOT_RD_MESH_SHADER` | Request Vulkan EXT mesh shaders during device creation. |
| `CUSTOM_RENDERER_MESH_SURFACES` | Request GPU-generated mesh-task counts for GPU scene pages. Requires the preceding device option. Ineligible surfaces retain the vertex path. |
| `CUSTOM_RENDERER_BACKEND_PROBE` | Development-only isolated device checks. This consumes the diagnostic frame and skips normal scene rendering. |

The renderer can select the switches independently. For example, enable only
the two compute options to compare queue scheduling without changing material
or geometry pipelines. Add `CUSTOM_RENDERER_TEMPORAL_STAND_IN=1` to exercise
the extra surface attachment and optional shading input. The probe and the
temporal test should both be disabled for timing.

## Composing a larger pipeline

Use the temporal feature as a reference for registering an extension without
editing the clustered strategy. The following are scheduling examples for
future work. They are not enabled rendering effects.

| Work | Input and lifetime | Suggested schedule and downstream contract |
| --- | --- | --- |
| Offscreen camera | Its own projection, size and viewport history | Request a sub-view at `UPDATE`. Import its resulting texture in the parent view. |
| Weather and water | World-owned fields and a fixed-step simulation | Advance once per engine frame. Publish the new state for geometry and lighting. |
| Probe or atmosphere cache | Long-lived pages or LUTs with an update budget | Select dirty regions at `UPDATE`, keep remaining work queued and publish a valid previous result until replacements are ready. |
| Visibility | A depth pyramid and GPU-written work lists | Explicitly order pyramid construction, binning and the indirect consumer. Keep the counter in the graph. |
| Motion or material masks | Feature-owned surface chunks | Register the output at startup. Read the populated attachment after `OPAQUE`, with no independent geometry traversal. |
| Indirect light | World data, G-buffer and per-view history | Publish a named output before declaring the producer at `LIGHTING_INPUTS`. Both lighting consumers can use the neutral fallback. |
| Volumes and refraction | Computed 3D extent and optionally a snapshot of scene color | Integrate after the inputs are available. Preserve the pre-composite version when a later writer overwrites it. |
| Temporal resolve | Camera history, jitter and internal resolution | Set inputs during `update_scene`. Order reconstruction at `POST_TRANSPARENT` or `UPSCALE` and hand off the final color to `PRESENT`. |

Order passes with anchors and explicit edges. Resource access informs
validation, lifetime and queue eligibility. It cannot repair a missing
dependency. Keep texture-heavy work on graphics until the device implements
image ownership and layout transitions for a separate family.

## Device scheduling

The graph pairs an explicitly asynchronous compute pass with the next eligible
raster pass. It checks explicit edges, logical handles, external RIDs, history
owners and physical pool slots. Device-level dependencies can still reject the
pair. The current implementation admits one buffer-only pair per device frame.
Compute lists that bind images stay on graphics. Render targets, history and
texture layout transitions remain on the graphics queue.

The device inserts two ordering nodes, retains the cluster scan's internal
barriers and timestamps, and splits the graphics submission around the
independent draw. The prefix signals distinct binary semaphores for graphics
and compute. The suffix waits for both. The ordinary frame fence consequently
covers both queues. A frame slot is recycled only after its fence completes,
including during synchronous flushes. The queue labels are logical decisions.
`inputs.previous_device_slot` reports the previous completed use of the same
device slot. Its timestamp intersection measures overlap of recorded intervals,
not simultaneous occupancy of every execution unit.

Godot's obsolete `draw_list_begin_split()` always returns `ERR_UNAVAILABLE`.
The new native `draw_list_end_parallel()` requests worker recording after
validation. Workers use independent command pools and immutable command bytes.
The rendering thread finalizes the render pass and framebuffer, then consumes
the secondary buffers in scheduled order. Multi-subpass, empty and excess
lists remain inline. Original feature callbacks never run concurrently against
the mutable RenderingDevice state.

## Storage handover

The placed object has its own native buffer, RID and range. The original
allocation outlives it. The graph delays handover through the last reader,
adds an alias barrier on each first use including subsequent frame reuse and
advances the logical generation. Placement rejection falls back to an ordinary
allocation. Vulkan uses VMA suballocations, D3D12 uses D3D12MA alias resources,
and Metal uses an existing placement heap and offset when available. The
current scope is storage buffers. Texture placement and general heap packing
are outside this implementation.

The device probe writes two disjoint 4,096-byte and 256-byte scratch ranges,
resolves them into an 8 by 8 checkerboard, and compares every byte to the
separate allocation result. It repeats on the same graph. A separate compute
probe uses two lanes with divergent descriptor indices and checks the returned
colors. Both tests exercised real placement and indexing on Windows Vulkan and
D3D12. Metal has source changes only and needs a platform build and test.

## Geometry and material paths

The mesh path reads the canonical indexed vertex pages as storage, using the
existing packed normal, tangent and UV layout. Compute emits indirect mesh
group dimensions and a separate visible-record index table. Each mesh group
expands up to 32 indexed triangles into 96 vertices. Geometry from the same
page can also be read through fixed vertex input during warm-up. The device
graph combines these read-only access masks. Fragment shader chunks, culling
classes and the original G-buffer formats are shared by both paths.

This path exercises actual GPU-generated indirect mesh draws. It does not
precompute locality-optimized meshlets, compress topology or perform individual
meshlet occlusion tests. The mesh stage is native-only to preserve the existing
script resource arrays. The Vulkan driver enables the extension only on request
and skips the optional re-spirv optimizer for unsupported mesh instructions.
The D3D12 NIR and Metal shader translators do not currently implement the mesh
stage and reject it before stage table lookup. Keep task 8.5 open.

The optional page table uses GLSL `nonuniformEXT` and preserves implicit
texture derivatives. Every array element has a valid fallback. The default
path retains the 16 individual page bindings. The indexed material path needs
no dedicated feature set for the pages. Other features still use their own
sets. This is a bounded descriptor table, with no unbounded heap or general
Godot material-language syntax. Keep task 8.6 open for the wider contract.

## Verification and reproduction

Follow [the Rider build procedure](../frame_architecture_execution.md#2-build-procedure).
Use the [existing fixture commands](frame_architecture_validation.md#reproduction)
with the options above. For backend-only validation use the following in an
isolated development process.

```powershell
$exe = 'R:\git\godot\bin\godot.windows.editor.dev.x86_64.console.exe'
$project = 'R:\git\godot_projects\orthographic-1'
$env:CUSTOM_RENDERER_BACKEND_PROBE = '1'
$env:CUSTOM_RENDERER_GRAPH_VALIDATE = '1'
foreach ($driver in @('vulkan', 'd3d12')) {
    & $exe --path $project --rendering-method custom_clustered `
      --rendering-driver $driver --resolution 1280x720 --disable-vsync `
      --audio-driver Dummy --quit-after 6 res://tests/forward_material_compatibility_fixture.tscn
}
```

Check the API name and both probe success messages. An unsupported-device
message indicates fallback. A zero process exit alone is insufficient. The
probe does not change the Vulkan-only scene backend gate.

During review, two queues in a single Vulkan family produced no measurable
overlap on this RTX 3070 Laptop GPU. The final scheduler uses a dedicated
family. Six fixture configurations produced matching images and identical
logical order between the worker and graphics fallback runs. In one Bistro
diagnostic run, all 16 sampled completed slots overlapped by 267,264 to
296,960 ns. Four secondary lists were recorded by three to four workers.
Queue availability was also tested with the device queue option disabled.
A second physical single-family GPU was not available.

In the Vulkan material fixture capture, RenderDoc event 71 was
`vkCmdDrawMeshTasksIndirectCountEXT` with two subcommands, followed by
ordinary forward draws. At event 72 the outputs were five G-buffer attachments
and depth. The capture had 72 events, seven conventional draws and no high
severity replay messages. The tool counts mesh dispatches separately. Match
frame-ring resources by RID. Present-based capture numbering can differ from
the engine frame counter by one.

The generated development build banner can lag the source revision. Preserve
the actual commit and the active flags alongside benchmark runs. The Windows
Ninja graph uses a response-file rule for some D3D12 objects which can omit
header tracking even with English diagnostics. After an interface change
verify that the concrete driver object was actually recompiled.

## Acceptance measurements

These tests used the Windows x86-64 development editor built from
`42ee3d49ce`, Vulkan, the RTX 3070 Laptop GPU, 1280 by 720, MSAA off, 300
warm-up frames and 120 measured frames per process. Graph validation and
dumps were disabled for timing. CPU and GPU values are medians of the three
per-process medians. Graph statistics pool the 360 frame samples per profile.

| Profile | CPU ms | GPU ms | Graph median us | Graph p95 us | Graph max us | Frames above 100 us |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Default | 7.766 | 3.662 | 50 | 81 | 116 | 6 |
| Async clusters, workers and indexed pages | 8.184 | 3.646 | 58 | 86 | 150 | 5 |
| Previous profile plus mesh surfaces and storage placement enabled | 7.857 | 3.402 | 55 | 81 | 117 | 5 |

All nine runs had identical structural counters. The original three fixture
hashes held. The default and queued Bistro images matched the historical
reference byte for byte. Mesh rendering differed at two of 921,600 pixels by
one code value, within the repository comparator's tolerance. The mesh shader
expands vertices and is not guaranteed to be faster. Caching per-page labels
and reusing the page set across cull classes reduced the mesh graph median
from 107 to 55 us in these runs. The placement switch permits reuse when a
suitable lifetime exists. The backend test explicitly verifies the reuse.

The current review accepts graph declaration plus compilation when **each
individual run** meets p95 at or below 100 us. The run values were 97, 71,
71, 89, 86, 78, 71, 87 and 81 us. The original strict check remains visible
as `strict_passed`. Across all 1,080 samples, 16 exceeded the ceiling.
The command-line runner still checks comparability, exact structural counts
and timing stability separately. Compare the requested feature switches in
the aggregate with the runtime dump to distinguish fallback.

Resource validation covers graph handles, cache generations, framebuffers and
explicitly declared built-in draw and compute bindings. Its accepted boundary
does not include intercepting arbitrary raw RenderingDevice calls in future
third-party callbacks. UNSAFE host steps retain their explicit side effects.
The graph tests intentionally reject stale handles and undeclared descriptors.
