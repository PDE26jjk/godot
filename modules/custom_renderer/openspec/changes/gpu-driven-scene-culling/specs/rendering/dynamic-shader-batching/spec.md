## MODIFIED Requirements

### Requirement: Indirect command ranges are validated

The batch builder SHALL validate every complete command range before submitting
an indirect draw and shall not rely on the first-command check performed by the
rendering device. Command ranges that a compute pass generates on the GPU SHALL
be covered by a command capacity that is guaranteed before the pass is
dispatched, and the device-side draw count SHALL NOT be able to exceed that
capacity.

#### Scenario: Command count exceeds buffer capacity

- **WHEN** the requested command count and stride exceed the remaining command
  buffer
- **THEN** the batch builder SHALL reject the submission and report the range
  error

#### Scenario: Commands are generated on the GPU

- **WHEN** an indirect draw uses commands written by a compute pass
- **THEN** the maximum draw count passed to the device SHALL be bounded by the
  command capacity of the group and the compute pass SHALL NOT write more
  commands than that capacity
