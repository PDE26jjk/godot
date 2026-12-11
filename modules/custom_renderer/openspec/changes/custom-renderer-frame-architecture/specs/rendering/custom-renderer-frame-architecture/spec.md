## ADDED Requirements

### Requirement: Frame Graph

The renderer SHALL schedule its GPU passes and its CPU-side lists through one
`FrameGraph` per `_render_scene()` call. A pass SHALL declare every resource it
uses, textures, buffers, acceleration structures and lists, before it records,
SHALL record with the resources the graph resolved for it, and a long-lived
resource SHALL enter the graph as an external resource. The order of the
passes SHALL come from the explicit dependence edges, and a resource declaration
SHALL NOT change it.

#### Scenario: Passes run in the order of their edges

- **WHEN** a feature adds a pass at an anchor and another feature adds a pass
  at a later anchor
- **THEN** the graph records them in that order, whatever resources the two
  passes declare

#### Scenario: An edge reorders inside an anchor

- **WHEN** a pass names another pass of the same anchor as a dependency and was
  added before it
- **THEN** the graph records it after that pass

#### Scenario: An edge to a later anchor is reported

- **WHEN** a pass names a pass of a later anchor as a dependency
- **THEN** the renderer reports both passes and the anchors they sit at, and
  the anchor order is not changed

#### Scenario: A cycle in the edges is reported

- **WHEN** the edges of the passes form a cycle
- **THEN** the renderer reports the passes that form it and builds no schedule

#### Scenario: A pass nobody reads is removed

- **WHEN** a pass writes only resources that no remaining pass reads and that
  are not exported
- **THEN** the compiled graph omits the pass and allocates no storage for its
  outputs

#### Scenario: A pass asks to be kept

- **WHEN** a pass writes only resources that no remaining pass reads and it
  calls `keep()`
- **THEN** the pass is not removed, and the dump states that `keep()` kept it

#### Scenario: A feature does not add a pass

- **WHEN** the condition of a feature is not met in a frame and the feature
  does not add one of its passes
- **THEN** the pass is not in the graph, nothing is allocated for it, and the
  dump lists it with the reason that the feature did not add it

#### Scenario: A declaration that reads a later writer is reported

- **WHEN** the validation mode is enabled and a pass declares a read of a
  resource that only a later pass writes
- **THEN** the renderer reports the pass and the writer, and the order is not
  changed

#### Scenario: A transient read with no writer is reported

- **WHEN** the validation mode is enabled and a pass reads a transient resource
  that no pass writes
- **THEN** the renderer reports the pass and the resource

#### Scenario: Undeclared resource use is reported

- **WHEN** the validation mode is enabled and a pass records with a resource it
  did not declare
- **THEN** the renderer reports the pass and the resource

#### Scenario: Compilation stays within its budget

- **WHEN** the Bistro scene renders in the build the benchmark uses
- **THEN** declaring and compiling the graph together take at most 0.1 ms of
  CPU per frame, and the time is part of the frame statistics

#### Scenario: A resource gets the size it asked for

- **WHEN** a feature creates a transient texture at half the internal size, a
  3D texture with an explicit size, and a 3D texture whose size is computed
  from the internal size
- **THEN** the three resources get those sizes, and the two derived ones
  follow a change of the internal size while the explicit one does not

### Requirement: Scene Context

One `_render_scene()` call SHALL build one `SceneContext` that holds the
engine's render data, the frame slot, the camera, the target, the history
handles and the `FrameGraph`.

#### Scenario: One call, one context and one graph

- **WHEN** `_render_scene()` renders a frame
- **THEN** it builds one `SceneContext` and one `FrameGraph`

#### Scenario: Unsupported entry points build nothing

- **WHEN** the engine calls `_render_material()`, `_render_uv2()`,
  `_render_sdfgi()` or `_render_particle_collider_heightfield()`
- **THEN** the renderer still reports the call as unsupported and builds no
  context and no graph

### Requirement: Host Steps Are Passes

`CustomSceneRenderer` SHALL hand the strategy a `SceneHost` interface with the
two steps only the renderer can perform, rendering the shadow maps and
presenting the frame. Both steps SHALL run as passes of the graph that features
add, so that a feature can replace either one.

#### Scenario: The recorded order does not change

- **WHEN** a frame renders
- **THEN** the shadow map step records before the first pass that reads the
  shadow atlas, and the present step records after the last pass that writes
  the scene color

#### Scenario: The shadow method is replaced

- **WHEN** a feature other than the shadow map feature is selected to produce
  shadows
- **THEN** no shadow map pass is added to the graph, the selected feature's
  passes run instead, and `CustomSceneRenderer`, `ClusteredShadingStrategy`
  and `FrameGraph` are unchanged

#### Scenario: The strategy completes the presentation path

- **WHEN** the clustered strategy has recorded the last pass of a frame
- **THEN** it runs the present step of the host before `render()` returns

#### Scenario: A frame that does not run presents nothing

- **WHEN** `_render_scene()` returns before the graph is built, because a
  reflection probe was requested, the backend check failed, no strategy is
  registered or `prepare()` failed
- **THEN** no context and no graph are built and the present step is not run

#### Scenario: A graph that fails to build presents nothing

- **WHEN** the edges of the passes form a cycle or a structural error is
  reported
- **THEN** no schedule is produced, no pass is recorded and the present step
  is not run, so the viewport keeps the image of the last frame

#### Scenario: A host pass lists what it does not declare

- **WHEN** the dump lists `Shadow Maps` or `Present`
- **THEN** the pass carries the mark `undeclared` and the dump lists the side
  effects the graph does not see

### Requirement: Frame-Wide Inputs

The `SceneContext` SHALL carry the inputs the whole frame shares, the camera
matrices, the sub-pixel jitter, the exposure normalization and the internal
size. A feature SHALL be able to set them in `update_scene()`, and the adapter
SHALL apply them once, before any pass is declared.

#### Scenario: A jitter set by one feature reaches every pass

- **WHEN** a feature sets a sub-pixel jitter for a frame
- **THEN** every pass that reads the camera matrices of the frame sees the
  jittered matrices, and every transient target has the internal size set for
  the frame

#### Scenario: A pass does not add jitter on its own

- **WHEN** a feature does not set a jitter
- **THEN** the camera matrices of the frame carry no jitter

#### Scenario: The previous frame is available

- **WHEN** a feature computes motion vectors
- **THEN** the scene context gives it the camera matrices and the time of the
  previous frame, jittered and unjittered

### Requirement: Cross-Frame State

State that outlives a frame SHALL live in long-lived objects with frame and
release hooks. A feature that needs a cache which is not complete in one frame
SHALL own that cache, SHALL update it at most once per engine frame before the
graph is built, and SHALL bound each update by a work budget.

#### Scenario: The budget leaves work queued

- **WHEN** the queued work of a cache exceeds its budget
- **THEN** the update runs the budgeted part and keeps the rest queued, and
  every pass that reads the cache is still scheduled and reads a valid
  resource

#### Scenario: One update per engine frame

- **WHEN** a second `_render_scene()` call runs in the same engine frame
- **THEN** it reads the cache and does not start a second update

### Requirement: History and Delayed Readback

The renderer SHALL provide history resources for temporal passes and one
asynchronous readback helper for results the CPU needs a few frames later. A
pass SHALL name the frame of a history it reads, and the graph SHALL NOT assume
one.

#### Scenario: A pass names the frame it reads

- **WHEN** a pass reads a history resource and names the frame it reads
- **THEN** the read resolves to that frame's buffer, the write to the buffer of
  the frame it names, and the buffers rotate at the end of the call

#### Scenario: A history read without a frame is reported

- **WHEN** the validation mode is enabled and a pass reads a history resource
  without naming a frame
- **THEN** the renderer reports the pass, and no frame is assumed

#### Scenario: A post effect reads the current frame

- **WHEN** a pass such as a blur or a bloom names the current frame
- **THEN** it reads what earlier passes of this frame wrote, and no buffer of an
  earlier frame is involved

#### Scenario: A history keeps several past frames

- **WHEN** a history resource has more than two buffers and a pass reads the
  buffer of a frame further back than the previous one
- **THEN** the read resolves to that frame's buffer, the write to the current
  frame's buffer, and the buffers rotate at the end of the call

#### Scenario: History follows the viewport

- **WHEN** the viewport is resized
- **THEN** the history resources of the viewport are recreated and no pass
  reads content of the old size

#### Scenario: World history is not tied to a camera

- **WHEN** a feature keeps state across frames that does not depend on the
  camera
- **THEN** its previous and current state swap once per engine frame, and
  every viewport of that frame reads the same state

#### Scenario: Readback does not stall the frame

- **WHEN** a pass copies a result for the CPU
- **THEN** the copy completes on a later frame and the recording pass performs
  no synchronous GPU wait

### Requirement: RenderFeature and Stage Anchors

Each rendering capability SHALL be a `RenderFeature`. A feature SHALL add its
passes at the stage anchors of design decision 5 and SHALL name the features it
requires.

#### Scenario: A missing requirement fails at startup

- **WHEN** a registered feature requires a feature that is not registered, or
  the requirements form a cycle
- **THEN** renderer startup fails with a message that names the feature

#### Scenario: An anchor has the position of its engine callback

- **WHEN** a feature adds a pass at `POST_OPAQUE`
- **THEN** the pass runs after the opaque color is complete and before the sky
  is drawn, which is the position of
  `COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_OPAQUE` in Forward+

#### Scenario: A new feature edits no central code

- **WHEN** a feature is registered with its passes and bindings
- **THEN** its passes are scheduled and profiled without a change to
  `CustomSceneRenderer`, `ClusteredShadingStrategy` or `FrameGraph`

### Requirement: Optional Inputs

A pass SHALL be able to declare a read as optional.

#### Scenario: The producer is absent

- **WHEN** no feature produces the resource of an optional read
- **THEN** the graph binds a neutral default and the pass records and runs
  without a null resource

#### Scenario: The producer is present

- **WHEN** a feature produces the resource
- **THEN** the pass reads it and the default is not bound

### Requirement: Alternative Producers of One Binding

Features that are alternative methods for the same input SHALL offer the same
binding, and at most one producer of a binding SHALL be enabled.

#### Scenario: Two producers are enabled

- **WHEN** two features that offer the same binding are both enabled
- **THEN** renderer startup reports the conflict and names both features

#### Scenario: One method replaces another

- **WHEN** the enabled producer of the `indirect_lighting` binding is replaced
  by another method
- **THEN** deferred lighting and forward surfaces read the binding unchanged,
  and the baseline images and timings serve to compare the two methods

#### Scenario: Two methods run together

- **WHEN** one feature offers shadow maps and another offers traced shadow
  transmittance
- **THEN** both run in the frame, because they offer different bindings and
  the one-producer rule applies to one binding name

### Requirement: Surface Outputs Are Offered by Features

A feature SHALL be able to offer a per-surface output: a named attachment and
the shader code that fills it. The surface pass SHALL build its attachments
and its pipeline variant from the enabled surface outputs.

#### Scenario: A new G-buffer channel edits no surface feature

- **WHEN** a feature registers a per-surface output, such as motion vectors
- **THEN** the surface pass writes the output without a change to the surface
  feature, and its pipeline key includes the output

### Requirement: Shader Bindings Belong to Features

Each new feature SHALL expose its bindings in its own descriptor set. The
pipeline key SHALL contain the set of active shading features. A GLSL helper
that more than one shader uses SHALL exist in one include file.

#### Scenario: Two feature sets give two pipeline keys

- **WHEN** the same shader is built for a frame with a feature enabled and for
  a frame without it
- **THEN** the two pipelines have different keys

#### Scenario: A shared helper exists once

- **WHEN** the forward and the deferred shader use PCF shadow sampling
- **THEN** both include the same definition from one file

### Requirement: Strategy Boundary Unchanged

The frame graph SHALL run behind the existing `CustomShadingStrategy`
boundary.

#### Scenario: The clustered strategy runs the frame graph

- **WHEN** `CustomSceneRenderer` renders a scene with the clustered strategy
- **THEN** it drives the strategy only through `CustomShadingStrategy` and the
  `SceneHost` steps it handed over, render buffers and pass targets keep their
  ownership, and `_render_scene()` adds no frame step of its own

### Requirement: Frame Dump

The renderer SHALL write the phases, the schedule and the resource flow of a
frame on request.

#### Scenario: The dump lists the frame that ran

- **WHEN** a frame is dumped
- **THEN** every pass, the two host steps included, is listed in execution
  order with its feature, its stage anchor, the edges it depends on, its kind,
  its time and the counters it attaches, and every removed pass is listed with
  its reason

#### Scenario: An undeclared pass is marked

- **WHEN** the dump lists an `UNSAFE` pass
- **THEN** the pass carries the mark `undeclared`, because the graph does not
  know what it reads

#### Scenario: The dump shows how each resource flowed

- **WHEN** a frame is dumped
- **THEN** every resource is listed with its kind, the pass that wrote it, the
  passes that read it and its lifetime, and every optional input names the
  feature that produced it or states that the default was bound

#### Scenario: The dump follows the frame

- **WHEN** two frames compile different pass lists
- **THEN** their dumps differ in exactly those passes

#### Scenario: The dump explains the scene-only frame

- **WHEN** a frame renders surfaces from scene records only and no deferred
  draw item
- **THEN** the dump lists the G-buffer and the deferred lighting pass as
  executed, and names the passes that read their outputs

### Requirement: Visual Parity

The migrated renderer SHALL produce the images and the frame times of the
recorded baseline.

#### Scenario: Images and timings match the baseline

- **WHEN** the migrated renderer renders the Bistro scene and the committed
  fixtures at a fixed camera
- **THEN** the image hashes equal the recorded baseline and the benchmark
  medians stay within the noise of the baseline

### Requirement: Work Lists and Indirect Dispatch

A pass SHALL be able to declare a GPU-built work list and an indirect draw or
dispatch sized by the counter of that list. The validation mode SHALL report
an indirect consumer that names no counter.

#### Scenario: A pass dispatches from a GPU-built list

- **WHEN** a compute pass bins pixels into a work list and a second pass
  declares an indirect dispatch that reads the counter of that list
- **THEN** the graph records the binning pass before the dispatching pass, and
  the dispatching pass draws or dispatches the count the list holds

#### Scenario: The producer of a named counter is listed

- **WHEN** an indirect consumer names a counter that one pass writes
- **THEN** the dump lists the writing pass as the producer of that counter

#### Scenario: An indirect consumer without a counter is reported

- **WHEN** the validation mode is enabled and a pass declares an indirect draw
  or dispatch without naming a counter resource
- **THEN** the renderer reports the pass

### Requirement: Snapshot Reads

A pass SHALL be able to declare a snapshot read of a resource while a later
pass writes the resource itself. The graph SHALL insert the copy at the place
of the pass in the authored order.

#### Scenario: An overlay reads a snapshot

- **WHEN** a pass declares a snapshot read of a G-buffer texture and a later
  pass writes the same texture
- **THEN** the overlay reads the copy made at its own place, the writer is
  recorded after it, and both passes run

#### Scenario: A read before a write needs no snapshot

- **WHEN** a pass reads a resource at a place before the pass that writes it
- **THEN** it reads what the resource holds at that place, and no copy is made

### Requirement: Sub-Views

A feature SHALL be able to render another camera inside the same frame. The
sub-view SHALL build its own context and graph, SHALL run at the `UPDATE`
anchor and SHALL publish its output as an external resource of the calling
graph.

#### Scenario: A screen inside the scene

- **WHEN** a feature renders a sub-view into a texture and a pass of the main
  graph reads that texture
- **THEN** the sub-view is recorded before the pass that reads it

#### Scenario: A sub-view is kept

- **WHEN** only the requesting feature declares the read of a sub-view's output
- **THEN** the sub-view still runs

### Requirement: Simulation State

A simulation SHALL own its state, SHALL advance with a fixed step that does not
depend on the frame time, and SHALL publish its results as external resources.

#### Scenario: The step does not follow the frame time

- **WHEN** two frames have different frame times
- **THEN** the simulation advances the same number of steps in both and its
  state stays continuous

### Requirement: Frame Conventions

The frame SHALL carry conventions that no feature may change: the depth
convention, the luminance unit and exposure range, the clamp for values
accumulated in half precision, the tile size and the sampling pattern of a
half-resolution input.

#### Scenario: A pass assumes another convention

- **WHEN** the validation mode is enabled and a pass declares a read with a
  convention that is not the frame's
- **THEN** the renderer reports the pass and the convention

### Requirement: Shader Variant Budget

The renderer SHALL register shader chunks per feature and surface output, SHALL
report the number of live pipeline variants and SHALL evict variants that were
not used recently.

#### Scenario: The budget is exceeded

- **WHEN** a feature set would need more variants than the budget allows
- **THEN** the renderer reports it, and the feature has to use a runtime
  binding instead of a define

### Requirement: Pooled Storage and Caches

A cache keyed by a raw RID SHALL NOT outlive the resource the graph assigned to
that RID. The validation mode SHALL report a pass that records with a RID the
graph did not hand it.

#### Scenario: A pooled texture is reused

- **WHEN** one pooled texture serves two different logical resources in two
  frames
- **THEN** no cached uniform set and no framebuffer of the first frame is used
  for the second, and the validation mode reports a pass that still holds the
  first RID

### Requirement: Several Acceleration Structures

A frame SHALL be able to hold several acceleration structures, and a ray
tracing pass SHALL declare the structure it traces, the instance mask and the
ray flags.

#### Scenario: Two passes use different masks

- **WHEN** a shadow pass and a reflection pass trace the same scene with
  different instance masks
- **THEN** both declare their mask, and the validation mode reports a traced
  pass that declares none

### Requirement: Engine Capabilities

The engine work the architecture needs SHALL be planned with its cost, and the
frame graph SHALL NOT depend on a capability the engine does not expose today.

#### Scenario: The graph runs on the engine of today

- **WHEN** the migrated renderer runs on an unmodified engine
- **THEN** every pass of the frame is scheduled, ordered and profiled,
  and no pass requires subpass chaining, a second queue, parallel recording,
  aliasing, a mesh shader or bindless indexing

#### Scenario: A capability is added later

- **WHEN** one of the engine capabilities of design decision 12 is added
- **THEN** the pass and resource model of the graph is unchanged, and only the
  compiled schedule gains the optimization
