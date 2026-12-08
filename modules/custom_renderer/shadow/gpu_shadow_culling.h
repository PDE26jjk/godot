/**************************************************************************/
/*  gpu_shadow_culling.h                                                  */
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
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,    */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#ifndef GPU_SHADOW_CULLING_H
#define GPU_SHADOW_CULLING_H

#include "core/templates/hash_map.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "shadow/gpu_shadow_abi.h"

inline constexpr const char GPUSHADOW_CASTER_CULL_GLSL[] = R"glsl(#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer CasterRecords {
	uint data[];
}
casters;

layout(set = 0, binding = 1, std430) readonly buffer ViewRecords {
	uint data[];
}
views;

layout(set = 0, binding = 2, std430) writeonly buffer IndirectCommands {
	uint data[];
}
commands;

layout(set = 0, binding = 3, std430) writeonly buffer CompactIndices {
	uint data[];
}
compact_indices;

layout(set = 0, binding = 4, std430) buffer DrawCounts {
	uint data[];
}
draw_counts;

layout(set = 0, binding = 5, std430) readonly buffer CasterIndices {
	uint data[];
}
caster_indices;

layout(set = 0, binding = 6, std430) readonly buffer CasterPages {
	uint data[];
}
caster_pages;

layout(set = 0, binding = 7, std430) readonly buffer CasterPipelines {
	uint data[];
}
caster_pipelines;

layout(push_constant, std430) uniform Params {
	uint caster_count;
	uint view_count;
	uint page_count;
	uint command_capacity;
	uint caster_stride;
	uint pipeline_count;
	uint padding[2];
}
params;

bool outside_view(mat4 p_world_to_light, vec3 p_center, vec3 p_extent) {
	vec4 corners[8] = {
		p_world_to_light * vec4(p_center + vec3(-p_extent.x, -p_extent.y, -p_extent.z), 1.0),
		p_world_to_light * vec4(p_center + vec3(p_extent.x, -p_extent.y, -p_extent.z), 1.0),
		p_world_to_light * vec4(p_center + vec3(-p_extent.x, p_extent.y, -p_extent.z), 1.0),
		p_world_to_light * vec4(p_center + vec3(p_extent.x, p_extent.y, -p_extent.z), 1.0),
		p_world_to_light * vec4(p_center + vec3(-p_extent.x, -p_extent.y, p_extent.z), 1.0),
		p_world_to_light * vec4(p_center + vec3(p_extent.x, -p_extent.y, p_extent.z), 1.0),
		p_world_to_light * vec4(p_center + vec3(-p_extent.x, p_extent.y, p_extent.z), 1.0),
		p_world_to_light * vec4(p_center + vec3(p_extent.x, p_extent.y, p_extent.z), 1.0)
	};

	bool outside_left = true;
	bool outside_right = true;
	bool outside_bottom = true;
	bool outside_top = true;
	bool outside_near = true;
	bool outside_far = true;
	for (uint i = 0; i < 8; i++) {
		const vec4 corner = corners[i];
		outside_left = outside_left && corner.x < -corner.w;
		outside_right = outside_right && corner.x > corner.w;
		outside_bottom = outside_bottom && corner.y < -corner.w;
		outside_top = outside_top && corner.y > corner.w;
		outside_near = outside_near && corner.z < -corner.w;
		outside_far = outside_far && corner.z > corner.w;
	}
	return outside_left || outside_right || outside_bottom || outside_top ||
			outside_near || outside_far;
}

bool outside_planes(uint p_view_base, vec3 p_center, vec3 p_extent) {
	const float radius = length(p_extent);
	for (uint plane_index = 0; plane_index < 6u; plane_index++) {
		const uint plane_base = p_view_base + 16u + plane_index * 4u;
		const vec3 normal = vec3(
				uintBitsToFloat(views.data[plane_base + 0]),
				uintBitsToFloat(views.data[plane_base + 1]),
				uintBitsToFloat(views.data[plane_base + 2]));
		const float plane_distance =
				uintBitsToFloat(views.data[plane_base + 3]);
		if (dot(normal, p_center) - plane_distance < -radius) {
			return true;
		}
	}
	return false;
}

void main() {
	const uint linear_index = gl_GlobalInvocationID.x;
	const uint total_work = params.caster_count * params.view_count;
	if (linear_index >= total_work) {
		return;
	}

	const uint view_index = linear_index / params.caster_count;
	const uint caster_slot = linear_index % params.caster_count;
	const uint caster_index = caster_indices.data[caster_slot];
	if (caster_index == 0xFFFFFFFFu) {
		return;
	}
	const uint page_index = caster_pages.data[caster_slot];
	const uint base_pipeline = caster_pipelines.data[caster_slot];
	const uint pipeline_index =
			caster_pipelines.data[params.caster_count + view_index * 3u + base_pipeline];
	const uint caster_base = caster_index * params.caster_stride;
	const uint caster_flags = casters.data[caster_base + 30];
	if ((caster_flags & (1u << 5)) == 0u ||
			(caster_flags & (1u << 0)) == 0u ||
			(caster_flags & (1u << 4)) != 0u ||
			casters.data[caster_base + 23] == 0xFFFFFFFFu ||
			casters.data[caster_base + 25] == 0u) {
		return;
	}

	const uint view_base = view_index * 52u;
	const uint caster_mask = views.data[view_base + 43];
	if ((casters.data[caster_base + 20] & caster_mask) == 0u) {
		return;
	}

	const mat4 world_to_light = mat4(
			vec4(
					uintBitsToFloat(views.data[view_base + 0]),
					uintBitsToFloat(views.data[view_base + 1]),
					uintBitsToFloat(views.data[view_base + 2]),
					uintBitsToFloat(views.data[view_base + 3])),
			vec4(
					uintBitsToFloat(views.data[view_base + 4]),
					uintBitsToFloat(views.data[view_base + 5]),
					uintBitsToFloat(views.data[view_base + 6]),
					uintBitsToFloat(views.data[view_base + 7])),
			vec4(
					uintBitsToFloat(views.data[view_base + 8]),
					uintBitsToFloat(views.data[view_base + 9]),
					uintBitsToFloat(views.data[view_base + 10]),
					uintBitsToFloat(views.data[view_base + 11])),
			vec4(
					uintBitsToFloat(views.data[view_base + 12]),
					uintBitsToFloat(views.data[view_base + 13]),
					uintBitsToFloat(views.data[view_base + 14]),
					uintBitsToFloat(views.data[view_base + 15])));
	const vec3 center = vec3(
			uintBitsToFloat(casters.data[caster_base + 12]),
			uintBitsToFloat(casters.data[caster_base + 13]),
			uintBitsToFloat(casters.data[caster_base + 14]));
	const vec3 extent = vec3(
			uintBitsToFloat(casters.data[caster_base + 16]),
			uintBitsToFloat(casters.data[caster_base + 17]),
			uintBitsToFloat(casters.data[caster_base + 18]));
	const uint view_type = views.data[view_base + 41];
	if (view_type == 2u) {
		const vec3 light_center =
				(world_to_light * vec4(center, 1.0)).xyz;
		const float range = uintBitsToFloat(views.data[view_base + 40]);
		if (length(light_center) - length(extent) > range) {
			return;
		}
	}
	const bool outside = view_type == 2u
			? outside_planes(view_base, center, extent)
			: outside_view(world_to_light, center, extent);
	if (outside) {
		return;
	}

	const uint group_index =
			(view_index * params.page_count + page_index) *
					params.pipeline_count +
			pipeline_index;
	const uint accepted_index = atomicAdd(draw_counts.data[group_index], 1u);
	if (accepted_index >= params.caster_count) {
		return;
	}
	const uint command_index = group_index * params.command_capacity + accepted_index;
	const uint command_base = command_index * 5u;
	commands.data[command_base + 0] = casters.data[caster_base + 25];
	commands.data[command_base + 1] = 1u;
	commands.data[command_base + 2] = casters.data[caster_base + 24];
	commands.data[command_base + 3] = 0u;
	commands.data[command_base + 4] = caster_index;
	compact_indices.data[command_index] = caster_index;
}
)glsl";

inline constexpr const char GPUSHADOW_INDIRECT_GLSL[] = R"glsl(#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 vertex_position;
layout(location = 0) out float dp_clip;

layout(set = 0, binding = 0, std430) readonly buffer CasterRecords {
	uint data[];
}
casters;

layout(push_constant, std430) uniform ViewData {
	mat4 shadow_matrix;
	float depth_scale;
	uint flags;
	uint padding[2];
}
view;

void main() {
	const uint base = gl_InstanceIndex * 44u;
	const mat4 model = transpose(mat4(
			vec4(
					uintBitsToFloat(casters.data[base + 0]),
					uintBitsToFloat(casters.data[base + 1]),
					uintBitsToFloat(casters.data[base + 2]),
					uintBitsToFloat(casters.data[base + 3])),
			vec4(
					uintBitsToFloat(casters.data[base + 4]),
					uintBitsToFloat(casters.data[base + 5]),
					uintBitsToFloat(casters.data[base + 6]),
					uintBitsToFloat(casters.data[base + 7])),
			vec4(
					uintBitsToFloat(casters.data[base + 8]),
					uintBitsToFloat(casters.data[base + 9]),
					uintBitsToFloat(casters.data[base + 10]),
					uintBitsToFloat(casters.data[base + 11])),
			vec4(0.0, 0.0, 0.0, 1.0)));
	vec4 view_position =
			view.shadow_matrix * model * vec4(vertex_position, 1.0);
	if ((view.flags & 1u) != 0u) {
		const float z_far = abs(view.depth_scale);
		const float side = view.depth_scale < 0.0 ? -1.0 : 1.0;
		view_position.z *= side;
		dp_clip = view_position.z;
		const float distance = length(view_position.xyz);
		vec3 projected = normalize(view_position.xyz);
		projected.xy /= 1.0 - projected.z;
		projected.z = distance / z_far * 2.0 - 1.0;
		gl_Position = vec4(
				projected.xy,
				0.5 - 0.5 * projected.z,
				1.0);
	} else {
		dp_clip = -1.0;
		gl_Position = view_position;
	}
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in float dp_clip;

void main() {
	if (dp_clip > 0.0) {
		discard;
	}
}
)glsl";

inline constexpr const char GPUSHADOW_INDIRECT_DUAL_PARABOLOID_GLSL[] =
		R"glsl(#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 vertex_position;
layout(location = 0) out float dp_clip;

layout(set = 0, binding = 0, std430) readonly buffer CasterRecords {
	uint data[];
}
casters;

layout(push_constant, std430) uniform ViewData {
	mat4 shadow_matrix;
	float depth_scale;
	uint flags;
	uint padding[2];
}
view;

void main() {
	const uint base = gl_InstanceIndex * 44u;
	const mat4 model = transpose(mat4(
			vec4(
					uintBitsToFloat(casters.data[base + 0]),
					uintBitsToFloat(casters.data[base + 1]),
					uintBitsToFloat(casters.data[base + 2]),
					uintBitsToFloat(casters.data[base + 3])),
			vec4(
					uintBitsToFloat(casters.data[base + 4]),
					uintBitsToFloat(casters.data[base + 5]),
					uintBitsToFloat(casters.data[base + 6]),
					uintBitsToFloat(casters.data[base + 7])),
			vec4(
					uintBitsToFloat(casters.data[base + 8]),
					uintBitsToFloat(casters.data[base + 9]),
					uintBitsToFloat(casters.data[base + 10]),
					uintBitsToFloat(casters.data[base + 11])),
			vec4(0.0, 0.0, 0.0, 1.0)));
	vec4 view_position =
			view.shadow_matrix * model * vec4(vertex_position, 1.0);
	const float z_far = abs(view.depth_scale);
	const float side = view.depth_scale < 0.0 ? -1.0 : 1.0;
	view_position.z *= side;
	dp_clip = view_position.z;
	const float distance = length(view_position.xyz);
	vec3 projected = normalize(view_position.xyz);
	projected.xy /= 1.0 - projected.z;
	projected.z = distance / z_far * 2.0 - 1.0;
	gl_Position = vec4(
			projected.xy,
			0.5 - 0.5 * projected.z,
			1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in float dp_clip;

void main() {
	if (dp_clip > 0.0) {
		discard;
	}
}
)glsl";

class GPUShadowCulling {
public:
	static constexpr uint32_t MAX_CASTERS = 12000;
	static constexpr uint32_t MAX_VIEWS = 196;
	static constexpr uint32_t WORKGROUP_SIZE = 64;

	struct alignas(16) PushConstant {
		uint32_t caster_count = 0;
		uint32_t view_count = 0;
		uint32_t page_count = 0;
		uint32_t command_capacity = 0;
		uint32_t caster_stride = sizeof(GPUShadow::CasterRecord) / sizeof(uint32_t);
		uint32_t pipeline_count = 0;
		uint32_t padding[2] = {};
	};

private:
	// Indirect inputs are frame-ringed with the rendering-device delay.
	struct FrameSlot {
		RID view_buffer;
		RID caster_index_buffer;
		RID caster_page_buffer;
		RID caster_pipeline_buffer;
		RID command_buffer;
		RID compact_index_buffer;
		RID count_buffer;
		Vector<uint32_t> zero_counts;
	};

	struct UniformKey {
		RID caster_buffer;
		uint32_t slot = 0;

		bool operator==(const UniformKey &p_other) const {
			return caster_buffer == p_other.caster_buffer && slot == p_other.slot;
		}

		static uint32_t hash(const UniformKey &p_key) {
			uint64_t hash = p_key.caster_buffer.get_id();
			hash ^= uint64_t(p_key.slot) * 0x9E3779B97F4A7C15ULL;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	RID shader;
	RID pipeline;
	Vector<FrameSlot> slots;
	HashMap<UniformKey, RID, UniformKey> uniform_sets;
	uint32_t current_slot = 0;
	uint32_t frame_serial = 0;
	uint32_t capacity_casters = 0;
	uint32_t capacity_views = 0;
	uint32_t capacity_pages = 0;
	uint32_t capacity_pipelines = 0;
	uint32_t last_caster_count = 0;
	uint32_t last_view_count = 0;
	uint32_t last_page_count = 0;
	uint32_t last_pipeline_count = 0;
	bool cached_result_valid = false;
	uint32_t cached_result_slot = 0;
	uint32_t cached_caster_count = 0;
	uint32_t cached_view_count = 0;
	uint32_t cached_page_count = 0;
	uint32_t cached_pipeline_count = 0;
	bool initialized = false;

	bool _initialize();
	bool _ensure_buffers(
			uint32_t p_caster_count,
			uint32_t p_view_count,
			uint32_t p_page_count,
			uint32_t p_pipeline_count);
	RID _get_uniform_set(RID p_caster_buffer, uint32_t p_slot);
	void _release();

public:
	GPUShadowCulling();
	~GPUShadowCulling();

	bool cull(
			RID p_caster_buffer,
			const Vector<uint32_t> &p_caster_indices,
			const Vector<uint32_t> &p_caster_pages,
			const Vector<uint32_t> &p_caster_pipelines,
			const Vector<uint32_t> &p_view_pipeline_remaps,
			uint32_t p_page_count,
			uint32_t p_pipeline_count,
			uint32_t p_candidate_capacity,
			const Vector<GPUShadow::ViewRecord> &p_views,
			bool p_cache_result);
	bool reuse_cached_result(
			uint32_t p_caster_count,
			uint32_t p_view_count,
			uint32_t p_page_count,
			uint32_t p_pipeline_count);
	bool has_cached_result(
			uint32_t p_caster_count,
			uint32_t p_view_count,
			uint32_t p_page_count,
			uint32_t p_pipeline_count) const;
	void invalidate_cached_result();
	void release();

	RID get_command_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].command_buffer
				: RID();
	}
	RID get_caster_index_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].caster_index_buffer
				: RID();
	}
	RID get_compact_index_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].compact_index_buffer
				: RID();
	}
	RID get_count_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].count_buffer
				: RID();
	}
	uint32_t get_caster_count() const { return last_caster_count; }
	uint32_t get_view_count() const { return last_view_count; }
	uint32_t get_page_count() const { return last_page_count; }
	uint32_t get_pipeline_count() const { return last_pipeline_count; }
	uint32_t get_command_stride() const { return sizeof(GPUShadow::IndirectIndexedCommand); }
	uint32_t get_command_offset(uint32_t p_view, uint32_t p_page, uint32_t p_pipeline) const {
		const uint32_t group =
				(p_view * last_page_count + p_page) * last_pipeline_count +
				p_pipeline;
		return group * last_caster_count *
				sizeof(GPUShadow::IndirectIndexedCommand);
	}
	uint32_t get_count_offset(uint32_t p_view, uint32_t p_page, uint32_t p_pipeline) const {
		const uint32_t group =
				(p_view * last_page_count + p_page) * last_pipeline_count +
				p_pipeline;
		return group * sizeof(GPUShadow::DrawCount);
	}
};

#endif // GPU_SHADOW_CULLING_H
