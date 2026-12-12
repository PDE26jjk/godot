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

void main() {
	InstanceData instance = instances.records[gl_InstanceIndex];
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
#ifdef CR_INDEXED_PAGES
#extension GL_EXT_nonuniform_qualifier : require
#endif

layout(location = 0) in vec2 uv_interp;
layout(location = 1) flat in uint material_index_interp;
layout(location = 0) out vec4 frag_color;

#ifdef CR_INDEXED_PAGES
layout(set = 0, binding = 1) uniform sampler2DArray material_pages[16];
#else
layout(set = 0, binding = 1) uniform sampler2DArray material_page_0;
layout(set = 0, binding = 2) uniform sampler2DArray material_page_1;
layout(set = 0, binding = 3) uniform sampler2DArray material_page_2;
layout(set = 0, binding = 4) uniform sampler2DArray material_page_3;
layout(set = 0, binding = 5) uniform sampler2DArray material_page_4;
layout(set = 0, binding = 6) uniform sampler2DArray material_page_5;
layout(set = 0, binding = 7) uniform sampler2DArray material_page_6;
layout(set = 0, binding = 8) uniform sampler2DArray material_page_7;
layout(set = 0, binding = 9) uniform sampler2DArray material_page_8;
layout(set = 0, binding = 10) uniform sampler2DArray material_page_9;
layout(set = 0, binding = 11) uniform sampler2DArray material_page_10;
layout(set = 0, binding = 12) uniform sampler2DArray material_page_11;
layout(set = 0, binding = 13) uniform sampler2DArray material_page_12;
layout(set = 0, binding = 14) uniform sampler2DArray material_page_13;
layout(set = 0, binding = 15) uniform sampler2DArray material_page_14;
layout(set = 0, binding = 16) uniform sampler2DArray material_page_15;
#endif

struct MaterialData {
	vec4 albedo;
	vec4 emission;
	uint texture_placements_low;
	uint texture_placements_high;
	uint flags;
	float roughness;
	float metallic;
	float ao;
	float alpha_scissor_threshold;
	uint padding;
	vec4 uv1_scale;
	vec4 uv1_offset;
};

layout(set = 0, binding = 18, std430) readonly buffer Materials {
	MaterialData records[];
} materials;

const uint PLACEMENTS_PER_WORD = 3U;
const uint PLACEMENT_BITS = 9U;
const uint PLACEMENT_MASK = (1U << PLACEMENT_BITS) - 1U;
const uint PAGE_MASK = 0x0FU;
const uint LAYER_SHIFT = 4U;

vec4 sample_material_page(MaterialData p_material, uint p_channel, vec2 p_uv) {
	const uint word = p_channel < PLACEMENTS_PER_WORD
			? p_material.texture_placements_low
			: p_material.texture_placements_high;
	const uint channel_in_word = p_channel < PLACEMENTS_PER_WORD
			? p_channel
			: p_channel - PLACEMENTS_PER_WORD;
	const uint placement =
			(word >> (channel_in_word * PLACEMENT_BITS)) & PLACEMENT_MASK;
	const uint page = placement & PAGE_MASK;
	const uint layer = placement >> LAYER_SHIFT;
	const vec3 uv_layer = vec3(p_uv, float(layer));
#ifdef CR_INDEXED_PAGES
	return texture(material_pages[nonuniformEXT(page)], uv_layer);
#else
	switch (page) {
		case 0:
			return texture(material_page_0, uv_layer);
		case 1:
			return texture(material_page_1, uv_layer);
		case 2:
			return texture(material_page_2, uv_layer);
		case 3:
			return texture(material_page_3, uv_layer);
		case 4:
			return texture(material_page_4, uv_layer);
		case 5:
			return texture(material_page_5, uv_layer);
		case 6:
			return texture(material_page_6, uv_layer);
		case 7:
			return texture(material_page_7, uv_layer);
		case 8:
			return texture(material_page_8, uv_layer);
		case 9:
			return texture(material_page_9, uv_layer);
		case 10:
			return texture(material_page_10, uv_layer);
		case 11:
			return texture(material_page_11, uv_layer);
		case 12:
			return texture(material_page_12, uv_layer);
		case 13:
			return texture(material_page_13, uv_layer);
		case 14:
			return texture(material_page_14, uv_layer);
		default:
			return texture(material_page_15, uv_layer);
	}
#endif
}

void main() {
	MaterialData material = materials.records[material_index_interp];
	const vec2 uv = uv_interp * material.uv1_scale.xy + material.uv1_offset.xy;
	frag_color = sample_material_page(material, 0U, uv) * material.albedo;
}
