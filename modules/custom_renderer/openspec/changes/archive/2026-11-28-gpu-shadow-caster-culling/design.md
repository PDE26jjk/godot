## Context

See `proposal.md` for motivation. The custom renderer now has a runtime
shadow-depth path that consumes `render_shadows` and `render_shadow_count`;
this change formalizes its ownership, CPU fallback, and GPU caster culling.
`RenderShadowData` still carries CPU instance arrays, so the scene-wide
candidate handoff remains a separate borrowed interface.

The custom batching GPU storage also has fixed limits of 4096 instance records,
512 material records, and 4096 indirect commands. It is not a suitable shadow
store for the 12K-caster stress target and must not be stretched implicitly.

The first validated backend is Windows Vulkan. Directional CSM is part of the
first shadow baseline; its view contract is prepared for later unified shadow
storage management. D3D12 follows the same high-level contract after Vulkan.

## Goals / Non-Goals

**Goals:**

- Establish dynamic CPU reference shadows for directional CSM and point/spot
  lights in the custom renderer.
- Introduce one shared shadow-frame and shadow-view ownership model from the
  beginning.
- Remove per-light, per-face CPU traversal of GPU-eligible static opaque
  surface casters.
- Preserve correctness when unsupported casters remain on the CPU path.
- Expose device-side indirect count with complete Vulkan limits and feature
  handling.
- Guarantee capacity correctness before GPU culling is selected.
- Make memory, culling, shadow rendering, submission, fallback, and cache state
  observable.

**Non-Goals:**

- Implement deferred lighting, clustered light shading, GI, SDFGI, VoxelGI, or
  lightmaps.
- GPU-cull skinned, blend-shape, alpha-mask, or incompatible geometry in the
  first vertical slice.
- Introduce VSM, EVSM, virtual shadow maps, or offline shadow baking.
- Implement a general GPU occlusion-culling system for the main camera.
- Support Metal in the first milestone.

## Decisions

### Establish a custom shadow baseline before GPU optimization

The change first adds a runtime shadow frame with CPU caster lists and real
shadow-depth rendering. Directional CSM is implemented first, followed by
point cube/dual-paraboloid and spot views. The CPU baseline is both a visible
feature and the image reference for GPU culling.

The shadow manager owns view descriptions and render submission, but reuses
`LightStorage` runtime depth targets where their semantics fit. It does not
inherit `RenderForwardClustered` or depend on its private state.

Alternative rejected: adding GPU culling directly into a renderer that does not
render shadows. Compute output would have no valid destination or reference.

### Use a shared shadow-view contract

Directional cascades and positional light faces are represented by the same
view descriptor: revision, world-to-light transform, projection or six planes,
range, face or cascade index, receiver layers, caster mask, and depth target.

The first renderer maintains separate directional and positional atlas/cube
resources internally. The contract lets a later shadow manager unify resource
allocation, runtime caching, and eventual virtual shadow paging without
changing lighting consumers.

Alternative rejected: separate unrelated CSM and positional shadow systems.
That would duplicate culling, diagnostics, and future migration work.

### Keep the candidate handoff independent of public object layout

The scene cull layer publishes its conservative shadow-caster union through a
render-thread-local handoff for the duration of `render_scene()`. The handoff is
cleared immediately after the call and does not add members to
`RenderShadowData`, `RenderDataRD`, or renderer base classes.

This boundary is intentional. Adding apparently harmless fields to the shared
`RenderShadowData` layout caused heap corruption across Forward+, mobile,
custom, D3D12, and Vulkan even after all tracked translation units were rebuilt.
The side channel avoids changing public object layout while preserving borrowed
pointer lifetimes for the synchronous render call.

Alternative rejected: extending `RenderShadowData` with scene-candidate
pointers. The engine-wide layout change is not safe enough for this isolated
feature.

### Model GPU culling at shadow-draw granularity

The GPU caster record describes a shadow-draw candidate, not only a mesh
instance. It includes:

- instance transform and conservative world bounds;
- surface and geometry range;
- primitive and index information;
- layer and shadow-caster masks;
- pipeline or material-shadow class;
- cull mode, double-sided behavior, and alpha-mask eligibility;
- scene, mesh, surface, and material revisions.

The first GPU-eligible subset is static opaque triangles using one unified
depth pipeline per cull mode. Indexed surfaces are consumed directly. Canonical
non-indexed triangle surfaces may be converted to indexed page ranges by the
existing geometry pool before GPU submission. Alpha-mask, skinned, blend-shape,
and incompatible vertex layouts remain in a CPU batch.

The renderer composes the GPU and CPU batches within each shadow view. A
surface is assigned to exactly one path, preventing double rendering or
silently missing geometry.

Alternative rejected: culling only mesh instances and deferring surface/pipeline
selection to draw time. Shadow indirect commands require a valid surface,
geometry range, and pipeline before submission.

### Implement directional CSM before positional GPU culling

The directional shadow baseline uses the engine's configured cascade mode and
validated four-cascade setup. Cascade fitting and stabilization use the current
camera projection, with runtime updates and no baked scene data.

After the shared CPU depth path is stable, the first GPU-culling vertical slice
targets static opaque CSM casters. Positional cube, dual-paraboloid, and spot
views follow through the same view and caster interfaces.

Alternative rejected: GPU-culling positional faces before validating CSM and
shared shadow ownership. CSM supplies the simplest multi-view path, does not
change between cube representations, and establishes the shadow manager that
the later unified design needs.

### Guarantee capacity before selecting the GPU path

The first version uses the conservative full-capacity contract. When the GPU
path is selected, every view's command and compact-index capacity is at least
its current candidate count. Therefore GPU culling cannot produce a valid
visibility result that lacks storage for every accepted caster.

If the configured global shadow-culling budget cannot provide that capacity,
the renderer selects the complete CPU path before submitting GPU culling. It
does not wait for a GPU overflow flag, because waiting would require count
readback or defer correctness to a later frame.

The initial working-set budget is 128 MiB for view metadata, compact indices,
commands, and counts, excluding shadow-depth targets. A 12K-caster and 32-cube
light stress configuration remains within that budget or uses the documented
CPU fallback. Future bounded compaction is a separate optimization.

Alternative rejected: post-GPU overflow diagnostics with best-effort lists.
That cannot satisfy correctness without CPU readback.

### Expose indirect count with complete device constraints

The public rendering-device and graph paths add indirect-count commands matching
the existing Vulkan and D3D12 driver methods.

The implementation must:

- enable and query Vulkan `drawIndirectCount`;
- reject unsupported capability combinations before selecting the GPU path;
- enforce `max_draw_count <= maxDrawIndirectCount`;
- validate the complete `command_offset + max_draw_count * stride` extent;
- validate `count_offset + sizeof(uint32_t)` and alignment;
- enforce the backend minimum stride and alignment;
- require indirect and count buffer usage flags;
- transition compute-write buffers to indirect-read state.

Alternative rejected: relying on the native call to fail validation at draw
time. Invalid ranges must be rejected before submission.

### Partition static and dynamic shadow work

Static caster view results may be cached only when all static caster revisions,
all static shadow-caster masks, and the complete view description are
unchanged. Any relevant static scene or light change invalidates the affected
global static cache.

Dynamic casters are GPU-culled against every relevant view each frame and then
combined with the static list. A moving caster can therefore enter views that
previously rejected it without invalidating unrelated static data.

Record lifetime uses `RenderingDevice::get_frame_delay()` or an explicit fence.
The same rule applies to culling view, index, command, compact-list, and count
buffers that remain readable by indirect draws. A hard-coded two-frame window
is not sufficient.

Alternative rejected: invalidating cached views only where a moving caster was
previously accepted. A caster may enter a different view or alter depth
coverage in any view.

### Keep separate budgets for culling and shadow targets

The culling budget covers GPU caster records, views, indices, commands, and
counters. Shadow target memory is budgeted separately because 32 cube lights
expand to 192 faces.

The shadow-light budget determines how many positional lights receive
high-resolution cube or atlas entries. CSM uses its configured atlas and
cascade count. Unsupported or over-budget lights do not silently lose their
CPU caster lists; they reduce shadow allocation priority or remain unshadowed
according to explicit light selection rules.

The first runtime limits are 64 MiB for directional targets, 256 MiB for
positional targets, 32 positional shadowed lights, and 192 positional cube
faces. Directional and positional allocations are accounted separately.
Positional lights are accepted in deterministic view order until the light
limit is reached. If the positional target budget is exceeded, positional
views are cleared and reported as unshadowed rather than partially rendering
with an implicit allocation. Directional views are treated the same way when
their target budget is exceeded.

Alternative rejected: treating 32 cube lights as 32 shadow resources. The
actual view and target count is six times larger.

### Select the GPU path in deterministic stages

The renderer applies selection gates in this order: explicit environment
disable, optional editor safety override, required indirect and storage
capabilities, shadow geometry readiness, caster and view capacity, full
working-set budget, and indirect descriptor availability. The first failing
gate determines the CPU fallback reason.

Path selection, unsupported caster fallback, and over-budget decisions emit at
most one diagnostic per reason. Positional light and target-budget decisions
also report total faces, rendered faces, unshadowed faces, and the selected
face-size range. GPU count and time diagnostics are delayed and bounded; count
readback never occurs in the submission frame.

### Reset shadow state without retaining stale device handles

Shadow reset releases parent uniform sets before deleting the caster store that
owns their buffers, then releases culling resources, pipelines, shaders, caches,
counters, frame-local candidate maps, and diagnostic state. Renderer recreation
uses the same cleanup path before constructing new resources.

The next render after a reset performs full initialization and waits for shadow
geometry readiness before selecting the GPU path again. Test hooks can request
an in-place reset or full shadow-renderer recreation at a selected frame. These
hooks exercise simulated device reset and renderer restart without changing
the normal runtime path.

### Run structural and device smoke tests at shadow initialization

Shadow initialization runs the handoff self-test, caster-storage lifecycle
self-test, and a GPU culling smoke test covering directional, cube,
dual-paraboloid, and spot view types. The culling test combines a nearby
indexed caster, a view-rejected caster, and a CPU-only unsupported caster so
the GPU and CPU accounting remains exhaustive without duplicate draw
ownership.

The same self-test verifies stale record updates retain stable identities,
removed records are reclaimed through the frame-delay window, repeated reloads
do not grow storage, and rejected capacity cannot satisfy the full-capacity
contract.

### Measure shadow phases independently

Performance runs use the 12K-mesh stress scene with configurable directional,
omni, and spot lights. Fixed and moving CPU-reference runs disable GPU caster
selection. GPU runs record accepted and rejected caster-view pairs, culling
working-set bytes, shadow target bytes, CPU view filtering, CPU submission,
GPU culling, and complete GPU shadow work.

GPU timestamps span from before culling dispatch through completion of the
shadow depth submissions. They are separate from CPU submission and target
memory accounting, so culling cost is not inferred from wall-clock frame time.

### Validate command composition with RenderDoc

RenderDoc captures use deterministic command-line test options because the
injected process does not inherit ad-hoc scenario environment variables. A
`--force-shadow-redraw` option keeps otherwise static shadow views in the
captured frame. The RenderDoc-injected self-test defers synchronous GPU count
verification, while normal runtime initialization still executes the complete
self-test.

After the current working-tree fixes are recaptured, the recorded command
streams must match diagnostics for all four view types. The existing captures
are historical and must not be used as current acceptance evidence.
Directional CSM, cube, dual-paraboloid, and spot captures use indirect-count
draws into their expected depth targets. The mixed capture contains both a
direct CPU fallback draw and indirect GPU draws in the same shadow pass and
target. All captures pass high-severity clean validation and exact draw/pass
count assertions.

### Validate both indirect-count backends

An isolated startup test exercises the public
`draw_list_draw_indirect_count()` path on Vulkan and D3D12 using a minimal
pipeline and a zero device count. The zero count prevents test geometry from
affecting the frame while still reaching the backend indirect-count command.

The same test verifies deterministic public validation for zero maximum count,
command and count offset alignment, stride alignment and minimum size, missing
indirect usage, command and count range overflow, and the finite device limit
where one exists. Vulkan and D3D12 produce the same core diagnostics; D3D12
also exercises its bounded maximum draw-count rejection.

## Data Flow

```text
RendererSceneCull
  -> shared ShadowFrame
       -> directional cascade views
       -> positional cube / DP / spot views
       -> CPU fallback surface batches
       -> GPU-eligible static and dynamic surface batches

GPU eligible batch
  -> compute culling per view
  -> compact indices and device count
  -> indirect indexed shadow draws

CPU + GPU batches
  -> shared runtime shadow-depth targets
  -> deferred and forward lighting sampling
```

Required handoff fields:

- shadow view RID or stable view index;
- depth target and atlas/cube rectangle;
- CPU fallback caster list;
- GPU compact-list and count-buffer RIDs;
- expected maximum draw count;
- static and dynamic revisions;
- path-selection and capacity diagnostics.

## Risks / Trade-offs

- **Broadened scope** -> implement the CPU baseline and CSM first, then land the
  static opaque GPU slice before enabling dynamic or alpha-mask GPU culling.
- **Mixed-path complexity** -> assign each surface to exactly one path and test
  the combined image per view.
- **Conservative capacity growth** -> report working-set bytes and fall back to
  CPU when the shadow-culling budget cannot cover all candidates.
- **192 positional faces at 32 lights** -> keep a separate shadow-light and
  target-resolution budget; do not infer target capacity from light count.
- **Stale dynamic transforms** -> revision checks and frame-delay or fence-based
  record lifetime.
- **Backend divergence** -> capability-gate every required feature and keep the
  CPU path as the visual reference.
- **Editor interactions** -> test scene reload, editor viewport rendering,
  renderer recreation, and device reset before GPU culling is default.

## Migration Plan

1. Add dynamic CPU shadow-depth rendering and references for directional CSM
   and positional lights.
2. Extend `RenderDataRD` and shadow frame handoff with shared view and mixed
   CPU/GPU caster information.
3. Introduce persistent GPU caster and view data for static opaque CSM
   casters.
4. Add indirect-count support and validate complete Vulkan limits.
5. Enable GPU culling for static opaque positional views.
6. Add dynamic caster culling while unsupported surfaces remain on the CPU
   path.
7. Add conservative static-view caching and runtime invalidation.
8. Package the unified view manager for later directional, positional, and
   virtual shadow storage integration.

Rollback selects the complete CPU shadow path; scene data and lighting require
no migration.
