# incremental-shadow-update Specification

## Purpose

Define how the custom renderer keeps the CPU state of the shadow path across
frames, so that the CPU cost of a shadow frame is proportional to the instances
whose shadow-relevant state changed and no longer to the number of candidates,
casters and views.

## ADDED Requirements

### Requirement: Shadow state is kept per instance across frames

Each scene shadow candidate instance SHALL own its shadow state: the stamps of
the instance state it was resolved against, the caster store slots of its
GPU-drawn surfaces and the eligibility of each surface. The
renderer SHALL resolve an instance again only when at least one of these
sources changed: the transform of the instance, the skeleton, the mesh
instance, the material override, the material overlay or a
surface material, the layer mask, the double-sided shadow flag, the mesh, the
data of a surface updated in place, the shadow info of a material the instance
uses, a caster record of the instance
that the store recycled, a pooled range of one of its surfaces that the
geometry pool released, or a conversion that completed in the geometry pool.
The stamps SHALL be the values the resolution read, or an order-sensitive
fingerprint of them, so that a setter the engine calls again with the value
the instance already holds is not a change.
For an instance without such a change the work of a frame SHALL be limited to
comparisons, the touch of its casters and the sequential emission of the
caster list. It SHALL NOT contain an engine call, a hash table insertion or a
memory allocation. The mesh storage SHALL report the meshes that changed in
place, and the renderer SHALL read the generation of a surface or the version
and the values of the material of a reused instance only when the storage that
owns them reported a change. It SHALL NOT read them once per slot per frame.

#### Scenario: One caster moves in a static scene

- **WHEN** one shadow caster moves and every other candidate is unchanged
- **THEN** the renderer SHALL resolve the state of that caster only and SHALL
  leave the state of every other candidate unchanged

#### Scenario: The engine sets an unchanged value again

- **WHEN** the engine calls a setter of an instance with the value the instance
  already holds
- **THEN** the renderer SHALL treat the instance as unchanged

#### Scenario: An instance is created or freed elsewhere in the scene

- **WHEN** an instance is created or freed while the shadow candidates are
  unchanged
- **THEN** the renderer SHALL NOT resolve a candidate again because of it

#### Scenario: A caster record is recycled

- **WHEN** the caster store recycles a record that the state of an instance
  refers to, because the instance was not a candidate for several frames
- **THEN** the renderer SHALL resolve that instance again in the frame in which
  it is a candidate again, before its caster is submitted

#### Scenario: An instance is freed

- **WHEN** an instance with shadow state is freed
- **THEN** no later frame SHALL read that state

#### Scenario: Nothing was reported

- **WHEN** no storage reported a mesh or a material of a reused instance as
  changed in the frame
- **THEN** the renderer SHALL resolve nothing and SHALL NOT read the generation
  of the surfaces or the values of the materials of the instance

#### Scenario: A material is replaced on the mesh

- **WHEN** the material of a surface is replaced on the mesh itself, with the
  surface materials of the instance unchanged
- **THEN** the renderer SHALL resolve the instance in that frame

#### Scenario: Mesh data is updated in place

- **WHEN** the vertex, attribute or index data of a surface of a reused
  instance is updated in place, which the engine reports to no dependency
- **THEN** the renderer SHALL resolve the instance again in that frame, and its
  caster SHALL refer to the converted data of the update once the conversion
  completed

#### Scenario: The pool could not convert a surface

- **WHEN** the geometry pool reports a surface of an instance as converting, as
  waiting for a job slot, or as failing because it has no free range or page
  budget
- **THEN** the renderer SHALL resolve the instance again when the pool
  completes a conversion or publishes a release and in the next frame in which
  the pool is idle, and SHALL NOT resolve it again for a surface that the pool
  cannot convert because of its data

#### Scenario: A reused instance has GPU-drawn and CPU-drawn surfaces

- **WHEN** a reused instance has one surface the GPU path draws and one surface
  the CPU path draws
- **THEN** the CPU draw list of every view SHALL contain the second surface
  only

#### Scenario: A conversion completes without candidates

- **WHEN** a conversion of the geometry pool completes in a frame in which the
  scene candidate list is empty
- **THEN** the renderer SHALL complete the shadow frame without reading the
  candidate list

#### Scenario: A pooled range is released while the instance is hidden

- **WHEN** the geometry pool releases the pooled range of a mesh of an instance
  while the instance is not a candidate
- **THEN** the renderer SHALL resolve the instance in the frame in which it is
  a candidate again

#### Scenario: Another mesh is released

- **WHEN** the geometry pool releases a range of a mesh that a reused instance
  does not use
- **THEN** the renderer SHALL leave that instance unresolved

### Requirement: A material changed in place reaches the shadow pass

The renderer SHALL detect a material changed in place through the version the
material storage keeps, SHALL compute the shadow info of a material again when
its version rose, and SHALL resolve an instance again in the frame in which the
shadow info of a material of one of its surfaces differs from the values its
state was resolved with. A change of the material RID SHALL NOT be required
for that, and the cost of the check SHALL grow with the number of materials and
not with the number of surfaces.

#### Scenario: The cull mode changes in place

- **WHEN** the cull mode of the material of a static caster is changed in place
- **THEN** the shadow draws of the next frame SHALL use the new cull mode

#### Scenario: A parameter of a transparent material changes in place

- **WHEN** the alpha scissor threshold, the albedo alpha or the albedo texture
  of a material changes in place
- **THEN** the shadow draws of the next frame SHALL use the new value, on the
  GPU path and on the CPU path

### Requirement: The global instance revision does not invalidate shadow state

The renderer SHALL NOT use the global revision of the geometry instances to
decide whether shadow state is reused, and SHALL NOT compare a signature over
the whole candidate set for that decision.

#### Scenario: Any instance in the scene is marked dirty

- **WHEN** an instance is marked dirty and its shadow state is unchanged
- **THEN** the shadow state of the other candidates SHALL be reused

### Requirement: GPU shadow metadata is reused while its inputs are unchanged

The renderer SHALL decide whether the GPU shadow metadata and the cull result
are reused from the view description, a signature of the caster list and a write
revision of the caster store. The store SHALL raise its write revision when the
content of a record changes and when a record is recycled, and SHALL NOT raise
it when a record is rewritten with equal content.

#### Scenario: A CPU fallback surface is resolved again with equal result

- **WHEN** an instance with a GPU-drawn surface and a CPU-drawn surface is
  resolved again and none of its values changed
- **THEN** the cull result of the previous frame SHALL be reused

#### Scenario: A caster moves

- **WHEN** the record of a caster changes
- **THEN** the cull SHALL be dispatched again in that frame

#### Scenario: The engine delivers the same candidates in another order

- **WHEN** the candidate list of a frame contains the same instances as the
  previous frame in a different order
- **THEN** the caster list SHALL equal the one of the previous frame and the
  renderer SHALL NOT rebuild the metadata or dispatch the cull again

### Requirement: The scene shadow candidate list is built in one pass

While the scene candidate handoff is active, the engine SHALL build the scene
shadow candidate list inside the query that enumerates the instances of the
scenario, with the conditions of the previous filter, and SHALL NOT copy the
result into a second array or through a deduplication set. The candidate list
SHALL contain the same instances as before.

#### Scenario: Hidden and excluded instances

- **WHEN** the scene contains instances that are hidden, do not cast shadows or
  are outside the visible layers
- **THEN** the candidate list SHALL not contain them

#### Scenario: The handoff is not active

- **WHEN** the scene candidate handoff is not active
- **THEN** the engine SHALL fill the per-pass instance arrays as before

### Requirement: The incremental shadow path is observable and checkable

The renderer SHALL count the candidates it checked, the instances it resolved
again and the reason of each resolution, and report whether the cull result was
reused. It SHALL provide a switch that resolves every entry again on every
frame through the same code path, and a self-test that also runs a full
  resolution on every frame and reports every difference from the incremental
  result.

#### Scenario: Diagnostics are enabled

- **WHEN** renderer diagnostics are enabled
- **THEN** the statistics SHALL report the checked and resolved counts and the
  resolution reasons of the frame

#### Scenario: A change source is missing

- **WHEN** the self-test is enabled and a change is not detected by the
  incremental path
- **THEN** the renderer SHALL report the instance and the differing values

#### Scenario: The switch is off

- **WHEN** the incremental path is switched off
- **THEN** every candidate SHALL be resolved again on every frame and the
  shadow images SHALL equal those of the incremental path
