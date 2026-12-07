# Custom Renderer

This module contains the first milestone of the custom renderer branch.

## Renderer Method

Select `rendering/renderer/rendering_method = custom_base_color` in Project Settings, or start the engine with:

```text
--rendering-method custom_base_color
```

The engine creates `RenderBaseColor` through a factory registered by this module. The renderer consumes the normal culled scene instance list from `RendererSceneCull` and writes directly into Godot's render buffers.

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

- Lighting or shadow sampling in the base-color shading pass; the shadow-depth
  targets are not yet consumed by the current albedo-only shader.
- GI, normal mapping or clustered visibility.
- Multimesh and particle geometry.
- Renderer-specific pipeline specialization or mobile GPU tuning.

## Main Class

`BaseColorRenderer` is a scene node registered by the module.

`RenderBaseColor` is the renderer-method scene implementation. `BaseColorRenderer` is an independent diagnostic scene node; it is not an automatic fallback for the `custom_base_color` method.

Properties:

- `render_root_path`: Root node containing the scene meshes.
- `camera_path`: Camera used for the custom view and projection.
- `render_scale`: Internal render resolution multiplier.
- `clear_color`: Background color.
- `hide_source_3d`: Disables source Forward+ scene rendering for the selected camera.
- `show_statistics`: Prints surface and target information during rebuild.

## Minimal Verification Scene

Use a simple test scene containing:

1. A `Node3D` scene root.
2. A current `Camera3D`.
3. One or more `MeshInstance3D` nodes with `BaseMaterial3D` materials.
4. A `BaseColorRenderer` node pointing to the scene root and camera.

Diagnostic `BaseColorRenderer` nodes create their output `TextureRect` automatically. This is not used by the `custom_base_color` renderer method.

## Editor and Renderer-Method Limitations

The `custom_base_color` renderer is expected to render the main test scene in
both game mode and the editor 3D viewport. Editor viewport rendering, selection,
resize and scene reload are part of the foundation acceptance criteria.

The renderer method name is currently wired through engine startup code rather
than a general renderer-method registry. User shaders receive the Compatibility
renderer branch, FSR and TAA are rejected, and startup diagnostics may still
identify Forward+.

## File Layout

- `render_base_color.h/.cpp`: renderer-method implementation and render-buffer integration.
- `shaders/base_color.glsl`: vertex and fragment shader stages; SCons generates `base_color.glsl.gen.h`.
- `base_color_renderer.h/.cpp`: standalone diagnostic scene node.
- `batching_feasibility_spike.h/.cpp`: opt-in Vulkan indirect and geometry
  conversion validation.
- `gpu_batching_abi.h`: frozen instance, material, geometry-range and indirect
  command layout plus resource budgets.
- `batching_gpu_storage.h/.cpp`: frame-ring instance/material buffers, stable
  record indices and dirty-range uploads.
- `batching_geometry_pool.h/.cpp`: persistent canonical geometry pages, range
  reuse and delayed invalidation.
- `batching_material_pages.h/.cpp`: compatible texture-array pages, layer
  assignment and memory budgets.
- `shaders/page_base_color.glsl`: per-surface material-page shader.
- `shaders/batch_base_color.glsl`: indirect batch shader using
  `gl_InstanceIndex`.
- `register_types.cpp`: class registration and renderer factory registration.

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
- `openspec/changes/custom-renderer-foundation`: independent scene host and
  replaceable shading strategy.
- `openspec/changes/pipeline-identity-cache`: versioned pipeline identity,
  scoped cache and off-draw-list creation.
- `openspec/changes/dynamic-shader-grouped-batching`: static opaque geometry
  pages, material pages and indirect batching.
- `openspec/changes/pipeline-warmup`: deferred project-manifest, priority and
  fallback-family work.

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

Visual Studio project files are generated and ignored by Git. Regenerate them after adding C++ files:

```powershell
scons platform=windows target=editor dev_build=yes vsproj=yes vsproj_gen_only=yes vsproj_name=godot
```

Reload the solution after regeneration.
