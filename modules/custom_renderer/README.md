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

The module does not yet implement:

- Lighting, shadows, GI, full transparency sorting, normal mapping, or batching.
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
- `register_types.cpp`: class registration and renderer factory registration.

## Design Documents

- `docs/dynamic_shader_batching.md`: current lower-layer batching design and
  backend constraints.
- `docs/pipeline_identity_cache.md`: versioned identity, scoped cache,
  off-draw-list creation and device-cache behavior.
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

## Build

Rider and command-line incremental builds must use the existing Ninja wrapper:

```powershell
& R:\Tools\godot-ninja-rider-build.bat -j 16
```

Rider intentionally runs this command through `Before launch -> Build`. That
step is an incremental Ninja check, not a request for a full rebuild. With no
changed sources or build graph it should complete in about 1-2 seconds without
compiling C++.

Do not run `scons` directly for an incremental build. Direct SCons calls can
alter the shared build environment without regenerating the Ninja graph used by
Rider, forcing thousands of unnecessary rebuilds.

Regenerate the Ninja graph only after changing SConstruct files, build options,
the module list or generated-file rules. The maintained configuration is
documented in `R:\git\godot_projects\godot-rider-debugging.md`.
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
