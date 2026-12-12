import assert from "node:assert/strict";
import test from "node:test";

import {
  assessStability,
  buildComparableSignature,
  buildMarkdownSummary,
  buildProcessArguments,
  graphBudget,
  mean,
  median,
  normalizeConfig,
  parseArguments,
  percentile,
  structuralCountersEqual,
  variationPercent,
} from "./run_direct_path_benchmark.mjs";

const BASE_CONFIG = {
  renderer_method: "custom_clustered",
  rendering_driver: "vulkan",
  viewport: [1280, 720],
  msaa: 4,
  warmup_frames: 300,
  measured_frames: 120,
  repeat_count: 3,
  unstable_threshold_percent: 40,
  timeout_seconds: 300,
  scene: "res://tests/direct_path_benchmark.tscn",
};

function createRun(cpuMedian, gpuMedian, counters = { visible_surfaces: 1977 }) {
  return {
    engine: { version: "4.8.beta", hash: "abc" },
    hardware: {
      gpu_vendor: "Vendor",
      gpu: "GPU",
      graphics_api: "Vulkan",
      graphics_api_version: "1.3",
    },
    scene: { identifier: "orthographic-1/main.tscn", hash_md5: "scene" },
    config: {
      renderer_method: "custom_clustered",
      rendering_driver: "vulkan",
      viewport: [1280, 720],
      msaa: 4,
      warmup_frames: 300,
      measured_frames: 120,
    },
    summary: {
      total_cpu: { median_msec: cpuMedian, p95_msec: cpuMedian + 1 },
      total_gpu: { median_msec: gpuMedian, p95_msec: gpuMedian + 1 },
      structural_counters: counters,
      stages: {
        "Scene Setup": { cpu: { median_msec: 1 }, gpu: { median_msec: 0.1 } },
        "Record Scene Passes": { cpu: { median_msec: 5 }, gpu: { median_msec: 4 } },
      },
    },
    artifacts: { image: { path: "run.png", hash_md5: "image" } },
  };
}

test("argument parsing supports space and equals forms", () => {
  assert.deepEqual(parseArguments(["--runs", "2", "--msaa=8"]), { runs: "2", msaa: "8" });
});

test("configuration uses defaults and command-line overrides", () => {
  const defaults = normalizeConfig(BASE_CONFIG);
  assert.deepEqual(defaults.viewport, [1280, 720]);
  assert.equal(defaults.warmup_frames, 300);
  assert.equal(defaults.measured_frames, 120);

  const overridden = normalizeConfig(BASE_CONFIG, {
    width: "1920",
    height: "1080",
    runs: "5",
    warmup: "10",
    frames: "30",
    msaa: "2",
  });
  assert.deepEqual(overridden.viewport, [1920, 1080]);
  assert.equal(overridden.repeat_count, 5);
  assert.equal(overridden.warmup_frames, 10);
  assert.equal(overridden.measured_frames, 30);
  assert.equal(overridden.msaa, 2);
});

test("configuration rejects unsupported renderer and MSAA", () => {
  assert.throws(() => normalizeConfig({ ...BASE_CONFIG, renderer_method: "forward_plus" }));
  assert.throws(() => normalizeConfig({ ...BASE_CONFIG, msaa: 3 }));
});

test("summary statistics are deterministic", () => {
  const values = [1, 2, 3, 4, 100];
  assert.equal(mean(values), 22);
  assert.equal(median(values), 3);
  assert.equal(percentile(values, 0.95), 100);
  assert.equal(variationPercent([10, 10, 10]), 0);
});

test("stability uses total median variation", () => {
  assert.equal(assessStability([
    createRun(10, 5),
    createRun(10.5, 5.2),
    createRun(10.2, 5.1),
  ], 15).state, "stable");
  assert.equal(assessStability([
    createRun(10, 5),
    createRun(20, 5),
    createRun(10, 5),
  ], 15).state, "unstable");
});

test("comparability includes environment and benchmark configuration", () => {
  const first = createRun(10, 5);
  const second = createRun(12, 6);
  assert.equal(buildComparableSignature(first), buildComparableSignature(second));

  const mismatch = createRun(12, 6);
  mismatch.config.msaa = 8;
  assert.notEqual(buildComparableSignature(first), buildComparableSignature(mismatch));
});

test("graph budget pairs declaration and compilation on each individual frame", () => {
  const sample = (declare, compile) => ({
    counters: { frame_graph_declare_usec: declare, frame_graph_compile_usec: compile },
  });
  assert.equal(graphBudget([{ samples: [{ counters: {} }] }]), null);
  const runs = [{ samples: [sample(90, 10), sample(10, 90)] }];
  assert.equal(graphBudget(runs).passed, true);
  runs.push({ samples: [sample(99, 2)] });
  assert.deepEqual(graphBudget(runs), {
    samples: 3, median_usec: 100, p95_usec: 101, max_usec: 101,
    budget_usec: 100, over_budget_frames: 1, run_p95_usec: [100, 101], strict_passed: false, passed: false,
  });
});

test("a long frame stays visible even when p95 passes", () => {
  const samples = Array.from({ length: 20 }, (_, i) => ({
    counters: { frame_graph_declare_usec: i === 19 ? 200 : 50, frame_graph_compile_usec: 10 },
  }));
  const budget = graphBudget([{ samples }]);
  assert.equal(budget.passed, true);
  assert.equal(budget.strict_passed, false);
  assert.equal(budget.max_usec, 210);
  assert.equal(graphBudget([{ samples }, { samples: [] }]), null);
  assert.equal(graphBudget([{ samples }, { samples: [samples[19]] }]).passed, false);
});

test("requested renderer features participate in comparability", () => {
  const run = createRun(10, 5);
  const other = { ...run, requested_features: { GODOT_RD_ASYNC_COMPUTE: true } };
  assert.notEqual(buildComparableSignature(run), buildComparableSignature(other));
});

test("structural counters must match exactly", () => {
  assert.equal(structuralCountersEqual([
    createRun(10, 5),
    createRun(11, 6),
  ]), true);
  assert.equal(structuralCountersEqual([
    createRun(10, 5),
    createRun(11, 6, { visible_surfaces: 1976 }),
  ]), false);
});

test("process arguments keep the benchmark window offscreen and unthrottled", () => {
  const args = buildProcessArguments(BASE_CONFIG, "R:/project", {});
  assert.ok(args.includes("-32000,-32000"));
  assert.ok(args.includes("--disable-vsync"));
  assert.ok(args.includes("1280x720"));
  assert.ok(args.includes("--rendering-method"));
  assert.ok(args.includes("custom_clustered"));
  assert.equal(args.at(-1), "res://tests/direct_path_benchmark.tscn");
});

test("markdown summary exposes stability and dominant stages", () => {
  const markdown = buildMarkdownSummary({
    status: "success",
    comparability: { comparable: true },
    structural_counters_identical: true,
    stability: {
      state: "stable",
      cpu_variation_percent: 1,
      gpu_variation_percent: 2,
    },
    dominant: {
      cpu: { name: "Record Scene Passes", median_msec: 5 },
      gpu: { name: "Record Scene Passes", median_msec: 4 },
    },
    runs: [createRun(10, 5)],
  });
  assert.match(markdown, /Stability: `stable`/);
  assert.match(markdown, /Record Scene Passes/);
});
