#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 vertex_position;
layout(location = 4) in vec2 vertex_uv;
layout(location = 0) out vec2 uv_interp;

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
} camera_data;

layout(push_constant, std430) uniform DrawIndex {
	vec4 transform_0;
	vec4 transform_1;
	vec4 transform_2;
	vec4 albedo;
	uint sampler_class;
	uint flags;
	uint padding_0;
	uint padding_1;
} draw_data;

void main() {
	uv_interp = vertex_uv;
	mat4 model = transpose(mat4(
			draw_data.transform_0,
			draw_data.transform_1,
			draw_data.transform_2,
			vec4(0.0, 0.0, 0.0, 1.0)));
	gl_Position = camera_data.view_projection * model * vec4(vertex_position, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec2 uv_interp;
layout(location = 0) out vec4 frag_color;

layout(set = 0, binding = 1) uniform sampler2D albedo_filter_0;
layout(set = 0, binding = 2) uniform sampler2D albedo_filter_1;
layout(set = 0, binding = 3) uniform sampler2D albedo_filter_2;
layout(set = 0, binding = 4) uniform sampler2D albedo_filter_3;
layout(set = 0, binding = 5) uniform sampler2D albedo_filter_4;
layout(set = 0, binding = 6) uniform sampler2D albedo_filter_5;

layout(push_constant, std430) uniform DrawIndex {
	vec4 transform_0;
	vec4 transform_1;
	vec4 transform_2;
	vec4 albedo;
	uint sampler_class;
	uint flags;
	uint padding_0;
	uint padding_1;
} draw_data;

vec4 sample_albedo(vec2 p_uv) {
	switch (draw_data.sampler_class) {
		case 0:
			return texture(albedo_filter_0, p_uv);
		case 1:
			return texture(albedo_filter_1, p_uv);
		case 2:
			return texture(albedo_filter_2, p_uv);
		case 3:
			return texture(albedo_filter_3, p_uv);
		case 4:
			return texture(albedo_filter_4, p_uv);
		default:
			return texture(albedo_filter_5, p_uv);
	}
}

void main() {
	frag_color = sample_albedo(uv_interp) * draw_data.albedo;
}
