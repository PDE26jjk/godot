#!/usr/bin/env node

import { spawn } from "node:child_process";
import { access, mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

export const REQUIRED_STAGES = [
  "Scene Setup",
  "Initialize Shading Strategy",
  "Collect Draw Items",
  "Sort Draw Items",
  "Resolve Pipelines",
  "Build Indirect Groups",
  "Upload Batching Data",
  "Upload Camera Data",
  "Prepare Complete",
  "Record Scene Passes",
  "Post Process + Tonemap",
  "Scene Complete",
];

const SCRIPT_PATH = fileURLToPath(import.meta.url);
const SCRIPT_DIR = path.dirname(SCRIPT_PATH);
const GODOT_ROOT = path.resolve(SCRIPT_DIR, "../../..");
const DEFAULT_PROJECT = path.resolve(GODOT_ROOT, "../godot_projects/orthographic-1");
const DEFAULT_GODOT = path.join(GODOT_ROOT, "bin", "godot.windows.editor.dev.x86_64.exe");
const DEFAULT_CONFIG = path.join(SCRIPT_DIR, "direct_path_benchmark_config.json");

export function parseArguments(argv) {
  const result = {};
  for (let index = 0; index < argv.length; index++) {
    const argument = argv[index];
    if (argument === "--help" || argument === "-h") {
      result.help = true;
      continue;
    }
    if (!argument.startsWith("--")) {
      throw new Error(`Unexpected argument: ${argument}`);
    }
    const separator = argument.indexOf("=");
    if (separator >= 0) {
      result[argument.slice(2, separator)] = argument.slice(separator + 1);
      continue;
    }
    const key = argument.slice(2);
    const value = argv[index + 1];
    if (value === undefined || value.startsWith("--")) {
      throw new Error(`Missing value for --${key}`);
    }
    result[key] = value;
    index++;
  }
  return result;
}

function parseInteger(value, name) {
  const number = Number(value);
  if (!Number.isInteger(number) || number < 0) {
    throw new Error(`${name} must be a non-negative integer`);
  }
  return number;
}

function parseNumber(value, name) {
  const number = Number(value);
  if (!Number.isFinite(number) || number <= 0) {
    throw new Error(`${name} must be a positive number`);
  }
  return number;
}

function parseNonNegativeNumber(value, name) {
  const number = Number(value);
  if (!Number.isFinite(number) || number < 0) {
    throw new Error(`${name} must be a non-negative number`);
  }
  return number;
}

function parseNumberOrZero(value, name) {
  return parseNonNegativeNumber(value, name);
}

export function normalizeConfig(baseConfig, overrides = {}) {
  const viewport = overrides.width && overrides.height
    ? [parseInteger(overrides.width, "width"), parseInteger(overrides.height, "height")]
    : [...baseConfig.viewport];
  const config = {
    ...baseConfig,
    viewport,
    scene: overrides.scene ?? baseConfig.scene,
    repeat_count: overrides.runs === undefined
      ? parseInteger(baseConfig.repeat_count, "repeat_count")
      : parseInteger(overrides.runs, "runs"),
    warmup_frames: overrides.warmup === undefined
      ? parseInteger(baseConfig.warmup_frames, "warmup_frames")
      : parseInteger(overrides.warmup, "warmup"),
    measured_frames: overrides.frames === undefined
      ? parseInteger(baseConfig.measured_frames, "measured_frames")
      : parseInteger(overrides.frames, "frames"),
    msaa: overrides.msaa === undefined
      ? parseInteger(baseConfig.msaa, "msaa")
      : parseInteger(overrides.msaa, "msaa"),
    unstable_threshold_percent: overrides.threshold === undefined
      ? parseNumber(baseConfig.unstable_threshold_percent, "unstable_threshold_percent")
      : parseNumber(overrides.threshold, "threshold"),
    timeout_seconds: overrides.timeout === undefined
      ? parseNumber(baseConfig.timeout_seconds, "timeout_seconds")
      : parseNumber(overrides.timeout, "timeout"),
    camera_rotation_degrees_per_second: overrides["camera-rotation-dps"] === undefined
      ? parseNonNegativeNumber(
        process.env.CUSTOM_RENDERER_BENCHMARK_CAMERA_ROTATION_DPS ?? 0,
        "camera_rotation_degrees_per_second",
      )
      : parseNonNegativeNumber(overrides["camera-rotation-dps"], "camera_rotation_degrees_per_second"),
    camera_start_yaw_degrees: overrides["camera-start-yaw"] === undefined
      ? parseNumberOrZero(
        process.env.CUSTOM_RENDERER_BENCHMARK_CAMERA_START_YAW ?? 0,
        "camera_start_yaw_degrees",
      )
      : parseNumberOrZero(overrides["camera-start-yaw"], "camera_start_yaw_degrees"),
  };

  if (config.repeat_count < 1) {
    throw new Error("repeat_count must be at least one");
  }
  if (config.measured_frames < 1) {
    throw new Error("measured_frames must be at least one");
  }
  if (config.viewport.length !== 2 || config.viewport.some((value) => value < 1)) {
    throw new Error("viewport must contain two positive integers");
  }
  if (![0, 2, 4, 8].includes(config.msaa)) {
    throw new Error("msaa must be 0, 2, 4 or 8");
  }
  if (config.renderer_method !== "custom_clustered") {
    throw new Error("The direct-path baseline requires custom_clustered");
  }
  if (config.rendering_driver !== "vulkan") {
    throw new Error("The direct-path baseline requires Vulkan");
  }
  return config;
}

export function mean(values) {
  return values.reduce((sum, value) => sum + value, 0) / values.length;
}

export function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  const middle = Math.floor(sorted.length / 2);
  return sorted.length % 2 === 0
    ? (sorted[middle - 1] + sorted[middle]) * 0.5
    : sorted[middle];
}

export function percentile(values, fraction) {
  const sorted = [...values].sort((a, b) => a - b);
  const index = Math.max(0, Math.min(sorted.length - 1, Math.ceil(sorted.length * fraction) - 1));
  return sorted[index];
}

export function variationPercent(values) {
  if (values.length < 2) {
    return 0;
  }
  const average = mean(values);
  if (average === 0) {
    return 0;
  }
  return ((Math.max(...values) - Math.min(...values)) / average) * 100;
}

export function buildComparableSignature(run) {
  return JSON.stringify({
    engine_version: run.engine.version,
    engine_hash: run.engine.hash,
    gpu_vendor: run.hardware.gpu_vendor,
    gpu: run.hardware.gpu,
    graphics_api: run.hardware.graphics_api,
    graphics_api_version: run.hardware.graphics_api_version,
    scene: run.scene.identifier,
    scene_hash: run.scene.hash_md5,
    renderer_method: run.config.renderer_method,
    rendering_driver: run.config.rendering_driver,
    viewport: run.config.viewport,
    msaa: run.config.msaa,
    warmup_frames: run.config.warmup_frames,
    measured_frames: run.config.measured_frames,
    requested_features: run.requested_features ?? {},
  });
}

function stableValue(value) {
  if (Array.isArray(value)) {
    return value.map(stableValue);
  }
  if (value && typeof value === "object") {
    return Object.fromEntries(Object.keys(value).sort().map((key) => [key, stableValue(value[key])]));
  }
  return value;
}

export function structuralCountersEqual(runs) {
  if (runs.length === 0) {
    return true;
  }
  const reference = JSON.stringify(stableValue(runs[0].summary.structural_counters));
  return runs.every((run) => JSON.stringify(stableValue(run.summary.structural_counters)) === reference);
}

export function assessStability(runs, thresholdPercent) {
  const cpuMedians = runs.map((run) => run.summary.total_cpu.median_msec);
  const gpuMedians = runs.map((run) => run.summary.total_gpu.median_msec);
  const cpuVariation = variationPercent(cpuMedians);
  const gpuVariation = variationPercent(gpuMedians);
  return {
    state: cpuVariation <= thresholdPercent && gpuVariation <= thresholdPercent ? "stable" : "unstable",
    threshold_percent: thresholdPercent,
    cpu_variation_percent: cpuVariation,
    gpu_variation_percent: gpuVariation,
    cpu_medians_msec: cpuMedians,
    gpu_medians_msec: gpuMedians,
  };
}

export function findDominantStage(runs, metric) {
  const totals = new Map();
  for (const run of runs) {
    for (const [name, stage] of Object.entries(run.summary.stages)) {
      totals.set(name, (totals.get(name) ?? 0) + stage[metric].median_msec);
    }
  }
  let dominant = { name: "unavailable", median_msec: 0 };
  for (const [name, total] of totals.entries()) {
    const value = total / runs.length;
    if (value > dominant.median_msec) {
      dominant = { name, median_msec: value };
    }
  }
  return dominant;
}

export function graphBudget(runs) {
  if (runs.some((run) => !run.samples?.length)) return null;
  const samples = runs.flatMap((run) => run.samples);
  if (!samples.length) return null;
  const times = [];
  for (const { counters } of samples) {
    const declare = counters?.frame_graph_declare_usec;
    const compile = counters?.frame_graph_compile_usec;
    if (!Number.isFinite(declare) || !Number.isFinite(compile) || declare < 0 || compile < 0) return null;
    times.push(declare + compile);
  }
  const limit = 100;
  const over = times.filter((time) => time > limit).length;
  const runP95 = runs.map((run) => percentile(run.samples.map(({ counters }) =>
    counters.frame_graph_declare_usec + counters.frame_graph_compile_usec), 0.95));
  return {
    samples: times.length,
    median_usec: median(times),
    p95_usec: percentile(times, 0.95),
    max_usec: Math.max(...times),
    budget_usec: limit,
    over_budget_frames: over,
    run_p95_usec: runP95,
    strict_passed: over === 0,
    passed: runP95.every((time) => time <= limit),
  };
}

export function buildAggregate(runs, config, comparable, countersEqual, stability) {
  const status = comparable && countersEqual
    ? (stability.state === "stable" ? "success" : "unstable")
    : "failed";
  return {
    schema_version: 1,
    status,
    timestamp: new Date().toISOString(),
    config,
    comparability: {
      comparable,
      signatures: runs.map(buildComparableSignature),
    },
    requested_features: runs[0]?.requested_features ?? {},
    structural_counters_identical: countersEqual,
    frame_graph_budget: graphBudget(runs),
    stability,
    dominant: {
      cpu: findDominantStage(runs, "cpu"),
      gpu: findDominantStage(runs, "gpu"),
    },
    runs: runs.map((run, index) => ({
      index: index + 1,
      engine: run.engine,
      hardware: run.hardware,
      scene: run.scene,
      summary: run.summary,
      artifacts: run.artifacts,
    })),
  };
}

export function buildMarkdownSummary(aggregate) {
  const lines = [
    "# Direct Path Performance Baseline",
    "",
    `- Status: \`${aggregate.status}\``,
    `- Comparable runs: \`${aggregate.comparability.comparable}\``,
    `- Structural counters identical: \`${aggregate.structural_counters_identical}\``,
    `- Stability: \`${aggregate.stability.state}\``,
    `- CPU variation: ${aggregate.stability.cpu_variation_percent.toFixed(2)}%`,
    `- GPU variation: ${aggregate.stability.gpu_variation_percent.toFixed(2)}%`,
    `- Dominant CPU stage: \`${aggregate.dominant.cpu.name}\` (${aggregate.dominant.cpu.median_msec.toFixed(3)} ms median)`,
    `- Dominant GPU stage: \`${aggregate.dominant.gpu.name}\` (${aggregate.dominant.gpu.median_msec.toFixed(3)} ms median)`,
    "",
    "## Runs",
    "",
    "| Run | CPU median | CPU p95 | GPU median | GPU p95 |",
    "|---:|---:|---:|---:|---:|",
  ];
  for (const run of aggregate.runs) {
    lines.push(
      `| ${run.index} | ${run.summary.total_cpu.median_msec.toFixed(3)} ms | ` +
      `${run.summary.total_cpu.p95_msec.toFixed(3)} ms | ` +
      `${run.summary.total_gpu.median_msec.toFixed(3)} ms | ` +
      `${run.summary.total_gpu.p95_msec.toFixed(3)} ms |`,
    );
  }
  const graph = aggregate.frame_graph_budget;
  if (graph) {
    lines.push(
      "",
      "## Frame Graph Declaration and Compilation",
      "",
      "- Median " + graph.median_usec + " us, p95 " + graph.p95_usec + " us, maximum " + graph.max_usec + " us.",
      "- " + graph.over_budget_frames + " of " + graph.samples + " frames exceeded " + graph.budget_usec + " us.",
      "- Strict per-frame ceiling " + (graph.strict_passed ? "passed" : "failed") + ".",
      "- Per-run p95 (" + graph.run_p95_usec.join(", ") + " us) " + (graph.passed ? "passed" : "failed") + ".",
    );
  }
  lines.push(
    "",
    "## Structural Counters",
    "",
    "```json",
    JSON.stringify(aggregate.runs[0]?.summary.structural_counters ?? {}, null, 2),
    "```",
    "",
  );
  return lines.join("\n");
}

export function buildProcessArguments(config, project, absoluteOutputs) {
  return [
    "--path", project,
    "--rendering-method", config.renderer_method,
    "--rendering-driver", config.rendering_driver,
    "--resolution", `${config.viewport[0]}x${config.viewport[1]}`,
    "--position", "-32000,-32000",
    "--disable-vsync",
    "--audio-driver", "Dummy",
    config.scene,
  ];
}

function buildEnvironment(config, absoluteOutputs, runIndex) {
  return {
    ...process.env,
    CUSTOM_RENDERER_BENCHMARK: "1",
    CUSTOM_RENDERER_STRATEGY: "base_color",
    CUSTOM_RENDERER_BENCHMARK_RENDERER: config.renderer_method,
    CUSTOM_RENDERER_BENCHMARK_DRIVER: config.rendering_driver,
    CUSTOM_RENDERER_BENCHMARK_SCENE_ID: config.scene_identifier,
    CUSTOM_RENDERER_BENCHMARK_MAIN_SCENE: config.main_scene_path,
    CUSTOM_RENDERER_BENCHMARK_VIEWPORT: config.benchmark_viewport_path,
    CUSTOM_RENDERER_BENCHMARK_CAMERA: config.camera_path,
    CUSTOM_RENDERER_BENCHMARK_ANIMATION: config.animation_path,
    CUSTOM_RENDERER_BENCHMARK_WIDTH: String(config.viewport[0]),
    CUSTOM_RENDERER_BENCHMARK_HEIGHT: String(config.viewport[1]),
    CUSTOM_RENDERER_BENCHMARK_MSAA: String(config.msaa),
    CUSTOM_RENDERER_BENCHMARK_WARMUP: String(config.warmup_frames),
    CUSTOM_RENDERER_BENCHMARK_FRAMES: String(config.measured_frames),
    CUSTOM_RENDERER_BENCHMARK_REPEATS: String(config.repeat_count),
    CUSTOM_RENDERER_BENCHMARK_UNSTABLE_PERCENT: String(config.unstable_threshold_percent),
    CUSTOM_RENDERER_BENCHMARK_CAMERA_ROTATION_DPS: String(config.camera_rotation_degrees_per_second),
    CUSTOM_RENDERER_BENCHMARK_CAMERA_START_YAW: String(config.camera_start_yaw_degrees),
    CUSTOM_RENDERER_BENCHMARK_OUTPUT_JSON: absoluteOutputs.json.replaceAll("\\", "/"),
    CUSTOM_RENDERER_BENCHMARK_OUTPUT_REPORT: absoluteOutputs.report.replaceAll("\\", "/"),
    CUSTOM_RENDERER_BENCHMARK_OUTPUT_IMAGE: absoluteOutputs.image.replaceAll("\\", "/"),
    CUSTOM_RENDERER_BENCHMARK_RUN_INDEX: String(runIndex),
    CUSTOM_RENDERER_BENCHMARK_RUN_ID: `run-${String(runIndex).padStart(2, "0")}`,
  };
}

async function writeAtomic(filePath, content) {
  const temporaryPath = `${filePath}.tmp`;
  await mkdir(path.dirname(filePath), { recursive: true });
  await writeFile(temporaryPath, content, "utf8");
  await rm(filePath, { force: true });
  await rename(temporaryPath, filePath);
}

function validateRun(run, config) {
  if (run.schema_version !== 1 || run.status !== "success") {
    throw new Error("Benchmark result schema/status is invalid");
  }
  if (!Array.isArray(run.samples) || run.samples.length !== config.measured_frames) {
    throw new Error(`Benchmark returned ${run.samples?.length ?? 0} samples instead of ${config.measured_frames}`);
  }
  if (config.camera_rotation_degrees_per_second === 0) {
    const firstStages = Object.keys(run.samples[0]?.stages ?? {});
    for (const stage of REQUIRED_STAGES) {
      if (!firstStages.includes(stage)) {
        throw new Error(`Benchmark result is missing stage ${stage}`);
      }
    }
  }
  if (run.config.viewport[0] !== config.viewport[0] || run.config.viewport[1] !== config.viewport[1]) {
    throw new Error("Benchmark result viewport does not match the effective configuration");
  }
  if (run.config.msaa !== config.msaa) {
    throw new Error("Benchmark result MSAA does not match the effective configuration");
  }
}

function runProcess(command, args, environment, timeoutSeconds, logPath) {
  return new Promise((resolve, reject) => {
    const child = spawn(command, args, {
      windowsHide: true,
      env: environment,
      stdio: ["ignore", "pipe", "pipe"],
    });
    let stdout = "";
    let stderr = "";
    let settled = false;
    const timer = setTimeout(() => {
      if (settled) {
        return;
      }
      settled = true;
      if (process.platform === "win32") {
        spawn("taskkill", ["/pid", String(child.pid), "/T", "/F"], { windowsHide: true });
      } else {
        child.kill("SIGKILL");
      }
      reject(new Error(`Benchmark timed out after ${timeoutSeconds} seconds`));
    }, timeoutSeconds * 1000);

    child.stdout.on("data", (chunk) => {
      stdout += chunk.toString();
    });
    child.stderr.on("data", (chunk) => {
      stderr += chunk.toString();
    });
    child.on("error", (error) => {
      if (settled) {
        return;
      }
      settled = true;
      clearTimeout(timer);
      reject(error);
    });
    child.on("close", async (code) => {
      if (settled) {
        return;
      }
      settled = true;
      clearTimeout(timer);
      await writeAtomic(logPath, `${stdout}\n--- STDERR ---\n${stderr}`);
      if (code !== 0) {
        reject(new Error(`Benchmark process exited with ${code}; see ${logPath}`));
        return;
      }
      resolve();
    });
  });
}

function outputPaths(outputDirectory, runIndex) {
  const runId = `run-${String(runIndex).padStart(2, "0")}`;
  return {
    json: path.join(outputDirectory, `${runId}.json`),
    report: path.join(outputDirectory, `${runId}.md`),
    image: path.join(outputDirectory, `${runId}.png`),
    log: path.join(outputDirectory, `${runId}.log`),
  };
}

async function runBenchmark(options) {
  const baseConfig = JSON.parse(await readFile(options.configPath, "utf8"));
  const config = normalizeConfig(baseConfig, options.overrides);
  const project = path.resolve(options.project);
  const outputDirectory = options.output
    ? path.resolve(options.output)
    : path.join(project, config.output_directory.replace(/^res:\/\//, ""));
  await mkdir(outputDirectory, { recursive: true });

  const runs = [];
  for (let runIndex = 1; runIndex <= config.repeat_count; runIndex++) {
    const paths = outputPaths(outputDirectory, runIndex);
    console.log(`[benchmark] run ${runIndex}/${config.repeat_count}`);
    await runProcess(
      path.resolve(options.godot),
      buildProcessArguments(config, project, paths),
      buildEnvironment(config, paths, runIndex),
      config.timeout_seconds,
      paths.log,
    );
    const run = JSON.parse(await readFile(paths.json, "utf8"));
    validateRun(run, config);
    await access(run.artifacts.image.path);
    run.requested_features = Object.fromEntries([
      "GODOT_RD_ASYNC_COMPUTE", "GODOT_RD_PARALLEL_RECORDING", "GODOT_RD_MESH_SHADER",
      "CUSTOM_RENDERER_ASYNC_CLUSTERS", "CUSTOM_RENDERER_MESH_SURFACES",
      "CUSTOM_RENDERER_INDEXED_MATERIALS", "CUSTOM_RENDERER_ALIAS_STORAGE",
      "CUSTOM_RENDERER_TEMPORAL_STAND_IN", "CUSTOM_RENDERER_GRAPH_VALIDATE",
    ].map((key) => [key, process.env[key] === "1"]));
    runs.push(run);
  }

  const signatures = runs.map(buildComparableSignature);
  const comparable = signatures.every((signature) => signature === signatures[0]);
  const countersEqual = structuralCountersEqual(runs);
  const stability = assessStability(runs, config.unstable_threshold_percent);
  const aggregate = buildAggregate(runs, config, comparable, countersEqual, stability);
  const summaryJsonPath = path.join(outputDirectory, "direct_path_baseline_summary.json");
  const summaryMarkdownPath = path.join(outputDirectory, "direct_path_baseline.md");
  await writeAtomic(summaryJsonPath, `${JSON.stringify(aggregate, null, 2)}\n`);
  await writeAtomic(summaryMarkdownPath, `${buildMarkdownSummary(aggregate)}\n`);

  console.log(`[benchmark] summary: ${summaryJsonPath}`);
  console.log(`[benchmark] report: ${summaryMarkdownPath}`);
  console.log(`[benchmark] status=${aggregate.status} comparable=${comparable} structural=${countersEqual} stability=${stability.state}`);
  if (!comparable || !countersEqual) {
    process.exitCode = 3;
  }
}

function printHelp() {
  console.log(`Usage: node run_direct_path_benchmark.mjs [options]

Options:
  --project <path>     Godot project path
  --godot <path>       Godot executable path
  --config <path>      Benchmark JSON configuration
  --output <path>      Output directory
  --scene <path>       Benchmark scene resource
  --runs <count>       Number of repeated runs
  --warmup <count>     Warmup frame count
  --frames <count>     Measured frame count
  --width <pixels>     Viewport width
  --height <pixels>    Viewport height
  --msaa <0|2|4|8>     MSAA level
  --threshold <percent> Stability threshold
  --camera-rotation-dps <degrees> Camera rotation after warmup
  --camera-start-yaw <degrees> Initial camera yaw offset
  --timeout <seconds>  Per-run timeout
`);
}

export async function main(argv = process.argv.slice(2)) {
  const overrides = parseArguments(argv);
  if (overrides.help) {
    printHelp();
    return;
  }
  await runBenchmark({
    project: overrides.project ?? DEFAULT_PROJECT,
    godot: overrides.godot ?? DEFAULT_GODOT,
    configPath: overrides.config ?? DEFAULT_CONFIG,
    output: overrides.output,
    overrides,
  });
}

if (process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href) {
  main().catch((error) => {
    console.error(`[benchmark] ERROR: ${error.message}`);
    process.exitCode = 2;
  });
}
