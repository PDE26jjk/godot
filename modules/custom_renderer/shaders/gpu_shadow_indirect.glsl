#[vertex]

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
