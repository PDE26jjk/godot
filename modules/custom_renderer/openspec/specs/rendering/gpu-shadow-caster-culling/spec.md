# gpu-shadow-caster-culling Specification

## Purpose

Provide dynamic directional and positional shadow-depth rendering, generate
GPU caster visibility for supported surfaces, and define a unified runtime
shadow-view contract without requiring GI, lightmaps, or other baked data.

## Requirements

### Requirement: Dynamic shadow-depth rendering exists before GPU culling

The custom renderer SHALL render runtime depth shadows for directional CSM and
point and spot lights. The path MUST be usable with no baked lightmap, GI
probe, or offline shadow data.

#### Scenario: Directional CSM baseline

- **WHEN** an enabled directional light casts shadows
- **THEN** the custom renderer SHALL render its configured runtime cascades
  into directional shadow targets

#### Scenario: Point-light baseline

- **WHEN** an enabled point light casts shadows
- **THEN** the custom renderer SHALL render its configured cube or
  dual-paraboloid depth representation

#### Scenario: Spot-light baseline

- **WHEN** an enabled spot light casts shadows
- **THEN** the custom renderer SHALL render a runtime positional shadow view

#### Scenario: No baked lighting data

- **WHEN** the scene contains no baked lighting data
- **THEN** directional and positional shadows SHALL still render and update
  dynamically

### Requirement: Directional and positional views share a shadow contract

Directional cascades and positional light faces SHALL expose a common runtime
view description containing identity, transform or planes, range, target,
mask, revision, and caster-source information. The contract MUST support later
unified management of directional, positional, and other runtime shadow
storage.

#### Scenario: Directional cascade view

- **WHEN** a directional cascade is rendered
- **THEN** its view SHALL use the shared shadow-view handoff

#### Scenario: Positional face view

- **WHEN** a point or spot face is rendered
- **THEN** its view SHALL use the same handoff and diagnostics model

#### Scenario: Future shadow storage

- **WHEN** directional and positional storage are later managed by one shadow
  manager
- **THEN** lighting consumers SHALL not require a different caster-list or
  view-selection contract

### Requirement: Caster eligibility is surface-aware and current

GPU caster input SHALL describe the drawable shadow surface, not only the mesh
instance. Inputs MUST include transform, conservative bounds, masks, geometry
range, primitive and index information, shadow pipeline or cull class, and
revision data sufficient to reject stale GPU work.

#### Scenario: Multi-surface mesh

- **WHEN** one mesh has multiple caster surfaces with different or shared
  shadow pipelines
- **THEN** each surface SHALL have an independently valid caster record

#### Scenario: Moving caster

- **WHEN** a caster moves or changes visibility
- **THEN** shadow views SHALL use the new data without retaining the previous
  visibility result

#### Scenario: Changed mesh structure

- **WHEN** a mesh surface is added, removed, reloaded, or replaced
- **THEN** shadow work referencing the previous geometry revision SHALL NOT be
  submitted

#### Scenario: Removed caster

- **WHEN** a caster is removed
- **THEN** later shadow views SHALL NOT reference its device-side records

### Requirement: Mixed CPU and GPU caster paths remain correct

When GPU culling is selected, GPU-eligible surfaces and unsupported CPU
surfaces SHALL be composed into the same shadow view. Each surface MUST be
assigned to exactly one path.

#### Scenario: Unsupported geometry

- **WHEN** a caster uses an unsupported alpha-mask, skinned, blend-shape, or
  geometry-layout path, or an unsupported non-indexed layout
- **THEN** it SHALL render through the CPU path without being omitted from the
  view

#### Scenario: Mixed scene

- **WHEN** one shadow view contains GPU-eligible and CPU-only casters
- **THEN** both groups SHALL contribute to the same depth target without a
  duplicate surface draw

### Requirement: GPU culling is capability-gated

When the GPU culling path is selected, every active supported shadow view SHALL
use GPU-generated caster visibility. The renderer SHALL first verify all
required indirect, descriptor, shader, and buffer capabilities. Otherwise it
MUST select the complete CPU path before submitting GPU commands.

#### Scenario: Supported Vulkan device

- **WHEN** the active Vulkan device supports the complete required feature set
- **THEN** supported views SHALL select the GPU culling path

#### Scenario: Missing device capability

- **WHEN** indirect count, indirect first instance, required shader storage, or
  another required feature is unavailable
- **THEN** the renderer SHALL use the CPU path and emit one actionable
  diagnostic

### Requirement: Draw counts stay device-side

The GPU path SHALL use a device-side command count. The primary path MUST NOT
wait for a caster or command count before recording or submitting a shadow
pass.

#### Scenario: Current-frame count

- **WHEN** a shadow count is produced by compute in the current frame
- **THEN** draw submission SHALL consume it through a count buffer

#### Scenario: Diagnostic counters

- **WHEN** diagnostics request culling counts
- **THEN** the renderer SHALL read them through a delayed diagnostic path
  rather than stalling the render thread

### Requirement: Capacity is guaranteed before GPU selection

Every selected GPU shadow view SHALL reserve command and compact-index capacity
for its complete candidate set. If the configured global budget cannot provide
that capacity, the renderer MUST use the CPU path before submission. It MUST
NOT depend on a post-GPU overflow signal to preserve correctness.

#### Scenario: Capacity equals candidate count

- **WHEN** every caster is accepted by a view
- **THEN** the view SHALL still have storage for every accepted command

#### Scenario: Capacity cannot cover candidates

- **WHEN** the full-capacity contract cannot be satisfied
- **THEN** the renderer SHALL select the CPU path for that frame and report
  the budget reason

#### Scenario: Forced small-capacity test

- **WHEN** a test lowers the shadow-culling budget below the candidate set
- **THEN** the GPU path SHALL be rejected before submission and no out-of-range
  command SHALL be recorded

### Requirement: Indirect-count ranges are valid before submission

The renderer SHALL validate complete command, count, stride, offset, alignment,
usage, and backend-limit constraints using the maximum submitted draw count.
The Vulkan path MUST enable and query indirect-count support.

#### Scenario: Maximum command range

- **WHEN** a view submits a maximum draw count
- **THEN** the complete command extent SHALL fit inside the command buffer

#### Scenario: Count buffer range

- **WHEN** a count buffer is bound
- **THEN** its offset, alignment, usage, and four-byte count range SHALL be
  valid

#### Scenario: Compute-to-indirect synchronization

- **WHEN** compute writes caster lists and counts used by a later draw
- **THEN** graph tracking SHALL insert the required indirect-read transition

### Requirement: Static caching cannot serve stale results

Static view lists MAY be cached only while the relevant static scene revision,
caster masks, and view description are unchanged. Dynamic casters SHALL be
re-evaluated for every relevant view and combined with the static list.

#### Scenario: Static scene and light

- **WHEN** all static inputs remain unchanged
- **THEN** the renderer MAY reuse a static caster list

#### Scenario: Static caster changes

- **WHEN** a static caster, mask, mesh, material pipeline, or shadow view
  changes
- **THEN** affected cached static results SHALL be rebuilt before use

#### Scenario: Dynamic caster enters a view

- **WHEN** a dynamic caster moves into a view that previously rejected it
- **THEN** current-frame dynamic culling SHALL add it without depending on the
  cached static list

### Requirement: Shadow results match the CPU reference

GPU-culled views SHALL match the CPU reference for supported surfaces within a
documented tolerance. Directional CSM, point cube/DP, spot, static, moving,
reloaded, and removed cases MUST be covered.

#### Scenario: Directional CSM comparison

- **WHEN** the CPU and GPU paths render the same CSM scene
- **THEN** every cascade SHALL remain within the documented image tolerance

#### Scenario: Positional shadow comparison

- **WHEN** the CPU and GPU paths render the same point or spot scene
- **THEN** the composed shadow coverage SHALL remain within the documented
  tolerance

#### Scenario: Dynamic invalidation

- **WHEN** a caster, mesh, material pipeline, or light changes between frames
- **THEN** the next frame SHALL NOT show stale or missing shadow coverage

### Requirement: Shadow work is observable

The renderer SHALL expose per-view candidate, CPU fallback, accepted, rejected,
command, cache, memory-budget, CPU-time, GPU-cull-time, shadow-render-time, and
submission diagnostics.

#### Scenario: Four point lights

- **WHEN** four shadow-casting point lights are active
- **THEN** diagnostics SHALL report every positional view and distinguish
  culling, rasterization, and submission cost

#### Scenario: Thirty-two cube lights

- **WHEN** the thirty-two-light stress scene is active
- **THEN** diagnostics SHALL report 192 positional views, shadow-target budget,
  culling-memory budget, and any CPU fallback

#### Scenario: Repeated unsupported condition

- **WHEN** the same fallback reason persists across frames
- **THEN** the renderer SHALL avoid unbounded repeated logging

### Requirement: GPU work lifetimes remain safe

Records, lists, commands, and counts referenced by in-flight GPU work MUST NOT
be overwritten before that work completes. Record reuse SHALL use the device
frame delay or an explicit fence. Device reset, renderer shutdown, and resource
reload MUST release or invalidate dependent shadow state.

#### Scenario: Rapid light update

- **WHEN** views change on consecutive frames
- **THEN** in-flight shadow work SHALL retain the records associated with its
  own frame

#### Scenario: Renderer shutdown

- **WHEN** the renderer shuts down while shadow submissions are pending
- **THEN** dependent resources SHALL be released without use-after-free or
  device validation errors
