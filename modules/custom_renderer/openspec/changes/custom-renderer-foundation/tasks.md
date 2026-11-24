## 1. Renderer Boundary

- [x] 1.1 Inventory all 17 `RendererSceneRender` pure virtual callbacks, all 9
  `RendererSceneRenderRD` pure virtual callbacks and all 9 render-geometry
  instance callbacks, and record their disposition in an implementation note
- [x] 1.2 Add the independent custom scene-renderer host and verify the module
  builds without including `render_forward_clustered.h`
- [x] 1.3 Add custom render-buffer data through the base render-buffer setup
  callback and verify color and depth targets are created
- [x] 1.4 Implement safe unsupported callbacks for GI, bake, SDFGI, material and
  particle paths and verify each can be invoked without a null-resource crash
- [x] 1.5 Add a custom geometry-instance implementation for create, free,
  transform, material, LOD and dirty-state callbacks and verify all nine pure
  virtuals are exercised
- [x] 1.6 Add session-scoped diagnostic de-duplication and verify recurring GI
  and unsupported callbacks report once per cause
- [x] 1.7 Verify the rendering-method factory selects the independent host and
  reports the selected backend

## 2. Replaceable Shading Boundary

- [x] 2.1 Define the scene-shading strategy boundary for prepare, execute and
  release operations and verify a test strategy can be substituted
- [x] 2.2 Move base-color shader initialization and draw recording behind the
  strategy boundary and verify existing shader compilation tests pass
- [x] 2.3 Define lower-layer inputs for visible surfaces, material data,
  transforms and pass targets without depending on Forward+ instance buffers
- [x] 2.4 Add a direct per-surface strategy path for static meshes and verify
  the main Bistro environment renders
- [x] 2.5 Add transparent ordering to the direct path and verify glass and other
  transparent materials remain visible
- [x] 2.6 Add the skinned mesh-instance vertex-array path and verify the
  animated character renders correctly
- [x] 2.7 Invoke post-processing, tonemapping and presentation explicitly from
  the strategy and verify the captured presented image, not only the color
  attachment, is compared
- [x] 2.8 Override `is_dynamic_gi_supported()` and
  `is_volumetric_supported()` to return false and verify their dedicated
  initialization and shader compilation are skipped
- [x] 2.9 Document remaining shared effect initialization performed by
  `RendererSceneRenderRD::init()` and verify the main scene does not depend on it

## 3. Test Scene Integration

- [x] 3.1 Add a deterministic Vulkan launch preset or command that disables
  the project's current D3D12 driver selection for validation
- [x] 3.2 Make the capture path force the orthographic main camera current and
  verify projection and camera position in captured diagnostics
- [x] 3.3 Capture a baseline of `orthographic-1/main.tscn` and verify the floor,
  Bistro environment and character are all visible
- [x] 3.4 Add image comparison for geometry, transform and albedo coverage and
  document allowed flat-lighting differences
- [x] 3.5 Verify unsupported GI, normal-mapping, metallic-roughness and shadow
  contributions are reported without affecting renderer stability
- [x] 3.6 Open the main scene in the editor with `custom_base_color` selected and
  verify the 3D viewport renders through the custom renderer
- [x] 3.7 Verify object selection, viewport camera movement and viewport resize
  continue to update the custom-rendered scene
- [x] 3.8 Reload and reopen the main scene in the editor and verify renderer
  resources are recreated without restarting the editor
- [x] 3.9 Document the `custom_base_color` engine integration effects, including
  user-shader renderer branching, FSR/TAA rejection and startup-banner output

## 4. Resource Lifecycle

- [x] 4.1 Implement deterministic creation and destruction order for shaders,
  samplers, uniform sets, pipelines and framebuffers and verify clean shutdown
- [x] 4.2 Add render-buffer resize and MSAA-change handling and verify no stale
  framebuffer format is reused
- [x] 4.3 Add diagnostics for active strategy, backend, surfaces, transparent
  draws, skinned draws and unsupported features
- [x] 4.4 Verify repeated scene reloads do not duplicate persistent resources
- [x] 4.5 Verify geometry-instance material and transform changes invalidate the
  correct renderer state without depending on Forward+ surface caches

## 5. Foundation Validation

- [x] 5.1 Run the main scene on Vulkan and verify the orthographic framing
  matches the reference camera in game mode and the editor 3D viewport
- [x] 5.2 Verify opaque, transparent and skinned surfaces appear in the same
  frame without requiring Forward+ scene data
- [x] 5.3 Verify replacing the base-color strategy with a no-op test strategy
  does not change the custom renderer host or lower-layer contracts
- [x] 5.4 Update the module architecture and validation documentation with the
  implemented strategy boundary, callback matrix, editor workflow and known
  visual exclusions
- [x] 5.5 Run `openspec validate custom-renderer-foundation --strict` and verify
  the change remains structurally valid
