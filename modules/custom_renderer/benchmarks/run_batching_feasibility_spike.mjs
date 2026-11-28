#!/usr/bin/env node

import { spawn } from "node:child_process";
import { access, mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";

const SCRIPT_PATH = fileURLToPath(import.meta.url);
const SCRIPT_DIR = path.dirname(SCRIPT_PATH);
const GODOT_ROOT = path.resolve(SCRIPT_DIR, "../../..");
const DEFAULT_PROJECT = path.resolve(GODOT_ROOT, "../godot_projects/orthographic-1");
const DEFAULT_ENGINE = path.join(GODOT_ROOT, "bin", "godot.windows.editor.dev.x86_64.console.exe");
const DEFAULT_OUTPUT = path.join(
  DEFAULT_PROJECT,
  "renders",
  "benchmarks",
  "batching_feasibility_spike_summary.json",
);

function parseArguments(argv) {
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

function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  const middle = Math.floor(sorted.length / 2);
  return sorted.length % 2 === 0
    ? (sorted[middle - 1] + sorted[middle]) * 0.5
    : sorted[middle];
}

function summarize(values) {
  return {
    min: Math.min(...values),
    median: median(values),
    max: Math.max(...values),
  };
}

async function readJson(filePath) {
  return JSON.parse(await readFile(filePath, "utf8"));
}

async function writeJsonAtomic(filePath, value) {
  await mkdir(path.dirname(filePath), { recursive: true });
  const temporaryPath = `${filePath}.tmp`;
  await writeFile(temporaryPath, `${JSON.stringify(value, null, 2)}\n`, "utf8");
  await rm(filePath, { force: true });
  await rename(temporaryPath, filePath);
}

async function runSpike(engine, project, scene, outputPath) {
  const argumentsList = [
    "--path", project,
    "--rendering-method", "custom_base_color",
    "--rendering-driver", "vulkan",
    "--resolution", "1280x720",
    "--position", "-32000,-32000",
    "--disable-vsync",
    "--audio-driver", "Dummy",
    "--quit-after", "5",
    scene,
  ];
  const environment = {
    ...process.env,
    CUSTOM_RENDERER_BATCHING_SPIKE: "1",
    CUSTOM_RENDERER_BATCHING_SPIKE_SCENE: "orthographic-1/main.tscn",
    CUSTOM_RENDERER_BATCHING_SPIKE_OUTPUT: outputPath.replaceAll("\\", "/"),
  };

  return await new Promise((resolve, reject) => {
    const child = spawn(engine, argumentsList, {
      cwd: GODOT_ROOT,
      env: environment,
      windowsHide: true,
    });
    let stdout = "";
    let stderr = "";
    child.stdout.on("data", (chunk) => {
      stdout += chunk.toString();
    });
    child.stderr.on("data", (chunk) => {
      stderr += chunk.toString();
    });
    child.on("error", reject);
    child.on("close", (code) => {
      if (code !== 0) {
        reject(new Error(`Spike process exited with ${code}.\n${stderr}`));
        return;
      }
      resolve({ stdout, stderr });
    });
  });
}

function requireSpikeResult(result, runIndex) {
  if (result.schema_version !== 1 || result.status !== "success") {
    throw new Error(`Spike run ${runIndex} did not report success.`);
  }
  if (!result.capabilities?.multi_draw_indirect ||
      !result.capabilities?.draw_indirect_first_instance) {
    throw new Error(`Spike run ${runIndex} is missing required Vulkan capabilities.`);
  }
  if (!result.instance_index_test?.passed ||
      result.instance_index_test.observed_record !== result.instance_index_test.expected_record) {
    throw new Error(`Spike run ${runIndex} did not resolve firstInstance through gl_InstanceIndex.`);
  }
  if (!result.synthetic_compressed_conversion?.passed ||
      result.synthetic_compressed_conversion.compressed_surface_count < 1) {
    throw new Error(`Spike run ${runIndex} did not exercise compressed surface conversion.`);
  }
  if (!result.cpu_conversion?.inventory?.material_page_budget_fits ||
      !result.cpu_conversion.inventory.geometry_budget_fits) {
    throw new Error(`Spike run ${runIndex} exceeds a frozen batching resource budget.`);
  }
  const abi = result.abi;
  if (abi?.version !== 2 ||
      abi.instance_record_size !== 64 ||
      abi.instance_record_alignment !== 16 ||
      abi.material_record_size !== 64 ||
      abi.material_record_alignment !== 16 ||
      abi.geometry_range_size !== 16 ||
      abi.geometry_range_alignment !== 16 ||
      abi.indirect_indexed_command_size !== 20) {
    throw new Error(`Spike run ${runIndex} reported an unexpected GPU batching ABI layout.`);
  }
}

async function validateAbiHeader() {
  const headerPath = path.join(SCRIPT_DIR, "..", "gpu_batching_abi.h");
  const source = await readFile(headerPath, "utf8");
  const includes = [...source.matchAll(/^#include\s+(.+)$/gm)].map((match) => match[1].trim());
  const allowedIncludes = new Set(["<cstddef>", "<cstdint>"]);
  const forbidden = includes.filter((include) => !allowedIncludes.has(include));
  if (forbidden.length !== 0) {
    throw new Error(`GPU batching ABI gained strategy or renderer dependencies: ${forbidden.join(", ")}`);
  }
  return includes;
}

function metricSummary(runs, section, field) {
  return summarize(runs.map((result) => result[section][field]));
}

function buildSummary(runs, artifacts, abiDependencies) {
  const reference = runs[0];
  return {
    schema_version: 1,
    status: "success",
    timestamp: new Date().toISOString(),
    backend: {
      graphics_api: reference.graphics_api,
      graphics_api_version: reference.graphics_api_version,
      device: reference.device,
    },
    capabilities: reference.capabilities,
    abi: {
      ...reference.abi,
      strategy_independent: true,
      header_dependencies: abiDependencies,
    },
    instance_index_test: {
      first_instance: reference.instance_index_test.first_instance,
      expected_record: reference.instance_index_test.expected_record,
      observed_records: runs.map((result) => result.instance_index_test.observed_record),
      passed: true,
    },
    scene_conversion: {
      mesh_count: reference.cpu_conversion.mesh_count,
      surface_count: reference.cpu_conversion.surface_count,
      supported_surface_count: reference.cpu_conversion.supported_surface_count,
      compressed_surface_count: reference.cpu_conversion.compressed_surface_count,
      converted_vertices: reference.cpu_conversion.converted_vertices,
      converted_indices: reference.cpu_conversion.converted_indices,
      source_bytes: reference.cpu_conversion.source_bytes,
      destination_bytes: reference.cpu_conversion.destination_bytes,
      lod_index_bytes: reference.cpu_conversion.lod_index_bytes,
      source_readback_usec: metricSummary(runs, "cpu_conversion", "source_readback_usec"),
      decode_usec: metricSummary(runs, "cpu_conversion", "decode_usec"),
      interleave_usec: metricSummary(runs, "cpu_conversion", "interleave_usec"),
      total_usec: metricSummary(runs, "cpu_conversion", "total_usec"),
    },
    synthetic_compressed_conversion: {
      grid_size: reference.synthetic_compressed_conversion.grid_size,
      surface_count: reference.synthetic_compressed_conversion.surface_count,
      compressed_surface_count: reference.synthetic_compressed_conversion.compressed_surface_count,
      converted_vertices: reference.synthetic_compressed_conversion.converted_vertices,
      converted_indices: reference.synthetic_compressed_conversion.converted_indices,
      source_bytes: reference.synthetic_compressed_conversion.source_bytes,
      destination_bytes: reference.synthetic_compressed_conversion.destination_bytes,
      source_readback_usec: metricSummary(runs, "synthetic_compressed_conversion", "source_readback_usec"),
      decode_usec: metricSummary(runs, "synthetic_compressed_conversion", "decode_usec"),
      interleave_usec: metricSummary(runs, "synthetic_compressed_conversion", "interleave_usec"),
      total_usec: metricSummary(runs, "synthetic_compressed_conversion", "total_usec"),
    },
    surface_inventory: reference.cpu_conversion.inventory,
    artifacts,
  };
}

async function main() {
  const options = parseArguments(process.argv.slice(2));
  if (options.help) {
    console.log(`Usage: node run_batching_feasibility_spike.mjs [options]

Options:
  --engine <path>    Godot console executable
  --project <path>   orthographic-1 project directory
  --scene <path>     Main scene resource path
  --runs <count>     Number of repeated runs (default: 3)
  --output <path>    Summary JSON output path`);
    return;
  }

  const engine = path.resolve(options.engine ?? DEFAULT_ENGINE);
  const project = path.resolve(options.project ?? DEFAULT_PROJECT);
  const scene = options.scene ?? "res://main.tscn";
  const runCount = Number(options.runs ?? 3);
  const outputPath = path.resolve(options.output ?? DEFAULT_OUTPUT);
  if (!Number.isInteger(runCount) || runCount < 1) {
    throw new Error("--runs must be a positive integer");
  }
  await access(engine);
  await access(path.join(project, "project.godot"));
  const abiDependencies = await validateAbiHeader();

  const runs = [];
  const artifacts = [];
  for (let runIndex = 1; runIndex <= runCount; runIndex++) {
    const rawPath = path.join(
      path.dirname(outputPath),
      `batching_feasibility_spike_run_${String(runIndex).padStart(2, "0")}.json`,
    );
    console.log(`[batching-spike] run ${runIndex}/${runCount}`);
    await runSpike(engine, project, scene, rawPath);
    const result = await readJson(rawPath);
    requireSpikeResult(result, runIndex);
    runs.push(result);
    artifacts.push(rawPath);
  }

  const summary = buildSummary(runs, artifacts, abiDependencies);
  await writeJsonAtomic(outputPath, summary);
  console.log(`[batching-spike] summary: ${outputPath}`);
  console.log(
    `[batching-spike] status=success first_instance=${summary.instance_index_test.observed_records.join(",")} ` +
    `scene_total_median_us=${summary.scene_conversion.total_usec.median} ` +
    `compressed_total_median_us=${summary.synthetic_compressed_conversion.total_usec.median}`,
  );
}

main().catch((error) => {
  console.error(`[batching-spike] ERROR: ${error.message}`);
  process.exitCode = 1;
});
