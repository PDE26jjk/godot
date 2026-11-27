## Context

See `proposal.md` for motivation and the delta spec for behavioral
requirements.

The current renderer derives from `RenderForwardClustered` and replaces only
the scene-render entry point. This retains implicit dependencies on
Forward+-owned render-buffer custom data, cluster state, surface caches, GI and
shadow resources that the custom renderer does not use.

The target test scene uses an orthographic camera, a static Bistro environment,
transparent materials, a skinned animated character, and Forward+ features
such as VoxelGI and SSAO that are intentionally outside this change.

The direct base class requires 26 pure virtual callbacks: 17 from
`RendererSceneRender` and 9 from `RendererSceneRenderRD`. A custom geometry
instance requires 9 additional pure virtual callbacks. These callbacks include
instance creation, pipeline generation, environment quality settings, baking,
GI queries, render-buffer setup and texture access.

The material, mesh, texture and light storage subsystems are initialized by the
renderer compositor rather than by `RenderForwardClustered`. The
`RenderForwardClustered` singleton is used only inside its own implementation.
`BaseMaterial3D` generates spatial shader source and stores material parameters
through the generic material storage table, so the custom renderer can continue
to read material parameters after removing the inheritance.

## Goals / Non-Goals

**Goals:**

- Establish an independent rendering-device scene host.
- Keep scene shading replaceable above stable lower-level rendering contracts.
- Render the main test scene with a base-color strategy on Vulkan.
- Preserve a direct per-surface path for transparent and skinned surfaces.
- Own instance lifetime and invalidation through a custom geometry-instance
  implementation.
- Make unsupported engine callbacks explicit and safe.
- Make post-processing, tonemapping and final presentation explicit.

**Non-Goals:**

- Implement Forward+ parity.
- Implement SDFGI, VoxelGI, SSAO, GI, shadows, or cluster lighting.
- Decide whether the final scene renderer uses forward or deferred shading.
- Implement dynamic shader-grouped batching or pipeline warmup.
- Validate D3D12 during this change.
- Implement renderer-specific editor gizmos or custom editor UI.

## Decisions

### Decision: Derive directly from `RendererSceneRenderRD`

The custom renderer owns its render-buffer custom data and pass orchestration.
It implements unsupported callbacks as explicit stubs instead of inheriting
Forward+ behavior that is not part of the custom renderer contract.

Alternative considered:

- Continue deriving from `RenderForwardClustered`. Rejected because it keeps
  unused cluster, GI, shadow and surface-cache state in the ownership model.

### Decision: Account for all base and geometry-instance callbacks

The implementation maintains a complete callback matrix covering all 17
`RendererSceneRender` pure virtuals, all 9 `RendererSceneRenderRD` pure
virtuals and all 9 `RenderGeometryInstance` pure virtuals. Each callback is
classified as implemented, a safe no-op, an unsupported result or out of
scope.

Alternative considered:

- Count only callbacks declared directly on `RendererSceneRenderRD`. Rejected
  because it omits most of the renderer contract inherited from
  `RendererSceneRender`.

### Decision: Use a custom geometry-instance type

The custom geometry instance owns surface invalidation, material-override
changes, transform changes, LOD bias and future geometry-range hooks. It does
not depend on ForwardClustered surface caches or transform uniform sets.

Alternative considered:

- Reuse `GeometryInstanceForwardClustered`. Rejected because it carries cluster,
  GI, shadow and material-cache assumptions that are outside the custom
  renderer model.

### Decision: Separate scene host, pass scheduler and shading strategy

The scene host owns lifecycle and render buffers. The pass scheduler owns pass
ordering and target selection. A shading strategy owns shader selection and
draw recording for the visible surfaces.

Alternative considered:

- Put shading decisions directly in the renderer subclass. Rejected because it
  would make forward and deferred strategies difficult to replace.

### Decision: Use a base-color strategy as the foundation proof

The first strategy renders albedo texture and tint, applies object transforms,
and writes opaque color and depth. It renders transparent and skinned surfaces
through direct draws. Advanced material response and lighting are deferred.

Alternative considered:

- Implement a complete Forward+ replacement before decoupling. Rejected because
  it combines a large feature-parity effort with the architectural refactor.

### Decision: Make presentation an explicit strategy responsibility

The base scene render entry point returns immediately after `_render_scene`.
Post-processing, tonemapping, antialiasing and presentation therefore remain
the shading strategy's responsibility. The foundation strategy calls the
chosen post-process and tonemap path explicitly.

Alternative considered:

- Assume the base renderer completes presentation. Rejected because the base
  render path does not invoke post-processing after the custom scene callback.

### Decision: Keep unsupported effects explicit

GI, specialized baking, SDFGI and related callbacks return empty or unsupported
results and emit diagnostics. They do not execute through inherited Forward+
state. Diagnostics are rate-limited to one report per cause per session because
several callbacks can run every frame.

Alternative considered:

- Ignore the callbacks without reporting them. Rejected because silent fallback
  hides missing functionality and makes scene differences difficult to debug.

### Decision: Disable unsupported effect capabilities before initialization

The custom renderer overrides dynamic-GI and volumetric capability queries to
return false. This prevents their dedicated initialization and shader
compilation paths while preserving the base renderer entry contract. Any
remaining sky or post-process initialization is documented explicitly.

Alternative considered:

- Let the base class initialize every effect and only avoid calling it. Rejected
  because it compiles unused shaders and allocates unused effect state.

### Decision: Make Vulkan the first validated backend

The implementation uses only `RenderingDevice` abstractions where possible, but
the acceptance run is Vulkan. D3D12 and Metal compatibility are separate
follow-up changes.

Alternative considered:

- Gate the foundation on three backends. Rejected because it delays the
  architectural proof and expands diagnosis before the renderer boundary is
  stable.

### Decision: Support the editor 3D viewport in the foundation

The custom renderer is the acceptance path in both game mode and the editor 3D
viewport. Opening the main test scene with `custom_base_color` selected SHALL
render through the custom renderer. Basic selection, viewport movement and
resize operations must not require switching to Forward+.

The editor's existing overlays and gizmos remain editor-owned. This change
requires the 3D scene output and viewport interaction to remain usable; it does
not add renderer-specific editor UI.

The existing `custom_base_color` string remains an engine integration
constraint: it is checked in three startup locations, user shaders receive the
Compatibility renderer branch, FSR and TAA are rejected, and the startup banner
may still identify Forward+.

Alternative considered:

- Require editing in Forward+ and only using the custom renderer in game mode.
  Rejected because visual acceptance must occur inside the editor workflow.
- Add a general renderer-method registration API before editor validation.
  Deferred because it expands engine-core scope without validating the scene
  renderer itself.

## Risks / Trade-offs

- Direct subclassing exposes several pure virtual callbacks → Add narrowly
  scoped stubs, maintain a 26-callback matrix and test each unsupported path.
- Geometry-instance behavior is easy to overlook → Implement and test all nine
  pure virtual callbacks, including material and transform invalidation.
- Base render-buffer helpers may assume effect-specific data → Create custom
  render-buffer data early and avoid calling effect helpers without explicit
  capability checks.
- Post-processing may be skipped accidentally → Make it an explicit strategy
  step and compare the presented image, not only the color attachment.
- Shared base initialization still compiles some effects → Disable GI and
  volumetric capability paths and document remaining mandatory initialization.
- Removing Forward+ inheritance may temporarily reduce feature coverage →
  Keep the test scene acceptance at base-color correctness and document visual
  deviations.
- The main scene has multiple cameras with `current = true` → Force the
  overview camera in automated capture and verify projection before rendering.
- Transparent and skinned fallback draws may dominate submission cost → Keep
  them correct for the foundation and move eligible static surfaces to
  batching in the next change.
- The custom rendering method changes global engine behavior → Document the
  renderer-name, shader-branch, FSR/TAA and startup-banner effects and validate
  game mode only.
- Editor viewport integration may depend on editor-only render-path assumptions
  → Validate scene opening, selection, viewport resize and scene reload before
  expanding renderer features.

## Migration Plan

1. Introduce the independent renderer host and custom render buffers behind the
   existing rendering-method selector.
2. Move the current base-color drawing behavior onto the replaceable strategy.
3. Add safe unsupported callbacks and diagnostics.
4. Add capability overrides for dynamic GI and volumetric effects.
5. Validate the orthographic main scene in both game mode and the editor 3D
   viewport on Vulkan.
6. Retain a renderer selection switch for rollback to the previous custom
   implementation until the foundation passes its acceptance tests.

Rollback:

- Restore the previous custom scene-render factory and keep the independent
  renderer registered but not selected.
