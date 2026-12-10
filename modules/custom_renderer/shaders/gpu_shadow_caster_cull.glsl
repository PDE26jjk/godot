#[compute]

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
