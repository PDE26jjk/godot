## MODIFIED Requirements

### Requirement: Static caching cannot serve stale results

Static view lists MAY be cached only while the state of every caster they
contain, the caster masks, and view description are unchanged. The state of a
caster SHALL be judged per instance: a change of one caster SHALL NOT invalidate
the cached state of another caster. Dynamic casters SHALL be re-evaluated for
every relevant view and combined with the static list.

#### Scenario: Static scene and light

- **WHEN** all static inputs remain unchanged
- **THEN** the renderer MAY reuse a static caster list

#### Scenario: Static caster changes

- **WHEN** a static caster, mask, mesh, material pipeline, or shadow view
  changes
- **THEN** affected cached static results SHALL be rebuilt before use

#### Scenario: Dynamic caster enters a view

- **WHEN** a dynamic caster moves into a view that previously rejected it
- **THEN** current-frame dynamic culling SHALL add it without depending on the
  cached static list

#### Scenario: One caster changes among unchanged casters

- **WHEN** the state of one caster changes and the other casters are unchanged
- **THEN** the renderer SHALL rebuild only the state of that caster and SHALL
  keep the cached state of the others
