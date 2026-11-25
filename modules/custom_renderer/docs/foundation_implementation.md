# Custom Renderer Foundation Implementation

## Scope

This note records callback ownership and deliberate behavior for the independent
custom scene renderer. It supplements
`openspec/changes/custom-renderer-foundation`.

## RendererSceneRender callbacks

There are 17 pure virtual declarations in `RendererSceneRender`. The RD base
already provides implementations for the sky family; the custom host either
uses that implementation or provides the behavior below.

| Callback | Disposition |
|---|---|
| `geometry_instance_create` | Creates `CustomGeometryInstance` |
| `geometry_instance_free` | Deletes the custom instance |
| `geometry_instance_get_pair_mask` | Returns zero because light/GI pairing is outside the milestone |
| `get_max_lights_total` | Returns zero because lighting is outside the milestone |
| `get_max_lights_per_mesh` | Returns zero because lighting is outside the milestone |
| `mesh_generate_pipelines` | No-op until pipeline identity cache is implemented |
| `get_pipeline_compilations` | Returns zero until pipeline identity cache is implemented |
| `sdfgi_update` | Safe no-op with a rate-limited diagnostic |
| `sdfgi_get_pending_region_count` | Returns zero |
| `sdfgi_get_pending_region_bounds` | Returns an empty AABB |
| `sdfgi_get_pending_region_cascade` | Returns zero |
| `sky_allocate` | Uses the RD base implementation |
| `sky_initialize` | Uses the RD base implementation |
| `sky_set_radiance_size` | Uses the RD base implementation |
| `sky_set_mode` | Uses the RD base implementation |
| `sky_set_material` | Uses the RD base implementation |
| `sky_bake_panorama` | Uses the RD base implementation |

## RendererSceneRenderRD callbacks

The RD base adds nine pure virtual callbacks.

| Callback | Disposition |
|---|---|
| `setup_render_buffer_data` | Installs custom scene render-buffer data |
| `_render_scene` | Runs the selected shading strategy and post-processing |
| `_render_material` | Safe no-op with a rate-limited diagnostic |
| `_render_uv2` | Safe no-op with a rate-limited diagnostic |
| `_render_sdfgi` | Safe no-op with a rate-limited diagnostic |
| `_render_particle_collider_heightfield` | Safe no-op with a rate-limited diagnostic |
| `_render_buffers_get_normal_texture` | Returns an empty RID |
| `_render_buffers_get_velocity_texture` | Returns an empty RID |
| `base_uniforms_changed` | No-op because the custom strategy owns its uniform sets |

## RenderGeometryInstance callbacks

`RenderGeometryInstanceBase` supplies common state handling. The custom type
implements the nine remaining pure virtual callbacks.

| Callback | Disposition |
|---|---|
| `_mark_dirty` | Marks instance-dependent rendering dirty |
| `set_use_lightmap` | Records lightmap state and marks dirty |
| `set_lightmap_capture` | Copies SH data and marks dirty |
| `clear_light_instances` | Clears paired-light state |
| `pair_light_instance` | Records the pair for future batching/lighting work |
| `pair_reflection_probe_instances` | Records probe pairings |
| `pair_decal_instances` | Records decal pairings |
| `pair_voxel_gi_instances` | Records VoxelGI pairings |
| `set_softshadow_projector_pairing` | Records shadow/projector state and marks dirty |

## Capability and initialization policy

- `is_dynamic_gi_supported()` returns false.
- `is_volumetric_supported()` returns false.
- VoxelGI instance creation and update paths return empty/no-op results.
- SDFGI debug and render callbacks return safe no-op results.
- The RD base still initializes sky and common post-processing resources. This
  is documented as remaining shared initialization.

## Diagnostic policy

Unsupported callbacks use a per-session `HashSet` keyed by reason. Repeating the
same unsupported callback does not print again during the process lifetime.

## Visual Profiler stages

`custom_renderer_profiling.h` wraps Godot's `RENDER_TIMESTAMP` mechanism in
`CUSTOM_RENDERER_PROFILE_STAGE`. The custom host and base-color strategy emit
the following stages under the engine's `Render 3D Scene` entry:

- `CR: Scene Setup`
- `CR: Initialize Shading Strategy`
- `CR: Collect Draw Items`
- `CR: Sort Draw Items`
- `CR: Resolve Pipelines`
- `CR: Upload Camera Data`
- `CR: Prepare Complete`
- `CR: Record BaseColor Pass`
- `CR: Post Process + Tonemap`
- `CR: Scene Complete`

The macro checks Godot's timestamp-capture state before recording anything, so
normal rendering does not add timestamp queries. The stages expose both CPU and
GPU timings through the editor Visual Profiler.

## Validation commands

Incremental builds must use the shared Ninja wrapper:

```text
R:\Tools\godot-ninja-rider-build.bat -j 16
```

Do not call SCons directly for incremental builds; doing so can desynchronize
the object signatures from the Ninja graph used by Rider.

Rider's `Before launch -> Build` invokes the wrapper as an incremental check.
An up-to-date tree completes in about 1-2 seconds and emits no `Compiling ...`
steps. `Rebuild` is different: it regenerates `build.ninja` before building and
must not be used as the normal Debug workflow. If thousands of targets appear
after an accidental direct SCons invocation, run the wrapper once to converge
the state and check it again with `R:\Tools\godot-ninja-rider-build.bat -n`.

Game-mode capture:

```text
bin\godot.windows.editor.dev.x86_64.console.exe
    --path R:\git\godot_projects\orthographic-1
    --rendering-method custom_base_color
    --rendering-driver vulkan
    res://tests/main_capture.tscn
    -- --custom-renderer-main-capture
```

Editor validation:

```text
node R:\git\godot_projects\godot-mcp\scripts\capture_editor_viewport.mjs
    --project R:\git\godot_projects\orthographic-1
    --godot R:\git\godot\bin\godot.windows.editor.dev.x86_64.exe
    --scene res://main.tscn
    --output res://renders/custom_renderer_editor_3d.png
    --interact
    --reload
```

The Vulkan renderer driver overrides the project's persisted D3D12 driver.
The capture scene forces the orthographic overview camera and disables the
player animation tree for deterministic framing.

Editor capture uses the project's
`addons/custom_renderer_validation` plugin. The plugin opens the scene, selects
the root, changes the editor viewport camera and size, optionally reloads the
scene, captures the editor 3D viewport, writes a result file and exits. It does
not use keyboard or mouse automation, places the editor window offscreen and
sets the no-focus window flag.

## Renderer-method integration effects

- `custom_base_color` is checked in three startup locations.
- User shaders currently resolve the Compatibility renderer branch.
- FSR and TAA settings are rejected by engine startup validation.
- The startup banner and editor theme fallback may still identify Forward+.
- A general custom-renderer registration mechanism remains future engine work.
