## Why

The custom clustered renderer (`custom_clustered`) renders direct-lit images
that match the baseline without indirect lighting, and its sources are now
grouped into `core/`, `frame/`, `gpu/`, `shadow/`, `lights/` and `tools/`. The
split only moved definitions into more translation units. The runtime structure
did not change:

- One class owns the frame. `ClusteredShadingStrategy`
  (`frame/clustered_shading_strategy.h`, 593 lines) keeps 159 data members:
  every shader, pipeline bucket, uniform-set cache, GPU buffer, material
  registry, scene-record table and diagnostic flag. Its `prepare()`
  (`frame/clustered_shading_strategy.cpp:820`) and `render()` (`:2405`) call
  every stage of the frame in a fixed order.
- Every new rendering feature has to edit those two functions and add members
  to that class. Which stages run is decided by hand-written conditions that
  nothing records, and which stage produces or consumes a resource is written
  down nowhere. The scene-only black screen fixed at
  `frame/clustered_shading_strategy.cpp:2017` was such a condition being
  wrong. Nothing records what a frame actually did, so such a failure had to
  be found by reading code.
- Leftovers of the rename are still in the tree.
  `benchmarks/run_direct_path_benchmark.mjs:137-138` rejects
  `custom_clustered` and aborts, `README.md:79-82` and `:92-93` list files that
  no longer exist, and `CustomBaseColor` names remain at
  `core/custom_scene_renderer.cpp:688,847` and
  `frame/clustered_shading_strategy.cpp:140,148,156`.
- Shader code lives in five `.glsl` files and five C++ headers that hold GLSL
  text. `D_GGX`, `sample_shadow_pcf`, `sample_shadow_pcss` and
  `sample_light_shadow` exist twice (`shaders/forward_pbr_shaders.h:383,441,461,566`
  and `shaders/clustered_deferred_shaders.h:492,643,672,785`). All 68
  descriptor bindings of the two lighting headers sit in set 0.

Sky, decals, reflections, GI, volumetric effects, temporal antialiasing and
post-processing all have to fit into this frame. They need a structure in which
a feature is one unit that declares what it reads and writes, instead of more
branches inside `prepare()` and `render()`.

## What Changes

- Establish a frame-equivalence safety net before any structural work: repair
  the benchmark harness and the README, remove the residual names, move the GLSL
  text of the five headers into `.glsl` files with shared includes, capture
  reference images and prove that the capture repeats, then record the baseline
  of the cleaned renderer.
- Add a `FrameGraph`: the passes of one `_render_scene()` call with their
  declared resources, ordered by explicit dependence edges — the stage anchors
  generate them and a feature adds its own — sorted topologically with the
  order of addition as the tie-break. A resource declaration never decides the
  order; it gives the lifetime of transient resources, the validation of
  undeclared use and the frame dump. The graph removes the passes whose results
  reach no sink. Resources have an explicit, a scaled or a computed size,
  including 3D textures and arrays. The graph has a CPU budget.
- Let a feature offer a per-surface output, such as motion vectors or a
  material mask, so that a new G-buffer channel does not edit the surface
  feature.
- Add a `SceneContext` that exists once per `_render_scene()` call and holds
  the engine's render data, the frame slot, the camera, the target, the history
  handles and the graph. State that outlives frames stays in long-lived objects
  that are handed to features explicitly.
- Let a feature set the inputs the whole frame shares (camera jitter, exposure,
  internal resolution) before any pass is declared. Temporal upscaling and
  temporal antialiasing need that.
- Let a feature keep state across frames: caches with a per-frame work budget,
  updated once per engine frame and shared by every later call of that frame.
- Support temporal passes with per-viewport history resources (a pass names
  the frame it reads and the frame it writes) and one asynchronous readback
  helper for delayed GPU-to-CPU results.
- Define `RenderFeature`: a self-contained rendering capability that declares
  the features it requires, adds passes at named stage anchors and offers
  bindings to shading passes. Optional inputs fall back to neutral defaults,
  and alternative methods for one input offer the same binding.
- Make the two steps that only `CustomSceneRenderer` can perform today
  replaceable like everything else. The renderer hands the strategy a
  `SceneHost` interface with two steps, rendering the shadow maps and
  presenting the frame. Two features wrap them as passes of the graph. A later
  feature that is selected instead of them (ray-traced shadows, a custom post
  chain) leaves `CustomSceneRenderer` unchanged, and the recorded order of the
  commands stays what it is today.
- Move the existing stages into features: surface routing, light clusters,
  opaque G-buffer with GPU scene records, deferred lighting, forward surfaces,
  fallback and compatibility passes. `ClusteredShadingStrategy` shrinks to the
  adapter that runs the graph behind the existing `CustomShadingStrategy`
  boundary.
- Give each new feature its own descriptor set and record the active shading
  features in the pipeline key, with a budget on the number of pipeline
  variants.
- Add the concepts a shipped open-world pipeline needs beyond passes and
  resources: GPU-built work lists with indirect dispatch, versioned (snapshot)
  reads of a resource, sub-views rendered inside the frame, simulation state
  with a fixed step, frame conventions every pass must respect, and several
  acceleration structures with instance masks.
- Keep pooled transient storage safe: a cache keyed by a raw RID must not
  outlive the resource the graph assigned to that RID.
- Make the frame that ran readable. The graph exists in code only, so the
  inspection tool is a dump of one frame: every pass in execution order,
  including the two host steps, with its feature, its stage anchor, its time
  and the reason it was removed, and for every resource the pass that wrote
  it, the passes that read it and its lifetime.
- Add a resource-access validation mode and a structural self-test, and verify
  that images and frame times match the recorded baseline.

## Capabilities

### New Capabilities

- `custom-renderer-frame-architecture`: frame graph, scene context, long-lived
  state and cross-frame caches, history resources, `RenderFeature` with stage
  anchors, feature-owned shader bindings, and the frame dump.

### Modified Capabilities

- None. `custom-scene-foundation` keeps holding, including that the strategy
  completes the presentation path: it does so through the present step of the
  host.

## Impact

- `modules/custom_renderer/core/custom_scene_renderer.cpp`: the shadow block
  (`:637-686`) and the output block (`:690-710`) become the two methods of the
  `SceneHost` interface, and `_render_scene()` keeps the setup, `prepare()` and
  `render()`.
- `modules/custom_renderer/frame/`: `ClusteredShadingStrategy` and its partials
  become the adapter plus one feature per stage. The frame graph kernel and the
  context are new files in the same directory.
- `modules/custom_renderer/gpu/`, `lights/`, `core/`: the existing pools,
  stores and caches gain frame and release hooks; `CustomPipelineCache` gets
  the shading feature mask in its key; `core/custom_scene_renderer.cpp:715-729`
  keeps reporting the other entry points as unsupported.
- `modules/custom_renderer/shaders/`: the five headers with GLSL text become
  `.glsl` files with shared includes. Pipeline identities change once, because
  the shader hash is a hash of the text.
- `modules/custom_renderer/benchmarks/` and `README.md`: `custom_clustered` and
  the current file layout.
- `openspec/changes/clustered-deferred-lighting` has 10 open tasks and
  `openspec/changes/pipeline-warmup` has 29. This change moves the code that
  their tasks 4.6 and 7.2-7.4 edit and changes the pipeline key that
  `pipeline-warmup` builds on, so the order of the three changes has to be
  decided before this one starts (see design.md, Open Questions).
- `servers/rendering/` and `drivers/`: a task group for the engine
  capabilities the architecture needs and the engine does not expose today.
  The engine is modifiable, so they are planned work with a cost each, not
  unreachable: a public subpass binding (the driver and the device already
  support subpasses and multipass framebuffers), a queue assignment for
  asynchronous compute (the device graph already owns a secondary queue
  family), parallel pass recording (`draw_list_begin_split()` and the
  secondary command buffers already exist), placed resources for transient
  aliasing, and — at the largest cost — mesh shaders and bindless descriptor
  indexing. Which of them this change carries and which become their own
  change is an open question (see design.md, decision 12).
- No change to Godot's public `RenderingServer` API or to scene files.
