## 1. Benchmark Configuration

- [x] 1.1 Add a benchmark configuration object for software renderer, driver,
  viewport, MSAA, warmup frame count, measured frame count, repeat count,
  unstable threshold and output paths, and verify defaults and overrides with a
  focused test
- [x] 1.2 Validate that benchmark mode is running with `custom_base_color` on
  Vulkan and emit an explicit failure result when the requested backend or
  renderer is unavailable
- [x] 1.3 Record the forced orthographic scene, fixed camera pose, viewport
  size and disabled animation dependency in the benchmark configuration and
  verify the generated result contains the effective values

## 2. Structural Counters

- [x] 2.1 Add per-frame counters for visible surfaces, opaque draws, transparent
  draws, skinned draws and direct fallback draws and verify the orthographic
  scene reports the accepted direct-path counts
- [x] 2.2 Add per-frame counters for pipeline binds, material binds and
  vertex-array binds and verify they increment once per issued draw
- [x] 2.3 Add pipeline cache hit, miss, creation-success, creation-failure and
  active-entry counters and verify a known lookup sequence produces the
  expected values
- [x] 2.4 Expose an immutable counters snapshot to the benchmark collector and
  verify normal rendering remains functional when benchmark capture is disabled

## 3. Frame Timing Collector

- [x] 3.1 Enable RenderingServer frame profiling only while benchmark capture is
  active and verify normal runs do not request timestamp queries
- [x] 3.2 Collect CPU and GPU samples for every `CR:` frame-profile stage after
  `frame_post_draw` and verify all required stages appear in one measured frame
- [x] 3.3 Discard the configured warmup window before measurement and verify
  first-use shader and pipeline setup are absent from the measured samples
- [x] 3.4 Compute mean, median and p95 for each stage and total frame time and
  verify the calculations against deterministic fixed sample data
- [x] 3.5 Mark results unstable when median total CPU or GPU time varies by more
  than 15 percent across three runs and verify all samples remain present

## 4. Result Artifacts

- [x] 4.1 Define a versioned benchmark JSON schema containing engine build, GPU,
  driver, scene hash, effective configuration, samples, summaries, counters and
  stability state
- [x] 4.2 Write JSON atomically and emit a concise Markdown report identifying
  dominant stages, structural counts and stability problems
- [x] 4.3 Verify incomplete, unsupported and writer-failure paths return
  non-zero status and do not leave a plausible partial result

## 5. Command-Line Runner

- [x] 5.1 Add a command-line benchmark runner that launches the binary without
  Codex MCP, keeps the window off the foreground, runs 60 warmup and 120
  measured frames by default and exits automatically
- [x] 5.2 Run the benchmark three times by default and verify the generated
  summary records per-run results and the cross-run stability decision
- [x] 5.3 Verify structural counters are identical across comparable runs and
  refuse direct timing comparison when engine build, GPU, driver, scene hash,
  viewport, MSAA or renderer configuration differs
- [x] 5.4 Verify a benchmark run exits with code zero only when image capture,
  timing collection, counter collection and report generation all complete

## 6. RenderDoc Reference

- [x] 6.1 Document a command-line RenderDoc capture recipe for the same fixed
  scene and measured frame window without requiring UI automation
- [x] 6.2 Capture one Vulkan reference frame and record its draw-call, pipeline
  state and custom-stage summary together with the external capture path
- [x] 6.3 Verify benchmark mode changes neither the reference image nor the
  structural draw counts used by the RenderDoc summary

## 7. Accepted Baseline

- [x] 7.1 Run the complete benchmark on the target machine and commit the
  versioned JSON summary and Markdown report without committing raw per-run
  samples or RenderDoc capture files
- [x] 7.2 Identify the dominant CPU and GPU direct-path stages and record the
  measured pipeline, draw and state-change costs
- [x] 7.3 Record provisional regression thresholds for pipeline-identity-cache
  comparisons using the observed cross-run variability
- [x] 7.4 Update the module implementation and profiling documentation with the
  benchmark command, artifact schema and accepted baseline
- [x] 7.5 Run `openspec validate direct-path-performance-baseline --strict` and
  verify the change remains structurally valid
