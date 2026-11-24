#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 vertex_position;
layout(location = 4) in vec2 vertex_uv;
layout(location = 0) out vec2 uv_interp;

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
} camera_data;

layout(push_constant, std430) uniform DrawData {
	mat4 model;
	vec4 modulate;
} draw_data;

void main() {
	uv_interp = vertex_uv;
	gl_Position = camera_data.view_projection * draw_data.model * vec4(vertex_position, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec2 uv_interp;
layout(location = 0) out vec4 frag_color;

layout(set = 0, binding = 1) uniform sampler2D albedo_texture;

layout(push_constant, std430) uniform DrawData {
	mat4 model;
	vec4 modulate;
} draw_data;

void main() {
	frag_color = texture(albedo_texture, uv_interp) * draw_data.modulate;
}
