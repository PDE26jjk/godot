## MODIFIED Requirements

### Requirement: Stage timing capture

The benchmark SHALL capture CPU and GPU timings for every `CR:` stage emitted
by the custom renderer during the measurement window. A marker that splits a
stage into segments SHALL be emitted at the start of the segment it names,
because a row is measured from its marker to the next marker. The segments of
a stage SHALL cover the stage without a gap, so that their times add up to the
time of the stage.

#### Scenario: Complete stage set

- **WHEN** a measured frame completes
- **THEN** the result SHALL include timings for scene setup, strategy
  initialization, item collection, sorting, camera upload, base-color
  recording, post-processing/tonemap and completion

#### Scenario: Summary statistics

- **WHEN** the measurement window ends
- **THEN** the result SHALL report the mean, median and 95th percentile for
  each stage and for total measured frame time

#### Scenario: Segment markers bracket their segment

- **WHEN** only the code of one segment of a stage is made slower
- **THEN** only the row of that segment SHALL grow, by about the added time,
  and the sum of the segment rows SHALL stay equal to the time of the stage
