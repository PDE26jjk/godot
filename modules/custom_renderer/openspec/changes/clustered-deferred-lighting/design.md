## Context

See `proposal.md` for motivation. The custom renderer batches eligible opaque
surfaces and keeps transparent and skinned geometry on direct paths. Geometry
contract version 2 uses position, packed normal, packed tangent with
handedness, and UV1 at a 32-byte stride. Material records expose emission,
roughness, metallic, AO, channel flags, alpha-scissor metadata, and packed
page/layer placements for all six texture channels. Albedo, normal, roughness,
metallic, AO, and emission share the material page pool.

The reproducible scene inventory is recorded in
`docs/benchmarks/clustered_deferred_scene_inventory.json`. It reports 1999
surfaces, all with normal, tangent, and UV1 data. Actual normal textures cover
1995 surfaces, metallic and roughness textures cover 1963 surfaces, emission
textures cover 7 surfaces, and AO textures cover none. No surface uses alpha
scissor, alpha hash, alpha depth prepass, or a non-default UV1 transform.

The shadow prerequisite supplies a shared runtime manager for directional CSM
and positional depth shadows. The first deferred lighting implementation is
validated without shadows before CSM and positional sampling are added.

The existing MCP server can launch or attach only to a viewport-capture child
process. Godot's Visual Profiler data belongs to an active game debugger session
launched from the editor, so it is unavailable through the current MCP process
model.

## Goals / Non-Goals

**Goals:**

- Produce complete dynamic direct lighting with no baked GI or lightmaps.
- Expand geometry and material contracts enough to represent the scene's
  supported StandardMaterial3D PBR surfaces.
- Keep opaque deferred geometry, light records, and cluster data on the GPU.
- Support 10,000 active unshadowed local lights with bounded memory and
  correctness-preserving overflow.
- Sample runtime directional CSM and point/spot shadows.
- Keep transparent rendering ordered, lit, and independently replaceable.
- Preserve a surface-description boundary for a future VisBuffer frontend.
- Observe the user's active editor and debugger session without launching an
  agent-owned performance instance.

**Non-Goals:**

- Implement a visibility buffer in this change.
- Implement VSM, EVSM, MSM, virtual shadow maps, or shadow baking.
- Implement GI, SDFGI, VoxelGI, SSR, SSGI, or lightmaps.
- Implement TAA or deferred hardware MSAA.
- Replace the transparent path with order-independent transparency.
- Support custom shaders or rectangular area lights without a documented
  fallback.
- Treat editor F10 counters as equivalent to Visual Profiler frame markers.
- Build a general editor remote-execution or UI-automation service.

## Decisions

### Use clustered deferred for the first dynamic-lighting pipeline

An opaque pass writes compact surface data, followed by clustered deferred
lighting. Transparent geometry uses a dynamically lit forward shader with the
same light-cluster and shadow data.

This is selected over visibility-buffer rendering because deferred is easier to
validate with StandardMaterial3D, while the current performance problem is
outside material resolve. A future visibility buffer can replace the opaque
frontend behind the same surface contract.

Alternative rejected: visibility buffer immediately. It does not fix shadow
caster selection and adds compute material resolve, derivatives, wave
coherence, and AA constraints before a dynamic-lighting baseline exists.

### Expand geometry and material inputs as explicit prerequisites

Canonical geometry gains a versioned layout supporting:

- position;
- geometric normal;
- tangent with handedness;
- UV1.

The target packed stride is 24 to 32 bytes. The exact layout is frozen with
size, alignment, and shader-interface assertions. Compressed source data is
decoded during geometry conversion; unsupported source layouts remain direct.

Material input supports albedo, normal, roughness, metallic, ambient occlusion,
and emission channels when enabled by StandardMaterial3D. Texture pages, UV
transforms, sampler classes, and texture revisions are part of the material
record and pipeline identity.

A compatibility inventory is required before freezing the layout. It records
actual normal, roughness, metallic, AO, and emission textures, tangents,
compression, alpha scissor, double-sided mode, and UV transforms. The existing
`normal_enabled` count alone is not sufficient evidence.

Alternative rejected: reconstructing every normal map from derivatives at draw
time. Geometry edges, UV seams, mirrored UVs, and packed tangent spaces would
not match StandardMaterial3D closely enough.

### Keep material residency under explicit channel budgets

The current aggregate source-plus-page residency budget is provisionally
1.5 GiB, subdivided into albedo, normal, packed material-channel, and emission
budgets. This is a guardrail for the current allocator, not an accepted target
footprint.

The measured Bistro residency is approximately 416 MiB of unique compressed
source textures plus approximately 683 MiB of page arrays. However, each page
currently reserves 32 layers regardless of demand. The measured page
allocation is therefore approximately 267 MiB larger than a one-copy,
demand-sized layout would require.

The source inventory reports DXT1/BC1 and DXT5/BC3 textures with complete mip
chains; no uncompressed resident PBR source is accepted by the page path.
Surface-level resolution counts are 1,083 at 2048 by 2048 and 912 at 16 by 16.
The resident allocator has 10 pages and therefore 320 fixed layers. It uses 187
layers, for 58.4 percent layer utilization and 133 reserved empty layers.
A perfectly proportional demand-sized page allocation would be approximately
399 MiB, or roughly 284 MiB below the current page allocation. This is a
sizing bound rather than an allocator result because page formats, dimension
groups, and layer occupancy cannot be perfectly repacked without the
follow-up inventory.

Per-unique-texture resolution and sampled-format distribution is not yet
retained by the allocator. The reproducible surface inventory and aggregate
source accounting are measured; unique-texture histograms, source-RID sharing,
fragmentation, and mip-tail residency remain part of the deferred follow-up.

Over-budget textures or unsupported channel combinations route their surfaces
to the forward or direct fallback. Existing revision and transactional page
allocation rules remain mandatory.

Alternative rejected: adding normal and material pages without a new aggregate
budget. The current albedo pages already duplicate a substantial source
texture set.

### Defer texture streaming and demand-sized pages

Texture streaming and page-capacity right-sizing are intentionally outside this
change. They require a separate design covering residency planning, mip-tail
selection, eviction, frame-delay-safe replacement, descriptor updates, and
fallback behavior.

The follow-up design SHALL first inventory unique textures per channel by
dimensions, sampled format, mip count, compression, source allocation, sharing,
and render-target status. It SHALL then compare demand-sized page arrays,
fixed-size overflow pages, mip streaming, and backend-specific bindless source
views before changing the 1.5 GiB provisional ceiling.

Acceptance for the follow-up is expected to report page-layer utilization and
allocation overhead, preserve zero Bistro material-budget fallbacks, and select
a target aggregate budget from measured unique texture payload plus explicit
headroom.

### Use a compact single-sample G-buffer

The first vertical slice uses 24 bytes of color surface data per pixel plus
depth:

- world position: RGBA16F, 8 bytes;
- shading normal and roughness: RGBA8, 4 bytes;
- base color: RGBA8, 4 bytes;
- metallic, AO, and surface coverage: RGBA8, 4 bytes;
- emission: RGBA8, 4 bytes.

The additional world-position attachment avoids deriving position from the
engine depth convention during the first integration. It is an explicit
intermediate step toward the replaceable surface-description boundary; a later
VisBuffer frontend may reconstruct position from depth and omit this
attachment.

Alpha scissor is evaluated during surface generation. Double-sided surfaces
flip the shading normal for back faces. Normal mapping uses the canonical
tangent basis; surfaces without compatible tangent data are not accepted by
the deferred path when a normal texture is enabled.

Alternative rejected: four full-resolution RGBA16F attachments. It wastes
bandwidth and would make the current deferred baseline unrepresentative.

### Use 32 by 32 tiles with 32 view-depth slices

The cluster grid uses 32 by 32 pixel screen tiles and 32 view-depth slices.
Larger tiles reduce count, prefix, prepare, and scatter work while the lighting
shader still resolves only the lights overlapping the current tile and slice.
Editor-main-scene profiling accepts the added lighting overdraw because the
complete cluster build path remains faster than the 16 by 16 variant.
Orthographic cameras divide the valid near-to-far range linearly. Perspective
cameras use a logarithmic distribution and the engine's depth convention.

The initial budgets are:

- 16,384 persistent light records;
- 256 light indices per cell before global overflow;
- 8,388,608 global light-index entries, approximately 32 MiB as 32-bit values.

The grid dimensions are derived from the render size. Offset, count, and index
buffers are resized with the viewport.

Alternative rejected: 16 by 16 tiles in the first version. They were replaced
after profiling showed that cluster construction cost dominated the reduced
lighting overdraw.

### Assign lights from their affected cell bounds

For each light, the builder projects its influence into a clipped screen tile
range and depth-slice range. Work is emitted only for that affected range; the
GPU does not test every light against every cluster.

The builder counts references, performs prefix sums, and scatters compact light
indices. Cell lists and the global list use stable light IDs.

Directional lights and screen-filling local lights enter the global
large-contribution list. If a cell exceeds 256 references or the global index
budget is exhausted, affected lights enter the same global list so no light is
silently dropped. This preserves correctness at increased shading cost.

If the bounded global index storage itself cannot represent another
assignment, the renderer switches that view to the unclustered correctness
fallback. The fallback evaluates every visible supported light for each shaded
surface, reports the overflow count, and remains in use until the light and
cluster set fits again. Overflow can therefore reduce performance, but it
cannot drop lighting or make the result depend on update order.

Alternative rejected: dropping overflow lights or deferring correctness to a
later frame. The result would depend on camera and update order and fail the
no-bake dynamic-light contract.

### Upload lights through persistent dirty records

The renderer converts engine light data into stable custom light records
containing type, transform, color, energy, range, attenuation, spot parameters,
shadow index, flags, and revision.

Only changed records are uploaded. Removed lights release IDs after the device
frame-delay safety window. Shadowed-light indices use the shared shadow-view
identity supplied by the shadow manager.

Alternative rejected: rebuilding all 16K light records every frame.

### Separate shadowed and unshadowed light lists

Every visible supported light remains available to cluster assignment. Only a
configured subset allocates directional or positional shadow targets.
Shadowed and unshadowed lists share the material shader permutation and differ
through light-record flags and shadow indices.

Directional CSM uses the shared directional shadow manager. Point and spot
shadows use the shared positional shadow manager.

Alternative rejected: implicit shadowing for every visible light. It couples
light count to shadow-target capacity without a quality benefit.

### Use dynamic depth maps with PCF first and PCSS later

The initial filter is stable PCF over runtime CSM and positional depth maps.
PCSS is added as an optional quality mode after correctness. VSM is excluded
because it does not reduce caster selection and adds moment, blur, point-light
seam, and light-bleeding complexity.

Alternative rejected: VSM as the first filter. The current measured problem is
caster culling, not PCF sampling.

### Preserve a replaceable opaque surface contract

Clustered lighting consumes coverage, world position, normal, base color,
roughness, metallic response, material flags, and shadow indices through a
surface interface.

The first implementation fills it from the deferred G-buffer. A later
visibility-buffer implementation may resolve equivalent values from an
instance/triangle ID buffer without changing:

- cluster layout;
- light records;
- shadow selection;
- transparent ordering;
- final compositing.

Alternative rejected: binding clustered lighting directly to G-buffer texture
layouts.

### Attach profiling through an editor bridge

Performance acceptance uses a reusable Godot editor plugin plus a loopback MCP
bridge. The editor plugin registers an `EditorDebuggerPlugin`, enables the
built-in `visual` profiler on request, captures
`visual:hardware_info` and `visual:profile_frame`, and stores a bounded frame
ring buffer. The MCP server reads that buffer without launching another editor
or game.

Godot currently sends known debugger messages only to their built-in parser.
The editor-debugger path will offer those messages to registered plugin
captures as well while preserving the built-in handler. This reuses the exact
Visual Profiler payload and avoids exposing or scraping internal
`EditorVisualProfiler` UI state.

Editor F10 counters remain a separate `editor.stats` source. They describe the
editor scene viewport and custom-renderer counters; they are not Visual Profiler
frames from the running game.

The detailed bridge contract is maintained in
`godot-mcp/docs/editor_visual_profiler_bridge.md`. It defines project-local
discovery, loopback JSON transport, token validation, marker-path
reconstruction, aggregate statistics, and bounded storage.

Alternative rejected: parsing the Visual Profiler tree controls. The visible
tree contains only the selected frame, depends on translated labels, and cannot
provide raw frame history or stable marker paths.

Alternative rejected: requiring projects to write benchmark reports manually.
That preserves the process mismatch and makes comparisons depend on the active
scene, warmup, and frame selection being communicated by hand.

### Use spatial AA only in the first deferred path

The first deferred opaque path uses one surface sample per pixel and SMAA as
the quality target, with FXAA as a lower-cost option. TAA is excluded because
motion vectors, history, disocclusion, and dynamic geometry need a separate
design. Hardware-MSAA viewports use the documented base-color fallback.

Alternative rejected: claiming TAA in this change through
`_render_buffers_get_velocity_texture()`, which currently returns an invalid RID
and has no history implementation behind it.

## Architecture

```text
Versioned geometry + PBR material inputs
  -> opaque surface pass
  -> compact G-buffer
  -> 32x32x32 light clusters
  -> deferred direct lighting
       -> global large/overflow light list
       -> default directional CSM and positional shadow sampling
  -> transparent forward lighting
  -> SMAA/FXAA and post processing
```

The deferred and transparent paths share:

- stable light records and cluster storage;
- shadowed/unshadowed light membership;
- directional CSM and positional shadow indices;
- camera and exposure data;
- GPU timing and diagnostic counters.

Performance observation has a separate control path:

```text
Existing editor
  -> active F5 game debugger session
       -> visual profiler messages
            -> Godot MCP editor bridge
                 -> loopback report request from MCP
```

## Risks / Trade-offs

- **Scene material coverage** -> complete the actual texture and tangent
  inventory before freezing the vertex and material ABI.
- **Material memory growth** -> enforce channel and aggregate budgets with
  direct fallback.
- **10K assignment cost** -> emit work only for affected cells and move large
  or overflowing lights into the global list.
- **Global overflow shading cost** -> retain correctness, expose counts, and
  tune capacities from measured workloads rather than dropping lights.
- **Cluster seams and depth errors** -> test known points against a CPU oracle
  for orthographic and perspective cameras.
- **G-buffer bandwidth** -> freeze a compact layout and compare explicitly with
  the base-color and future VisBuffer frontends.
- **Normal-map mismatch** -> use authored or validated canonical tangents and
  route unsupported tangent spaces to forward fallback.
- **Transparent cost** -> implement a real lit forward path and do not claim
  the existing 570 direct surfaces become cheaper.
- **AA limitations** -> expose single-sample deferred and retain the MSAA
  fallback.
- **Shadow-target pressure** -> separate visible and shadowed light budgets and
  rely on the shared shadow manager's target policy.
- **Editor overlay and dynamic deformation acceptance** -> final completion is
  gated on `renderer-editor-overlay-skinned-forward`, which covers editor gizmo
  semantics and active-version/deformation-revision correctness for animated
  surfaces.
- **Profiler data ambiguity** -> label Visual Profiler frames and editor
  viewport counters separately, record frame ranges and warmup exclusions, and
  reject stale bridge discovery records.
- **Profiler overhead during long sessions** -> use explicit start/stop controls
  and bounded frame/area storage with no sampling while disabled.
- **Multiple editor windows** -> return separate sessions and require an
  explicit session identifier when more than one matches the project.

## Migration Plan

1. Inventory actual vertex attributes and StandardMaterial3D channels.
2. Version and implement geometry and material input expansion.
3. Capture a dynamic-light reference from a controlled forward path.
4. Implement opaque surface capture and validate decoded attributes without
   lighting.
5. Implement the 32x32x32 cluster builder and validate against a CPU oracle.
6. Add deferred direct lighting without shadows.
7. Integrate directional CSM and positional PCF from the shared shadow manager;
   add PCSS after correctness.
8. Implement the ordered transparent forward lighting path.
9. Validate 10K-light capacity, overflow, memory, and performance.
10. Add the editor-attached MCP profiler bridge and use it for optimization
    measurements from the user's active editor session.
11. Select clustered deferred as the default custom strategy only after image,
    fallback, memory, and performance acceptance pass.

Rollback keeps the existing base-color strategy selectable. No scene asset or
baked-data migration is required.
