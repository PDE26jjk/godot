## ADDED Requirements

### Requirement: The positional shadow update does not copy scene candidates per pass

While the scene candidate handoff is active, the scene culler SHALL pass the
scene candidate list to the shadow renderer once per frame and SHALL NOT copy
it into the per-pass instance arrays of a positional light. The shadow renderer
SHALL take its casters from the scene candidate list.

#### Scenario: Many lights redraw in one frame

- **WHEN** several positional lights redraw their shadows in one frame
- **THEN** the CPU time of the positional shadow update SHALL NOT grow with the
  number of shadow passes multiplied by the number of scene candidates

#### Scenario: The scene candidate handoff is not active

- **WHEN** the active renderer does not require scene candidates
- **THEN** the scene culler SHALL fill the per-pass instance arrays of every
  shadow pass as before

### Requirement: Profiler rows of the positional shadow update are bounded

While the scene candidate handoff is active, the scene culler SHALL report the
positional shadow update of a frame with one profiler interval and SHALL NOT
emit an interval per light or per shadow pass.

#### Scenario: A thousand lights

- **WHEN** a frame updates the shadows of many positional lights while the
  scene candidate handoff is active
- **THEN** the profiler SHALL show one `Render Light3D` row for the frame and
  the number of its rows SHALL NOT grow with the number of lights

#### Scenario: The scene candidate handoff is not active

- **WHEN** the active renderer does not require scene candidates
- **THEN** the scene culler SHALL emit its profiler intervals as before
