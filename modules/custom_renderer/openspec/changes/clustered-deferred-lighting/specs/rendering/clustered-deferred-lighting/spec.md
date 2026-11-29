## Purpose

Provide fully dynamic local lighting through versioned PBR surface inputs, a
compact deferred pass, and GPU-built clustered light lists without requiring
GI, lightmaps, or other offline lighting data.

## ADDED Requirements

### Requirement: Deferred-compatible geometry carries required attributes

The opaque geometry path SHALL provide a versioned layout containing position,
geometric normal, UV1, and tangent data when normal mapping requires it.
Compressed and uncompressed source layouts MUST convert into a declared
canonical layout or use a documented fallback.

#### Scenario: Normal-mapped opaque surface

- **WHEN** a supported opaque material enables normal mapping
- **THEN** its deferred geometry SHALL provide a validated tangent space and
  normal-map inputs

#### Scenario: Missing or incompatible tangent space

- **WHEN** tangent data is absent, mirrored, or incompatible with the canonical
  layout
- **THEN** the surface SHALL use the documented forward or direct fallback
  rather than applying an incorrect normal map

#### Scenario: Existing position-and-UV-only layout

- **WHEN** a source surface still uses the previous position-and-UV-only
  contract
- **THEN** it SHALL be identified by version and SHALL NOT be accepted as a
  complete deferred surface

### Requirement: Deferred materials expose supported PBR channels

The opaque path SHALL provide base color, normal, roughness, metallic, ambient
occlusion, and emission inputs when the supported StandardMaterial3D feature is
enabled. Texture revisions, UV transforms, sampler class, and material flags
MUST participate in residency and pipeline identity.

#### Scenario: Textured PBR material

- **WHEN** a supported opaque material uses albedo, normal, roughness,
  metallic, AO, or emission textures
- **THEN** every enabled channel SHALL be resolved from its current revision

#### Scenario: Changed texture content

- **WHEN** the content revision of a resident material texture changes
- **THEN** later frames SHALL NOT sample the previous texture content

#### Scenario: Over-budget material residency

- **WHEN** source and page data exceed the configured material budget
- **THEN** affected surfaces SHALL use the documented fallback and report the
  budget reason

### Requirement: Opaque surfaces provide complete deferred attributes

The opaque path SHALL generate depth and enough surface data to evaluate
supported dynamic materials, including base color, shading normal, geometric
normal, roughness, metallic response, and material eligibility flags.

#### Scenario: Standard opaque material

- **WHEN** a supported opaque StandardMaterial3D surface is visible
- **THEN** its deferred data SHALL produce lighting inputs within the
  documented reference tolerance

#### Scenario: Alpha-scissor material

- **WHEN** a supported opaque surface uses alpha scissor
- **THEN** rejected fragments SHALL NOT write opaque surface data or depth

#### Scenario: Double-sided material

- **WHEN** a supported double-sided surface is viewed from the back
- **THEN** its shading normal SHALL be corrected without changing coverage

#### Scenario: Unsupported material

- **WHEN** a material cannot be represented by the deferred surface contract
- **THEN** its surface SHALL use a documented forward or direct fallback

#### Scenario: No baked lighting

- **WHEN** the environment contains no lightmap, SDFGI, or VoxelGI contribution
- **THEN** supported opaque and transparent surfaces SHALL still receive the
  active real-time lights and shadows

### Requirement: Clustered light indexing has bounded layout

The renderer SHALL build device-side light visibility for 32 by 32 pixel screen
tiles and 32 view-depth slices. Orthographic cameras SHALL use a linear depth
distribution; perspective cameras SHALL use a logarithmic distribution
consistent with the engine depth convention.

The first implementation SHALL support at least 16,384 persistent light
records, 256 references per cell before overflow, and a global index budget of
8,388,608 references.

#### Scenario: Orthographic camera

- **WHEN** an orthographic view builds clusters
- **THEN** known world points SHALL map to the expected tile and linear depth
  slice

#### Scenario: Perspective camera

- **WHEN** a perspective view builds clusters
- **THEN** known world points SHALL map to the expected tile and logarithmic
  depth slice

#### Scenario: Viewport resize

- **WHEN** the render size changes
- **THEN** cluster offsets, counts, and index storage SHALL resize or recreate
  for the new grid without stale cell references

### Requirement: Light assignment is footprint-driven and correct under overflow

The renderer SHALL assign each light only to the tile and depth cells covered
by its conservative influence. Directional and screen-filling local lights
SHALL use a bounded global contribution list.

If a cell exceeds its local capacity or the global index budget is exhausted,
affected lights MUST remain correct through the global list rather than being
dropped.

#### Scenario: Point light overlaps several clusters

- **WHEN** a point light intersects multiple tile and depth cells
- **THEN** its stable index SHALL be available to every covered cell

#### Scenario: Large-area contribution

- **WHEN** a light covers most of the view
- **THEN** it SHALL use the global contribution list instead of filling every
  local cell

#### Scenario: Cell overflow

- **WHEN** a cell would exceed 256 local light references
- **THEN** the additional light contribution SHALL remain correct through the
  global list and the condition SHALL be reported

#### Scenario: Global index overflow

- **WHEN** the global light-index budget cannot represent an assignment
- **THEN** affected lights SHALL remain correct through the documented
  conservative path and the budget condition SHALL be reported

#### Scenario: Ten thousand unshadowed lights

- **WHEN** the stress scene contains 10,000 active unshadowed local lights
- **THEN** neither CPU nor GPU SHALL perform an all-lights-by-all-cells nested
  loop, and the renderer SHALL report assignment time, memory, and overflow

### Requirement: Light records remain current

The renderer SHALL maintain stable device-side light records containing type,
transform, color, energy, range, attenuation, spot parameters, shadow index,
flags, and revision. Changed records MUST be uploaded before the frame that
uses them, and removed records MUST be reclaimed safely.

#### Scenario: Moving dynamic light

- **WHEN** a point or spot light moves or changes
- **THEN** its illumination and shadow index SHALL update without a bake or
  scene reload

#### Scenario: Changing light color and energy

- **WHEN** light color, energy, range, or attenuation changes
- **THEN** the next rendered frame SHALL use the new values

#### Scenario: Light visibility change

- **WHEN** a light is disabled or removed
- **THEN** stale light indices SHALL NOT contribute to later frames

#### Scenario: Repeated add and remove

- **WHEN** lights are added and removed repeatedly
- **THEN** record and index storage SHALL remain bounded after the device
  frame-delay window

### Requirement: Clustered lighting is independent of opaque frontend

Cluster records and light assignment SHALL remain usable by deferred opaque
lighting, transparent forward lighting, and a future visibility-buffer
frontend.

#### Scenario: Deferred frontend selected

- **WHEN** opaque lighting consumes compact deferred surfaces
- **THEN** it SHALL read the shared cluster and light-record contracts

#### Scenario: Transparent forward selected

- **WHEN** a transparent surface consumes clustered lighting
- **THEN** it SHALL use the same light records and cluster data without
  requiring deferred surface storage

#### Scenario: Future surface frontend selected

- **WHEN** a visibility-buffer frontend supplies equivalent surface values
- **THEN** cluster layout, light records, shadows, and compositing SHALL remain
  unchanged

### Requirement: Deferred lighting is fully dynamic

The deferred pass SHALL evaluate active directional, point, and spot lights
against the clustered light data every rendered frame. Cached offline lighting
SHALL NOT be required.

#### Scenario: Shadowless deferred baseline

- **WHEN** the first deferred stage is enabled without shadow sampling
- **THEN** directional, point, and spot direct light SHALL still be evaluated
  dynamically

#### Scenario: Added shadow sampling

- **WHEN** runtime directional CSM or positional shadow sampling is enabled
- **THEN** moving lights and casters SHALL update their shadowed contribution
  without a bake

### Requirement: Directional and positional shadows use shared runtime data

Deferred lighting SHALL sample runtime directional CSM and point/spot shadow
representations through the shared shadow-view contract. It MUST NOT require
lightmaps or baked shadow data.

#### Scenario: Directional cascade

- **WHEN** a directional light casts shadows
- **THEN** the selected runtime CSM cascade SHALL attenuate deferred direct
  light

#### Scenario: Point-light shadow

- **WHEN** a supported point light casts shadows
- **THEN** deferred lighting SHALL sample its runtime cube or dual-paraboloid
  representation

#### Scenario: Unshadowed light

- **WHEN** a light does not cast shadows
- **THEN** it SHALL illuminate clustered surfaces without requiring a shadow
  target allocation

#### Scenario: PCSS quality mode

- **WHEN** PCSS is enabled
- **THEN** its sampling cost and supported light types SHALL be reported, and
  disabling it SHALL return to the documented PCF result

### Requirement: Transparent and dynamic geometry keeps a real lit forward path

Transparent surfaces SHALL remain on an ordered forward path that evaluates
the same supported PBR material inputs, clustered lights, directional CSM, and
positional shadows. Skinned, blend-shape, or other unsupported deferred
geometry MUST use that path or a documented direct fallback.

#### Scenario: Transparent Bistro surface

- **WHEN** a visible transparent material uses the lit forward path
- **THEN** it SHALL retain back-to-front ordering and receive clustered lights
  and shadows without writing opaque deferred data

#### Scenario: Animated character

- **WHEN** a skinned character is visible
- **THEN** it SHALL render with the documented dynamic lighting path and remain
  consistent with the deferred result

#### Scenario: Transparent blend mode

- **WHEN** a transparent surface uses mix or additive blending
- **THEN** its ordered material path SHALL preserve the reference blending
  behavior within tolerance

### Requirement: Deferred antialiasing is explicit

Initial deferred surfaces SHALL use one sample per pixel and post-process SMAA
or FXAA. Hardware-MSAA viewports MUST report deferred as unsupported and use
the documented base-color fallback. TAA SHALL NOT be claimed by this
capability.

#### Scenario: Single-sample deferred viewport

- **WHEN** a supported viewport renders the deferred path
- **THEN** SMAA or FXAA SHALL be selectable and reported

#### Scenario: MSAA viewport

- **WHEN** hardware MSAA is enabled
- **THEN** the renderer SHALL use the documented fallback and emit a bounded
  diagnostic

#### Scenario: TAA requested

- **WHEN** TAA is requested for the deferred path
- **THEN** it SHALL be reported as unavailable until a separate motion-vector
  and history contract exists

### Requirement: Lighting diagnostics and fallbacks are explicit

The renderer SHALL report active and shadowed light counts, cluster
assignments, cell and global overflow, light-record usage, texture-page memory,
surface fallback reasons, directional and positional shadow target pressure,
and stage timings.

#### Scenario: Cluster resource exhaustion

- **WHEN** a cluster or global light-index budget overflows
- **THEN** the renderer SHALL use the conservative global contribution path
  and report the affected counts

#### Scenario: Deferred path unavailable

- **WHEN** the device, material, antialiasing mode, or shadow contract lacks a
  required capability
- **THEN** the renderer SHALL use the documented base-color or forward fallback
  and issue a one-time diagnostic

### Requirement: Performance evidence comes from the active editor session

Performance measurements for this capability SHALL attach to an editor that the
user already has open and to its active game debugger session when Visual
Profiler data is requested. The MCP integration MUST NOT launch a replacement
editor or game process as an implicit performance-measurement step.

The profiler report SHALL identify the editor session, frame-number range,
warmup exclusion, hardware, and whether each value came from the Visual
Profiler or the editor scene viewport.

#### Scenario: Active F5 debugger session

- **WHEN** the user starts the project from an already-open editor and requests
  Visual Profiler collection through MCP
- **THEN** MCP SHALL collect frames from that existing debugger session without
  replacing or relaunching it

#### Scenario: No active debugger session

- **WHEN** no game debugger session is active
- **THEN** the request SHALL return a typed unavailable result and SHALL NOT
  launch a game or editor automatically

#### Scenario: Editor scene statistics

- **WHEN** MCP reads counters equivalent to the editor F10 overlay
- **THEN** the result SHALL be identified as editor-viewport data and SHALL NOT
  be represented as Visual Profiler frame data

#### Scenario: Aggregated marker report

- **WHEN** a profiler report requests aggregate statistics
- **THEN** nested marker paths SHALL be reconstructed and each selected marker
  SHALL report sample count, minimum, mean, median, P95, P99, maximum, and
  separately labeled CPU and GPU values for the requested frame window
