## Purpose

Ensure animated surfaces use one validated deformation state for visible
shading, material input, lighting, and shadow rendering.

## ADDED Requirements

### Requirement: Dynamic geometry uses active deformed attributes

Skinned and blend-shape surfaces SHALL consume the current active mesh-instance
positions, normals, tangents, and handedness for the selected animation frame.
Source-format metadata alone MUST NOT determine dynamic-path eligibility.

#### Scenario: Idle skeletal animation

- **WHEN** a skinned mesh applies a small idle pose change
- **THEN** its position, normal, tangent, and lighting response SHALL change
  continuously without black-white flips or bind-pose facets

#### Scenario: Blend-shape animation

- **WHEN** blend-shape weights change
- **THEN** the visible surface SHALL use the updated positions and normals

#### Scenario: Missing active tangent

- **WHEN** normal mapping requires a tangent that is absent from the active
  deformed vertex version
- **THEN** the surface SHALL use the documented fallback without sampling an
  invalid tangent basis

### Requirement: Visible and shadow draws share deformation

Dynamic visible surfaces and shadow casters SHALL reference the same monotonic
deformation revision and animation frame. The current buffer slot MUST NOT be
used as the revision by itself.

#### Scenario: Moving skinned caster

- **WHEN** a skinned caster moves through an animation
- **THEN** its cast shadow SHALL follow the same deformation as its visible
  surface

#### Scenario: Different vertex arrays

- **WHEN** visible and shadow draws request different attributes and therefore
  use different vertex-array RIDs
- **THEN** they shall still compare equal when they reference the same
  deformation revision

#### Scenario: Stale shadow revision

- **WHEN** the visible surface advances to a new deformation revision
- **THEN** a shadow draw using the previous revision SHALL be rejected or
  routed to the correctness fallback

### Requirement: Dynamic fallback is visible and deterministic

An unsupported dynamic vertex or material combination SHALL remain visible on a
documented fallback path and SHALL report one bounded reason.

#### Scenario: Invalid normal-map basis

- **WHEN** an animated material requests normal mapping but the active tangent
  basis is invalid
- **THEN** the surface SHALL remain visible without per-frame black-white
  instability

#### Scenario: Stable fallback selection

- **WHEN** an animated surface remains on a fallback across multiple frames
- **THEN** it shall not alternate paths solely because of double-buffer slot
  changes
