# Frame Architecture Execution Plan

Working document for implementing
`openspec/changes/custom-renderer-frame-architecture`.

The change artifacts (`proposal.md`, `design.md`, `specs/`, `tasks.md`) are
owned by the review agent. This file does not restate them. It records the
decisions taken during the execution review, the build procedure that the
implementation has to follow on this machine, the complete file manifest that is
created in one pass, and the frame graph algorithm that is agreed before any of
it is written.

For the current implementation, validation results and unresolved review points,
see [the integration report](benchmarks/frame_architecture_validation.md).
Section 7 is a historical log. Earlier entries describe intermediate states.
The later [device capability report](benchmarks/frame_engine_capabilities.md)
covers the expanded engine scope, optional paths and revised acceptance criteria.

## 1. Decisions

| Id | Decision |
| --- | --- |
| D1 | Every source file of the whole change is created before the first build graph regeneration. Files whose task has not started contain only the licence header and an `#ifndef` guard, or nothing for `.cpp`. No task creates a file later. |
| D2 | The shader library keeps the semantics of today's shaders. Helpers are deduplicated where they are already equivalent, and the two that are not equivalent (`sample_shadow_pcf`, `sample_shadow_pcss`) keep their current behaviour per shader. Efficiency is preserved: no extra texture samples, no extra branches in the hot path. |
| D3 | A uniform set cache is keyed by `(RID, generation)`. The transient pool increments the generation of a pooled resource each time it hands it out again. A cache entry of an older generation is never reused. |
| D4 | The order of the two earlier changes (`clustered-deferred-lighting`, `pipeline-warmup`) is not a dependency of this work. They have fallen behind and are handled after this change. Their open tasks are expected to be rewritten against the new structure. |
| D5 | The original deferral of engine work was superseded by the requested device integration. See the capability report for backend coverage and remaining limits. |
| D6 | The light cluster build moves to the `PRE_OPAQUE` anchor as task 6.3 states. The recorded command order therefore changes: the cluster dispatch moves from `prepare()` to after the shadow views. The image must not change. The acceptance wording that requires the old command order is superseded by this decision. |
| D7 | Stale `CustomBaseColor` references are found by searching `BaseColor` and the string `custom_base_color`, not by trusting line numbers. |
| D8 | The frame graph algorithm is agreed in section 5 before the kernel is written. |
| D9 | Every capture, benchmark and self-test runs with MSAA disabled (`msaa 0`). The deferred path requires one sample, so the committed baseline at `msaa 4` is not reproducible and is re-captured. |
| D10 | This change does not merge the draw lists of adjacent raster passes. A merge needs the attachment set, which a pass record does not carry today; it becomes possible in 8.1, which adds it. Every pass records its own list. |
| D11 | A frame without a schedule presents nothing. The early exits and a failed compilation of the graph follow one rule: no context, no graph, no pass, no present. |
| D12 | `keep()` is explicit only, never a default. The dump marks a pass that was kept by it. |

## 2. Build Procedure

Three properties of this machine make the build order part of the work rather
than an afterthought: a new `.cpp` requires a build graph regeneration, that
regeneration has a known hang, and Rider's file list is generated separately
from the Ninja graph.

### 2.1 The single regeneration

Because of D1 the change needs **one** graph regeneration for the whole
implementation, not one per task.

1. Create every file of section 3. Fill the licence header and the include
   guard. Leave the body empty.
2. Update `SCsub` in the same edit: add the `GLSL_HEADER` entries of section 4,
   add `frame/features/*.cpp`, and extend the `Depends` line so that the shared
   GLSL includes rebuild the shaders that use them.
3. Stop the daemon, then regenerate the graph with the fixed argument list:

```powershell
R:\Tools\godot-ninja-rider-build.bat shutdown-ninja-scons-daemon

R:\Tools\scons481\Scripts\scons.exe `
  --directory=R:\git\godot `
  progress=no `
  platform=windows `
  target=editor `
  arch=x86_64 `
  dev_build=yes `
  d3d12=yes `
  accesskit=no `
  angle=no `
  mesa_libs=R:\git\godot\bin\build_deps\mesa `
  agility_sdk_path=R:\git\godot\bin\build_deps\agility_sdk `
  ninja=yes `
  ninja_auto_run=no `
  ninja_file=build.ninja
```

4. Regenerate the Visual Studio project so that Rider can open the new files:

```powershell
R:\Tools\scons481\Scripts\scons.exe `
  --directory=R:\git\godot `
  progress=no `
  platform=windows `
  target=editor `
  arch=x86_64 `
  dev_build=yes `
  d3d12=yes `
  accesskit=no `
  angle=no `
  mesa_libs=R:\git\godot\bin\build_deps\mesa `
  agility_sdk_path=R:\git\godot\bin\build_deps\agility_sdk `
  vsproj=yes `
  vsproj_gen_only=yes `
  vsproj_name=godot
```

5. Check that `godot.vcxproj`, `godot.vcxproj.filters` and
   `godot.windows.editor.x86_64.generated.props` list the new sources.
6. Restore the three commands that the regeneration overwrites:

```text
Build:   R:\Tools\godot-ninja-rider-build.bat -j 16
Rebuild: fixed argument list above, then the Ninja wrapper
Clean:   R:\git\godot\run_ninja_env.bat -t clean
```

7. Converge once through the wrapper: `R:\Tools\godot-ninja-rider-build.bat -j 16`.
8. Reload the solution in Rider.

### 2.2 Daily build

```powershell
R:\Tools\godot-ninja-rider-build.bat -j 16
```

Rider's `Before launch -> Build` runs exactly this. With no change it finishes
in one to two seconds and compiles nothing. `scons` is never run for an
incremental build.

Editing a `.glsl` takes **two** runs of the wrapper. The first run regenerates
the `*.glsl.gen.h`, which the SCons daemon does as a deferred step after ninja has
already decided that the objects are up to date; the second run compiles them.
The sign that the first run did its job is a second run that lists `Compiling`
for the files that include the header, and a third run that is idle again.

Set `VSLANG=1033` for the build process when the MSVC output is localized,
otherwise `Note: including file` lines can be missing from `.ninja_deps` and the
target reports `#deps 0`.

### 2.3 Graph regeneration hang

The regeneration can stop after printing `Generating: build.ninja` and never
finish. Three signals together mean it hung: no completion line for more than
thirty seconds, the two `scons.exe` python processes stop consuming CPU, and
`R:\git\godot\build.ninja` stops changing its length and timestamp.

Terminate only the processes that match the full command line:

```powershell
Get-CimInstance Win32_Process |
  Where-Object {
    $_.Name -like 'python*.exe' -and
    $_.CommandLine -match 'scons.exe' -and
    $_.CommandLine -match '--directory=R:\\git\\godot'
  } | Select-Object ProcessId, ParentProcessId, CommandLine
```

Never terminate by image name. Never retry in a loop.

A build that stops at `Starting scons daemon...` with no CPU activity is a stale
`.ninja\scons_daemon_dirty`. Confirm that no `ninja_scons_daemon.py` or
`ninja_daemon_build.py` process exists, remove that one file, run the wrapper
again.

### 2.4 The daemon shutdown can hang on its own

`shutdown-ninja-scons-daemon` hangs when the pid in `.ninja\scons_daemon_dirty`
no longer exists. Two `ninja_daemon_build.py ... --exit` processes stay alive
with no CPU use, and `ninja.exe -f build.ninja shutdown-ninja-scons-daemon`
never returns, because the helper retries `getresponse()` on a socket timeout in
an endless loop instead of failing.

This is not the graph regeneration hang of 2.3: `build.ninja` keeps its old
timestamp and the SCons step never starts. Signals:

- `ninja.exe -f R:\git\godot\build.ninja shutdown-ninja-scons-daemon` alive for
  minutes with CPU flat;
- two `R:\Tools\scons481\Scripts\python.exe ... ninja_daemon_build.py <port>
  R:\git\godot\.ninja --exit` children, CPU flat;
- the number in `.ninja\scons_daemon_dirty` belongs to no process.

Recovery: stop the wrapper run, stop only those two helper pids, then delete
`.ninja\scons_daemon_dirty` and `.ninja\scons_daemon_portfile`. Leave the
`.stale_<date>` copies, `.ninja_lock`, `.ninja_log` and `.ninja_deps` alone; the
lock belongs to the OS handle, not to the file. A regeneration that follows does
not need the daemon at all, so it can run directly.

### 2.5 Header changes

Task 3.1 and the frame graph move large member sets between objects. After a
public header changes, verify that the target recorded its dependencies:

```powershell
& R:\git\godot\run_ninja_env.bat -t deps `
  'bin\obj\modules\custom_renderer\frame\clustered_shading_adapter.windows.editor.dev.x86_64.obj'
```

For a translation unit with includes, `#deps 0` means the binary is unsafe to run or debug.
The intentionally empty `frame/gpu_work_list.cpp` has no includes. Its work-list
implementation lives in the graph kernel. Check every module object using a
continuation-aware target list. A single-line match misses long paths.

```powershell
Set-Location R:\git\godot
$graph = (Get-Content -Raw -LiteralPath .\build.ninja) -replace '\$\r?\n\s*', ' '
$targets = [regex]::Matches($graph, '(?m)^build\s+(bin\\obj\\modules\\custom_renderer\\[^ :]+\.obj):') |
    ForEach-Object { $_.Groups[1].Value }
& .\run_ninja_env.bat -t deps @targets |
    Select-String 'custom_renderer.*#deps|not found'
```

If an object with includes has lost its dependencies, follow this recovery procedure. Stop the
daemon, delete only the module objects listed in `build.ninja` under
`bin\obj\modules\custom_renderer\`, and rebuild through the wrapper. Never use
`run_ninja_env.bat -t clean <target>`: the transitive clean removes the shared
`.glsl.gen.h` files and the next parallel build starts before the daemon has
regenerated them.

### 2.6 Never delete

`.ninja\`, `bin\obj`, `.sconsign.dblite`. Only the single
`.ninja\scons_daemon_dirty` marker is removable, and only when no daemon runs.

## 3. Source File Manifest

All files are created in one pass (D1). "Filled at" names the task that gives the
file its content; every other file stays an empty placeholder until then.

### 3.1 Frame graph

| File | Filled at |
| --- | --- |
| `frame/frame_graph_types.h` | 2.1 |
| `register_types.cpp` (self-test entry) | 2.1, replaced by 2.7 |
| `frame/frame_graph.h` | 2.1 |
| `frame/frame_graph.cpp` | 2.1, 2.2 |
| `frame/frame_graph_compile.cpp` | 2.3 |
| `frame/frame_graph_validation.cpp` | 2.3, 2.5, 2.11 |
| `frame/frame_graph_dump.cpp` | 2.6 |
| `frame/frame_graph_self_test.cpp` | 2.1, 2.7, 2.8, 2.9, 2.10, 2.11 |
| `frame/gpu_work_list.h` / `.cpp` | 2.8 |
| `frame/history_resource.h` / `.cpp` | 2.4 |
| `frame/async_readback.h` / `.cpp` | 2.4 |

### 3.2 Context, features, shading

| File | Filled at |
| --- | --- |
| `frame/scene_context.h` / `.cpp` | 4.1, 4.3, 4.4, 4.5 |
| `frame/render_feature.h` / `.cpp` | 5.1 |
| `frame/shading_bindings.h` / `.cpp` | 5.2, 5.3 |
| `frame/surface_outputs.h` / `.cpp` | 5.4, 5.5, 5.6 |
| `frame/simulation.h` / `.cpp` | 3.2 |
| `frame/scene_host.h` | 6.5 |
| `frame/clustered_shading_adapter.cpp` | 6.1 |

### 3.3 Migrated features

All under `frame/features/`.

| File | Filled at |
| --- | --- |
| `surface_routing_feature.h` / `.cpp` | 6.2 |
| `light_cluster_feature.h` / `.cpp` | 6.3 |
| `gpu_scene_command_feature.h` / `.cpp` | 6.3 |
| `opaque_gbuffer_feature.h` / `.cpp` | 6.3 |
| `deferred_lighting_feature.h` / `.cpp` | 6.3 |
| `forward_surface_feature.h` / `.cpp` | 6.4 |
| `fallback_surface_feature.h` / `.cpp` | 6.4 |
| `material_compatibility_feature.h` / `.cpp` | 6.4 |
| `shadow_map_feature.h` / `.cpp` | 6.5 |
| `present_feature.h` / `.cpp` | 6.5 |
| `temporal_stand_in_feature.h` / `.cpp` | 7.3, test only, behind an environment switch |

### 3.4 Existing files that change

| File | Change | Task |
| --- | --- | --- |
| `SCsub` | `GLSL_HEADER` entries, `frame/features/*.cpp`, include dependency | 1.4 |
| `frame/clustered_shading_strategy.h` / `.cpp` | shrink to the adapter, members leave | 3.1, 6.1 |
| `core/custom_scene_renderer.cpp` | two host methods, hand the host over | 6.5 |
| `core/custom_shading_strategy.h` | `set_scene_host` | 6.5 |
| `core/custom_pipeline_cache.*` | `ShadingFeatureMask` in the key | 5.3 |
| `gpu/batching_geometry_pool.*` | `frame_begin`, `frame_end`, `release` | 3.1 |
| `gpu/batching_gpu_storage.*` | hooks | 3.1 |
| `gpu/gpu_scene_culling.h` | GLSL text leaves, ABI stays | 1.4 |
| `shadow/gpu_shadow_culling.h` | GLSL text leaves, ABI stays | 1.4 |
| `lights/clustered_light_builder_shaders.h` | deleted, text moves to `.glsl` | 1.4 |
| `shaders/forward_pbr_shaders.h` | deleted | 1.4 |
| `shaders/clustered_deferred_shaders.h` | deleted | 1.4 |
| `benchmarks/run_direct_path_benchmark.mjs` | accept `custom_clustered` | 1.1 |
| `benchmarks/benchmark_runner.test.mjs` | same | 1.1 |
| `benchmarks/run_batching_feasibility_spike.mjs` | same | 1.1 |
| `README.md` | class list and file layout | 1.2 |

## 4. Shader Files

Nine sources, three shared includes. Every source keeps the text it has today;
the includes only hold helpers that are already equivalent.

| Source | Origin | Kind | Generated symbol |
| --- | --- | --- | --- |
| `shaders/clustered_forward_pbr.glsl` | `shaders/forward_pbr_shaders.h` | vertex + fragment | `clustered_forward_pbr_shader_glsl` (unchanged) |
| `shaders/clustered_deferred_surface.glsl` | `shaders/clustered_deferred_shaders.h:34` | vertex + fragment | `clustered_deferred_surface_shader_glsl` |
| `shaders/clustered_deferred_lighting.glsl` | `shaders/clustered_deferred_shaders.h:370` | vertex + fragment | `clustered_deferred_lighting_shader_glsl` |
| `shaders/clustered_deferred_dfg.glsl` | `shaders/clustered_deferred_shaders.h:1213` | fragment | `clustered_deferred_dfg_shader_glsl` |
| `shaders/clustered_light_builder.glsl` | `lights/clustered_light_builder_shaders.h` | compute | `clustered_light_builder_shader_glsl` (unchanged) |
| `shaders/gpu_scene_command.glsl` | `gpu/gpu_scene_culling.h` | compute | `gpu_scene_command_shader_glsl` |
| `shaders/gpu_shadow_caster_cull.glsl` | `shadow/gpu_shadow_culling.h:39` | compute | `gpu_shadow_caster_cull_shader_glsl` |
| `shaders/gpu_shadow_indirect.glsl` | `shadow/gpu_shadow_culling.h:243` | vertex | `gpu_shadow_indirect_shader_glsl` |
| `shaders/gpu_shadow_indirect_dual_paraboloid.glsl` | `shadow/gpu_shadow_culling.h:320` | vertex | `gpu_shadow_indirect_dual_paraboloid_shader_glsl` |

The two sources whose generated name equals the name the code used before keep it,
so only seven call sites change. `clustered_forward_pbr.glsl` carries the prefix
for that reason alone; the text is the one of `forward_pbr_shaders.h`.

Shared includes, expanded at build time:

| Include | Content |
| --- | --- |
| `shaders/include/brdf.glsl` | `D_GGX`, `V_GGX`, `schlick_fresnel`, luminance helpers |
| `shaders/include/shadow_sampling.glsl` | `sample_shadow_pcf`, `sample_shadow_pcss`, `sample_shadow_filtered`, `sample_omni_shadow` |
| `shaders/include/light_shadow.glsl` | `sample_light_shadow` |

### 4.1 Constraints of `GLSL_HEADER`

`GLSL_HEADER` runs `build_raw_headers`, which writes one
`static const char <basename>_shader_glsl[]` per source and expands `#include`
at build time. Consequences that the extraction has to respect:

- The symbol name follows the file name. Every consumer that names
  `clustered_forward_pbr_shader_glsl`, `clustered_deferred_surface_shader`,
  `clustered_deferred_lighting_shader`, `clustered_deferred_dfg_shader`,
  `clustered_light_builder_shader_glsl`, `GPUScene::GPUSCENE_COMMAND_GLSL`,
  `GPUSHADOW_CASTER_CULL_GLSL`, `GPUSHADOW_INDIRECT_GLSL` and
  `GPUSHADOW_INDIRECT_DUAL_PARABOLOID_GLSL` is updated to the generated name, and
  the generated header is included in the translation unit that uses it.
- An `#include` is resolved relative to the including file only, and it must
  stand on its own line: the parser consumes the line it finds the directive on.
- An include has to sit after the `#[stage]` marker, `#version` and
  `#VERSION_DEFINES`, otherwise the stage split breaks.
- Includes are not registered as sources. `SCsub` has to add them to the
  `Depends` line, otherwise editing an include rebuilds nothing.

### 4.2 Behaviour that must not change

The extraction is not a pure move for two helpers:

- `sample_shadow_pcf`: the deferred version returns `1.0` when the UV leaves
  `[0, 1]`, the forward version has no such test.
- `sample_shadow_pcss`: the deferred version writes the four
  `debug_pcss_*`/`debug_shadow_*` globals and the forward version does not.

The shared include therefore selects the behaviour per shader with
`CUSTOM_RENDERER_SHADOW_UV_BOUNDS` and `CUSTOM_RENDERER_SHADOW_DEBUG_STATE`,
which only the deferred source defines; the forward path keeps the cost it has
today. `D_GGX`, `V_GGX`, `schlick_fresnel`, `sample_shadow_filtered` and
`sample_light_shadow` are equivalent and became shared without a define, and
`sample_omni_shadow` differs only by a hoisted local, so one text serves both.
Section 7.3 holds the comparison that established this.

The generated headers also remove the reason the long literals are split into
adjacent `R"glsl(...)"` pieces (`MSVC` has a 64 KiB literal limit), so a source
becomes one literal again.

## 5. Frame Graph Algorithm

Not implemented yet. This is the draft that is agreed before the kernel is
written.

### 5.1 Handles and records

```text
ResourceHandle { uint32 index; uint32 kind; }   // kind: TEXTURE, BUFFER, AS, LIST
PassHandle     { uint32 index; }

ResourceRecord {
  kind, desc (type/format/mips/size/view count or buffer size/usage),
  lifetime (EXTERNAL, TRANSIENT, HISTORY),
  writer passes[], readers passes[],
  first use, last use,
  resolved RID, generation,
  export flag, default resource (optional inputs)
}

PassRecord {
  name, kind (RASTER, COMPUTE, COPY, RAYTRACE, UNSAFE),
  anchor, insertion index,
  declared reads[] (with usage and optional flag), writes[],
  depends_on[], record callback
}
```

### 5.2 Order

Order is authored, never derived from resources.

1. A pass carries `(anchor, insertion_index)`. The two are compared as a pair;
   no packed scalar is used, because a packed key implies an upper bound on the
   passes of one anchor.
2. The anchor groups stay in anchor order: the anchor chain already makes every
   pass of a later anchor depend on every pass of an earlier one.
3. Inside one anchor, the passes are sorted topologically over the `depends_on`
   edges of that group. Among the passes that no edge of the group orders, the
   smallest `insertion_index` goes first. An edge may therefore reorder inside
   an anchor, which is what decision 5 of the design means by a feature naming
   a dependency.
4. An edge from a pass to a pass of a **later** anchor is a contradiction, not a
   reordering: the anchor chain already puts the later pass after the earlier
   one, so the edge closes a cycle. It is reported as "edge points at a later
   anchor" together with both passes and both anchors, so that a migration
   mistake is found without reading a cycle trace.
5. A cycle inside one anchor is reported with the passes that form it. No
   schedule is built in either case.

Because the final order is a total order and every edge points forward in it,
the reverse sweep of 5.3 is exact regardless of how the order was produced.

### 5.3 Removal

A pass is a sink when it writes an external resource — the scene color target is
one, no separate rule is needed — writes a history resource, is an `UNSAFE`
pass, or asks to be kept with `keep()`.

`keep()` is explicit and never a default. Its purpose is a pass whose output
nobody reads but which has to run: a debug buffer, a pass with a side effect the
graph cannot see. The dump marks such a pass as kept by `keep()`, so that it is
never mistaken for a pass that a reader justifies.

A pass survives when it is a sink or when a surviving pass reads a resource it
writes. Because the final order is total and every edge points forward in it,
one reverse sweep over the sorted list is exact; no fixpoint loop is needed.
`UNSAFE` passes are never removed. A resource that no surviving pass reads is
not allocated.

The scene-record-only chain relies on this rule: the G-buffer writes a transient,
deferred lighting reads it and writes the scene color, so the lighting pass is a
sink and the G-buffer survives with it. If the lighting pass wrote a transient
instead, `Present` would be a sink and the chain would still hold.

A pass that a feature did not add is absent from the graph and is listed in the
dump with that reason, which is a different record from a pass that was culled.

### 5.4 Lifetime and pooling

1. `first use` is the earliest index among the writer and the readers,
   `last use` the latest.
2. Live passes are walked in order. A written transient is matched against a
   free pooled resource with an identical description whose previous `last use` is
   smaller than the current index. No match creates a new entry.
3. The pool outlives the call: a reset drops the records, never the RIDs, so a
   warm frame allocates nothing. The generation of an entry advances only when the
   entry changes owner, which is the name of the logical resource it serves. The
   same resource keeping the same slot in the next frame therefore keeps its
   generation, and a cache keyed by `(RID, generation)` hits; a different resource
   taking the slot bumps it and the cache misses.
4. An entry keeps only the static identity of a resource and the size its RID was
   created at — never the description, because a description carries the callback
   that computes a size and that callback may belong to an object of an earlier
   frame. Matching therefore compares the static fields and the stored size
   against the size this call's description resolves to. When the size moved, as
   a resize makes it move, the entry is taken over **in place**: its RID is freed
   and the slot is refilled with the new identity. Removing the entry from the
   vector instead would shift every later index, and the resources this
   compilation already assigned would point at the slot of another one — two
   transients of one frame would render into the same texture. A slot that
   another resource of this call already holds is never taken over, whatever its
   size.
5. Aliasing of storage is out of scope (D5): pooled RIDs are reused, memory is
   not overlapped.
6. A pooled resource changes identity when it is handed out again, so nothing
   may outlive it by RID alone. That covers the uniform set caches, keyed by
   `(RID, generation)` as D3 states, and equally a framebuffer built from
   transient attachments: it is rebuilt when its attachment set changes, not
   only when its format does.

### 5.5 History

The graph owns no history buffer. `read_history(handle, frames_back)` and
`write_history(handle)` record which frame a pass names, and the graph asks the
owner for that buffer through `FrameGraphHistory::get_buffer(name, desc, count,
frames_back)`. A frame past the count is clamped to the oldest one.

Two scopes, and the owner is what separates them: the viewport history lives in
the render buffer custom data and is recreated on resize, so it rotates once per
call; the world history is owned by the feature that owns the effect and rotates
once per engine frame. Because the graph holds neither, a graph that lives one
call is still enough for both.

Three rules keep a frame number from being guessed:

- `read_history()` names the frame, `write_history()` produces the frame this
  call writes, and frame zero is a real frame rather than "unspecified".
- `read()` of a history resource names no frame at all, so the scan reports it as
  `HISTORY_READ_WITHOUT_FRAME`, and `get_texture_rid()` of a history refuses with
  an error instead of silently handing out the buffer of frame zero.
- A read of frame zero is an ordinary read of this call and is ordered against
  its writer; only a read of a past frame is exempt.

### 5.6 Snapshots

`read_snapshot(handle)` inserts a copy pass directly before the first pass that
reads it, and the copy target is an ordinary transient with its own lifetime. No
copy is inserted when no pass of a later anchor, or a later pass of the same
anchor, writes the resource.

The compilation does the insertion, not the feature: every authored pass is
renumbered to an odd insertion index, the copy takes the even one directly before
its reader, and it inherits the reader's dependencies. The copy is a pass like any
other, so it declares the read of the source and the write of the copy itself and
the removal rule keeps it because the reader reads what it wrote.

The copy has to be possible on the device, so the target is created with
`TEXTURE_USAGE_CAN_COPY_TO_BIT` and a source that does not state
`TEXTURE_USAGE_CAN_COPY_FROM_BIT` is reported as `SNAPSHOT_SOURCE_NOT_COPYABLE`
rather than failing inside `texture_copy`. A buffer copy runs with no list open,
which is what the executor gives a `COPY` pass. A texture with layers is copied
one layer at a time; a 3D texture copies its whole depth in one call, and a work
list is copied through its own getter because a work list handle is not a buffer
handle.

A resource that a snapshot was taken of carries that fact, and an overwrite of it
is not reported as two writers: taking a copy of the earlier value is the
statement that the overwrite was expected.

### 5.7 Recording and timing

Every pass records its own list: `RENDER_TIMESTAMP("CR: " + name)`, open the
list of its own kind, resolve the uniform sets and the bindings against the RIDs
the graph assigned, call the pass callback with a `PassContext` that hands out
exactly those RIDs, close the list.

Adjacent raster passes are **not** merged into one draw list in this change.
Merging requires the attachment set of every pass — a field a pass record does
not carry today — and it changes the render pass boundaries that task 6.5 has to
compare. Merging is task 8.1, whose precondition is that a pass records its
attachment set. An experiment behind a switch that defaults to off may measure
the gain, but its result never enters the baseline of tasks 1.5 and 7.2.

`UNSAFE` passes receive no list from the graph: the graph closes its own list
before them and reopens after, because the present step records its own lists
inside the engine's post-process call. A `COPY` pass receives no list either: the
engine refuses `buffer_copy` inside a draw, compute or raytracing list, and a
texture copy needs none. A `RAYTRACE` pass gets a raytracing list, which the
engine refuses to open while a compute list is active — that is why it cannot
share the compute branch.

A frame draws into more than one target — the G-buffer and the scene colour are
separate framebuffers — so a raster pass states its own with
`PassBuilder::render_target()`. A pass that states none uses the target of the
call, which is what a graph with one target needs.

The executor calls a hook once before the first pass of each anchor, so a host
step that has to happen between two anchors has a place to run: task 6.5 uses it
to call `CUSTOM_RENDERER_GRAPH`'s `end_frame` before the present step.

Both halves of the budget are measured with `OS::get_ticks_usec()`: the
declaration, from `begin_frame()` to `compile()`, and the compilation itself,
and both are reported in the frame statistics against the 0.1 ms budget.

### 5.8 Validation

Static, after the removal so that it can tell a pass that runs from one the
compilation dropped: a transient read with no earlier writer, a declared read
whose writer comes later, more than one writer, a history read without a frame,
an indirect consumer without a counter, a live pass with no record callback, a
pass that assumes another frame convention. Dynamic, at record time: a RID the
graph did not hand the pass, compared against the resource's `(RID, generation)`.

A report never changes the order. `CUSTOM_RENDERER_GRAPH_VALIDATE=1` enables it;
with the switch off the scan does not run at all, because it is a triple loop
over resources, passes and accesses.

### 5.9 Callbacks in a record

The graph keeps one record per resource and one per pass in a Godot `Vector`,
and that container relocates its elements with `memmove` when it grows: the
comment in `core/templates/cowdata.h` says it assumes the element type is
trivially relocatable. A `std::function` is not. With a small target it keeps a
pointer into its own storage, so after the vector grows that pointer addresses
the block that was just freed.

This was not a theory. The first version of the resource records used
`std::function` for the computed size and for the recording callback, and the
self-test died with an access violation inside
`std::_Func_class<Vector3i, FrameSize const &>::operator()`, called from
`TextureDesc::resolve_size`, with the register holding `0xFEEEFEEE`, the pattern
MSVC writes into a freed block.

The rule for this change:

- A callback that the graph stores is a **function pointer and a `void *`
  user pointer**, never a `std::function`. Both are trivially copyable, need no
  allocation, and survive any relocation.
- A captureless lambda converts to the function pointer on its own. A feature
  that needs state passes a static thunk and `this` as the user pointer.
- The same applies to any type a record holds: no self-referential storage
  inside an element of a Godot container.

### 5.10 Failure policy

One rule covers both the early exits of `_render_scene()` and a graph that fails
to compile: **a frame without a schedule presents nothing.** A cycle, an edge to
a later anchor, or any other structural error reports, produces no schedule,
records no pass and runs no present step. The viewport keeps the image of the
previous frame, which the compositor holds; nothing freezes, and the other
viewports and the editor continue.

A `dev_build` treats it as an error and asserts.

Open risk, to be reported rather than worked around: if the engine turns out to
require a present call to advance a state machine — a render buffer transition, a
resize that needs one handoff — that constraint is reported and this rule is
revised, not bypassed locally.

## 6. Gates

Every phase ends with the same three checks, recorded next to the phase:

1. `R:\Tools\godot-ninja-rider-build.bat -j 16` finishes with zero `Compiling`
   and zero `Linking` on a second run.
2. Image comparison against the baseline, **not on the main scene**. The main
   scene takes minutes to load, has thousands of objects and a lighting setup in
   which a difference of a few pixels cannot be attributed to a cause; it serves
   the performance measurements and the owner's own visual check. Correctness is
   measured on the small fixtures, which are deterministic to the bit:
   `tests/editor_skinned_fixture.tscn`, `tests/forward_material_compatibility_fixture.tscn`
   and `tests/transparent_wrapper.tscn`. A new small parity fixture may be added
   when a gate needs a case none of them covers.
3. One frame dump archived, with no undeclared access under the validation mode.
4. `CUSTOM_RENDERER_GRAPH_SELFTEST=1` prints `[FrameGraph] self-test passed`, and
   `CUSTOM_RENDERER_GRAPH_DEVICE_TEST=1` on a fixture prints
   `[FrameGraph] device self-test passed`. The second one needs a device, so it
   runs from `_render_scene()`; the first runs at module startup.

Every capture runs with MSAA disabled (D9).

Phase order: 1.1-1.5, then 2.x, then 3.x and 4.x, then 5.x, then 6.1-6.5 with a
comparison after each of them, then 7.x. Tasks 8.1-8.3 only if reached.

## 7. Measurements

### 7.1 Task 1.3, baseline capture

Captures of the state before the shader extraction, 1280x720, Vulkan, MSAA off,
fixed camera and fixed frame count:

| Scene | Invocation | Two captures |
| --- | --- | --- |
| Skinned fixture | `CUSTOM_RENDERER_SKINNED_OUTPUT`, `CUSTOM_RENDERER_SKINNED_FRAMES=90` | bit identical |
| Material compatibility | `CUSTOM_RENDERER_TEST_OUTPUT` | bit identical |
| Transparent | `res://tests/transparent_wrapper.tscn -- --frame=8` | bit identical |
| Main scene | `res://tests/main_capture.tscn -- --custom-renderer-main-capture --capture-frames=90` | **not** identical |

The main scene differs between two captures of the same frame: 16.8 % of the
pixels by one least significant bit, 0.385 % by more than 16, 0.027 % by more
than 128. The large deltas sit on thin metal rails and shelf edges.

A second, larger effect was measured later: with the shadows switched off, six
captures produced two distinct images, five of one hash and one that differs by
20.9 % of the pixels by one least significant bit. Running the benchmark twice
with the same binary also reports a different number of batch-eligible surfaces
per run (4, 5 and 10 across three runs) and a different indirect command count
(580, 581, 586). Neither difference follows from a source change: the binary that
produced the second image also produced the first one on its next run.

Both effects say the same thing: what the main scene shows by frame 90 is not
settled, because the geometry conversion on worker threads and the shadow path
have not reached their final state. That is why the correctness gate uses the
fixtures, whose captures are reproducible to the bit, and the main scene only
measures performance.

The editor overlay fixture has no capture entry point outside the editor, so it
is checked in the editor viewport by the owner.

### 7.2 Task 1.4, shader extraction

The nine sources were extracted mechanically, one `.glsl` per array, from the
text spans of the five headers, so no character was retyped. The two headers that
held nothing else are deleted; the three that also hold ABI declarations lost
only the arrays.

Result, from an independent comparison against `git show HEAD:`:

| Check | Result |
| --- | --- |
| Extracted text against the original raw string, 9 of 9 | byte identical |
| Skinned fixture PNG hash, before and after | identical |
| Material compatibility fixture PNG hash, before and after | identical |
| Transparent fixture PNG hash, before and after | identical |
| Deferred path: required stage list of the benchmark | all stages present, `structural=true` |
| Idle build after the one regeneration | 1.4 s, zero `Compiling`, zero `Linking` |

The pipeline identities still change once, because the build now hashes the
generated header text rather than the source literal.

### 7.3 Task 1.4b, shared helpers

`D_GGX`, `V_GGX`, `schlick_fresnel`, `sample_shadow_pcf`, `sample_shadow_pcss`,
`sample_omni_shadow`, `sample_shadow_filtered` and `sample_light_shadow` now live
in the three includes. Before merging, every pair was compared after renaming its
parameters to positions, so formatting and parameter names could not hide a
difference:

| Helper | Result of the comparison |
| --- | --- |
| `D_GGX`, `V_GGX`, `schlick_fresnel` | same logic |
| `sample_shadow_filtered`, `sample_light_shadow` | same logic |
| `sample_shadow_pcf` | the deferred copy alone returns 1.0 outside the UV range |
| `sample_shadow_pcss` | the deferred copy alone writes the four debug globals |
| `sample_omni_shadow` | the deferred copy hoists one local, same values |

The shared text is the deferred one, and the two differences sit behind
`CUSTOM_RENDERER_SHADOW_UV_BOUNDS` and `CUSTOM_RENDERER_SHADOW_DEBUG_STATE`,
which only the deferred source defines. The forward source keeps its behaviour
and its cost: no extra bounds test, no write to a global that does not exist.

Result: the skinned and the material compatibility fixtures keep their exact PNG
hash, and the benchmark still reports every deferred stage with
`structural=true` and the same timing range (CPU 7.47 ms against 7.68 ms before,
GPU 4.13 ms against 3.95 ms).

### 7.4 Task 1.5, baseline

Image hashes of the cleaned renderer, 1280x720, Vulkan, MSAA off, shadows on:

| Fixture | SHA-256 |
| --- | --- |
| `tests/editor_skinned_fixture.tscn` | `dbdf6bc4e7244376203e06df9ee37bd7e2413deb6ebc4beef50cd4ef7e374766` |
| `tests/forward_material_compatibility_fixture.tscn` | `445a78a665fdc85223f07a16a9ada966f4c9bf8372754cd742d82fa66d903e20` |
| `tests/transparent_wrapper.tscn` | `0a219633092d54e6d4657a561286affe747774dab7494f8f71f3acb9cd1fb51f` |

Benchmark of the main scene, three runs of 300 warmup and 120 measured frames:

| Run | CPU median | CPU p95 | GPU median | GPU p95 |
| --- | --- | --- | --- | --- |
| 1 | 7.543 ms | 8.553 ms | 4.127 ms | 4.194 ms |
| 2 | 7.508 ms | 9.181 ms | 4.168 ms | 4.266 ms |
| 3 | 7.506 ms | 9.577 ms | 4.160 ms | 4.259 ms |

The tool reports `status=failed` for this run because
`structural_counters_identical` is false, and that is not a regression: the same
scene at the same frame reports a different number of batch-eligible surfaces per
process. Across the three runs, `batch_eligible_surfaces` and `deferred_surfaces`
were 7, 4 and 5, `geometry_pool_surfaces` 581, 578 and 579, and the record total
583, 580 and 581. A handful of surfaces therefore land on the deferred path in
one process and on the geometry pool in another. Until that acquisition is made
deterministic, the structural check of task 7.2 has to compare the counters with
the tolerance the oscillation needs, or the change has to make the conversion
deterministic first; the two readings cannot both be true today.

### 7.5 Task 2.1, graph resources

The resource model of the graph is written and runs: a handle carries the kind it
names, a transient states its size one of four ways, an external resource keeps
the RID it was registered with, a list carries CPU storage, and a history keeps
its buffers across calls and rotates its slot at the end of one.

The check is a self-test that needs no device, so it runs at module startup:

```powershell
CUSTOM_RENDERER_GRAPH_SELFTEST=1 godot.windows.editor.dev.x86_64.console.exe --headless --path <project> --quit
```

It asserts, in order: an explicit 3D size of (64, 32, 8); an internal size that
follows the frame; a half size; a computed quarter size; a scaled size that
rounds up, since a quarter of 1001 has to be 251; the same four after the frame
shrinks to 800x400, where only the explicit one must not move; a list with data
and capacity; an external resource whose lifetime is external; a three buffer
history that visits slots 0, 1, 2 and 0 across four calls; the statistics of a
call; and that `reset()` leaves no record behind. A run prints
`[FrameGraph] resource self-test passed`.

Two choices of the model that the later tasks build on:

- An acceleration structure exists as an external resource only. The device builds
  one from geometry (`blas_create`) or from an instance count (`tlas_create`), so
  the feature that owns the scene data creates it and the graph carries it.
  Task 2.10 adds what a traced pass declares about it.
- The buffers of a history live beside the per-call records, keyed by name,
  because a record is dropped at the end of the call and the buffers must not be.
  A history that no feature asks for in a call is released at the end of it.

The self-test entry point sits in `register_types.cpp` behind
`CUSTOM_RENDERER_GRAPH_SELFTEST`, the same shape the module already uses for the
indirect count check. Task 2.7 replaces it with the structural self-test.

### 7.14 Tasks 2.9-2.11, snapshots, traced passes and pooled identity

`read_snapshot()` is a declaration the compilation expands, not a pass the
feature writes. Before the order is built, every authored pass is renumbered to
an odd insertion index, so a copy can take the even slot directly before its
reader; a copy inherits the dependencies of its reader and stands where the
reader stands. No copy is inserted when no pass of a later anchor, or a later
pass of the same anchor, writes the resource. The reader then reads the copy, and
the copy declares its own read and write like any other pass, which is what keeps
it from being removed as a pass nobody reads.

The overwrite that a snapshot asks for is not reported as `MULTIPLE_WRITERS`: the
copy is the statement that the earlier value was wanted. The resource carries
that fact, so a resource nobody snapshots is still reported.

A traced pass declares its structure, its instance mask and its ray flags with
`trace()`. The structure enters the reads, so it keeps the producer when the
producer is inside the graph. A traced pass that names no structure is reported
as `TRACE_WITHOUT_STRUCTURE`, and the dump prints `trace mask 0xNN flags 0xNN`
for every traced pass so a capture can be read against the declaration.

The record-time half of the undeclared-access check is in `PassContext`: a getter
refuses a resource the pass did not declare, and with the validation mode on it
reports `UNDECLARED_ACCESS` naming the pass and the resource. With the mode off
the refusal stays and only the report is absent.

Two items of task 2.11 remain, both blocked on code that does not exist yet:

- A uniform set cache keyed by the graph handle instead of the RID needs the
  descriptor sets of task 5.3, because nothing in the graph records with a
  uniform set today. The primitive is in place: `get_generation()` is the second
  half of the key.
- Rebuilding a framebuffer whose attachments changed matters where a pass builds
  one from transient attachments, which is 6.3. `FramebufferCacheRD` keys on the
  attachment RIDs, so a rebuilt attachment set already yields another entry; what
  6.3 must not do is keep the RID.

`pool_handover` covers the identity half: the same description serving another
logical resource in the next frame takes the same slot and advances its generation
from one to two, so a cache keyed by `(RID, generation)` cannot keep the content of
the previous owner.

### 7.13 Third review of tasks 2.3-2.7, and the fixes

The review of 2.3-2.7 found one silent rendering defect and a set of gaps. Fixed
in this pass, each with the check that now covers it:

| Defect | Fix | Covered by |
| --- | --- | --- |
| Replacing a stale pool slot used `pool.remove_at()`, which shifts every later index while the `pool_index` already written this compilation does not move. After a resize, two overlapping transients of the same format ended up in one slot and rendered into the same texture — the shape of a G-buffer | the slot is refilled in place, and a slot another resource of the call holds is never taken over | `pool_resize_pair`, which fails on the old code at the first `pool_index` comparison |
| `get_texture_rid()` of a history silently returned the buffer of frame zero | it refuses, and the scan reports `HISTORY_READ_WITHOUT_FRAME` for `read()` of a history | `history_frame` |
| A history read of frame zero was skipped by the writer check like any past frame | only a read of a past frame is exempt | `history_frame` |
| `HistoryRing` could not be checked without a device | the ring arithmetic is its own type | `history_frame`: three buffers, frame 0/1/2, clamping, three rotations back to the slot |
| The viewport history had no owner | `RenderBufferDataCustom` holds one and rebuilds it when the internal size changes in `configure()`, which the engine calls again on every reconfigure | code path; the buffers need a device |
| `CUSTOM_RENDERER_GRAPH_VALIDATE` was never read, so the scan ran on every compile | the constructor reads it once; the default is off | `settings` |
| A live pass with no record callback was skipped silently | the scan reports `PASS_WITHOUT_RECORD` | `settings` |
| One render target per graph | a raster pass states its own with `PassBuilder::render_target()` | code path |
| No place for a host step between two anchors | `set_anchor_hook()` runs once before the first pass of each anchor | code path |
| Only the compilation was measured | the declaration is measured too, `declare_usec` beside `compile_usec` | `settings` |
| The dump carried no edges, no `undeclared` mark, no RID, no resource flow and wrote no file | all five, and `CUSTOM_RENDERER_GRAPH_DUMP` / `_FRAMES` write one text and one JSON file per call | `dump`, and a manual run of the self-test with both variables set |
| The dump test did not compare two different pass lists | the second call's dump must differ in both forms | `dump` |

The `dump` check now also asserts the edge (`deps 0`), the `undeclared` mark of
the unsafe pass, a `flow` line with the writer and the reader, and the presence
of the identity field. A file-writing run was made with
`CUSTOM_RENDERER_GRAPH_DUMP=R:/Temp/graphdump/self` and
`_FRAMES=2,3`: exactly two pairs appeared, `_0002.txt/.json` and
`_0003.txt/.json`, and no pair for a frame the list did not name.

The device half of this pass is recorded in 7.15: the executor is checked on a
real device, so the paragraph below no longer describes what is missing.

### 7.23 The graph belongs to the viewport, not to the call

The context used to own its graph, and since the context lives on the stack of
`_render_scene()`, that meant a fresh pool of transient resources for every call and a
release at the end of it: exactly what the pool exists to avoid. The review named it as
a hazard to fix before 6.1, and 6.1 is where passes start creating transients every
frame.

`FrameGraph` now belongs to `RenderBufferDataCustom`, one per viewport, and
`SceneContext` borrows it: `bind_graph()` or the `p_graph` argument of `begin()`. The
context still closes it on every return path — `end_frame()` is what ends the call — so
ownership and lifetime are separate concerns: the viewport decides how long the pool
lives, the call decides when a frame of it begins and ends.

A sub-view has no viewport, so it brings a graph of its own, kept in the `SubView` the
calling context owns and released with it. That graph's pool lives one call, which is
the right lifetime for an extra camera: it is not the frame's pool and nothing of it is
worth carrying.

Evidence that the borrow is real: with `CUSTOM_RENDERER_SCENE_CONTEXT_LOG=1` on the
transparent fixture with `--frame=8`, the eight lines name **one** graph address —
`graph 254d4420` — so all eight calls of that viewport share one graph and one pool.
The same run also shows two calls of one engine frame reporting `frame 1`: the number
is the engine's now, which is what makes several calls of a frame share it and take a
`_callN` suffix in the dump.

Still open, and named by the review: the frame slot of the context is computed from the
engine frame while the storage computes its own from the calls it opened, so several
calls of one engine frame disagree. Unifying them is a 6.1 change, because it is 6.1
that starts feeding the storage from the same frame the context describes.

### 7.22 Task 4.6, the sub-view

`render_sub_view()` builds a second `SceneContext` and a second `FrameGraph` for
another camera, compiles it, and adds a pass to the calling graph at `UPDATE` whose
callback runs it. The sub-view is therefore a pass of the frame and not a second
render: the schedule of the call orders it against the other passes of `UPDATE`, a
call that fails to compile records no command of it, and the dump shows it, with the
output it writes declared like any other write. The sub-view's `SceneContext` is
owned by the call that asked for it, so it lives until the call ends whether or not
the pass ran, and its graph writes no dump file of its own — it shares the frame
number of the call, and that call writes the dump.

One thing the removal rule does not do: a sub-view runs even when no pass of the frame
reads its output, because its pass is a pass of `UPDATE` and those are never removed.
The design says the ordinary rule applies, on the assumption that a feature only asks
for what it reads; making the rule real needs a resource kind that is external storage
and still removable, which is a kernel extension this change does not carry. Until
then the rule of thumb is the assumption: a feature requests a sub-view only when it
reads it.

Three things make it a sub-view rather than a call of the engine: it opens through
`begin_inputs()` with the values it was given and has no `RenderDataRD`; its history
is the one the caller passes in, not the viewport's; and it is dumped under the frame
number of the call that asked for it instead of taking a number of its own. Its own
frame-wide inputs are applied after the recorder filled its passes and before its
graph is compiled, so a jitter a feature set for the sub-view is in its matrices. The
output texture is created by the requesting feature: the sub-view writes it as an
external resource of its own graph and the same RID enters the calling graph.

Verified on a device: a 4×4 texture, a sub-view that fills it with
`texture_update()`, and a pass **of the context's own graph** that takes the handle
`render_sub_view()` returned and resolves it with `p_context.texture()`, which has to
be the RID the sub-view filled. The bytes come back out of the texture through
`texture_get_data()` only after the frame executed, so the child ran as part of the
frame's own schedule. A second case adds a sub-view whose output no pass reads and
holds the behaviour above: the frame still runs it.

Two things the review of this task changed: the first version ran the sub-view at the
moment it was asked for, which put its commands on the device before the frame was
known to compile; and its self-test read the texture from the test's own RID instead
of through the context. A second review changed three more: `set_frame_size()` now
reports whether it accepted, so the context only follows it when it did; the
sub-view's inputs are applied before its compile; and the pass declares the output it
writes.

The frame number comes from the engine now: `begin()` takes it and hands it to the
graph, so a dump selects frames by the engine's number and a sub-view shares it
instead of consuming one.

The three fixtures keep their hashes (`dbdf6bc4`, `445a78a6`, `0a219633`), the three
self-tests pass, and the module builds with no warning.

### 7.21 Task 4.5, the jitter goes into the projection only

The rule is one line of arithmetic and one line of ownership. The arithmetic lives in
`apply_subpixel_jitter()` and touches the last column of the projection, which the
self-test asserts on both sides: the last column moves, the first, second and fourth
do not. The ownership is the context keeping the transform exactly as the engine
handed it, exposed as `get_light_buffer_transform()` — the same value
`update_light_buffers()` and `update_decal_buffer()` received in
`core/custom_scene_renderer.cpp` before `prepare()` ran.

To check that without a `RenderDataRD`, `begin()` was split: it reads the engine's
values and calls `begin_inputs()`, which is what a test calls directly. So the
self-test opens a call with a real transform and projection, sets a jitter the way a
feature will, applies it, and holds three things: the camera transform is unchanged
value for value, the light buffer transform is that same transform, and only the last
column of the view projection moved.

A jittered frame therefore keeps the light and decal buffers of the unjittered
camera: nothing in the context writes the transform, and the passes read
`get_view_projection()` while the buffers were built from `get_light_buffer_transform()`.

The three fixtures keep their hashes (`dbdf6bc4`, `445a78a6`, `0a219633`) — the
renderer goes through `begin_inputs()` now and the values it passes are the ones it
read from `scene_data`, so the frame is the same frame.

### 7.20 Task 4.4, the frame conventions

`FrameConventions` states the six things every pass of a frame has to agree on and no
feature may set: reversed Z with a depth clear of zero, luminance in nits with an
exposure range of −10 to 20 EV100, the largest finite half as the clamp of a value
that accumulates, the tile of the tile and binning passes, and the rotated grid of
four taps a pass that produces a half resolution input samples with.

`FrameConventions::get()` is one object for the life of the renderer, so "fixed at
startup" is a property of the type rather than a promise: there is no setter and no
copy that anyone can hand to a pass. `SceneContext::get_conventions()` hands that
same object out, and `clamp_for_half_accumulation()` and `half_res_offset()` are the
two operations a pass needs from it.

The tile is not a second copy of the number: the self-test holds the convention
against `ClusteredDeferred::TILE_SIZE`, so a change in one without the other fails the
check instead of drifting.

A pass that was written against something else says so with
`PassBuilder::assume_conventions()`. The scan reports `CONVENTION_MISMATCH` when the
assumption differs from the frame's and names the pass and the fields
(`depth convention`, `depth clear`, `exposure range`, `half accumulation clamp`,
`tile size`, `half resolution sampling`). A pass that reads the conventions from the
context declares nothing and is never reported, which is the normal case.

Verified in `[SceneContext]`: the conventions are one object, a value of either sign
is clamped to the half range, the tile agrees with the passes' own constant, a pass
that assumes the frame's conventions is silent, and a pass that flips the depth
convention is reported exactly once with the pass name and the field. The transparent
fixture keeps its hash (`0a219633`) and the module builds with no warning.

### 7.19 Task 4.3, the frame-wide inputs

The context now carries what the whole frame shares and what it needs from the frame
before it.

`FrameWideInputs` is the sub-pixel jitter, the exposure normalization and an internal
size that zero means "the size the engine gave". A feature sets them with
`set_jitter()`, `set_exposure_normalization()` and `set_internal_size()`, and
`apply_frame_wide_inputs()` applies them once: it resolves the internal size with
`FrameGraph::set_frame_size()` — which refuses once a resource or a pass exists,
because by then something has measured itself against the old size — and builds
`get_view_projection()`. The guard makes it idempotent, so the matrices a pass reads
cannot change halfway through a call. The renderer calls it right after `begin()`,
which is where the update of the features will call it in 6.1.

The jitter is a fraction of a pixel and clip space spans two units, so
`apply_subpixel_jitter()` adds twice the jitter over the internal size to the last
column of the projection and touches nothing else. A frame without a jitter gets the
camera's projection unchanged, and a half-resolution input keeps its sample grid
because the same fraction of a pixel moves it twice as far in clip space.

`get_camera_projection()` stays unjittered: that is the matrix the light and decal
buffers were built from, and 4.5 is the rule that keeps it that way.
`get_view_projection()` is what a pass reads.

`PreviousFrameState` is the other half: the camera transform, the projection, the
jittered projection and the time. `begin()` copies it from the viewport's
`RenderBufferDataCustom`, and `end()` writes this call's values back into the same
slot, so the matrices of a frame are the matrices of the frame before it by
construction and the first call of a viewport sees `valid == false`.

`SceneContext::run_self_test()` covers the four statements of the task without a
device: no jitter leaves the projection untouched, a jitter moves only the last
column by the expected amount, half the internal size doubles the shift, and the
state a frame writes is what the next one reads. That `set_frame_size()` is what a
transient resolves against is checked with `TextureDesc::resolve_size()`. A
transient created before the apply step would be measured against the engine's size,
which is why `set_frame_size()` refuses in that case instead of changing the ground
under a resource that already exists.

Verified: the three fixtures keep their hashes (`dbdf6bc4`, `445a78a6`, `0a219633`),
the context log still prints one line per call with the engine's sizes — nothing sets
an input yet, the features that do arrive with 5.1 — and the three self-tests pass.

### 7.18 Task 4.2, the cross-frame cache

A cache that is never complete in one frame needs three rules, and they are the
whole of `CrossFrameCache`, which lives in `frame/render_feature.*` because a
feature is what owns one:

- **The work of a frame is a set.** `enqueue()` ignores a key that is already
  queued, so several viewports of one frame asking for the same entry is one entry.
- **One update per engine frame.** `update()` remembers the frame it ran for; a
  second call in the same frame returns false and hands out nothing. This is what
  the task asks to verify, and it is the difference between two viewports sharing a
  cache and each paying for it.
- **The budget bounds the work, never drops it.** `update()` hands out the items
  that fit and leaves the rest queued, so the next frame continues where this one
  stopped. An item that costs more than the whole budget runs alone instead of
  waiting for a budget it can never fit — otherwise one expensive entry would stall
  the queue for good. A budget of zero still counts as the frame's update, because
  "nothing this frame" is a decision and not an absence of one.

The cache does not process anything: it hands the items to the feature, because only
the feature knows what processing one means. What is processed keeps its result
(`has_result()`), which is what "a partly updated cache lags, it is never missing"
means at this level; the fallback a reader uses before the first result is the
feature's own resource.

`run_cross_frame_cache_self_test()` runs at module startup next to the graph tests
and prints its own line, `[CrossFrameCache] self-test passed`. It covers the
duplicate key, the budget bounding the work, the remainder surviving to the next
frame, the second call in one frame, the zero budget, and the expensive item. No
device is needed, and nothing in the renderer uses the cache yet: the first owner
arrives with 5.1.

### 7.17 Task 4.1, the scene context

`SceneContext` lives on the stack of `_render_scene()`. It owns the `FrameGraph` of
the call and borrows the rest: the engine's `RenderDataRD`, the scene data, and the
viewport's histories. The destructor closes the graph, so every return path of the
call — including the ones a feature takes when it decides it cannot run — leaves a
closed frame instead of an open one.

It resolves once what cannot change during the call: the internal and target size,
the view count, the target format, the camera transform and projection, whether the
camera is orthogonal, and the slot of the frame in flight. The camera transform is
what the context can hold: the engine does not hand the camera's RID down to
`_render_scene()`, so identity comes from the viewport and the matrices, and a cache
that needs an identity keys on the viewport, not on a camera RID.

The four other entry points stay as they are — `_render_material()`,
`_render_uv2()`, `_render_sdfgi()` and
`_render_particle_collider_heightfield()` report unsupported and return before a
context exists, so they build no context and no graph. That is the "build nothing"
of the task, and it holds by construction rather than by a check.

Verified with `CUSTOM_RENDERER_SCENE_CONTEXT_LOG=1` on the transparent fixture with
`--frame=8`: eight calls print eight lines, one per call, each with one graph and no
pass in it — `[SceneContext] frame 1 slot 0 open yes internal 1280x720 target
1280x720 views 1 graph passes 0` — and the slot alternates 0/1 with the two frames
in flight. The three fixtures keep their hashes (`dbdf6bc4`, `445a78a6`,
`0a219633`).

The inputs that a feature sets (4.3), the frame conventions (4.4), the jitter rule
(4.5) and the sub-view (4.6) come next; the context is the place they attach to, and
the graph in it is still empty until 6.1 puts the passes in.

### 7.16 Task 3.1, the owners and their frame

Two things make an owner an owner: it holds the state, and it has a frame of its
own. The six objects already held most of it, so this pass gave them the same
three calls and moved the one cache that was still in the strategy.

| Owner | `frame_begin` | `frame_end` | Where it is called |
| --- | --- | --- | --- |
| `BatchingGeometryPool` | advances the pool frame and polls finished conversions | drops the ranges whose mesh moved on, publishes the releases | begin at the top of `prepare()`, end after the collection |
| `BatchingMaterialPagePool` | clears the growth counter of the frame | idem | with the pool, around the material resolution |
| `BatchingGPUStorage` | advances the frame slot and recycles the records of expired keys | uploads the dirty ranges and caches them for the slot | begin at the top of `prepare()`, end where the commands were written |
| `GPUSceneStore` | opens the record frame | commits it | with the storage |
| `ClusteredLightBuilder` | clears the cell count of the previous frame | nothing; the buffers outlive the frame and the next build overwrites the cells | begin at the top of `prepare()`, end at the end of `render()` |
| `CustomPipelineCache` | nothing; it evicts at the end | evicts when the budget is over | begin at the top of `prepare()`, end at the end of `render()` |

The end points differ on purpose: an owner closes when its data stops being used,
not when the frame ends. The two that do nothing at one end say so in a comment,
because a uniform interface is worth more than a method that invents work.

`CachedSurfaceInputs` left the strategy: it is now
`BatchingGeometryPool::SurfaceInputs`, reached through `find_surface()`,
`store_surface()`, `prune_surfaces()` and `clear_surfaces()`. What the cache holds
is a pool allocation — the arrays, the range inside a page, the format — so the
pages and the cache are released together, and the strategy no longer frees one
without the other. The caller still owns the validation of a hit: the revisions it
checks are its own.

Verified after the change: the three deterministic fixtures keep their exact
hashes (`dbdf6bc4…`, `445a78a6…`, `0a219633…`), both self-tests pass, and the
module builds with no warning.

What remains of 3.1, and why it is not in this pass:

- The `scene_*` bookkeeping — materials, entries, counters, the working set — is
  the scene store's. Moving it touches every site of the scene path, so it goes
  with the surface routing feature of 6.2, which is where that code leaves the
  strategy anyway.
- The descriptor sets, the shaders and the deferred targets are shading state, not
  owner state: 5.3 gives each feature its own set, and the strategy keeps them
  until then. The features receive the owners through their constructors in 5.1.

`material_resolutions` followed the surface cache: it is
`BatchingMaterialPagePool::Resolution`, reached through `find_resolution()`,
`store_resolution()`, `remove_resolution()`, `prune_resolutions()` and
`clear_resolutions()`. Every placement in an entry is a page allocation, so the
pages and the map are released together. `_resolve_material()` still returns a
reference into the map, which is what it did before; what changed is who owns the
storage. The three fixtures keep their hashes after this move as well.

One thing outside the module came out of the same pass: the editor could not
resolve a single include of the module, because the generated `godot.vcxproj` is a
Makefile project whose props carries no include path at all. `Directory.Build.props`
at the repository root now states the two roots the build really uses — the tree
and `modules/custom_renderer` — and MSBuild imports it before the project, so a
`vsproj` regeneration keeps it. It feeds IntelliSense only; the build still runs
the batch file.

### 7.15 Tasks 2.5, 2.6 and 2.8 at runtime, and task 3.2

The executor had two branches that only a device could show as wrong, and the
review named both:

| Defect | Why it failed | Fix |
| --- | --- | --- |
| A `COPY` pass was given a compute list | the engine refuses `buffer_copy` while a draw, compute or raytracing list is active, so a buffer snapshot failed at record time | a `COPY` pass gets no list; a texture copy needs none either |
| A `RAYTRACE` pass was given a compute list | the engine refuses to open a raytracing list while a compute list is active, so a traced pass could not record at all | `PassContext::raytracing_list` and `raytracing_list_begin()` / `raytracing_list_end()` for that kind |

`run_frame_graph_device_self_test()` now runs inside a real frame, because a
rendering device only exists there. It is started by
`CUSTOM_RENDERER_GRAPH_DEVICE_TEST=1` from `_render_scene()` once, and it records
compute passes, an `UNSAFE` pass between them, a pass that the compilation
removes, and — where the device has a raytracing pipeline — a traced pass. It
asserts the order of the callbacks, that each kind got the list of its kind and
nothing else, that the removed pass's callback never ran, and that the anchor
hook ran once per anchor. A run of the transparent fixture prints
`[FrameGraph] device self-test passed`.

The same entry point runs four more device tests:

- `device_snapshot`: a texture snapshot is copied for real, so the usage bits and
  the no-list rule are exercised where they matter.
- `device_history`: a three buffer history wraps and a resize hands out new
  storage, with real RIDs.
- `device_indirect`: a compute pass fills a work list and a second pass dispatches
  from its counter — this is the runtime half of task 2.8, and it is why the pool
  needed the work list branch: a pooled work list was created as a buffer, which
  left the handle with no RID at all.
- `device_simulation`: task 3.2 with real buffers.

The pool now creates a work list through the same branch as a buffer, because a
work list is a storage buffer plus the indirect usage; the branch was missing and
a pooled work list got an empty RID.

The dump learned its second half:

- `CUSTOM_RENDERER_GRAPH_DUMP_FRAMES` is a list of numbers (`2,3`), as the design
  says, not a count. Without it only the first frame is written.
- The header carries the number, and `set_frame_number()` lets the adapter name
  the engine frame; until it does, a process-wide counter stands in, because a
  graph lives one call and two graphs of one frame would both be call one.
- When the number already has a dump, the file gets a `_callN` suffix, which is
  what several calls of one frame (a main view and its sub-views) need.
- With the dump asked for, every resource the graph creates is named
  `cr <name> rid <hex>`, so a RenderDoc capture of the same frame shows the string
  the dump prints and the two can be read side by side. The name is only set when
  the dump is on, so a normal run pays nothing.

Task 3.2 is `FrameSimulation`: two device resources that the effect owns and the
graphs only borrow, a fixed delta, an accumulator, and `publish()` handing the
current state to a graph as an external resource. The device test drives its
counter: 0.0625 s advances nothing, 0.25 s advances twice, 0.1875 s adds two more
from the remainder, and the published handle is the state the steps last wrote.

The viewport history has its caller now: `_render_scene()` rotates it once after
the post process step, which is the "once per call" of the design.

### 7.12 Task 2.8, work lists and indirect calls

A work list is its own resource kind: the storage of the items, the size of one
item and the layout of an indirect record. Its counter is an ordinary buffer,
which is what keeps the removal rule simple: `indirect_draw(list, counter)` and
`indirect_dispatch(list, counter)` declare a read of the list and a read of the
counter, and a read of a buffer is exactly what keeps the pass that writes it. No
special case in the culling, no extra sink rule.

A consumer that names no counter cannot know how many items it has, so the pass
record carries `indirect_without_counter` and the scan reports
`INDIRECT_WITHOUT_COUNTER`. The flag lives on the pass rather than being reported
at declare time, because a compilation clears the reports and a second compile of
the same call has to report it again.

The self-test covers the three halves of the task: a compute pass that bins into a
list and writes the counter keeps both passes alive when a raster pass dispatches
from that counter; the same producer without a consumer is removed like any other;
and a consumer that names no counter is reported with a message that says so.

### 7.11 Tasks 2.6 and 2.7, the dump and its check

`get_dump_text()` and `get_dump_json()` report the same call in two forms: the
frame and target size, the counts, every resource with its kind, lifetime, size,
lifetime range, pooled slot and generation, the schedule in order with the kind and
the anchor of each pass, the removed passes with their reason, the reports of the
scan and the statistics. An external resource says `host` instead of a size,
because the graph never learned one and must not invent it.

A real dump of a three pass call:

```
frame 320x180 target 320x180 views 1
passes 3 scheduled, 1 removed, 0 executed
resources 3 texture, 0 buffer, 0 acceleration, 0 list; 2 transient, 1 external, 0 history
resource color                    texture      transient 320x180x1 pool 0 generation 1 use 0..1
resource unused                   texture      transient 320x180x1
resource scene_color              texture      external  host use 1..1 exported
schedule  0 Opaque               raster   OPAQUE             reads 0 writes 1
schedule  1 Lighting             compute  LIGHTING           reads 1 writes 1
schedule  2 Present              unsafe   PRESENT            reads 0 writes 0
removed Unused: nothing reads what it writes
statistics transient 921600 bytes, compile 7 usec
```

The dump also answers the question it is opened for: why does the frame draw
nothing. `_collect_black_frame_reasons()` names the two cases the graph can see —
no call open or no pass in the schedule, and a schedule where nothing writes an
exported resource and no `UNSAFE` pass runs. They carry the prefix `black` in the
text form and fill `black_frame` in the JSON form.

Task 2.7 turns the dump into a check: `dump_self_test` builds a call, compiles it,
and asserts the dump against what the call is. It checks the counts, the reason of
the removed pass, the lifetime range of a resource, the exported resource, that a
frame that does draw reports no black reason, the balance of the JSON braces, and
the two black frame cases, one of which must report exactly one reason and not
two. A failing check now crashes a `dev_build` through `CRASH_NOW_MSG` instead of
printing, so the check cannot pass unnoticed.

Task 2.7 asks for a structural self-test, not for a device run: a culled pass, an
edge that reorders, a cycle that is reported, a transient lifetime, a history swap,
an undeclared access and two frames with different pass lists. An earlier version
of this section said device execution was deferred to 6.x; nothing in the task list
asks for it, and 2.5 implements the execution itself. What the self-test still owes
from 2.7 is the undeclared access (it needs 2.11) and the two frames with different
pass lists.

### 7.10 Task 2.4 owners, and task 2.5

`HistoryResource` is the concrete owner the graph was missing. It holds one entry
per history name, creates the buffers on the first request, and rotates them on
`rotate()`. Who calls `rotate()` and when is the only difference between the two
scopes of the design: the viewport instance lives in the render buffer custom
data and rotates once per call, the world instance belongs to the feature and
rotates once per engine frame. `recreate()` drops the buffers of one scope, which
is what a resize does, and the next request creates them at the new size.

`AsyncReadback` holds one request at a time and never waits: it asks the device
for the pixels and hands them to a plain callback when they arrive, which is
usually a frame later. It is a `RefCounted` because the device wants a `Callable`
and `callable_mp` is how the engine builds one.

Task 2.5 adds the executor the recording needs:

- `execute()` walks the schedule, emits one `RENDER_TIMESTAMP("CR: " + name)` per
  pass, opens the list of the pass's kind, calls the callback with a
  `PassContext` that carries that list, and closes it. A raster pass gets a draw
  list, a compute, copy or ray tracing pass a compute list, and an `UNSAFE` pass
  gets none: it records its own, which is what the engine post process needs.
- `set_render_target(framebuffer, flags, colors)` states where the raster passes
  draw. The graph does not own the target and does not decide the clear beyond
  what the caller states; the G-buffer pass of 6.3 will state its own.
- `CUSTOM_RENDERER_GRAPH_VALIDATE` reaches `set_validation_enabled()`; with the
  switch off the scan does not run at all, which matters because it is a triple
  loop over resources, passes and accesses.
- `compile()` measures itself with `OS::get_ticks_usec()` and stores the result in
  the statistics, against the 0.1 ms budget.

What the self-test can check without a device: a fresh graph is not compiled and
has no schedule, the scan reports with the switch on and stays silent with it
off, and the compilation of a six pass call stays under the budget. Execution
itself needs a device and is checked in 6.x.

### 7.9 Task 2.4, history ownership

The graph no longer holds history buffers. It keeps the name, the description and
the buffer count of a history resource, plus a pointer to the owner, and
`get_history_rid()` asks that owner which buffer a frame number means. The two
scopes of the design then differ only in who owns the buffers and when they
rotate: the viewport history in the render buffer custom data, recreated on
resize; the world history in the feature, rotated once per engine frame.

`read_history(handle, frames_back)` and `write_history(handle)` are ordinary
accesses for the order and the removal, so a pass that writes a history survives
even though nothing in the graph reads it. A history read is exempt from the
read-before-writer report, because it names a past frame rather than this one.

The self-test uses a fake owner that records what it was asked for: a read of two
frames back reaches the owner as two, a read of nine frames back with a three
buffer history reaches it as two, and a pass that only writes a history stays in
the schedule. What is still missing is the device-backed owner and its wiring:
the resize recreation belongs with the render buffer custom data, and the
per-feature rotation with the feature that produces the effect.

### 7.8 Anchors, keep(), and the pool after the second review

| Change | Why |
| --- | --- |
| `StageAnchor` is the eighteen anchors of design decision 5, in the design order | `POST_OPAQUE` now follows `LIGHTING`, which is where the opaque colour is complete: in the deferred path the lighting pass is what fills it, so a pass at that anchor really runs after the colour is finished and before the sky |
| `keep()` moved from the resource to the pass builder | the statement is about a pass, and it is the only way to keep a pass that declares no output. `export_resource()` stays on the graph and is the "not exported" of the removal rule |
| the pool stores no description | a description carries the callback that computes a size, and a callback captured in an earlier call may belong to an object that is gone. The pool keeps the static identity and the size its RID was created at, and every match resolves the size from the description of the current call |
| an entry of another size is freed in the compilation that first resolves the new size | before this, a resize reused the entry because both sides resolved against the current frame, so the frame rendered into a target of the old size and the entry could never be evicted while it was in use |

`pool_resize_self_test` is the new check: two calls, 64x64 then 128x128, and it
asserts that the second call sees a target of the new size, that the pool holds
the same number of entries, and that the new entry starts at generation one.
The old code fails the first assertion, which is exactly the resize defect.

Known cost, recorded for 2.11: the generation only grows, so a frame that
alternates between two shapes creates a fresh set of `(RID, generation)` keys on
every call and nothing evicts the old ones. The caches have to own that eviction.

The two `BaseColor` labels were renamed afterwards: the profile stage is
`Record Scene Passes`, because it covers the recording of every surface pass of
the frame and the deferred path records inside it too, and the draw command
label is `CR: Fallback And Editor Overlay`. The benchmark tool, the required
stage list of its script and the assertion of its test moved in the same commit,
which a benchmark run with `status=success` confirms.

### 7.7 Review fixes of 2.3

The review of 2.3 found defects that the self-tests did not reach. Fixed in this
pass, each with the test that now covers it:

| Defect | Fix | Covered by |
| --- | --- | --- |
| `reset()` freed every pooled RID, so a warm frame allocated again and no cache could hit | `reset()` only clears the records; `release()` frees the pool, and the destructor calls it | `pool_persistence` |
| The generation advanced per assignment, which made a stable frame miss its cache | the entry records its owner, the generation advances only when the owner changes | `pool_persistence`, `pool` |
| `get_texture_rid()` before the compilation built a throwaway texture and silently returned a different RID than the passes got | a transient has no RID before `compile()`; the call is an error | code path only; it needs a device, so it is not in the self-tests |
| the cycle report named every pass that was still unscheduled, including the ones waiting behind the cycle | the report walks the dependency chain and names only the passes on the cycle | `cycle`, which now also asserts that a downstream pass is not named |
| `optional` reads were reported as a read with no writer | an optional read binds a default, so it is skipped by that report | not asserted; 5.2 adds the default binding |
| a history that grew its buffer count indexed past the buffers it had | the buffers are created until the count is met | code path only |
| a pass a feature decided not to add had no way to say so | `skip_pass(name, anchor, reason)` and the compilation appends it to the removed list with that reason | `skipped` |
| `BufferDesc::frame_slots` was never read | removed | compiler |
| the include guard of `clustered_shading_strategy.h` still said `BASE_COLOR` | renamed | compiler |
| the README still listed the three headers the extraction deleted | file layout updated | reading |

Two review findings stay open on purpose, because they are decisions rather than
defects:

- The anchor list is short of decision 5 and `POST_OPAQUE` sits before
  `LIGHTING`, while the spec says a pass at `POST_OPAQUE` runs after the opaque
  colour is complete. The list has to be settled before 6.x, not patched locally.
- The executor and the record-time undeclared-access report belong to one task,
  because the report needs a pass that actually records.

`keep()` stays resource level for now: making it a pass statement changes the
`PassBuilder` surface and the dump wording, which is a design decision.

Nothing else in the review was touched.

### 7.6 Task 2.3, compilation

`compile()` turns the authored passes into a schedule and is the only place that
decides the order. Six self-tests cover it, and all six pass:

| Check | What it proves |
| --- | --- |
| cull | a producer nobody reads is removed; a kept resource keeps its producer; an `UNSAFE` pass always survives; the schedule is the four remaining passes |
| order | an edge reorders two passes of one anchor (`Second` before `First`); the anchor order is kept; two more declarations leave the order untouched |
| edge | an edge to a later anchor is refused, the report names both passes and says the anchor is later |
| cycle | two passes of one anchor that name each other are refused with both names |
| validation | a read before its writer, a transient nobody writes and a resource with two writers are reported, and the order does not move |
| pool | two transients with the same description and disjoint lifetimes share one pooled resource, the generation advances, and an overlapping one gets its own |

Two implementation notes that the next tasks depend on:

- `ResourceRecord::last_use` starts at zero, not at `UINT32_MAX`. It is built
  with `MAX`, so a `UINT32_MAX` sentinel would win over every real position and
  every lifetime would look empty. The first run of the pool test failed exactly
  that way, with `a[0,-1]`.
- One reverse sweep is exact for the removal because the final order is total and
  every edge points forward in it. The sweep therefore needs no fixpoint loop,
  which is what section 5.3 claims and what the cull test exercises.

Pipeline identities change once here, in 1.4, because the shader text now comes
from the generated header. 1.4b changes them a second time for the four shaders
whose text it rewrites.
