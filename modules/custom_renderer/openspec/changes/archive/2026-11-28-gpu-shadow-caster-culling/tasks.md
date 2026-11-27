## 1. Shadow Baseline and Shared Ownership

- [x] 1.1 Define a shared runtime shadow frame and view model for directional
  cascades and positional faces; verify compile-time layout and ownership tests
  cover each view type
- [x] 1.2 Extend the custom-renderer shadow handoff with view identity, depth
  target or atlas rectangle, CPU caster list, GPU list and count handles,
  maximum draw count, and revision data; verify no Forward+ private type is
  required
- [x] 1.3 Implement runtime directional CSM target, cascade, refresh, and
  submission ownership using the configured cascade mode; verify a four-cascade
  reference renders without baked data
- [x] 1.4 Implement runtime point cube and dual-paraboloid target ownership and
  depth submission; verify both representations render and can switch at
  runtime
- [x] 1.5 Implement runtime spot-light positional target ownership and depth
  submission; verify its atlas rectangle and depth output
- [x] 1.6 Add CPU shadow-depth pipelines for supported opaque, alpha-mask,
  double-sided, reverse-cull, and dynamic geometry classes; verify each variant
  appears in RenderDoc and the CPU reference
- [x] 1.7 Add profiling and RenderDoc markers for every CPU caster query,
  filtering pass, shadow view, depth pass, and submission; verify four point
  lights report every phase separately
- [x] 1.8 Record fixed and moving CPU references for directional CSM, one,
  four, and thirty-two point lights, and spot lights; verify candidate,
  accepted, face, CPU, GPU shadow, target-memory, and submission costs are
  recorded

## 2. Contracts and Budgets

- [x] 2.1 Freeze the surface-aware caster, light-view, compact-list, command,
  count, and mixed CPU/GPU batch ABI with size and alignment checks; verify
  multi-surface meshes and multiple shadow pipeline classes are representable
- [x] 2.2 Define and verify revision invalidation for transforms, visibility,
  layer and caster masks, light parameters, mesh structure, material pipeline,
  and geometry lifetime
- [x] 2.3 Define a 128 MiB shadow-culling working-set budget excluding depth
  targets; verify view metadata, indices, commands, and counters are accounted
  and an over-budget frame selects the CPU path
- [x] 2.4 Define separate shadow-target and shadowed-light budgets for
  directional CSM, cube/DP positional shadows, and the thirty-two-light stress
  scene; verify 192 positional faces receive explicit resolution or fallback
  decisions
- [x] 2.5 Define the deterministic CPU/GPU selection policy and one-time
  diagnostics for capability, budget, unsupported-caster, and editor safety;
  verify diagnostics report the selected path before submission
- [x] 2.6 Confirm a new shadow store is used instead of the existing
  4096-instance, 512-material, and 4096-command batching limits; verify the
  shadow stress data can be represented independently

## 3. Rendering-Device Indirect Count

- [x] 3.1 Enable and query Vulkan `drawIndirectCount`; verify unsupported
  Vulkan configurations fail capability admission before GPU path selection
- [x] 3.2 Expose indexed and non-indexed indirect-count commands through
  `RenderingDevice`; verify a minimal test renders the count stored in a device
  buffer
- [x] 3.3 Add indirect and count buffer usage, alignment, and command-graph
  tracking; verify a compute-write to indirect-read test inserts the required
  transition
- [x] 3.4 Validate `maxDrawIndirectCount`, count offset and four-byte extent,
  count alignment, stride minimum and alignment, and the complete
  `command_offset + max_draw_count * stride` extent; verify invalid ranges are
  rejected
- [x] 3.5 Validate the existing Vulkan and D3D12 driver indirect-count calls
  through the public interface; verify backend-specific alignment and usage
  failures produce deterministic errors

## 4. GPU Caster Data and Path Composition

- [x] 4.1 Implement persistent GPU caster records for instance transform,
  world bounds, layer and caster masks, surface index, geometry range,
  primitive, index format, shadow-pipeline class, cull mode, and revisions;
  verify a storage self-test resolves stable identities
- [x] 4.2 Implement frame-safe transform and record updates using
  `RenderingDevice::get_frame_delay()` or an explicit fence; verify in-flight
  work never observes overwritten records
- [x] 4.3 Integrate mesh, surface, material, transform, visibility, and mask
  revisions; verify add, remove, clear, reload, replacement, and material
  change invalidate dependent state
- [x] 4.4 Build one conservative scene-wide shadow candidate pool without
  per-light CPU convex queries; verify off-screen casters that can affect the
  main view remain candidates
- [x] 4.5 Classify each caster surface as GPU-eligible or CPU fallback exactly
  once per view; verify alpha-mask, skinned, blend-shape, non-indexed, and
  incompatible layouts take the CPU path
- [x] 4.6 Combine GPU and CPU batches within one shadow view without duplicate
  surface draws; verify mixed-path images and GPU draw counts match reference
  accounting
- [x] 4.7 Support non-indexed canonical geometry required by the existing pool
  and define which non-indexed meshes remain on CPU; verify unsupported cases
  are counted without silent omission
- [x] 4.8 Reclaim removed records and report active, free, pending, and stale
  capacities; verify repeated scene reload leaves no unbounded growth

## 5. Shadow Views and GPU Culling

- [x] 5.1 Generate immutable directional CSM view records with cascade split,
  fit, stabilization, planes, target, receiver and caster masks, and revisions;
  verify four cascade views match the CPU reference
- [x] 5.2 GPU-cull static opaque CSM casters as the first vertical slice;
  verify accepted and rejected counts match a deterministic CPU oracle
- [x] 5.3 Generate point cube views with independent face planes and metadata;
  verify each face produces a distinct reference caster count
- [x] 5.4 Generate dual-paraboloid and spot views; verify both representations
  match their CPU reference caster sets
- [x] 5.5 Implement GPU caster rejection against planes, range, visibility,
  layer and caster masks, pipeline class, and cull eligibility; verify the CPU
  oracle covers every input
- [x] 5.6 Before GPU selection, reserve command and compact-index capacity for
  every candidate in each view; verify an all-accepted view cannot overrun its
  storage
- [x] 5.7 Reject the GPU path before submission when the full-capacity contract
  cannot be satisfied; verify forced small-budget tests never record
  out-of-range commands
- [x] 5.8 Cache static view lists only when static caster revisions, masks, and
  view description are unchanged; verify any static revision rebuilds the
  affected global cache
- [x] 5.9 Re-cull all dynamic casters for every relevant view each frame;
  verify a caster moving into a previously rejected view appears in the same
  frame
- [x] 5.10 Add a delayed diagnostic path for counts and memory; verify culling,
  render-thread profiling, and RenderDoc inspection do not force count readback
- [x] 5.11 Enable static opaque GPU culling for positional views after the CSM
  slice passes; verify cube, DP, spot, and CSM use the shared view and list
  contracts

## 6. Renderer Integration and Lifecycle

- [x] 6.1 Render CPU fallback and GPU indirect batches into the same
  directional and positional depth targets; verify RenderDoc shows valid
  composition for each view type
- [x] 6.2 Bypass only the GPU-eligible per-light CPU traversal; verify the
  main-thread path still processes CPU-only casters and does not scan the full
  candidate set
- [x] 6.3 Preserve the complete CPU shadow path for unsupported devices,
  over-budget frames, editor safety, and the image oracle; verify environment
  selection and capability rejection occur before GPU command recording
- [x] 6.4 Add cleanup and reset handling for shadow frames, caster records,
  views, targets, lists, counts, and caches; verify renderer recreation,
  device reset, and shutdown without validation errors
- [x] 6.5 Expose bounded diagnostics for views, candidate and CPU lists,
  accepted and rejected counts, command capacity, working-set bytes, shadow
  target budget, cache state, storage path, CPU time, and GPU time

## 7. Validation

- [x] 7.1 Add runtime self-tests for directional CSM, cube, dual paraboloid,
  spot, stale conversion, mixed CPU/GPU batches, capacity rejection, removal,
  and record recycling; verify all self-tests pass
- [x] 7.2 Compare CPU-reference and GPU-culled images for CSM, point, and spot
  shadows with fixed and moving casters, moving lights, mesh reload, material
  change, and removal; verify all results meet image tolerances
- [x] 7.3 Benchmark one, four, and thirty-two point lights and a four-cascade
  directional light with the 12K-mesh stress scene; verify primary CPU culling
  remains below 1 ms and total shadow GPU time, target memory, and submission
  cost are reported separately
- [x] 7.4 Verify the 128 MiB shadow-culling budget and positional shadow-target
  budget at the stress configuration; verify over-budget inputs switch to CPU
  before submission and report the reason
- [x] 7.5 Capture and inspect Vulkan RenderDoc frames for CSM, cube, DP, spot,
  mixed CPU/GPU batches, and indirect-count draws; verify counts, lists,
  commands, and state transitions match diagnostics
- [x] 7.6 Run editor viewport, scene reload, strategy switch, renderer restart,
  device-reset simulation, and Debug builds; verify shadow correctness and no
  GPU validation errors
- [x] 7.7 Run `openspec validate gpu-shadow-caster-culling --strict` and verify
  the change remains structurally valid
