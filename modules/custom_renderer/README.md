# Custom Renderer

This module contains the first milestone of the custom renderer branch.

## Renderer Method

Select `rendering/renderer/rendering_method = custom_clustered` in Project Settings, or start the engine with:

```text
--rendering-method custom_clustered
```

The engine creates `CustomSceneRenderer` through a factory registered by this module. The renderer consumes the normal culled scene instance list from `RendererSceneCull` and writes directly into Godot's render buffers.

## Current Scope

- Renders culled mesh instances through an independent `RenderingDevice` pass.
- Uses the active camera transform and projection, including orthographic cameras.
- Uses a color and depth attachment with reverse-Z depth testing.
- Samples the material Albedo texture and multiplies it by the material tint.
- Uses the engine mesh vertex buffers, including mesh-instance buffers maintained by Godot's skinning pipeline.
- Copies the result into the normal viewport render target.
- Runs the renderer's post-process and tonemap handoff after the custom scene pass.
- Exposes named custom-renderer stages in the editor Visual Profiler.
- Batches compatible static opaque surfaces by pipeline through indexed
  indirect commands.
- Registers the static opaque surfaces of the main camera once and draws them
  with commands that a compute pass writes, so the main-camera path no longer
  processes every eligible surface on the CPU each frame; the surfaces the GPU
  path cannot draw keep their per-frame draw items.
- Converts newly visible static geometry on worker threads while rendering the
  source surfaces through the direct path.
- Keeps transient transforms and material values in frame-ring storage buffers.
- Packs compatible albedo textures into bounded material pages.
- Preserves per-surface fallback for transparent, skinned, incompatible and
  unavailable-pipeline content.
- Shadow candidate resolution is incremental per instance; see
  `docs/incremental-shadow-update.md`.
- Renders directional CSM, point cube/dual-paraboloid, and spot shadow-depth
  targets with CPU fallback and Vulkan GPU caster culling.

The module does not yet implement:

- GI.
- Multimesh and particle geometry.
- Renderer-specific pipeline specialization or mobile GPU tuning.

## Main Classes

- `CustomSceneRenderer` owns scene setup and implements the `SceneHost`
  operations for shadow rendering and presentation.
- `CustomShadingStrategy` is the replaceable strategy boundary. The clustered
  adapter opens the view, invokes the feature registry and executes its graph.
- `RenderFeatureRegistry` validates dependencies and bindings at startup. It
  collects frame inputs, prepares GPU resources, publishes bindings and declares
  passes in separate phases. Extension factories register at server startup.
- `SceneContext` carries one call's camera, history and feature bindings. The
  viewport keeps the graph allocation pool across calls.
- `FrameGraph` orders passes by anchor and explicit edges, culls unused work,
  allocates transients and records each scheduled pass.
- `CustomShadowRenderer` (`shadow/`): directional, point and spot shadow views
  with the CPU fallback and the GPU caster path.
- `GPUSceneStore`, `GPUSceneCulling` (`gpu/`): persistent scene records, the
  command buffer the compute pass writes and the culling state.
- `BatchingGeometryPool`, `BatchingGPUStorage`, `BatchingMaterialPagePool`
  (`gpu/`): geometry pages, frame-ring buffers and material pages.
- `CustomPipelineCache` (`core/`): versioned pipeline identities and the scoped
  identity cache.
- `ClusteredLightBuilder` (`lights/`): the cluster assignment dispatch.
- `ForwardSceneMaterialPass` (`core/`): the compatibility pass for materials the
  custom shaders do not cover.

## Minimal Verification Scene

Use a simple test scene containing:

1. A `Node3D` scene root.
2. A current `Camera3D`.
3. One or more `MeshInstance3D` nodes with `BaseMaterial3D` materials.
4. A `WorldEnvironment` and at least one `Light3D`.

## Editor and Renderer-Method Limitations

The `custom_clustered` renderer is expected to render the main test scene in
both game mode and the editor 3D viewport. Editor viewport rendering, selection,
resize and scene reload are part of the foundation acceptance criteria.

The renderer method name is currently wired through engine startup code rather
than a general renderer-method registry. User shaders receive the Compatibility
renderer branch, FSR and TAA are rejected, and startup diagnostics may still
identify Forward+.

## File Layout

`register_types.cpp` and `SCsub` are the module entry points: they register the
classes, the renderer factory and the generated shader headers.

- `core/custom_scene_renderer.h/.cpp`: renderer-method implementation,
  render-buffer integration, the shadow step and the post-process handoff.
- `core/custom_shading_strategy.h`: the interface the renderer drives.
- `core/custom_pipeline_cache.h/.cpp`: pipeline identity and cache.
- `core/custom_geometry_instance.h/.cpp`: the culled instance the strategy
  receives.
- `core/forward_material_compatibility.h/.cpp`: compatibility pass.
- `core/custom_shadow_state.h`, `core/custom_renderer_diagnostics.h`: shared
  shadow state and the one-time diagnostics.
- `frame/clustered_shading_adapter.cpp` composes the built-in features,
  drives the registry and closes the scene owners before presentation.
- `frame/clustered_shading_strategy.h/.cpp` contains draw state, lighting
  resources, surface pipelines and their lifetime management.
- `frame/clustered_shading_strategy_deferred.cpp` manages deferred targets,
  shading bindings and light records.
- `frame/features/` contains surface routing, GPU command generation, cluster
  construction, raster passes, shading, compatibility and the two host steps.
- `frame/frame_graph*.{h,cpp}` contains declarations, compilation, execution,
  validation, dump writers and CPU and device tests.
- `frame/scene_context.*`, `frame/history_resource.*`, `frame/async_readback.*`
  and `frame/simulation.*` manage per-call and cross-frame state.
- `frame/render_feature.*`, `frame/shading_bindings.*` and
  `frame/surface_outputs.*` define the extension interfaces.
- `frame/clustered_shading_strategy_materials.cpp`: material resolution.
- `frame/clustered_shading_strategy_uniforms.cpp`: uniform set creation and the
  texture uniform set cache.
- `frame/clustered_shading_strategy_statistics.cpp`: the statistics and the
  diagnostic switches.
- `frame/clustered_shading_strategy_internal.h`: the members the partials share.
- `frame/custom_renderer_profiling.h`: the profiler stage macro.
- `gpu/gpu_batching_abi.h`: frozen instance, material, geometry-range and
  indirect command layout plus resource budgets.
- `gpu/batching_gpu_storage.h/.cpp`: frame-ring instance and material buffers,
  stable record indices and dirty-range uploads.
- `gpu/batching_geometry_pool.h/.cpp`: canonical geometry pages, range reuse and
  delayed invalidation.
- `gpu/batching_material_pages.h/.cpp`: texture-array pages, layer assignment and
  memory budgets.
- `gpu/gpu_scene_culling.h`: scene records, the store and the culling state.
- `gpu/clustered_deferred_contracts.h`: the deferred G-buffer and light buffer
  layouts shared by the strategy and the shaders.
- `lights/clustered_light_builder.h/.cpp`: cluster assignment.
- `shadow/custom_shadow_renderer.h/.cpp`, `_views`, `_surface`, `_diagnostics`,
  `_internal.h`: shadow view collection, drawing and statistics.
- `shadow/gpu_shadow_caster_store.h/.cpp`: caster records and the GPU caster path.
- `shadow/gpu_shadow_culling.h`: the caster cull state.
- `shadow/gpu_shadow_abi.h`: the shadow record layouts.
- `shaders/*.glsl`: shader sources; SCons generates `*.glsl.gen.h` next to them.
  `clustered_forward_pbr.glsl`, the three deferred sources, the light builder and
  the three shadow sources build to the arrays the renderer parses.
- `shaders/include/*.glsl`: helpers expanded into a shader at build time, listed
  as dependencies of the generated headers rather than built themselves.
- `tools/direct_path_benchmark.h/.cpp`, `direct_path_statistics.h/.cpp`: the
  in-engine benchmark and its statistics.

## Design Documents

- `docs/dynamic_shader_batching.md`: current lower-layer batching design and
  backend constraints.
- `docs/clustered_deferred_lighting.md`: implemented deferred surface and
  lighting slice, fallback behavior, and remaining clustered-lighting work.
- `docs/pipeline_identity_cache.md`: versioned identity, scoped cache,
  off-draw-list creation and device-cache behavior.
- `docs/batching_feasibility_spikes.md`: Vulkan instance-index, indirect
  capability and CPU geometry conversion results.
- `docs/batching_baseline_contract.md`: direct-path counters, RenderDoc
  reproducibility, scene inventory, ABI and budgets.
- `docs/batching_gpu_storage.md`: frame-ring, dirty-update and record-path
  validation.
- `docs/batching_geometry_pool.md`: canonical geometry pages, lifetime and
  Bistro measurements.
- `docs/batching_material_pages.md`: texture compatibility, page budgets and
  fallback behavior.
- `docs/gpu-driven-scene-culling.md`: scene records, the compute command pass,
  the gate, the budgets, the switches and the measurements.
- `docs/benchmarks/batching_performance.json`: direct and batched three-process
  performance results.
- `docs/benchmarks/batching_image_comparison.json`: fixed-scene, animation and
  mutation image comparisons.
- `docs/benchmarks/batching_renderdoc_before.json`: current-code direct-path
  Vulkan capture summary.
- `docs/benchmarks/batching_renderdoc_after.json`: Vulkan indirect submission
  capture summary.
- `docs/benchmarks/batching_failure_validation.json`: degraded submission,
  budget exhaustion, pipeline fallback and record-overflow results.
- `docs/benchmarks/batching_reveal_stutter.json`: orthographic
  wall-to-hall visibility reveal diagnosis.
- `docs/incremental-shadow-update.md`: incremental shadow candidate resolution.
- `docs/foundation_implementation.md`: the scene host and the strategy
  boundary.
- `docs/frame_architecture_execution.md`: decisions, build procedure, source
  manifest and frame graph algorithm of the frame architecture change.
- `docs/forward_plus/`: notes on the Forward+ frame the custom renderer is
  compared against.
- `openspec/changes/archive/2026-11-28-custom-renderer-foundation`: independent
  scene host and replaceable shading strategy.
- `openspec/changes/archive/2026-11-28-pipeline-identity-cache`: versioned
  pipeline identity, scoped cache and off-draw-list creation.
- `openspec/changes/archive/2026-11-28-dynamic-shader-grouped-batching`: static
  opaque geometry pages, material pages and indirect batching.
- `openspec/changes/archive/2026-11-28-gpu-shadow-caster-culling`: the GPU
  caster path of the shadow renderer.
- `openspec/changes/archive/2026-11-28-direct-path-performance-baseline`: the
  accepted direct-path baseline.
- `openspec/changes/custom-renderer-frame-architecture`: frame graph, scene
  context and feature-owned passes.
- `openspec/changes/clustered-deferred-lighting`, `pipeline-warmup`,
  `gpu-driven-scene-culling`, `incremental-shadow-update`,
  `forward-material-compatibility-pass`, `skinned-deformation-consistency`:
  the active changes.

## Optional device paths

[Frame graph device capabilities](docs/benchmarks/frame_engine_capabilities.md)
documents the opt-in queue, worker recording, placed storage buffers, mesh
draws and indexed material pages, along with test commands and limitations.
The default clustered renderer continues to use the single graphics queue,
inline recording, indexed triangles and fixed material bindings.

## Performance Baseline

The accepted direct-path benchmark and RenderDoc reference are documented in
`docs/direct_path_benchmark.md`. Run the repeatable benchmark with:

```powershell
node .\benchmarks\run_direct_path_benchmark.mjs
```

Pipeline identity cache behavior and diagnostics are documented in
`docs/pipeline_identity_cache.md`.

Dynamic batching feasibility results are documented in
`docs/batching_feasibility_spikes.md`. Run its three-process validation with:

```powershell
node .\benchmarks\run_batching_feasibility_spike.mjs
```

Compare two rendered images with the documented batching tolerance:

```powershell
python .\benchmarks\compare_images.py `
  R:\Temp\custom_renderer_final_direct\run-01.png `
  R:\Temp\custom_renderer_final_batched\run-01.png
```

## Build

Rider and command-line incremental builds must use the existing Ninja wrapper:

```powershell
& R:\Tools\godot-ninja-rider-build.bat -j 16
```

On systems with localized MSVC output, set `VSLANG=1033` for the build process.
Ninja recognizes English MSVC dependency lines; localized `Note: including
file` output can otherwise be omitted from `.ninja_deps` and produce `#deps 0`.

Rider intentionally runs this command through `Before launch -> Build`. That
step is an incremental Ninja check, not a request for a full rebuild. With no
changed sources or build graph it should complete in about 1-2 seconds without
compiling C++.

Do not run `scons` directly for an incremental build. Direct SCons calls can
alter the shared build environment without regenerating the Ninja graph used by
Rider, forcing thousands of unnecessary rebuilds.

Regenerate the Ninja graph only after changing SConstruct files, build options,
the module list, generated-file rules, or adding/removing C++ source files. The
maintained configuration is documented in
`R:\git\godot_projects\godot-rider-debugging.md`.
Run graph generation from a non-interactive console. If an interrupted
generation leaves `.ninja\scons_daemon_dirty` or
`.ninja\scons_daemon_portfile`, remove only those stale exact files before
running the documented command again.
Use Rider's `Build` for normal Debug launches; reserve `Rebuild` for changes that
actually require a new Ninja graph. If a direct SCons call has already
desynchronized the two states, run the wrapper once to convergence, verify with
`-n`, and then return to the wrapper for all incremental builds.

Full SCons graph regeneration:

```powershell
& R:\Tools\scons481\Scripts\scons.exe `
  --directory=R:\git\godot `
  progress=no `
  platform=windows `
  target=editor `
  arch=x86_64 `
  dev_build=yes `
  d3d12=yes `
  accesskit=no `
  angle=no `
  mesa_libs=R:\git\godot\bin\build_deps\mesa `
  agility_sdk_path=R:\git\godot\bin\build_deps\agility_sdk `
  ninja=yes `
  ninja_auto_run=no `
  ninja_file=build.ninja

& R:\Tools\godot-ninja-rider-build.bat -j 16
```

## Regenerate Visual Studio Files

Ninja and Rider consume different generated files. After adding or removing
translation units, stop the daemon, regenerate the graph with the complete
arguments above, then regenerate the Visual Studio project before building.
Use the same isolated SCons version and project-local dependencies.

```powershell
& R:\Tools\scons481\Scripts\scons.exe `
  --directory=R:\git\godot `
  progress=no `
  platform=windows `
  target=editor `
  arch=x86_64 `
  dev_build=yes `
  d3d12=yes `
  accesskit=no `
  angle=no `
  mesa_libs=R:\git\godot\bin\build_deps\mesa `
  agility_sdk_path=R:\git\godot\bin\build_deps\agility_sdk `
  vsproj=yes `
  vsproj_gen_only=yes `
  vsproj_name=godot
```

Verify the new sources in `godot.vcxproj`, `godot.vcxproj.filters` and
`godot.windows.editor.x86_64.generated.props`. Preserve `Directory.Build.props`.
Restore the three NMake commands in the generated props before reloading
the solution. [The build procedure](docs/frame_architecture_execution.md#2-build-procedure)
lists the commands, daemon recovery and header dependency checks. Run the
wrapper until an idle build has zero compilations and links. Shader changes
can require a generation pass followed by a compilation pass.
