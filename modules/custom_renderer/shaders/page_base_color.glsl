#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 vertex_position;
layout(location = 4) in vec2 vertex_uv;
layout(location = 0) out vec2 uv_interp;
layout(location = 1) flat out uint material_index_interp;

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
} camera_data;

struct InstanceData {
	vec4 transform_0;
	vec4 transform_1;
	vec4 transform_2;
	uint material_index;
	uint object_id;
	uint flags;
	uint padding;
};

layout(set = 0, binding = 17, std430) readonly buffer Instances {
	InstanceData records[];
} instances;

layout(push_constant, std430) uniform DrawIndex {
	uint instance_index;
} draw_index;

void main() {
	InstanceData instance = instances.records[draw_index.instance_index];
	uv_interp = vertex_uv;
	material_index_interp = instance.material_index;
	mat4 model = transpose(mat4(
			instance.transform_0,
			instance.transform_1,
			instance.transform_2,
			vec4(0.0, 0.0, 0.0, 1.0)));
	gl_Position = camera_data.view_projection * model * vec4(vertex_position, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec2 uv_interp;
layout(location = 1) flat in uint material_index_interp;
layout(location = 0) out vec4 frag_color;

layout(set = 0, binding = 1) uniform sampler2DArray albedo_page_0;
layout(set = 0, binding = 2) uniform sampler2DArray albedo_page_1;
layout(set = 0, binding = 3) uniform sampler2DArray albedo_page_2;
layout(set = 0, binding = 4) uniform sampler2DArray albedo_page_3;
layout(set = 0, binding = 5) uniform sampler2DArray albedo_page_4;
layout(set = 0, binding = 6) uniform sampler2DArray albedo_page_5;
layout(set = 0, binding = 7) uniform sampler2DArray albedo_page_6;
layout(set = 0, binding = 8) uniform sampler2DArray albedo_page_7;
layout(set = 0, binding = 9) uniform sampler2DArray albedo_page_8;
layout(set = 0, binding = 10) uniform sampler2DArray albedo_page_9;
layout(set = 0, binding = 11) uniform sampler2DArray albedo_page_10;
layout(set = 0, binding = 12) uniform sampler2DArray albedo_page_11;
layout(set = 0, binding = 13) uniform sampler2DArray albedo_page_12;
layout(set = 0, binding = 14) uniform sampler2DArray albedo_page_13;
layout(set = 0, binding = 15) uniform sampler2DArray albedo_page_14;
layout(set = 0, binding = 16) uniform sampler2DArray albedo_page_15;

struct MaterialData {
	vec4 albedo;
	vec4 emission;
	uint albedo_page;
	uint albedo_layer;
	uint sampler_class;
	uint flags;
	float roughness;
	float metallic;
	float ao;
	float alpha_scissor_threshold;
};

layout(set = 0, binding = 18, std430) readonly buffer Materials {
	MaterialData records[];
} materials;

vec4 sample_albedo(vec3 p_uv_layer, uint p_page) {
	switch (p_page) {
		case 0:
			return texture(albedo_page_0, p_uv_layer);
		case 1:
			return texture(albedo_page_1, p_uv_layer);
		case 2:
			return texture(albedo_page_2, p_uv_layer);
		case 3:
			return texture(albedo_page_3, p_uv_layer);
		case 4:
			return texture(albedo_page_4, p_uv_layer);
		case 5:
			return texture(albedo_page_5, p_uv_layer);
		case 6:
			return texture(albedo_page_6, p_uv_layer);
		case 7:
			return texture(albedo_page_7, p_uv_layer);
		case 8:
			return texture(albedo_page_8, p_uv_layer);
		case 9:
			return texture(albedo_page_9, p_uv_layer);
		case 10:
			return texture(albedo_page_10, p_uv_layer);
		case 11:
			return texture(albedo_page_11, p_uv_layer);
		case 12:
			return texture(albedo_page_12, p_uv_layer);
		case 13:
			return texture(albedo_page_13, p_uv_layer);
		case 14:
			return texture(albedo_page_14, p_uv_layer);
		default:
			return texture(albedo_page_15, p_uv_layer);
	}
}

void main() {
	MaterialData material = materials.records[material_index_interp];
	frag_color = sample_albedo(vec3(uv_interp, float(material.albedo_layer)), material.albedo_page) * material.albedo;
}
