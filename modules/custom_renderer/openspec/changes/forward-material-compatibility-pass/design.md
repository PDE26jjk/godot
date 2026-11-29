## Context

See `proposal.md` for motivation. Editor gizmos are ordinary scene instances
with reserved layer masks and ordinary `StandardMaterial3D` or
`ShaderMaterial` resources. Forward+ renders them through its general spatial
material pipeline rather than through gizmo-specific rendering code.

The custom renderer currently replaces `RenderForwardClustered` and owns the
scene framebuffer. Its previous editor-overlay path routed reserved layers
through a static shader that understood only a small subset of material
properties. That path cannot preserve arbitrary editor shader behavior.

## Goals / Non-Goals

**Goals:**

- Render editor overlays with their original spatial material semantics.
- Share the shader compiler and material execution contract with Forward+.
- Keep gizmo implementation independent from the active scene renderer.
- Integrate editor overlays with the custom renderer's existing color and
  depth buffers without entering the scene lighting pipeline.
- Make unsupported material cases observable and deterministic.

**Non-Goals:**

- Rewrite or enumerate editor gizmos.
- Add gizmo-, material-name-, or shader-name-specific branches.
- Render arbitrary user materials through the compatibility pass.
- Replace Forward+ rendering for scene geometry.
- Add editor overlays to clustered lighting, G-buffer generation, or shadows.

## Decisions

### Introduce a general forward scene-material compatibility pass

Create a reusable `ForwardSceneMaterialPass` that accepts neutral draw records
and executes them with the same spatial shader data and pipeline machinery used
by Forward+. A draw record describes geometry, active vertex format, material,
transform, instance flags, primitive, and framebuffer target. It does not
describe a gizmo type.

The pass will be used by the custom renderer for editor-reserved layers. The
same material executor can subsequently replace duplicated Forward+ internals
without changing its public contract.

Alternative rejected: maintain a separate static editor overlay shader. It
requires continuous property and shader emulation and cannot be generalized.

Alternative rejected: create one renderer branch per built-in gizmo material.
This couples the renderer to editor implementation details.

### Share spatial shader and material data

The compatibility pass will use the existing spatial `ShaderData` and
`MaterialData`, including their generated vertex input masks, pipeline keys,
specializations, uniform sets, and material parameters. The active renderer
initializes the shared spatial shader domain once, and both Forward+ and the
compatibility pass consume it.

Shader source text may be used for diagnostics or coarse classification, but it
MUST NOT define the rendering contract. The contract is the compiled shader and
material data.

Alternative rejected: extract arbitrary uniforms and infer fragment behavior
from shader text.

### Extract render-list material execution

Move the renderer-independent portion of Forward+ material submission into a
shared helper. This includes:

- cull-variant selection;
- shader pipeline lookup;
- vertex input mask and active vertex-format selection;
- material, transform, and render-pass uniform binding;
- specialization and push-constant construction;
- point-size emulation, primitive selection, and draw submission.

Renderer-specific sorting, visibility, light selection, and scene state remain
outside the helper. The helper will be callable from a neutral draw-list
adapter rather than requiring a Forward+ geometry-instance cache.

Alternative rejected: copy the Forward+ render list into the module. The copy
would drift when the scene shader ABI changes.

### Render overlays in a dedicated pass on the scene buffers

After the custom scene pass, the compatibility pass will open a draw list
against the existing color and depth attachments and submit only editor
overlay draw records. It will:

- preserve depth-tested and depth-test-disabled states;
- preserve alpha, cull, stencil, point-size, billboard, and render priority;
- sort by the renderer-neutral draw keys supplied by editor visibility;
- use default scene textures for effects not consumed by overlay materials;
- avoid writing scene G-buffers, shadow maps, or clustered light state.

The pass must work for deferred enabled, deferred disabled, base-color
fallback, and supported MSAA paths.

### Keep editor layer selection generic

Only `Engine::is_editor_hint()` and the documented reserved editor overlay
layer mask select the compatibility pass. Once selected, every material is
submitted through the same compiled-spatial-material contract. Grid,
selection-box, and manipulator layers are included or excluded according to
their documented editor role, not their material names.

### Remove legacy fallback behavior

The static shader in `editor_overlay_shaders.h`, shader-text property
inference, and overlay-specific material-record emulation will be removed after
the compatibility pass covers the fixture matrix. Unsupported compiled
material features will produce a bounded diagnostic and a deterministic
fallback; they will not silently become a different hand-written material.

## Risks / Trade-offs

- **Forward+ ABI extraction increases the initial change size** -> share
  compiled material data and render-list helpers, and validate equivalent
  pipelines against Forward+.
- **Spatial shader initialization adds editor startup cost** -> initialize the
  shared domain once, report shader compilation through existing pipeline
  counters, and measure cold startup.
- **Editor materials may request scene effects not needed by gizmos** -> bind
  deterministic default resources for unused effects and preserve all
  descriptor layouts.
- **Custom and Forward+ framebuffer formats differ** -> include framebuffer
  format and attachment layout in pipeline identity and test MSAA/no-deferred
  variants.
- **Layer selection can include unintended instances** -> restrict the pass to
  editor hint mode, use the documented reserved mask, and add a user-scene
  negative fixture.
- **Render-list extraction could regress Forward+** -> keep neutral adapters
  small and compare Forward+ captures before and after extraction.

## Migration Plan

1. Add a controlled arbitrary ShaderMaterial fixture with vertex deformation,
   fragment uniforms, vertex color, point size, alpha, and depth variants.
2. Extract the neutral forward material draw contract without changing the
   custom renderer.
3. Initialize and verify shared spatial shader/material data.
4. Integrate editor overlays into the custom framebuffer.
5. Replace the static overlay path and remove shader-text material inference.
6. Validate editor gizmos, renderer fallbacks, performance, and editor reload.

Rollback is an environment switch that restores the previous overlay path only
for diagnosis. Rollback mode is not an accepted final rendering mode.
