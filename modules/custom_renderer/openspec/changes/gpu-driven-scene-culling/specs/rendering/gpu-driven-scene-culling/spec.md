# gpu-driven-scene-culling Specification

## Purpose

Define how the custom renderer moves command generation for the main camera
from the CPU to the GPU, so that the per-frame CPU cost of the opaque pass
stops growing with the number of static opaque surfaces while the renderer
draws the same surfaces as the CPU path.

## ADDED Requirements

### Requirement: Static opaque surfaces are registered in a persistent GPU scene table

The custom renderer SHALL keep a scene record buffer that describes the static
opaque surfaces the GPU can draw. A record SHALL contain the geometry range,
the geometry page, the cull class, the material index and the object transform
of its surface. The renderer SHALL write a record when its
surface is registered and when the state the record mirrors changes. It SHALL
NOT rewrite a record, or resolve the geometry allocation, material or pipeline
of its surface, on frames in which that state is unchanged.

#### Scenario: A static surface is drawn on consecutive frames

- **WHEN** a registered static opaque surface is visible in two consecutive
  frames and its instance, mesh and material did not change
- **THEN** the renderer SHALL leave the record unchanged in the second frame
  and SHALL NOT resolve the geometry allocation, material or pipeline of that
  surface again

#### Scenario: A record changes while an earlier frame is in flight

- **WHEN** a record changes while a frame that reads the scene record buffer
  has not finished on the GPU
- **THEN** the renderer SHALL keep one buffer copy per frame slot and upload
  the changed record to each copy before that copy is read again, whether or
  not the record is drawn in between

#### Scenario: Several surfaces share one material

- **WHEN** registered surfaces share one material
- **THEN** the renderer SHALL refresh the material record of that material
  once per frame and SHALL use one material index for all of these surfaces

#### Scenario: A registered instance is not visible for several frames

- **WHEN** an instance with registered surfaces is absent from the visible
  instance array for longer than the frame slot count
- **THEN** the renderer SHALL keep the material index of its records valid, so
  that its surfaces show their own material when the instance becomes visible
  again

### Requirement: Per-frame CPU work does not scale with the surface count

The renderer SHALL process registered instances in one sequential pass over
the visible instance array of the frame. For an instance whose registration is
valid, the pass SHALL append one visible-instance entry and SHALL process only
the surfaces that the registration does not cover. The renderer SHALL NOT
create a draw item, sort, resolve a pipeline or build a batch group for a
surface that the GPU path draws in the same frame.

#### Scenario: Many static surfaces are visible

- **WHEN** N surfaces of registered instances are visible and the GPU path is
  active
- **THEN** the renderer SHALL create no draw item for these N surfaces and the
  work of the pass on their instances SHALL NOT depend on N

#### Scenario: A registered instance moves

- **WHEN** the transform of a registered instance changes
- **THEN** the renderer SHALL update the transform of its records before it
  submits the frame that shows the new transform

### Requirement: The GPU generates the draw commands of the visible instances

The renderer SHALL dispatch a compute pass that reads the visible-instance
entries, expands each entry into the records of that instance and appends one
indexed indirect command per record to the group given by the geometry page
and cull class of the record. A command SHALL use its record index as the
first instance so that the vertex shader reads the matching record. The pass
SHALL write the draw count of each group on the device and SHALL NOT drop a
record of a visible-instance entry. The renderer SHALL NOT depend on the order
of the commands inside a group.

#### Scenario: Several records share a group

- **WHEN** K expanded records belong to the same geometry page and cull class
- **THEN** the compute pass SHALL write exactly K commands into the command
  range of that group and SHALL set the draw count of the group to K

#### Scenario: The camera is orthographic

- **WHEN** a frame is rendered with an orthographic camera
- **THEN** the pass SHALL provide every record that the CPU path would draw
  for the same visible instances

### Requirement: Command capacity cannot be exceeded

The renderer SHALL size the command range of every group before the compute
pass is dispatched from the number of records registered in that group. The
sum of the command ranges SHALL NOT exceed the command buffer, and the pass
SHALL NOT write a command outside the range of its group.

#### Scenario: Records move between groups

- **WHEN** a registration adds records to a group after the previous frame
- **THEN** the renderer SHALL resize the command range of that group in the
  frame that draws the new records, before the pass is dispatched

#### Scenario: The number of geometry pages grows

- **WHEN** the geometry pool creates additional pages
- **THEN** the command buffer of a frame slot SHALL keep its size and every
  new group SHALL get a command range and a draw count

### Requirement: The deferred opaque pass is submitted with device-side draw counts

The renderer SHALL submit the G-buffer pass with one indexed indirect-count
draw per group that has a command range, bound to the geometry page and the
pipeline of the group, and SHALL NOT read a draw count back to the CPU in
order to draw. Draws that stay on the CPU SHALL be recorded in the same render
pass after the indirect-count draws.

#### Scenario: A group has no visible record

- **WHEN** no visible-instance entry refers to a record of a group
- **THEN** the indirect-count draw of that group SHALL draw nothing and the
  frame SHALL complete without an error

#### Scenario: A frame mixes both paths

- **WHEN** a frame contains registered static surfaces and transparent
  surfaces
- **THEN** the renderer SHALL draw the static surfaces through the
  indirect-count draws and the transparent surfaces through the existing
  forward pass, lit by the same light clusters

### Requirement: Draws that the GPU path cannot express stay on the CPU

The renderer SHALL draw a surface through the CPU path when the surface is
transparent, skinned, uses blend shapes, needs `FORWARD_PBR` or `DIRECT`
mode, is an editor overlay, or when the deferred path is not active in the
frame. The renderer SHALL decide this per surface. A registration SHALL cover
only the surfaces that the GPU path draws, and the other surfaces of the same
instance SHALL be drawn through the CPU path.

#### Scenario: A registered instance becomes transparent

- **WHEN** the material of a registered instance changes to a transparent
  material
- **THEN** the renderer SHALL withdraw the surface from its registration
  before the frame is drawn and SHALL draw the surface through the CPU forward
  path in the same frame

#### Scenario: A mesh has opaque and transparent surfaces

- **WHEN** an instance has one mesh with an opaque surface and a transparent
  surface
- **THEN** the renderer SHALL register the opaque surface and SHALL draw the
  transparent surface through the CPU path

### Requirement: The GPU path falls back when it cannot run

The renderer SHALL draw all surfaces through the CPU path when the device
cannot draw with indirect counts, when the scene working set exceeds its
budget, when the geometry pool expires unused ranges, or when the buffers of
the GPU path cannot be created. A failure inside the GPU path SHALL NOT leave
a registration or buffer behind that breaks a later frame.

#### Scenario: The device cannot draw with indirect counts

- **WHEN** the rendering device does not support indirect-count drawing
- **THEN** the renderer SHALL create no scene record buffer and SHALL draw
  every surface through the CPU path

#### Scenario: The geometry pool expires unused ranges

- **WHEN** the geometry pool is configured with a finite retention
- **THEN** the renderer SHALL select the CPU path for every surface in that
  frame

#### Scenario: The scene exceeds the record capacity

- **WHEN** a surface cannot be registered because the record capacity is
  exhausted
- **THEN** the renderer SHALL keep the registered surfaces on the GPU path,
  draw the unregistered surface through the CPU path and count it as an
  overflow in the statistics

### Requirement: Records follow the state of their instances

The renderer SHALL update or release a record when the transform, the material
override, a surface material, the mesh, the skeleton or the lifetime of its
instance changes. A record whose instance is absent from the visible instance
array SHALL NOT be drawn.

#### Scenario: An instance is hidden

- **WHEN** an instance with registered surfaces is hidden in the scene
- **THEN** the renderer SHALL stop drawing these surfaces in that frame and
  SHALL keep the registration while the instance stays hidden

#### Scenario: An instance is freed

- **WHEN** an instance with registered surfaces is freed
- **THEN** the renderer SHALL release its records so that no command refers to
  them and the record indices can be reused

#### Scenario: The pooled geometry of a registered surface is released

- **WHEN** the geometry pool releases the pooled range of a registered
  surface, because the structure of its mesh changed or because the pool found
  a changed generation of the surface
- **THEN** the renderer SHALL re-register or withdraw the surface before it
  draws that surface again

### Requirement: The GPU path draws the same surfaces as the CPU path

For a fixed camera and an unchanged scene the renderer SHALL draw the same
surfaces through the GPU path as through the CPU path. The final images of
both paths SHALL match within the tolerance of the image comparison, except
pixels of coplanar opaque surfaces, which depend on the draw order.

#### Scenario: The self-test compares both paths

- **WHEN** the scene self-test is enabled
- **THEN** the renderer SHALL build the surface set of the CPU path for the
  registered instances, compare it with the records the GPU pass drew and
  report every difference

#### Scenario: Image comparison against the CPU path

- **WHEN** the GPU path is switched off while the camera and the scene stay
  fixed and no coplanar opaque surfaces are in view
- **THEN** the final image SHALL match the image of the GPU path within the
  tolerance of the image comparison

### Requirement: The GPU path is observable

The renderer SHALL capture a GPU timestamp for the scene command pass, count
the registered instances, registered records, drawn records,
re-registrations, overflows and frames on the CPU path, and provide a switch
that disables the GPU path. It SHALL read the drawn counts from the GPU only
while statistics are captured. The visible surface count SHALL include the
surfaces that the GPU path draws.

#### Scenario: Diagnostics are enabled

- **WHEN** renderer diagnostics are enabled and the GPU path is active
- **THEN** the visual profiler SHALL show the GPU time of the scene command
  pass and the statistics SHALL report the registered and drawn record counts

#### Scenario: No statistics are captured

- **WHEN** a frame is rendered outside of a statistics capture
- **THEN** the renderer SHALL read no buffer of the scene command pass back to
  the CPU
