
#[vertex]

#version 450

#VERSION_DEFINES

#ifdef CR_MESH_SCENE
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 32) in;
layout(triangles, max_vertices = 96, max_primitives = 32) out;
layout(location = 0) out vec3 world_position_interp[];
layout(location = 1) out vec3 shading_normal_interp[];
layout(location = 2) out vec4 tangent_interp[];
layout(location = 3) out vec2 uv_interp[];
layout(location = 4) flat out uint material_index_interp[];

layout(set = 1, binding = 0, std430) readonly buffer PackedVertices { uint words[]; } vertices;
layout(set = 1, binding = 1, std430) readonly buffer PageIndices { uint data[]; } indices;
layout(set = 1, binding = 2, std430) readonly buffer DrawRecords { uint ids[]; } visible;
layout(push_constant, std430) uniform PageRange { uint first_command; } draw_range;
#else
layout(location = 0) in vec3 vertex_position;
layout(location = 1) in vec4 vertex_normal;
layout(location = 2) in vec4 vertex_tangent;
layout(location = 4) in vec2 vertex_uv;

layout(location = 0) out vec3 world_position_interp;
layout(location = 1) out vec3 shading_normal_interp;
layout(location = 2) out vec4 tangent_interp;
layout(location = 3) out vec2 uv_interp;
layout(location = 4) flat out uint material_index_interp;
#endif

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
} camera_data;

// GPU_SCENE_RECORDS selects the variant that the GPU scene path draws with. It
// reads the persistent record of binding 17 at gl_InstanceIndex instead of the
// per-frame instance record that the push constant addresses.
#ifdef GPU_SCENE_RECORDS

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

layout(set = 0, binding = 17, std430) readonly buffer SceneRecords {
	SceneRecord records[];
} scene_records;

#else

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

#endif

#ifdef CR_MESH_SCENE
// A workgroup expands up to 32 indexed triangles. The pool already rebases
// each index to its page. The fragment-stage material ABI is unchanged.
void main() {
	SceneRecord instance = scene_records.records[visible.ids[draw_range.first_command + gl_DrawID]];
	uint group = gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x;
	uint base = group * 32u;
	uint triangles = instance.index_count / 3u;
	uint count = min(32u, triangles - min(base, triangles));
	SetMeshOutputsEXT(3u * count, count);
	uint lane = gl_LocalInvocationIndex;
	if (lane >= count) {
		return;
	}
	mat4 model = transpose(mat4(instance.transform_0, instance.transform_1, instance.transform_2, vec4(0.0, 0.0, 0.0, 1.0)));
	mat3 normal_matrix = transpose(inverse(mat3(model)));
	for (uint corner = 0u; corner < 3u; ++corner) {
		uint dst = lane * 3u + corner;
		uint offset = indices.data[instance.first_index + base * 3u + dst] * 8u;
		vec3 position = uintBitsToFloat(uvec3(vertices.words[offset], vertices.words[offset + 1u], vertices.words[offset + 2u]));
		vec3 normal = unpackSnorm4x8(vertices.words[offset + 3u]).xyz;
		vec4 tangent = unpackSnorm4x8(vertices.words[offset + 4u]);
		vec4 world = model * vec4(position, 1.0);
		gl_MeshVerticesEXT[dst].gl_Position = camera_data.view_projection * world;
		world_position_interp[dst] = world.xyz;
		shading_normal_interp[dst] = normalize(normal_matrix * normal);
		tangent_interp[dst] = vec4(normalize(mat3(model) * tangent.xyz), tangent.w);
		uv_interp[dst] = uintBitsToFloat(uvec2(vertices.words[offset + 5u], vertices.words[offset + 6u]));
		material_index_interp[dst] = instance.material_index;
	}
	gl_PrimitiveTriangleIndicesEXT[lane] = uvec3(3u * lane, 3u * lane + 1u, 3u * lane + 2u);
}
#else
void main() {
#ifdef GPU_SCENE_RECORDS
	SceneRecord instance = scene_records.records[gl_InstanceIndex];
#else
	InstanceData instance = instances.records[draw_index.instance_index];
#endif
	mat4 model = transpose(mat4(
			instance.transform_0,
			instance.transform_1,
			instance.transform_2,
			vec4(0.0, 0.0, 0.0, 1.0)));
	mat3 normal_matrix = transpose(inverse(mat3(model)));
	vec4 world_position = model * vec4(vertex_position, 1.0);
	world_position_interp = world_position.xyz;
	shading_normal_interp = normalize(normal_matrix * vertex_normal.xyz);
	tangent_interp = vec4(normalize(mat3(model) * vertex_tangent.xyz), vertex_tangent.w);
	uv_interp = vertex_uv;
	material_index_interp = instance.material_index;
	gl_Position = camera_data.view_projection * world_position;
}

#endif

#[fragment]

#version 450

#VERSION_DEFINES
#ifdef CR_INDEXED_PAGES
#extension GL_EXT_nonuniform_qualifier : require
#endif

layout(location = 0) in vec3 world_position_interp;
layout(location = 1) in vec3 shading_normal_interp;
layout(location = 2) in vec4 tangent_interp;
layout(location = 3) in vec2 uv_interp;
layout(location = 4) flat in uint material_index_interp;

layout(location = 0) out vec4 world_position_out;
layout(location = 1) out vec4 normal_roughness_out;
layout(location = 2) out vec4 albedo_out;
layout(location = 3) out vec4 material_out;
layout(location = 4) out vec4 emission_out;
// CUSTOM_RENDERER_SURFACE_OUTPUT_DECLARATIONS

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

const uint MATERIAL_FLAG_HAS_ALBEDO_TEXTURE = 1U << 0;
const uint MATERIAL_FLAG_HAS_NORMAL_TEXTURE = 1U << 1;
const uint MATERIAL_FLAG_DOUBLE_SIDED = 1U << 2;
const uint MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE = 1U << 3;
const uint MATERIAL_FLAG_HAS_METALLIC_TEXTURE = 1U << 4;
const uint MATERIAL_FLAG_HAS_AO_TEXTURE = 1U << 5;
const uint MATERIAL_FLAG_HAS_EMISSION_TEXTURE = 1U << 6;
const uint MATERIAL_FLAG_EMISSION_OP_MULTIPLY = 1U << 25;
const uint MATERIAL_METALLIC_CHANNEL_SHIFT = 8U;
const uint MATERIAL_ROUGHNESS_CHANNEL_SHIFT = 11U;
const uint MATERIAL_AO_CHANNEL_SHIFT = 14U;
const uint MATERIAL_CHANNEL_MASK = 0x7U;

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

float sample_texture_channel(vec4 color, uint channel) {
	if (channel == 1U) {
		return color.g;
	}
	if (channel == 2U) {
		return color.b;
	}
	if (channel == 3U) {
		return color.a;
	}
	if (channel == 4U) {
		return dot(color.rgb, vec3(0.333333));
	}
	return color.r;
}

const uint MATERIAL_TEXTURE_ALBEDO = 0U;
const uint MATERIAL_TEXTURE_NORMAL = 1U;
const uint MATERIAL_TEXTURE_ROUGHNESS = 2U;
const uint MATERIAL_TEXTURE_METALLIC = 3U;
const uint MATERIAL_TEXTURE_AO = 4U;
const uint MATERIAL_TEXTURE_EMISSION = 5U;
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

vec2 oct_wrap(vec2 p_value) {
	return (1.0 - abs(p_value.yx)) * vec2(
			p_value.x >= 0.0 ? 1.0 : -1.0,
			p_value.y >= 0.0 ? 1.0 : -1.0);
}

vec2 oct_encode(vec3 p_normal) {
	p_normal /= max(abs(p_normal.x) + abs(p_normal.y) + abs(p_normal.z), 0.0001);
	if (p_normal.z < 0.0) {
		p_normal.xy = oct_wrap(p_normal.xy);
	}
	return p_normal.xy * 0.5 + 0.5;
}

void main() {
	MaterialData material = materials.records[material_index_interp];
	const vec2 uv = uv_interp * material.uv1_scale.xy + material.uv1_offset.xy;
	vec4 albedo = material.albedo;
	if ((material.flags & MATERIAL_FLAG_HAS_ALBEDO_TEXTURE) != 0U) {
		albedo *= sample_material_page(
				material, MATERIAL_TEXTURE_ALBEDO, uv);
	}
	if (material.alpha_scissor_threshold > 0.0 && albedo.a < material.alpha_scissor_threshold) {
		discard;
	}

	vec3 normal = normalize(shading_normal_interp);
	if (!gl_FrontFacing && (material.flags & MATERIAL_FLAG_DOUBLE_SIDED) != 0U) {
		normal = -normal;
	}
	vec3 tangent = tangent_interp.xyz;
	if ((material.flags & MATERIAL_FLAG_HAS_NORMAL_TEXTURE) != 0U) {
		vec2 sampled_normal_xy =
				sample_material_page(
						material, MATERIAL_TEXTURE_NORMAL, uv).xy *
						2.0 -
				1.0;
		float sampled_normal_z = sqrt(
				max(0.0, 1.0 - dot(sampled_normal_xy, sampled_normal_xy)));
		vec3 sampled_normal = vec3(
				sampled_normal_xy, sampled_normal_z);
		tangent = normalize(tangent - normal * dot(normal, tangent));
		vec3 bitangent = normalize(cross(normal, tangent)) * sign(tangent_interp.w);
		normal = normalize(mat3(tangent, bitangent, normal) * sampled_normal);
		if (!gl_FrontFacing && (material.flags & MATERIAL_FLAG_DOUBLE_SIDED) != 0U) {
			normal = -normal;
		}
	}

	float roughness = material.roughness;
	if ((material.flags & MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE) != 0U) {
		const uint channel =
				(material.flags >> MATERIAL_ROUGHNESS_CHANNEL_SHIFT) &
				MATERIAL_CHANNEL_MASK;
		roughness *= sample_texture_channel(
				sample_material_page(
						material, MATERIAL_TEXTURE_ROUGHNESS, uv),
				channel);
	}
	float metallic = material.metallic;
	if ((material.flags & MATERIAL_FLAG_HAS_METALLIC_TEXTURE) != 0U) {
		const uint channel =
				(material.flags >> MATERIAL_METALLIC_CHANNEL_SHIFT) &
				MATERIAL_CHANNEL_MASK;
		metallic *= sample_texture_channel(
				sample_material_page(
						material, MATERIAL_TEXTURE_METALLIC, uv),
				channel);
	}
	float ao = material.ao;
	if ((material.flags & MATERIAL_FLAG_HAS_AO_TEXTURE) != 0U) {
		const uint channel =
				(material.flags >> MATERIAL_AO_CHANNEL_SHIFT) &
				MATERIAL_CHANNEL_MASK;
		ao *= sample_texture_channel(
				sample_material_page(
						material, MATERIAL_TEXTURE_AO, uv),
				channel);
	}
	vec3 emission = material.emission.rgb;
	if ((material.flags & MATERIAL_FLAG_HAS_EMISSION_TEXTURE) != 0U) {
		vec3 emission_texture = sample_material_page(
				material, MATERIAL_TEXTURE_EMISSION, uv).rgb;
		if ((material.flags & MATERIAL_FLAG_EMISSION_OP_MULTIPLY) != 0U) {
			emission *= emission_texture;
		} else {
			emission += emission_texture;
		}
	}

	world_position_out = vec4(world_position_interp, 1.0);
	normal_roughness_out = vec4(
			oct_encode(normalize(normal)),
			clamp(roughness, 0.04, 1.0),
			1.0);
	albedo_out = vec4(albedo.rgb, 1.0);
	material_out = vec4(
			clamp(metallic, 0.0, 1.0),
			clamp(ao, 0.0, 1.0),
			1.0,
			clamp(material.emission.w, 0.0, 1.0));
	emission_out = vec4(max(emission, vec3(0.0)), 1.0);
// CUSTOM_RENDERER_SURFACE_OUTPUT_WRITES
}
