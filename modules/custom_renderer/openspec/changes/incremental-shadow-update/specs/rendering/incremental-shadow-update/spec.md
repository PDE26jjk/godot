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
sources changed: the transform or another dependency of the instance, the
skeleton, the mesh instance, the material override, the material overlay or a
surface material, the layer mask, the double-sided shadow flag, the mesh, the
shadow info of a material the instance uses, a caster record of the instance
that the store recycled, a pooled range of one of its surfaces that the
geometry pool released, or a conversion that completed in the geometry pool.
The stamps SHALL be the values the resolution read, or an order-sensitive
fingerprint of them, so that a setter the engine calls again with the value
the instance already holds is not a change.
For an instance without such a change the work of a frame SHALL be limited to
comparisons, the touch of its casters and the sequential emission of the
caster list. It SHALL NOT contain an engine call, a hash table insertion or a
memory allocation.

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

### Requirement: The global instance revision does not invalidate shadow state

The renderer SHALL NOT use the global revision of the geometry instances to
decide whether shadow state is reused, and SHALL NOT compare a signature over
the whole candidate set for that decision.

#### Scenario: Any instance in the scene is marked dirty

- **WHEN** an instance is marked dirty and its shadow state is unchanged
- **THEN** the shadow state of the other candidates SHALL be reused

### Requirement: GPU shadow metadata is reused while its inputs are unchanged

The renderer SHALL decide whether the GPU shadow metadata and the cull result
are reused from the view description, a revision of the caster list and a write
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
