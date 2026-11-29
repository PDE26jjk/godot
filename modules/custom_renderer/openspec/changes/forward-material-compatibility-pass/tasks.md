## 1. Controlled Compatibility Fixture

- [x] 1.1 Add a controlled editor-layer fixture using arbitrary spatial
  shaders with vertex displacement, fragment uniforms, texture sampling,
  vertex color, point size, alpha, depth-disabled, and depth-tested variants;
  verify the fixture opens without scene-specific dependencies
- [x] 1.2 Capture Forward+ reference images for the compatibility fixture at
  fixed camera, viewport, and material states; verify each material variant has
  a stable reference
- [x] 1.3 Add bounded diagnostics that identify the selected material,
  framebuffer, pipeline failure, and fallback reason; verify repeated failures
  print at most once per material and viewport

## 2. Shared Forward Material Contract

- [x] 2.1 Introduce a neutral material draw descriptor containing mesh surface,
  active vertex format, material, transform, instance flags, primitive, layer
  mask, and render order; verify it has no editor gizmo, material-path, or
  shader-name fields
- [x] 2.2 Initialize the shared spatial shader and material-data domain for the
  custom renderer; verify a test `ShaderMaterial` receives valid compiled
  `ShaderData` and `MaterialData`
- [x] 2.3 Extract Forward+ pipeline lookup, cull variant, vertex input mask,
  uniform binding, specialization, push constant, point-size, and draw
  submission into a reusable helper; verify Forward+ builds and retains its
  existing behavior
- [x] 2.4 Build the compatibility render-pass uniform set and transform
  resources from `RenderDataRD` and scene data; verify all required descriptor
  bindings are valid without entering clustered lighting
- [x] 2.5 Implement a compatibility draw loop over neutral descriptors; verify
  a non-gizmo arbitrary spatial shader renders in the controlled fixture

## 3. Custom Renderer Integration

- [x] 3.1 Select editor overlay instances only through editor hint mode and
  the documented reserved layer mask; verify user-scene materials outside that
  mask remain on their existing path
- [x] 3.2 Submit compatibility descriptors after the custom scene/transparent
  pass against the existing color and depth attachments; verify no deferred
  G-buffer, shadow, or clustered-light writes occur
- [x] 3.3 Preserve editor draw ordering and pipeline identity for depth test,
  depth write, cull, stencil, blend, alpha, render priority, framebuffer
  format, and MSAA sample count; verify x-ray and depth-tested variants do not
  share incompatible pipelines
- [x] 3.4 Support active skinned and blend-shape vertex formats through the
  compatibility descriptor without requiring a second deformation system;
  verify the original spatial material receives the active mesh-instance vertex
  attributes
- [x] 3.5 Remove the static editor overlay shader and shader-text property
  fallback; verify no editor-rendering branch in the custom renderer refers to
  gizmo, grid, handle, selection-box, or specific editor shader names

## 4. Editor Validation

- [x] 4.1 Verify the editor grid renders with its original vertex colors,
  normals, uniforms, distance fade, view-angle fade, and alpha
- [x] 4.2 Verify normal and x-ray selection boxes match Forward+ in color,
  thickness, depth visibility, and ordering
- [x] 4.3 Verify move, rotate, scale, trackball, point-handle, and
  camera-facing manipulator materials, including the MultiMesh View Origin
  axes, match Forward+ without renderer-specific handling
- [x] 4.4 Verify editor overlays with deferred enabled, deferred disabled,
  base-color fallback, and supported MSAA configurations
- [x] 4.5 Verify editor scene reload, renderer recreation, selection changes,
  tool changes, and material edits do not leave stale overlay pipelines,
  uniform sets, or transform resources
- [x] 4.6 Verify a large editor scene remains interactive and report overlay
  CPU submission, pipeline binds, pipeline creation, and GPU cost separately
  from the custom deferred scene pass
  - Manual validation reported no remaining gizmo errors.
  - Before cache recovery: `6 FPS`, `3D viewport CPU 397 ms`, `GPU 290 ms`,
    `24` shadow views, `33696` shadow candidate records, and `144 ms`
    shadow CPU.
  - After recovery: `58 FPS`, `3D viewport CPU 12 ms`, and `GPU 4.8 ms`.
  - Geometry conversion completion now invalidates stale shadow caches and
    changes the shadow path from `cpu_fallback` to `gpu_indirect`.
  - The editor diagnostics overlay reports renderer stages, pipeline cache
    activity, batching ranges, geometry conversion, and shadow paths separately.

## 5. Completion

- [x] 5.1 Run `git diff --check` and
  `openspec validate forward-material-compatibility-pass --strict`; verify the
  change remains structurally valid
