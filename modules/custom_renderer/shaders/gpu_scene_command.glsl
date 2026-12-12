#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

struct SceneRecord {
	vec4 transform_0;
	vec4 transform_1;
	vec4 transform_2;
	uint first_index;
	uint index_count;
	uint vertex_offset;
	uint vertex_count;
	uint geometry_page;
	uint cull_class;
	uint material_index;
	uint padding;
};

layout(set = 0, binding = 0, std430) readonly buffer SceneRecords {
	SceneRecord data[];
}
records;

layout(set = 0, binding = 1, std430) readonly buffer VisibleInstances {
	uvec2 data[];
}
entries;

layout(set = 0, binding = 2, std430) writeonly buffer IndirectCommands {
	uint data[];
}
commands;

layout(set = 0, binding = 3, std430) buffer DrawCounts {
	uint data[];
}
draw_counts;

layout(set = 0, binding = 4, std430) readonly buffer GroupTable {
	uvec2 data[];
}
groups;

#ifdef CR_MESH_SCENE
layout(set = 0, binding = 5, std430) writeonly buffer DrawRecords { uint ids[]; } visible;
#endif

layout(push_constant, std430) uniform Params {
	uint entry_count;
	uint cull_class_count;
	uint padding0;
	uint padding1;
}
params;

void main() {
	const uint entry_index = gl_GlobalInvocationID.x;
	if (entry_index >= params.entry_count) {
		return;
	}

	const uvec2 entry = entries.data[entry_index];
	for (uint offset = 0u; offset < entry.y; offset++) {
		const uint record_index = entry.x + offset;
		const SceneRecord record = records.data[record_index];
		const uint group_index =
				record.geometry_page * params.cull_class_count +
				record.cull_class;
		const uint slot = atomicAdd(draw_counts.data[group_index], 1u);
		const uint capacity = groups.data[group_index].y;
		if (slot >= capacity) {
			continue;
		}
		const uint command_base = (groups.data[group_index].x + slot) * 5u;
#ifdef CR_MESH_SCENE
		// Keep the existing command stride. One group expands 32 triangles.
		const uint task_count = (record.index_count / 3u + 31u) / 32u;
		commands.data[command_base + 0u] = min(task_count, 65535u);
		commands.data[command_base + 1u] = (task_count + 65534u) / 65535u;
		commands.data[command_base + 2u] = 1u;
		visible.ids[command_base / 5u] = record_index;
#else
		commands.data[command_base + 0u] = record.index_count;
		commands.data[command_base + 1u] = 1u;
		commands.data[command_base + 2u] = record.first_index;
#endif
		// The pooled index buffer already carries the vertex offset, so the base
		// vertex of the draw stays zero, as on the CPU path.
		commands.data[command_base + 3u] = 0u;
		commands.data[command_base + 4u] = record_index;
	}
}
