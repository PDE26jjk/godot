/**************************************************************************/
/*  clustered_light_builder_shaders.h                                     */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be        */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#ifndef CLUSTERED_LIGHT_BUILDER_SHADERS_H
#define CLUSTERED_LIGHT_BUILDER_SHADERS_H

static const char clustered_light_builder_shader_glsl[] = R"glsl(
#[compute]
#version 450

#VERSION_DEFINES

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

#define PASS_COUNT 1U
#define PASS_SCAN 2U
#define PASS_ADJUST 3U
#define PASS_PREPARE 4U
#define PASS_SCATTER 5U
#define PASS_COUNT_CELLS 6U
#define PASS_COUNT_FINALIZE 7U
#define MAX_SCAN_LEVELS 4U
#define LIGHT_PARALLEL_LANES 16U
#define INVALID_LIGHT 0xFFFFFFFFU
#define LIGHT_STATE_GLOBAL 1U
#define LIGHT_STATE_SHADOWED 2U
#define LIGHT_STATE_VALID 4U
#define LIGHT_STATE_OVERFLOW 8U

struct LightData {
	vec4 position;
	vec4 direction;
	vec4 color;
	uint type;
	uint flags;
	float range;
	float attenuation;
	float cos_outer;
	float spot_attenuation;
	uint shadow_index;
	uint revision;
};

layout(set = 0, binding = 0, std430) readonly buffer Lights {
	LightData records[];
} lights;

layout(set = 0, binding = 1, std430) buffer CellCounts {
	uint counts[];
} cell_counts;

layout(set = 0, binding = 2, std430) buffer ScanOffsets {
	uint offsets[];
} scan_offsets;

layout(set = 0, binding = 3, std430) buffer ScanSums {
	uint sums[];
} scan_sums;

layout(set = 0, binding = 4, std430) buffer LocalIndices {
	uint indices[];
} local_indices;

layout(set = 0, binding = 5, std430) buffer GlobalIndices {
	uint indices[];
} global_indices;

layout(set = 0, binding = 6, std430) buffer LightStates {
	uint states[];
} light_states;

layout(set = 0, binding = 7, std430) buffer RuntimeState {
	uint global_count;
	uint fallback;
	uint local_reference_count;
	uint maximum_cell_count;
} runtime_state;

layout(set = 0, binding = 8) uniform CameraData {
	mat4 view_projection;
	vec4 clear_color;
	vec4 camera_position;
	uint light_count;
	uint debug_mode;
	uint cluster_tile_size;
	uint padding_2;
	mat4 view_matrix;
	vec4 cluster_params;
	vec4 cluster_depth;
} camera_data;

layout(set = 0, binding = 9, std430) readonly buffer VisibleLights {
	uint record_indices[];
} visible_lights;

layout(push_constant, std430) uniform Params {
	uint pass_mode;
	uint active_light_count;
	uint cell_count;
	uint level_count;
	uint level;
	uint input_is_counts;
	uint input_offset;
	uint input_count;
	uint output_offset;
	uint sums_offset;
	uint group_count;
	uint tile_count_x;
	uint tile_count_y;
	uint depth_slices;
	uint screen_width;
	uint screen_height;
	uint total_cells;
	uint global_capacity;
	uint local_capacity;
	uint max_cell_references;
	uint level_offsets[4];
} params;

struct Footprint {
	bool valid;
	bool global;
	ivec2 tile_min;
	ivec2 tile_max;
	uint slice_min;
	uint slice_max;
};

uint light_slot(uint p_light_index) {
	return visible_lights.record_indices[p_light_index];
}

float view_depth(vec3 p_world_position) {
	return max(
			-(camera_data.view_matrix * vec4(p_world_position, 1.0)).z,
			0.0001);
}

uint depth_slice(float p_depth) {
	float near_plane = max(camera_data.cluster_depth.x, 0.0001);
	float far_plane = max(camera_data.cluster_depth.y, near_plane + 0.0001);
	float normalized_depth;
	if (camera_data.cluster_params.w > 0.5) {
		normalized_depth =
				(p_depth - near_plane) / (far_plane - near_plane);
	} else {
		normalized_depth = log(max(p_depth, near_plane) / near_plane) /
				log(far_plane / near_plane);
	}
	return uint(clamp(
			floor(normalized_depth * float(params.depth_slices)),
			0.0,
			float(params.depth_slices - 1U)));
}

Footprint light_footprint(LightData p_light) {
	Footprint footprint;
	footprint.valid = false;
	footprint.global = p_light.type == 1U;
	footprint.tile_min = ivec2(0);
	footprint.tile_max = ivec2(-1);
	footprint.slice_min = 0U;
	footprint.slice_max = 0U;
	if (footprint.global) {
		footprint.valid = true;
		return footprint;
	}

	vec3 center = p_light.position.xyz;
	float radius = max(p_light.range, 0.001);
	float center_depth = view_depth(center);
	float near_plane = camera_data.cluster_depth.x;
	float far_plane = camera_data.cluster_depth.y;
	float minimum_depth = max(center_depth - radius, 0.0001);
	float maximum_depth = center_depth + radius;
	if (minimum_depth <= near_plane) {
		footprint.valid = true;
		footprint.global = true;
		return footprint;
	}
	if (minimum_depth >= far_plane || maximum_depth <= near_plane) {
		return footprint;
	}

	vec2 ndc_min = vec2(1.0e20);
	vec2 ndc_max = vec2(-1.0e20);
	for (int axis = -1; axis <= 1; axis++) {
		for (int sign = -1; sign <= 1; sign += 2) {
			vec3 axis_offset = axis == 0 ?
					vec3(radius * float(sign), 0.0, 0.0) :
					axis == 1 ? vec3(0.0, radius * float(sign), 0.0) :
								vec3(0.0, 0.0, radius * float(sign));
			vec4 clip = camera_data.view_projection *
					vec4(center + axis_offset, 1.0);
			if (clip.w <= 0.0001) {
				footprint.valid = true;
				footprint.global = true;
				return footprint;
			}
			vec2 ndc = clip.xy / clip.w;
			ndc_min = min(ndc_min, ndc);
			ndc_max = max(ndc_max, ndc);
		}
	}

	vec2 screen_min = ndc_min * 0.5 + 0.5;
	vec2 screen_max = ndc_max * 0.5 + 0.5;
	screen_min -= vec2(1.5 / float(params.tile_count_x),
			1.5 / float(params.tile_count_y));
	screen_max += vec2(1.5 / float(params.tile_count_x),
			1.5 / float(params.tile_count_y));
	if (screen_max.x < 0.0 || screen_max.y < 0.0 ||
			screen_min.x > 1.0 || screen_min.y > 1.0) {
		return footprint;
	}

	footprint.tile_min = ivec2(clamp(
			ivec2(floor(screen_min * vec2(params.tile_count_x,
					params.tile_count_y))),
			ivec2(0),
			ivec2(params.tile_count_x - 1U, params.tile_count_y - 1U)));
	footprint.tile_max = ivec2(clamp(
			ivec2(floor(screen_max * vec2(params.tile_count_x,
					params.tile_count_y))),
			ivec2(0),
			ivec2(params.tile_count_x - 1U, params.tile_count_y - 1U)));
	footprint.slice_min = depth_slice(minimum_depth);
	footprint.slice_max = depth_slice(min(maximum_depth, far_plane));
	footprint.valid = true;
	return footprint;
}

uint footprint_cell_count(Footprint p_footprint) {
	if (!p_footprint.valid) {
		return 0U;
	}
	ivec2 tile_extent = p_footprint.tile_max - p_footprint.tile_min + 1;
	uint slice_extent = p_footprint.slice_max - p_footprint.slice_min + 1U;
	return uint(tile_extent.x) * uint(tile_extent.y) * slice_extent;
}

uint cell_index(ivec2 p_tile, uint p_slice) {
	return (p_slice * params.tile_count_y + uint(p_tile.y)) *
			params.tile_count_x + uint(p_tile.x);
}

void append_global(uint p_slot) {
	uint destination = atomicAdd(runtime_state.global_count, 1U);
	if (destination < params.global_capacity) {
		global_indices.indices[destination] = p_slot;
	} else {
		atomicExchange(runtime_state.fallback, 1U);
	}
}

uint footprint_cell_index(Footprint p_footprint, uint p_ordinal) {
	uint width = uint(p_footprint.tile_max.x - p_footprint.tile_min.x + 1);
	uint height = uint(p_footprint.tile_max.y - p_footprint.tile_min.y + 1);
	uint cells_per_slice = width * height;
	uint slice = p_footprint.slice_min + p_ordinal / cells_per_slice;
	uint within_slice = p_ordinal % cells_per_slice;
	ivec2 tile = p_footprint.tile_min +
			ivec2(within_slice % width, within_slice / width);
	return cell_index(tile, slice);
}

void count_light_footprint(uint p_light_index) {
	if (p_light_index >= params.active_light_count) {
		return;
	}
	uint slot = light_slot(p_light_index);
	LightData light = lights.records[slot];
	Footprint footprint = light_footprint(light);
	uint footprint_cells = footprint_cell_count(footprint);
	uint shadow_state = (light.flags & 1U) != 0U
			? LIGHT_STATE_SHADOWED
			: 0U;
	light_states.states[p_light_index] = 0U;
	if (!footprint.valid) {
		return;
	}
	if (footprint.global ||
			footprint_cells * 4U > params.total_cells * 3U ||
			footprint_cells > 65536U) {
		light_states.states[p_light_index] =
				LIGHT_STATE_VALID |
				LIGHT_STATE_GLOBAL |
				shadow_state;
		append_global(slot);
		return;
	}

	light_states.states[p_light_index] =
			LIGHT_STATE_VALID |
			shadow_state;
}

void count_light_cells(uint p_worker_index) {
	uint light_index = p_worker_index / LIGHT_PARALLEL_LANES;
	uint lane = p_worker_index % LIGHT_PARALLEL_LANES;
	if (light_index >= params.active_light_count ||
			(light_states.states[light_index] & LIGHT_STATE_VALID) == 0U ||
			(light_states.states[light_index] & LIGHT_STATE_GLOBAL) != 0U) {
		return;
	}
	uint slot = light_slot(light_index);
	LightData light = lights.records[slot];
	Footprint footprint = light_footprint(light);
	uint cells = footprint_cell_count(footprint);
	for (uint ordinal = lane; ordinal < cells;
			ordinal += LIGHT_PARALLEL_LANES) {
		uint cell = footprint_cell_index(footprint, ordinal);
		uint previous = atomicAdd(cell_counts.counts[cell], 1U);
		if (previous >= params.max_cell_references) {
			atomicOr(
					light_states.states[light_index],
					LIGHT_STATE_OVERFLOW);
		}
	}
}

void finalize_light(uint p_light_index) {
	if (p_light_index >= params.active_light_count) {
		return;
	}
	uint state = light_states.states[p_light_index];
	if ((state & LIGHT_STATE_VALID) != 0U &&
			(state & LIGHT_STATE_GLOBAL) == 0U &&
			(state & LIGHT_STATE_OVERFLOW) != 0U) {
		state = LIGHT_STATE_VALID |
				LIGHT_STATE_GLOBAL |
				(state & LIGHT_STATE_SHADOWED);
		light_states.states[p_light_index] = state;
		append_global(light_slot(p_light_index));
	} else {
		light_states.states[p_light_index] =
				state & ~LIGHT_STATE_OVERFLOW;
	}
}

shared uint scan_values[256];
shared uint scan_delta[256];

void scan_level() {
	uint local_index = gl_LocalInvocationIndex;
	uint group_index = gl_WorkGroupID.x;
	uint global_index = group_index * 256U + local_index;
	bool is_active = global_index < params.input_count;
	uint source_index = params.input_offset + global_index;
	uint value = 0U;
	if (is_active) {
		value = params.input_is_counts != 0U ?
				min(cell_counts.counts[source_index],
						params.max_cell_references) :
				scan_sums.sums[source_index];
	}
	scan_values[local_index] = value;
	barrier();
	for (uint stride = 1U; stride < 256U; stride <<= 1U) {
		scan_delta[local_index] =
				local_index >= stride ? scan_values[local_index - stride] : 0U;
		barrier();
		scan_values[local_index] += scan_delta[local_index];
		barrier();
	}
	uint inclusive = scan_values[local_index];
	if (is_active) {
		scan_offsets.offsets[params.output_offset + global_index] =
				inclusive - value;
	}
	if (local_index == 255U) {
		scan_sums.sums[params.sums_offset + group_index] =
				scan_values[255];
	}
	if (params.level == params.level_count - 1U && local_index == 0U) {
		runtime_state.local_reference_count = scan_values[255];
		if (scan_values[255] > params.local_capacity) {
			atomicExchange(runtime_state.fallback, 1U);
		}
	}
}

void adjust_offsets() {
	uint cell = gl_GlobalInvocationID.x;
	if (cell >= params.cell_count) {
		return;
	}
	uint offset = scan_offsets.offsets[cell];
	if (params.level_count > 1U) {
		offset += scan_offsets.offsets[
				params.level_offsets[1] + (cell >> 8U)];
	}
	if (params.level_count > 2U) {
		offset += scan_offsets.offsets[params.level_offsets[2] +
				(cell >> 16U)];
	}
	if (params.level_count > 3U) {
		offset += scan_offsets.offsets[params.level_offsets[3] +
				(cell >> 24U)];
	}
	scan_offsets.offsets[cell] = offset;
}

void prepare_indices() {
	uint cell = gl_GlobalInvocationID.x;
	if (cell >= params.cell_count) {
		return;
	}
	uint offset = scan_offsets.offsets[cell];
	uint count = min(
			cell_counts.counts[cell], params.max_cell_references);
	if (offset < params.local_capacity) {
		uint available = params.local_capacity - offset;
		for (uint index = 0U; index < min(count, available); index++) {
			local_indices.indices[offset + index] = INVALID_LIGHT;
		}
	}
	cell_counts.counts[cell] = 0U;
}

void scatter_light(uint p_worker_index) {
	uint light_index = p_worker_index / LIGHT_PARALLEL_LANES;
	uint lane = p_worker_index % LIGHT_PARALLEL_LANES;
	if (light_index >= params.active_light_count ||
			(light_states.states[light_index] & LIGHT_STATE_VALID) == 0U ||
			(light_states.states[light_index] & LIGHT_STATE_GLOBAL) != 0U) {
		return;
	}
	uint slot = light_slot(light_index);
	LightData light = lights.records[slot];
	Footprint footprint = light_footprint(light);
	if (!footprint.valid || footprint.global) {
		return;
	}
	uint invocation_maximum = 0U;
	uint cells = footprint_cell_count(footprint);
	for (uint ordinal = lane; ordinal < cells;
			ordinal += LIGHT_PARALLEL_LANES) {
		uint cell = footprint_cell_index(footprint, ordinal);
		uint slot_in_cell = atomicAdd(cell_counts.counts[cell], 1U);
		if (slot_in_cell < params.max_cell_references) {
			invocation_maximum = max(
					invocation_maximum, slot_in_cell + 1U);
			uint destination = scan_offsets.offsets[cell] +
					slot_in_cell;
			if (destination < params.local_capacity) {
				local_indices.indices[destination] = slot;
			}
		}
	}
	if (invocation_maximum > 0U) {
		atomicMax(runtime_state.maximum_cell_count, invocation_maximum);
	}
}

void main() {
	if (params.pass_mode == PASS_COUNT) {
		count_light_footprint(gl_GlobalInvocationID.x);
	} else if (params.pass_mode == PASS_COUNT_CELLS) {
		count_light_cells(gl_GlobalInvocationID.x);
	} else if (params.pass_mode == PASS_COUNT_FINALIZE) {
		finalize_light(gl_GlobalInvocationID.x);
	} else if (params.pass_mode == PASS_SCAN) {
		scan_level();
	} else if (params.pass_mode == PASS_ADJUST) {
		adjust_offsets();
	} else if (params.pass_mode == PASS_PREPARE) {
		prepare_indices();
	} else if (params.pass_mode == PASS_SCATTER) {
		scatter_light(gl_GlobalInvocationID.x);
	}
}
)glsl";

#endif // CLUSTERED_LIGHT_BUILDER_SHADERS_H
