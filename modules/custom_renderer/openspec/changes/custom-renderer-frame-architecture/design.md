## Context

`CustomSceneRenderer` derives from `RendererSceneRenderRD`. Its
`_render_scene()` (`core/custom_scene_renderer.cpp:538`) renders one view in a
fixed order:

| Step | Location |
| --- | --- |
| Reflection probe requested: report unsupported and return | `:545-548` |
| `shading_strategy->prepare()`: collect surfaces, refresh materials, commit scene records, upload, cluster, sort, resolve pipelines | `:632` |
| `shadow_renderer->render()`: all shadow views | `:637-686` |
| `shading_strategy->render()`: scene commands, G-buffer, deferred lighting, forward surfaces, or the non-deferred fallback path | `:689` |
| MSAA resolve | `:690-699` |
| `_render_buffers_post_process_and_tonemap()` | `:710` |

Facts the design builds on:

- **One call renders one view.** The framebuffer is one multiview framebuffer
  with `get_view_count()` layers (`:441-443`), and the deferred path requires
  one layer (`frame/clustered_shading_strategy_deferred.cpp:66`). The other
  entry points of the renderer report unsupported and return:
  `_render_material()`, `_render_uv2()`, `_render_sdfgi()` and
  `_render_particle_collider_heightfield()` (`:715-729`).
- **The renderer owns two steps the strategy cannot perform.** The shadow
  renderer needs `get_scene_pass()`, `copy_effects` and the warm-up state of
  the renderer. The post-processing handoff is
  `_render_buffers_post_process_and_tonemap()`, a member of
  `RendererSceneRenderRD`
  (`servers/rendering/renderer_rd/renderer_scene_render_rd.h:115`). The
  renderer already hands the strategy a collaborator at startup, the
  compatibility pass (`core/custom_scene_renderer.cpp:490-493`).
- **The engine has a device command graph, not a frame graph.**
  `RenderingDeviceGraph` (`servers/rendering/rendering_device_graph.h`)
  records draw, compute and raytracing list instructions and tracks resource
  usage for synchronization. It does not decide which stages of a frame run,
  in which order, or which transient resources they share.
- **The editor is not a view kind.** The editor viewport uses the same
  `_render_scene()` path. `Engine::get_singleton()->is_editor_hint()` appears
  in four places, among them the surface collection rule
  (`frame/clustered_shading_strategy.cpp:958-963`).
- **The engine's compositor callbacks** run in this order in Forward+
  (`servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp`):
  `PRE_OPAQUE` `:2257`, `POST_OPAQUE` `:2362`, `POST_SKY` `:2424`,
  `PRE_TRANSPARENT` `:2500`, `POST_TRANSPARENT` `:2562`. The callback types
  are declared at `servers/rendering/rendering_server_enums.h:642-648`. The
  custom renderer does not call `_process_compositor_effects()`.
- `GPUBatching::Budgets::FRAMES_IN_FLIGHT` is 2 (`gpu/gpu_batching_abi.h:125`).
- **The engine's `ClusterBuilderRD`** clusters more than lights: `add_light()`
  and `add_box()` (`servers/rendering/renderer_rd/cluster_builder_rd.h:236,373`).
- **Ray tracing exists below the renderer.** `RenderingDevice` has
  `blas_create`, `tlas_create`, `blas_build` and `tlas_build`
  (`servers/rendering/rendering_device.h:1388-1403`), raytracing pipelines and
  lists, `UNIFORM_TYPE_ACCELERATION_STRUCTURE`
  (`servers/rendering/rendering_device_commons.h:663`) and the device
  features `SUPPORTS_RAY_QUERY` and `SUPPORTS_RAYTRACING_PIPELINE` (`:1038-1039`).
  Nothing in the custom renderer uses them.
- **The render buffers have places for temporal upscaling.**
  `RenderSceneBuffersRD` defines `RB_TEX_COLOR_UPSCALED`,
  `RB_TEX_COLOR_SUBSAMPLED` and `RB_TEX_VELOCITY`
  (`servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h:50-58`).
  The handoff reads the upscaled texture when the scaling mode is temporal
  (`servers/rendering/renderer_rd/renderer_scene_render_rd.cpp:473`). The
  engine's `FSR2Effect` (`servers/rendering/renderer_rd/effects/fsr2.cpp`) is
  run by Forward+ (`forward_clustered/render_forward_clustered.cpp:2567,2608`).
  The custom renderer returns no velocity texture
  (`core/custom_scene_renderer.cpp:735-737`) and writes no motion vectors.
- **How shaders are built.** `GLSL_HEADER` runs `build_raw_headers`
  (`SConstruct:1202`), which expands `#include` (`glsl_builders.py:245-258`)
  and embeds the text. The SPIR-V is produced at runtime by
  `RDShaderFile::parse_versions_from_text()`
  (`frame/clustered_shading_strategy.cpp:139-248`), and the shader variants
  are made by editing the text (`:183-194`, `:232-234`). The hash that
  identifies a shader in a pipeline identity is a hash of that text
  (`frame/clustered_shading_strategy_internal.h:85-87`).
- **What the engine exposes for the frame graph.** Subpasses exist end to end
  except for one binding: `framebuffer_create_multipass()` is public
  (`servers/rendering/rendering_device.h:720`),
  `FramebufferCacheRD::get_cache_multipass()` exists, the driver has
  `Subpass`, `SubpassDependency` and `command_next_render_subpass()`
  (`servers/rendering/rendering_device_driver.h:642-685`), and the device
  already records `add_draw_list_next_subpass()`
  (`servers/rendering/rendering_device.cpp:6638`); there is no public way to
  advance a subpass from a draw list. The device graph owns a secondary queue
  family and a pool of secondary command buffers
  (`servers/rendering/rendering_device_graph.h:919`,
  `rendering_device_graph.cpp:1777-1792`), and `draw_list_begin_split()`
  (`servers/rendering/rendering_device.h:999`) records several draw lists in
  parallel. Ray tracing pipelines, lists and shader binding tables are public
  (`servers/rendering/rendering_device.h:1268-1436`).
- **What the engine does not have at all.** Mesh shaders, amplification
  shaders, bindless descriptor indexing and placed or aliasing resources have
  no occurrence in `servers/rendering/` or in `drivers/`. The engine is
  modifiable, so these are work with a cost, not a limit: decision 12 states
  the cost of each.
## Goals / Non-Goals

**Goals:**

- A new rendering feature is one unit: its passes, its CPU preparation, its
  bindings and the state it keeps. Adding it does not edit
  `CustomSceneRenderer`, the adapter or another feature.
- Every step of the frame that a later feature may replace is a feature. That
  includes the two steps the renderer owns today: the shadow maps and the
  presentation of the frame.
- The order of the passes is written in code, and the graph does not derive
  it from resource declarations. Every resource a pass uses is declared, so
  that the lifetime of transient resources, the validation of undeclared use
  and the frame dump follow from the declarations.
- A feature can keep state across frames (caches with a work budget, per-view
  history, delayed readbacks) and can set the inputs the whole frame shares,
  without adding members to a shared class.
- Images are identical and frame times stay within noise of the recorded
  baseline.
- The frame that ran can be read: which passes ran in which order, which were
  removed and why, and how each resource flowed from its writer to its
  readers.
- The architecture is general enough for the frames of shipped open-world
  pipelines: several resolution tiers, off-screen sub-views, GPU-built work
  lists, world-space caches the GPU updates on demand, snapshot reads
  and simulation state. This change implements
  the kernel and one self-test for each of them, not the features that use
  them.

**Non-Goals:**

- New visual features. This change moves the existing frame onto the structure
  and proves the structure with one test-only feature. Ray-traced shadows,
  post effects and temporal upscaling are features that come later.
- A graph asset, a hand-drawn pipeline or a visual editor. The graph exists in
  code only. The frame dump (decision 9) is the inspection tool. A viewer for
  the JSON dump can come later and is not part of this change.
- Re-laying out the existing descriptor set 0 of the two lighting headers.
  `clustered-deferred-lighting` task 1.4 freezes it.
- Cluster categories for decals and probes. They come with the change that
  adds decals or probes.
- Declared passes inside `CustomShadowRenderer` and inside the engine's
  post-processing path. Each stays one host step.
- Multiview rendering through the graph, new view kinds (reflection probes,
  material previews) and a cached compiled schedule.
- Implementing the engine capabilities of decision 12. They are planned work
  with a cost each; which of them this change carries and which become their
  own change is an open question.

## Decisions

### 1. Names state the lifetime and the role

| Name | Lives for | Holds |
| --- | --- | --- |
| Long-lived objects (`BatchingGeometryPool`, `BatchingMaterialPagePool`, `BatchingGPUStorage`, `GPUSceneStore`, `CustomPipelineCache`, `ClusteredLightBuilder`, caches owned by a feature) | as long as the renderer | state that outlives frames |
| `SceneHost` | as long as the renderer | the two steps only the renderer can perform |
| `SceneContext` | one `_render_scene()` call | the engine's `RenderDataRD`, the frame slot, the camera, the frame-wide inputs, the target size, format and view count, the history handles, the `FrameGraph` |
| `FrameGraph` | one `_render_scene()` call | the passes and resources of the call |
| `PassContext` | one `record()` call | the command list and the frame constants |
| `RenderFeature` | as long as the renderer | one rendering capability and the objects it owns |

Rules:

- "Context" names the two nested scopes only (scene, pass). A context is
  passed down the call, is read by its receivers and is owned by the code that
  created it.
- A long-lived object is named after what it holds (`...Pool`, `...Cache`,
  `...Store`, `...Atlas`). There is no common suffix and no registry. Features
  receive the objects they use through their constructors, so a dependency is
  visible at the construction site.
- A method name says what the method does: `read`, `write`, `read_optional`
  and `record` on a pass, `update_scene`, `add_passes` and `declare_bindings`
  on a feature.
- A term that Unity's Render Graph uses as well is kept only when the word
  itself describes the thing: `PassData` (the resources and parameters a pass
  records with), `record` (the verb of a RenderingDevice command buffer),
  `UNSAFE` (a pass that declares nothing, so the graph cannot protect it).
- Terms that are not kept: `import` (Godot uses the word for asset import, and
  it does not say who owns the resource), `CameraData` (Godot's `CameraData`
  is the camera state passed to `render_scene()`), `RendererList`, and
  `Profile` for anything that is not a measurement.

### 2. One `FrameGraph` per call, compiled on every frame

- The adapter builds one graph per `_render_scene()` call, in `render()`.
- A pass has two phases, declaration and recording. Its declaration lists the
  resources it reads, writes (an attachment included) or reads optionally,
  with `read()`, `write()` and `read_optional()` on the builder that
  `add_pass()` returns. `record()` receives a `PassContext` that hands out the
  resolved resources, together with the pass data the feature attached (its
  `PassData`), and records its commands. A declaration never changes the order
  of the passes.
- Pass kinds are `RASTER`, `COMPUTE`, `COPY`, `RAYTRACE` and `UNSAFE`. `UNSAFE`
  is for steps that record commands the graph cannot see: the two host steps
  and the forward material compatibility pass. An `UNSAFE` pass is never
  culled, and the dump marks it as undeclared.
- Resources enter the graph in three ways. `create_*` makes a transient
  resource whose lifetime the graph computes. `external_texture()`,
  `external_buffer()` and `external_acceleration_structure()` lend a
  long-lived resource that was created outside the graph, such as the shadow
  atlas, a scene record buffer or a top-level acceleration structure.
  `read_history()` and `write_history()` connect a resource to the history
  (decision 3); `read_history()` names the frame it reads, and a history read
  that names none is reported. CPU-side lists (the routed surface lists, the
  visible scene entries) are resources too.
- A transient resource has a description: the type (2D, 3D, array, cube), the
  format, the mip count, and a size that is explicit (a probe atlas of
  512x512), relative to a resolution class of the frame (half of the internal
  size), or computed by the feature (a froxel grid from the internal size and
  a cell size). The resolution classes of a frame are the output size, the
  internal size and the sizes derived from the internal size by a scale. The
  device supports the types (`servers/rendering/rendering_device_commons.h:382-386`)
  and the format fields `depth`, `array_layers` and `mipmaps` (`:437-439`).
- **The order comes from explicit edges, not from resource use.** A pass names
  the passes it depends on. The stage anchor of decision 5 generates those
  edges — every pass at an anchor depends on every pass at the previous anchor
  — and a feature adds edges of its own with `depends_on("name")`. A resource
  declaration never creates an edge.
- **An edge may reorder inside an anchor, never across anchors.** The anchor
  groups stay in anchor order. Inside one group the passes are sorted
  topologically over the edges of that group, and among passes that no edge
  orders, the order in which they were added decides. An edge that points from
  a pass to a pass of a later anchor is a contradiction, not a reordering: the
  anchor chain already makes the later pass depend on the earlier one, so such
  an edge closes a cycle and is reported with both passes and the anchors they
  sit at.
- **What the declarations are for.** They give three things and nothing else:
  the lifetime of a transient resource, from its first write to its last read
  in the sorted order; the validation of undeclared use; and the resource flow
  in the frame dump. A read sees the state the resource holds at the place of its
  pass, which is what makes a read before a write, an in-place read and write,
  and several writers of one resource well defined without any version
  machinery.
- **The declarations are checked against the sorted order.** The validation
  mode scans it and reports a pass that reads a transient resource no earlier
  pass writes, a pass whose declared read depends on a pass the sorted order
  places after it, a resource with several writers (as a note in the dump) and
  a pass that records with a resource it did not declare. None of these reports
  changes the order.
- Compilation removes the passes whose results reach no sink, computes the
  lifetime of each transient resource in the sorted order and pools transient
  storage by size and format. A pass is a sink when it writes an external
  resource — the scene color target among them — writes a history resource, is
  an `UNSAFE` pass, or asks to be kept with `keep()`. `keep()` is explicit,
  never a default, and the dump marks a pass that it keeps.
- **Every pass records its own list.** After `compile()` the graph executes
  the schedule: for each pass in order it adds its profile marker, opens a
  draw list for a raster pass and a compute list for a compute pass, hands
  the list to the pass in its `PassContext`, calls the pass's `record()` and
  closes the list. No list of the graph is open while an `UNSAFE` pass
  records, because an `UNSAFE` pass records its own lists. Adjacent raster
  passes are not merged into one draw list in this change: merging needs the
  attachment set of a pass, which the pass record does not carry, and it
  changes the render pass boundaries that task 6.5 compares. Merging is the
  work of task 8.1.
- **A feature decides whether its passes exist.** `add_passes()` runs on every
  frame, so a feature that does not need one of its passes in this frame does
  not add it: no skin surface in the frame, a switch is off, the view type does
  not take the feature. A pass that is not added is not in the graph at all and
  nothing is allocated for it. This is the only removal a feature decides; the
  removal of a pass whose results reach no reader is the graph's own rule.
- The graph is built and compiled again on every frame. The number of passes
  of a feature may change from frame to frame (one pass per cache page batch
  or per probe ring). Compilation is integer work over pooled arrays and
  allocates nothing after warm-up. Its CPU time is reported with the frame
  statistics.
- **CPU budget.** Declaring and compiling the graph together SHALL take at
  most 0.1 ms per frame on the Bistro scene, in the build the benchmark uses.
  The recorded total CPU time of that frame is 7.66 ms
  (`docs/benchmarks/shadow_incremental_performance.md:149`), so the budget
  is about one percent of it. The number is a proposal for the project owner
  to confirm or change.
- A persistent RID reaches a pass only through an `external_*` declaration. A
  pass that reads a long-lived object directly bypasses the graph; the
  validation mode (`CUSTOM_RENDERER_GRAPH_VALIDATE=1`) reports resources used
  in `record()` that the pass did not declare.
- **Work lists and indirect dispatch.** A work list is a resource whose
  contents are built on the GPU: pixels, rays, tiles or probes binned into an
  index list with a counter. A pass declares `indirect_draw` or
  `indirect_dispatch` and names the counter resource that sizes it. The
  producer of a counter that an indirect consumer names is never removed, and
  the validation mode reports an indirect consumer that names no counter. A
  tiled lighting pass, a ray binning pass and a per-material dispatch all need
  this; without it each of them falls back to a hand-written gate.
- **Snapshots are copies the code asks for.** A pass that has to read the
  state of a resource at its own place while a later pass writes the resource
  itself declares `read_snapshot()`: a G-buffer overlay, a deferred decal that
  writes back, a character layer drawn over a copy. The graph inserts the copy
  at the place of the pass, and the copy is an ordinary transient resource
  with its own lifetime. Because the order is authored, a plain read before a
  write needs no snapshot and no version: it reads what the resource holds at
  that place.
- **Several acceleration structures.** `external_acceleration_structure()` is
  not singular. A frame may hold a main structure, a secondary one and small
  specialized ones, and a `RAYTRACE` pass declares the structure it traces,
  the instance mask and the ray flags, so that a shadow pass and a reflection
  pass can use different masks of the same scene.
- **Pooled storage and caches keyed by RID.** Transient storage is pooled by
  size and format, so a raw RID is not a stable identity of a logical resource.
  A cache keyed by a RID and a frame slot — the texture uniform set cache of
  `frame/clustered_shading_strategy.h` is one — must be keyed by the graph
  handle of the resource, or invalidated when the graph assigns a different
  resource to that RID. The same holds for a framebuffer built from transient
  textures: it is rebuilt when its attachments change. The validation mode
  reports a pass that records with a RID the graph did not hand it.

### 3. State is placed by lifetime

- **Long-lived objects.** The persistent state now held by
  `ClusteredShadingStrategy` moves to the objects that own it. Each gets
  `frame_begin`, `frame_end` and `release`, called in a fixed order by the
  adapter.
- **Cross-frame caches owned by a feature.** A feature that needs a cache which
  is never complete in one frame keeps it in its own long-lived object. The
  cache is updated at most once per engine frame, in `update_scene()`. A
  per-frame work budget decides how much of the queued work runs; the rest
  stays queued. Readers always receive a valid resource, so a partly updated
  cache means a result that lags, never a missing one. A later call in the
  same engine frame reads the cache and does not trigger another update.
- **History.** A history resource is a set of buffers that rotate at the end
  of the call. A pass names the frame it reads and the frame it writes, and
  the graph never assumes one: a temporal accumulator names the frame before
  the current one, a method that keeps several past frames names a frame
  further back, and a pass that reads what earlier passes of this frame wrote
  — a blur or a bloom over the current frame — names the current frame. A
  history read that names no frame is reported by the validation mode. Reading
  and writing the same history says nothing about which frame is read. A
  history has as many buffers as the method needs: two for a temporal
  accumulator, more for a denoiser with a long history. History has a scope.
  Viewport history belongs to the viewport and is attached to its render-buffer
  data (`RenderBufferDataCustom`, `core/custom_scene_renderer.h:46`), so it
  survives frames and is recreated when the viewport is resized. World history
  is state that is not tied to a camera (a weather volume, a probe atlas); it
  lives in the feature's long-lived object and rotates once per engine frame.
- **Delayed readback.** One asynchronous readback helper copies GPU results to
  memory and hands them over a few frames later without a synchronous wait.
  It replaces the readback bookkeeping that `ClusteredShadingStrategy` and
  `CustomShadowRenderer` each keep today.
- **Simulation state.** A simulation is not a cache. It owns ping-pong state,
  advances with a fixed step and may run zero, one or several steps in an
  engine frame; the step never depends on the frame time. Ocean spectra, wind
  fields, weathering accumulation and puddle ripples are simulations. A
  simulation exposes `step(double p_delta)` and publishes its results as
  external resources of the graph.
- **Caches the GPU updates on demand.** A cross-frame cache is updated either
  by a CPU budget or by a signal the GPU produces: a change signal above a
  threshold writes an update list, and the next dispatch reads that list as an
  indirect argument. A world-space probe or radiance cache needs the second
  form, because only the GPU knows how much the lighting changed.

A dynamic indirect-lighting method is the hardest client of these rules, and
no method is chosen here. Whatever a method keeps across frames (a probe
volume, voxel clipmaps, a surface and a radiance cache) is state the feature
owns. Its per-frame GPU work is passes of the graph, bounded by the budget.
Its result is one binding that lighting reads.

### 4. The two host steps are passes

`CustomSceneRenderer` implements a small interface and hands it to the
strategy where it hands over the compatibility pass today
(`core/custom_scene_renderer.cpp:490-493`):

```cpp
class SceneHost {
public:
	// The shadow maps of the frame: core/custom_scene_renderer.cpp:637-686.
	virtual void render_shadow_maps(const RenderDataRD *p_render_data) = 0;
	// The MSAA resolve and the post-processing handoff: :690-710.
	virtual void present(const RenderDataRD *p_render_data) = 0;
};
```

- Two features wrap the steps. The shadow map feature adds the `UNSAFE` pass
  `Shadow Maps` at the `SHADOWS` anchor and declares the shadow atlas as
  written. The present feature adds the `UNSAFE` pass `Present` at the
  `PRESENT` anchor and declares the scene color as read. `_render_scene()`
  calls `prepare()` and `render()` and nothing else of the frame.
- Both steps are replaceable the way every other part is. A feature selected
  instead of the shadow map feature does not add `Shadow Maps`, so no shadow
  map is rendered, and `CustomSceneRenderer` stays as it is. The same holds
  for `Present`.
- The graph sees nothing inside the two passes. It places them by the anchor
  order, and the dump marks them `undeclared`.
- The recorded order of the commands does not change: `prepare()`, the shadow
  views, the scene passes, the resolve and the handoff.
- With this, the code satisfies what `custom-scene-foundation` asks: the
  strategy completes the post-processing and presentation handoff, through
  the host's present step.
- **Host passes declare a contract, not their contents.** `Shadow Maps`
  declares the shadow atlas as written and `Present` declares the scene color
  as read, and nothing else: the graph places the two passes by that contract.
  The dump marks both `undeclared` and lists the side effects the graph does
  not see, among them the caster store, the shadow warm-up state and
  `CustomPipelineCache::end_frame()`. `end_frame()` is called by the adapter
  after the last pass of the graph, before the present step.
- **A frame without a schedule presents nothing.** When `_render_scene()`
  returns before the graph exists — a reflection probe was requested, the
  backend check failed, no strategy is registered, or `prepare()` failed — no
  context and no graph are built and the present step is not run, which is the
  behavior of today. The same rule covers a graph that fails to build: a cycle
  in the edges or a structural error is reported, no schedule is produced, no
  pass is recorded and the present step is not run, so the viewport keeps the
  image of the last frame. A `dev_build` treats such a failure as an error.
- **Sub-views.** A feature may need a second camera inside the same frame: a
  screen inside the scene, a planar reflection, a probe capture, an off-screen
  interface. `render_sub_view()` builds a `SceneContext` and a graph of its
  own, runs the features that are valid for it and returns its output as an
  external resource of the calling graph. The requesting feature declares the
  read, so the ordinary removal rule applies. A sub-view runs at `UPDATE`,
  before the main geometry, and keeps its own history.

How a later change uses it:

- **Ray-traced shadows.** The feature keeps its acceleration structures in a
  long-lived object (a bottom-level structure per mesh and surface revision, a
  top-level structure per frame), builds them at `UPDATE` with the device API
  the engine has, and traces at `LIGHTING_INPUTS` or in the lighting pass.
  Shadow maps and traced shadows become interchangeable for the consumers
  when both offer one binding: a per-pixel transmittance per shadowed light.
  The shadow map feature then gains a pass that resolves its atlas into that
  texture. Moving the consumers to this binding is part of that change, not
  of this one.
- **Post effects and temporal upscaling.** Post effects at internal
  resolution are passes at `POST_TRANSPARENT`. The step from internal to
  output resolution is a pass at `UPSCALE` that writes the render buffer's
  upscaled texture, which the handoff reads when the scaling mode is temporal
  (`servers/rendering/renderer_rd/renderer_scene_render_rd.cpp:473`). The
  upscaler reads the motion vectors, the depth, the reactive mask of the
  forward surfaces and the previous frame through history resources, and sets
  the camera jitter as a frame-wide input (decision 10). Motion vectors are a
  binding that the opaque and the forward features produce; neither writes
  them today. The engine's `FSR2Effect` is one candidate for such a feature.

### 5. `RenderFeature` and the stage anchors

```cpp
class RenderFeature {
	// Features that must be registered before this one. Checked at startup.
	virtual Vector<FeatureId> requires() const;
	// CPU work before the graph is built. May set frame-wide inputs.
	virtual void update_scene(SceneContext &p_scene);
	// Preparation that needs the final frame-wide inputs, then the passes.
	virtual void add_passes(FrameGraph &p_graph, SceneContext &p_scene);
	// Bindings the feature offers to shading passes, declared at registration.
	virtual void declare_bindings(ShadingBindings &p_bindings);
};
```

Startup fails with a message naming the feature when `requires()` names a
feature that is not registered or when the requirements form a cycle.
Camera-dependent preparation (uniform sets, sorting) and everything that
decides from the shadow maps of the frame happens at the start of
`add_passes()`, as `_collect_deferred_shadow_views()` does today
(`frame/clustered_shading_strategy.cpp:2413`).

A feature adds its passes at a stage anchor. Each anchor names a state of the
frame's data, and the anchors generate the dependence edges of decision 2:
every pass at an anchor depends on every pass at the previous anchor. Inside
one anchor the order is the order of addition, unless a feature names an edge
of its own; an edge to a later anchor is reported, never applied. Five anchors
have the position of an engine compositor callback,
so that a later feature can invoke `_process_compositor_effects()` there:

| Order | Anchor | Data that is ready | Engine callback at this position | What runs there after the migration |
| --- | --- | --- | --- | --- |
| 1 | `UPDATE` | scene data: culled lists, indirect arguments, acceleration structures | none | GPU scene command pass |
| 2 | `SHADOWS` | shadow maps | none | `Shadow Maps` (host step) |
| 3 | `PRE_OPAQUE` | | `PRE_OPAQUE` | light cluster build |
| 4 | `DEPTH_PREPASS` | depth before shading | none | nothing yet |
| 5 | `OPAQUE` | the G-buffer | none | G-buffer pass |
| 6 | `LIGHTING_INPUTS` | per-pixel lighting inputs: occlusion, indirect light, shadow transmittance, decals | none | nothing yet |
| 7 | `LIGHTING` | opaque color | none | deferred lighting |
| 8 | `POST_OPAQUE` | | `POST_OPAQUE` | nothing yet |
| 9 | `SKY` | sky drawn | none | background color from the clear |
| 10 | `POST_SKY` | | `POST_SKY` | nothing yet |
| 11 | `PRE_TRANSPARENT` | | `PRE_TRANSPARENT` | nothing yet |
| 12 | `FORWARD` | forward-lit opaque surfaces drawn | none | skinned and blend-shape surfaces |
| 13 | `TRANSPARENT_PREPASS` | depth and normal of transparent surfaces | none | nothing yet |
| 14 | `TRANSPARENT_INPUTS` | inputs that need the transparent depth: reflections of glass and water, refraction background | none | nothing yet |
| 15 | `TRANSPARENT` | transparent surfaces composited | none | transparent surfaces |
| 16 | `POST_TRANSPARENT` | | `POST_TRANSPARENT` | nothing yet (post effects at internal resolution) |
| 17 | `UPSCALE` | | none | nothing yet (the step from internal to output resolution) |
| 18 | `PRESENT` | | none | `Present` (host step) |

Sky comes as two features when it is needed early: the radiance prefilter that
tracing and image-based lighting read runs at `UPDATE`, and the sky dome that
fills the background pixels runs at `SKY`.

Deferred lighting sits before `POST_OPAQUE` because an effect at that anchor
expects a finished opaque color. When the deferred path is not active, the
`OPAQUE` and `LIGHTING` features are replaced by the fallback surfaces feature
that draws straight to the color target
(`frame/clustered_shading_strategy.cpp:2854`).

### 6. Optional inputs, alternative producers and `requires`

- A pass can declare a read as optional. When no feature produces the
  resource, the graph binds a neutral default (a black or white 1x1 texture,
  an empty buffer) and the shader runs without a branch.
- A binding has a name, not an owner. Features that are alternative methods
  for the same input offer the same binding. Indirect lighting from screen
  space, from a probe volume, from a surface cache or from baked data all
  offer `indirect_lighting`; one of them is enabled at a time by a project
  setting, and startup reports two enabled producers of one binding. Deferred
  lighting and forward surfaces read the optional binding and do not know
  which feature produced it. A candidate to evaluate is one feature that
  produces an existing binding, and the images and timings of the baseline
  are the measuring stick.
- Methods that run together offer different bindings. Shadow maps for the far
  field and traced shadows for the near field are two features of one frame:
  one offers `sun_shadow_map`, the other `sun_shadow_transmittance`, and
  lighting reads both. The one-producer rule applies to one binding name.
- A feature that cannot work without another one names it in `requires()`.
  A feature that works better with another one declares the input as optional.

### 7. Shader bindings belong to features

- Each new feature exposes its bindings in its own descriptor set. The set 0 of
  the two existing lighting headers (68 bindings) is not re-laid out by this
  change.
- The pipeline key contains a `ShadingFeatureMask`, the set of shading features
  whose bindings a pipeline was built with. Two feature combinations produce
  two keys.
- GLSL helpers used by more than one shader live in one include file. The four
  helpers that exist twice today are the first to move.
- Per-surface outputs are offered by features as well. A surface output is a
  named attachment together with the shader chunk that fills it: motion
  vectors, a subsurface mask, a material class mask. The opaque surface
  feature builds its attachment list and its pipeline variant from the enabled
  surface outputs. A feature that needs a new G-buffer channel registers an
  output instead of editing the surface feature.
- **How an output reaches the shader.** A surface output is a chunk with a
  named insertion point in the shader text. The surface feature assembles the
  variant from the enabled outputs, so the sources that edit the text
  (`frame/clustered_shading_strategy.cpp:183-194`, `:232-234`) keep working
  and the assembled text is what the pipeline identity hashes.
- **Variant budget.** Without bindless indexing a pipeline is specialized per
  feature combination, so the number of variants is a resource that has to be
  budgeted. Chunks are registered per `(feature, surface output)` pair, the
  graph reports the number of live variants, a variant cache evicts the least
  recently used, and a warm-up list builds the variants of a known frame
  before the first frame is shown. A feature that would exceed the budget has
  to use a runtime binding instead of a define.

### 8. The strategy boundary stays

`CustomShadingStrategy` (`core/custom_shading_strategy.h:40-65`) is the
replaceable shading boundary required by `custom-scene-foundation`.
`ClusteredShadingStrategy` keeps implementing it. It gains one setter,
`set_scene_host()`, next to `set_forward_material_compatibility_pass()`. Its
`prepare()` is `update_scene()`, its `render()` is the graph. The surface-level
queries of the interface (`get_geometry_pool()`, `get_surface_pass_index()`,
`get_surface_order_priority()`) move to the surface routing feature and are
forwarded.

### 9. The frame dump is the inspection tool

The order is written in code and there is no graph asset to look at, so what
a frame actually did — which passes ran, which were removed and how many
there were — is known only after the frame was built. The debug output is
therefore a dump of the frame that ran, and because the graph is built on
every frame, the dump is always the real frame.

- `CUSTOM_RENDERER_GRAPH_DUMP=<file prefix>` writes the dump.
  `CUSTOM_RENDERER_GRAPH_DUMP_FRAMES` selects the frames to write (a list such
  as `1,100,101`); without it only the first frame is written.
- One dump per `_render_scene()` call, written as text to read and as JSON for
  tools.
- Header: frame number, target size, format and view count, the frame-wide
  inputs, the time of each feature's `update_scene()`, the compile time.
- Passes in execution order: index, name, feature, stage anchor, kind, profile
  time, the counters a pass attaches (draw items, scene entries, lights, the
  statistics of `CustomShadowRenderer::Stats` on `Shadow Maps`) and each
  resource with its access. An `UNSAFE` pass carries the mark `undeclared`.
- Removed passes: name, feature, stage anchor and the reason (no reader, or the
  feature did not add it).
- For every pass, the edges it depends on, and whether it ran or was removed.
- In the validation mode, every declared read whose writer the sorted order
  places after the reader, and every resource with several writers.
- Resources: name, kind (transient, external, history), format and size, the
  pass that wrote it, the passes that read it, the lifetime from the first
  write to the last read, and for a history resource the buffer index.
- Bindings: for every optional input, the feature that produced it or the fact
  that the default was bound.
- The RID of each resource is part of the dump, so a dump can be matched with
  a RenderDoc capture.
- Work lists: the counter value, the pass that wrote it and the indirect
  consumers that read it.
- Snapshots: the version that was read and the pass that wrote the original
  afterwards.
- Sub-views: the sub-view's own header and pass list, nested under the pass
  that requested it.
- The frame conventions.
- Pooled storage: the pool entry a transient resource took, and whether it
  reused a RID that another logical resource held in an earlier frame.

Two failures found during this work are what the dump has to explain: a frame
with scene records only must show the G-buffer and lighting passes as executed
and list their readers (the black screen fixed at
`frame/clustered_shading_strategy.cpp:2017`), and a frame that draws a forward
variant must show which uniform set resource each pass received (commit
`fde0e3bf7e`).

### 10. Frame-wide inputs are set once, before any pass is declared

- `SceneContext` carries the inputs the whole frame shares: the camera
  matrices, the sub-pixel jitter, the exposure normalization and the internal
  size. It also carries the camera matrices and the time of the previous
  frame, jittered and unjittered, so that motion vectors can be computed
  without the jitter. The previous-frame values come from the viewport
  history.
- A feature may set them in `update_scene()`. An upscaler sets the jitter and
  the internal size; an auto-exposure feature sets the exposure from the
  result of an earlier readback.
- After all `update_scene()` calls and before the first `add_passes()`, the
  adapter applies them: the jitter goes into the camera matrices, and the
  internal size fixes the size of every transient target of the frame. Every
  pass of the frame sees the same values. A pass never adds jitter on its own.
- The jitter goes into the projection only. The camera transform the engine's
  light and decal buffers were built from (`update_light_buffers()` and
  `update_decal_buffer()` in `core/custom_scene_renderer.cpp`, before
  `prepare()`) stays unjittered, so a jittered frame does not invalidate them.
- **Frame conventions.** Not everything a pass must agree on can be set by a
  feature. The conventions are fixed at startup, readable from the
  `SceneContext` and asserted by the validation mode: the depth convention
  (reversed Z, which the renderer already clears to `0.0`), the luminance unit
  and the exposure range in EV, the safe clamp for values accumulated in half
  precision, the tile size of the tile and binning passes, and the sampling
  pattern of a pass that produces a half-resolution input. A pass that assumes
  another convention is reported.

### 11. Check against the frame of a shipped open-world game

A published analysis of one frame of a current open-world game describes the
stage families below. Each one maps to mechanisms of this design. The check
added the resource descriptions of decision 2, the `DEPTH_PREPASS`,
`TRANSPARENT_PREPASS` and `TRANSPARENT_INPUTS` anchors, the world scope of
history, and the surface outputs of decision 7. A second pass over the same
frame added the work lists, the snapshot reads, the sub-views, the simulation
state and the frame conventions of decisions 2, 3, 4 and 10.

| Stage family of that frame | Mechanism |
| --- | --- |
| A screen inside the scene, rendered off-screen before the main view | not a pass of this frame: the engine renders it into its own viewport first, and materials sample the texture |
| Sky radiance prefilter and environment reflection map | a feature at `UPDATE`; bindings read by tracing and by lighting |
| Depth prepass, depth pyramid, compute culling, indirect draws | `DEPTH_PREPASS`; the lists and the indirect arguments are buffers at `UPDATE` |
| G-buffer with channels for motion vectors, a subsurface mask and decals | attachments of `OPAQUE`; the channels are surface outputs; decals modify them at `LIGHTING_INPUTS` |
| Hair written as a visibility buffer and resolved later | a raster pass and a compute pass of one feature |
| Skin and cloth overlay drawn over a snapshot of the G-buffer | passes at `LIGHTING_INPUTS` that read a copy of the G-buffer |
| Compute skinning, bottom-level refits, several top-level structures | a feature-owned long-lived object; buffers and acceleration structures at `UPDATE` |
| Raster cascaded shadow maps with a filter pyramid, and traced shadows for the near range | `SHADOWS` and `LIGHTING_INPUTS`; two bindings |
| World-space probe atlas and radiance cache with page tables | a feature-owned cross-frame cache with a budget; explicit-size textures and page table buffers |
| Indirect diffuse light and stochastic reflections traced at half resolution and denoised | passes at `LIGHTING_INPUTS`; half-size resources; viewport history |
| Tiled deferred lighting with per-material tile lists | GPU-built lists as buffers at `LIGHTING`; material classes in the pipeline key |
| Froxel volumetric fog in a 3D texture | computed-size 3D resources at `PRE_TRANSPARENT` |
| Transparent surfaces in three passes with a second round of traced reflections | `TRANSPARENT_PREPASS`, `TRANSPARENT_INPUTS`, `TRANSPARENT` |
| Temporal antialiasing, exposure, bloom, a dynamic 3D LUT, tonemapping, spatial upscaling | passes at `POST_TRANSPARENT` and `UPSCALE`; jitter and previous-frame matrices as frame-wide inputs |

What that frame needs and this design does not decide:

- **Device and shader capabilities.** The engine's `RenderingDevice` has ray
  query and raytracing pipelines (`SUPPORTS_RAY_QUERY`,
  `SUPPORTS_RAYTRACING_PIPELINE`), acceleration structure update and
  compaction flags (`servers/rendering/rendering_device_commons.h:918-924`),
  buffer device address, and 3D and array textures. It has no mesh or task
  shader stage (`SHADER_STAGE_*`, `:590-600`), and its headers declare no
  bindless descriptor indexing. Both are engine work with a cost, not a limit
  of the architecture: decision 12 states what each one takes and what it
  changes.
- **The present step as a plain blit.** A custom post chain that owns
  tonemapping needs the present step to copy the result to the target without
  processing it. Whether `_render_buffers_post_process_and_tonemap()` can be
  reduced to that is a question for the change that brings the first custom
  post effect.
- **Asynchronous compute.** The device graph owns a secondary queue family,
  so a pass kind for a second queue is engine work with a small cost, not a
  limit: decision 12.
- **The CPU budget at that scale.** A frame with several hundred passes has to
  be measured again against the budget of decision 2. A pass may record many
  dispatches.

### 12. Engine capabilities the architecture needs, and what they cost

The engine is modifiable, so nothing below is unreachable. Each row states
what exists today, what is missing and what the work is. The three
`RenderingDevice` backends are Vulkan, D3D12 and Metal.

| Capability | What exists today | What is missing | Cost |
| --- | --- | --- | --- |
| Subpass chaining and render pass merging | `framebuffer_create_multipass()` is public (`servers/rendering/rendering_device.h:720`), `FramebufferCacheRD::get_cache_multipass()` exists, the driver has `Subpass`, `SubpassDependency` and `command_next_render_subpass()` (`servers/rendering/rendering_device_driver.h:642-685`), and the device already records `add_draw_list_next_subpass()` (`servers/rendering/rendering_device.cpp:6638`) | a public way to advance a subpass from a draw list, and the frame graph merging adjacent raster passes that share attachments | small |
| Asynchronous compute | the device graph owns a secondary queue family and a pool of secondary command buffers (`servers/rendering/rendering_device_graph.h:919`, `rendering_device_graph.cpp:1777-1792`) | a pass kind, a queue assignment and the fences in the frame graph | small to medium |
| Parallel pass recording | `draw_list_begin_split()` (`servers/rendering/rendering_device.h:999`) and secondary command buffers run on the worker thread pool | frame graph passes that record on worker threads | small to medium |
| Transient memory aliasing | nothing: no placed or aliasing resource in the driver header or in the Vulkan driver | placed resource creation in the driver and the three backends, and the aliasing barriers | medium to large |
| Mesh shaders | nothing in `servers/rendering/` or `drivers/` | a stage in the driver enum, the shader compilation path and the three backends | large |
| Bindless descriptor indexing | nothing in `servers/rendering/` or `drivers/` | a descriptor heap API, shader language support and the three backends | large |

What each one changes in the architecture:

- **Pass merging, asynchronous compute and parallel recording** are
  optimizations of the compiled graph. The pass and resource model does not
  change for them, so they can be added after the migration.
- **Transient aliasing** changes how transient storage is allocated, not how
  it is declared. The lifetime computation of decision 2 is the input it
  needs, and the pooling rule of decision 2 already keeps a cache from
  outliving its RID.
- **Mesh shaders and bindless indexing** change what a pass can draw and how a
  pipeline is specialized. They are the only two items that touch the pipeline
  key and the surface output model: a bindless material path replaces part of
  the per-feature descriptor sets of decision 7, and a mesh shader geometry
  path changes the surface pass. The architecture must therefore not assume
  their absence — the variant budget of decision 7 stays valid, and the
  surface outputs stay the extension point.

## Data Flow

```
CustomSceneRenderer::_render_scene()
  |
  +-- shading_strategy->prepare()
  |     SceneContext
  |     RenderFeature::update_scene()        may set frame-wide inputs
  |     adapter applies the frame-wide inputs
  |
  +-- shading_strategy->render()
  |     RenderFeature::add_passes()
  |     FrameGraph: declare -> compile -> execute
  |       Shadow Maps (host) -> scene passes -> Present (host)
  |     RenderFeature::declare_bindings() supplies the bindings of each pass
  |
  +-- end of the call: history swap, readback hand-over, frame dump
```

## Risks / Trade-offs

- **A pass bypasses the graph.** A `record()` that uses a RID from a long-lived
  object directly is invisible to the lifetime computation and to the dump.
  *Mitigation*: the validation mode, run on the fixtures and on Bistro in Debug
  builds, and a review rule that a pass touches only its `PassData`.
- **An authored order that contradicts a declaration.** A feature adds a pass
  before the pass that writes what it reads, and the frame renders wrong
  instead of failing. *Mitigation*: the validation mode reports it, the dump
  shows the edges each pass depends on, and the self-test covers it.
- **The host passes are opaque.** `Shadow Maps` and `Present` record many
  commands the graph does not see. *Mitigation*: they declare what they write
  and read, the dump marks them and lists their statistics, and acceptance
  task 6.5 compares the recorded order of commands with the order before the
  migration.
- **Compilation on every frame.** The cost grows with passes and declared
  accesses. *Mitigation*: the CPU budget of decision 2, pooled arrays, no
  allocation after warm-up, and the compile time in the frame statistics.
- **Cross-frame state lags.** A cache that is updated under a budget is never
  current. *Mitigation*: the budget is a setting per feature, and the feature
  reports how much work is queued.
- **Shader permutations.** A feature that adds a compile-time define per
  combination multiplies the pipeline variants. *Mitigation*: optional inputs
  are runtime bindings with neutral defaults; a define is used for a
  structural difference only, as `CUSTOM_RENDERER_PACKED_VERTEX` is today.
- **Migration regressions.** Moving a 3,289-line class can change images or
  frame times. *Mitigation*: the baseline of task group 1, and image comparison
  after each migration task.
- **Variant explosion.** Without bindless indexing, per-feature descriptor
  sets multiply the pipeline variants. *Mitigation*: the variant budget of
  decision 7, runtime bindings with neutral defaults, and the reported count
  of live variants.
- **Pooled storage breaks a cache keyed by RID.** *Mitigation*: the rule of
  decision 2, and the validation mode reporting a pass that records with a RID
  the graph did not hand it.
- **A sub-view diverges from the main view.** Its frame-wide inputs, history
  and conventions are its own. *Mitigation*: the dump nests the sub-view, and a
  sub-view inherits the conventions of the frame that requested it.
- **The kernel grows past what one change can carry.** The mechanisms of
  decisions 2, 3, 4 and 10 are each one self-test, not one feature.
  *Mitigation*: every mechanism is verified by the structural self-test before
  the migration uses it, and the engine work of decision 12 is a separate task
  group that can become its own change.

## Migration Plan

1. Baseline and cleanup (task group 1): the benchmark harness works again, the
   tree has no leftover names, the shaders are files, the capture repeats, and
   the baseline is recorded.
2. Kernel, state and context (task groups 2-4) are added next to the existing
   code without changing what the frame does. The frame dump exists from here
   on.
3. The adapter replaces the body of `prepare()` and `render()` stage by stage
   (task group 6). The two host steps move into the graph last. After each
   task the images are compared with the baseline.
4. Acceptance (task group 7) includes a test-only feature that uses the
   cross-frame paths.
5. The engine capabilities of decision 12 (task group 8) are prerequisites
   only for the optimizations they enable. The migration does not wait for
   them, and the two large ones can become their own change.

## Open Questions

- Order against the two unfinished changes. `clustered-deferred-lighting` has
  tasks 7.2-7.4 (transparent ordering, blend modes, skinned path) that edit the
  forward stage this change moves, task 4.6 (surface-description consumer
  boundary) that this change's `OPAQUE` to `LIGHTING` contract defines, and
  validation tasks 8.2, 9.4, 9.7, 9.8 and 11.9. `pipeline-warmup` (29 open
  tasks, none started) builds on the pipeline key that gains the shading
  feature mask. Recommended order: this change's task group 1 and
  `clustered-deferred-lighting` task 1.4 first, because both are independent
  of the frame structure and this change leaves set 0 alone; then the frame
  migration; then tasks 7.2-7.4 and 4.6 on the new structure; then the
  validation tasks and `pipeline-warmup` last, because they measure the final
  structure and the final pipeline key. The decision belongs to the project
  owner.
- Cluster categories for decals and probes change the cluster resource and the
  shaders that read it, which `clustered-deferred-lighting` task 1.4 freezes.
  They belong to the change that adds the first consumer.
- The CPU budget of decision 2 (0.1 ms) is a proposal.
- Whether a temporal upscaler reuses the engine's `FSR2Effect` or is written
  for this renderer. The architecture is the same for both.
- Which engine capabilities of decision 12 this change carries. The cheap
  ones — the public subpass binding, the queue assignment, parallel recording
  — could be tasks of this change; transient aliasing, mesh shaders and
  bindless indexing are large enough to be their own changes. The decision
  belongs to the project owner.
- Whether a sub-view is a second `SceneContext` with its own graph, or a
  nested scope of the same graph. The first is simpler to reason about; the
  second lets the main graph order the passes of the sub-view.
- The numbers of the frame conventions: the exposure range in EV, the
  half-precision clamp and the tile size. They are proposals until a feature
  needs them.
