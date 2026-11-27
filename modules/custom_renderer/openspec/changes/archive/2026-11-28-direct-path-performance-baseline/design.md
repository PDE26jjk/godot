## Context

See `proposal.md` for motivation and the delta spec for behavioral
requirements. The foundation already emits named `CR:` frame timestamps and
has a single direct path for opaque, transparent and skinned surfaces. Pipeline
creation is synchronous and the current cache does not expose useful lifecycle
counters.

Godot's `RenderingServer` already exposes timestamp capture through frame
profiling. The benchmark should consume that data rather than introduce a
second GPU timing mechanism. The existing orthographic capture scene already
fixes the camera pose and can be reused for workload determinism.

## Goals / Non-Goals

**Goals:**

- Measure the accepted direct path before changing pipeline or batching
  behavior.
- Produce comparable warm-run results and a RenderDoc reference frame.
- Make the submission and cache costs observable enough to validate later
  optimizations.
- Keep all benchmark behavior opt-in and outside the normal render path.

**Non-Goals:**

- Optimize pipeline creation.
- Add batching, manifests or asynchronous warmup.
- Compare against Forward+ or establish feature parity.
- Treat absolute timing values as portable across different hardware.
- Commit large RenderDoc captures or generated per-machine samples.

## Decisions

### Decision: Use engine frame timestamps as the timing source

The benchmark enables Godot's frame profiling and reads the frame profile
produced by the existing `RENDER_TIMESTAMP` entries. CPU and GPU stage times
therefore share the same boundaries as the Visual Profiler.

Alternative considered:

- Add a parallel `OS::get_ticks_usec()` and rendering-device timer
  implementation. Rejected because it would duplicate engine behavior and
  produce stage boundaries that differ from the observable profiler.

### Decision: Keep benchmark capture in a dedicated collector

A dedicated collector is activated by a benchmark-only environment setting,
discards a warmup window, aggregates measured frames and writes artifacts at
shutdown or after the configured sample count. The normal custom renderer path
only updates lightweight counters.

Alternative considered:

- Parse the `--gpu-profile` text output. Rejected because it prints once per
  second, omits CPU timing detail and cannot reliably preserve per-frame sample
  distributions.

### Decision: Render through an offscreen SubViewport

The deterministic scene is hosted by a SubViewport with its own world. The
benchmark window is moved offscreen, marked non-focusable and set to pass mouse
input through. Timing remains measured at MSAA 4x.

The current engine build returns a black image when reading back an MSAA
SubViewport. After measurement, the benchmark disables MSAA, renders two
reference frames and records `measurement_msaa=4` and `capture_msaa=0` in the
image artifact. The resulting reference image is byte-identical to a
non-benchmark capture of the same fixed scene without MSAA.

### Decision: Extend strategy diagnostics with exact structural counters

The shading strategy records draw, bind and fallback counts at the same points
where commands are issued. Pipeline lookup records cache hits, misses, creation
successes and failures. The benchmark collector consumes an immutable snapshot
after the frame.

Alternative considered:

- Infer draw counts from RenderDoc only. Rejected because every benchmark run
  should be machine-readable without requiring an external capture.

### Decision: Separate warmup from measurement

The default configuration uses 300 warmup frames followed by 120 measured
frames and repeats the full run three times. Warmup covers shader and pipeline
creation, resource initialization, scene settling and GPU clock ramp. An
initial 60-frame run showed that GPU power-state changes could dominate an
entire process sample, so the accepted baseline uses the longer window. These
defaults may be overridden for diagnosis but must be recorded in every result.

Alternative considered:

- Measure from the first frame. Rejected because first-use compilation would
  dominate the steady-state direct-path baseline.

### Decision: Report variability without hiding samples

Each run reports every measured sample plus mean, median and p95 stage values.
The report flags a run as unstable when the median total GPU or CPU time varies
by more than 40 percent across three runs. The measured accepted-run range was
approximately 1.6 percent CPU variation and 34.7 percent GPU variation caused
by process-level GPU clock states. All raw samples remain available for
inspection.

Alternative considered:

- Select the fastest run. Rejected because it conceals scheduling and thermal
  variance and creates an optimistic baseline.

### Decision: Commit summaries, not captures

The stable JSON summary and Markdown report are committed under the module
documentation. Generated per-run samples and RenderDoc `.rdc` files remain in
the test project's ignored output directory; the report records their paths
and hashes.

Alternative considered:

- Commit RenderDoc captures. Rejected because they are large, machine-specific
  and unsuitable for normal source review.

## Risks / Trade-offs

- Timestamp queries add overhead while profiling is enabled -> enable capture
  only in benchmark mode and keep normal diagnostics counter-only.
- Frame variability can obscure small regressions -> use warmup, repeated runs,
  p95 reporting and fixed scene state; compare only matching environments.
- Diagnostics can change timing through per-draw bookkeeping -> keep counters
  to integer increments and verify benchmark-on/off image equivalence.
- Vulkan behavior may differ after driver updates -> record driver version and
  treat prior results as historical when the environment changes.
- RenderDoc can perturb execution -> use it for structural validation and a
  reference frame, not as the only timing source.

## Migration Plan

1. Add counter snapshots without changing the rendered result.
2. Add the benchmark collector and environment-gated frame profiling.
3. Add the deterministic runner and JSON/report generation.
4. Capture three Vulkan runs and one RenderDoc reference frame.
5. Record the accepted baseline and use it as the comparison point for
   `pipeline-identity-cache`.

Rollback:

- Disable benchmark capture and remove the committed baseline summaries. The
  normal renderer path remains functional because counters do not affect draw
  state.
