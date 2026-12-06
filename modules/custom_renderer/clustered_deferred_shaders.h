/**************************************************************************/
/*  clustered_deferred_shaders.h                                          */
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

#ifndef CLUSTERED_DEFERRED_SHADERS_H
#define CLUSTERED_DEFERRED_SHADERS_H

static const char clustered_deferred_surface_shader[] = R"glsl(
#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 vertex_position;
layout(location = 1) in vec4 vertex_normal;
layout(location = 2) in vec4 vertex_tangent;
layout(location = 4) in vec2 vertex_uv;

layout(location = 0) out vec3 world_position_interp;
layout(location = 1) out vec3 shading_normal_interp;
layout(location = 2) out vec4 tangent_interp;
layout(location = 3) out vec2 uv_interp;
layout(location = 4) flat out uint material_index_interp;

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

#[fragment]

#version 450

#VERSION_DEFINES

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
}
)glsl";

static const char clustered_deferred_lighting_shader[] = R"glsl(
#[vertex]

#version 450

#VERSION_DEFINES

void main() {
	vec2 position = vec2(-1.0);
	if (gl_VertexIndex == 1) {
		position = vec2(3.0, -1.0);
	} else if (gl_VertexIndex == 2) {
		position = vec2(-1.0, 3.0);
	}
	gl_Position = vec4(position, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) out vec4 frag_color;

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
	vec4 clear_color;
	vec4 camera_position;
	uint light_count;
	uint padding_0;
	uint cluster_tile_size;
	uint padding_2;
	mat4 view_matrix;
	vec4 cluster_params;
	vec4 cluster_depth;
} camera_data;

layout(set = 0, binding = 1) uniform sampler2D world_position_texture;
layout(set = 0, binding = 2) uniform sampler2D normal_roughness_texture;
layout(set = 0, binding = 3) uniform sampler2D albedo_texture;
layout(set = 0, binding = 4) uniform sampler2D material_texture;
layout(set = 0, binding = 5) uniform sampler2D emission_texture;
layout(set = 0, binding = 7) uniform sampler2D dfg_texture;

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

layout(set = 0, binding = 6, std430) readonly buffer Lights {
	LightData records[];
} lights;

layout(set = 0, binding = 8, std430) readonly buffer VisibleLights {
	uint record_indices[];
} visible_lights;

layout(set = 0, binding = 9, std430) readonly buffer ClusterOffsets {
	uint offsets[];
} cluster_offsets;

layout(set = 0, binding = 10, std430) readonly buffer ClusterCounts {
	uint counts[];
} cluster_counts;

layout(set = 0, binding = 11, std430) readonly buffer LocalIndices {
	uint indices[];
} local_light_indices;

layout(set = 0, binding = 12, std430) readonly buffer GlobalIndices {
	uint indices[];
} global_light_indices;

layout(set = 0, binding = 13, std430) readonly buffer ClusterRuntime {
	uint global_light_count;
	uint fallback;
	uint local_reference_count;
	uint maximum_cell_count;
} cluster_runtime;

layout(set = 0, binding = 14) uniform sampler2D directional_shadow_texture;
layout(set = 0, binding = 15) uniform sampler2D positional_shadow_texture;

struct ShadowViewRecord {
	mat4 view_projection;
	vec4 atlas_rect;
	vec4 parameters;
	vec4 extra;
	vec4 soft;
};

layout(set = 0, binding = 16, std430) readonly buffer ShadowViews {
	ShadowViewRecord records[];
} shadow_views;

const float PI = 3.14159265359;

vec2 oct_wrap(vec2 p_value) {
	return (1.0 - abs(p_value.yx)) * vec2(
			p_value.x >= 0.0 ? 1.0 : -1.0,
			p_value.y >= 0.0 ? 1.0 : -1.0);
}

vec3 oct_decode(vec2 p_encoded) {
	vec2 value = p_encoded * 2.0 - 1.0;
	vec3 normal = vec3(value, 1.0 - abs(value.x) - abs(value.y));
	if (normal.z < 0.0) {
		normal.xy = oct_wrap(normal.xy);
	}
	return normalize(normal);
}

float D_GGX(float NdotH, float roughness) {
	float a = NdotH * roughness;
	float k = roughness / (1.0 - NdotH * NdotH + a * a);
	float distribution = k * k / PI;
	return clamp(distribution, 0.0, 1.0);
}

float V_GGX(float NdotL, float NdotV, float alpha) {
	float visibility = 0.5 / mix(
			2.0 * NdotL * NdotV, NdotL + NdotV, alpha);
	return clamp(visibility, 0.0, 1.0);
}

float schlick_fresnel(float cosine) {
	float m = 1.0 - cosine;
	float m2 = m * m;
	return m2 * m2 * m;
}

vec3 F0(float metallic, float specular, vec3 albedo) {
	float dielectric = 0.16 * specular * specular;
	return mix(vec3(dielectric), albedo, vec3(metallic));
}

vec2 prefiltered_dfg(float roughness, float NdotV) {
	return textureLod(
			dfg_texture, vec2(NdotV, 1.0 - roughness), 0.0).rg;
}

vec3 get_energy_compensation(vec3 f0, float environment_brdf) {
	return 1.0 + f0 * (1.0 / max(environment_brdf, 0.0001) - 1.0);
}

float get_omni_attenuation(float distance_to_light, float inv_range, float decay) {
	float normalized_distance = distance_to_light * inv_range;
	normalized_distance *= normalized_distance;
	normalized_distance *= normalized_distance;
	normalized_distance = max(1.0 - normalized_distance, 0.0);
	normalized_distance *= normalized_distance;
	return normalized_distance * pow(max(distance_to_light, 0.0001), -decay);
}

struct LightContribution {
	vec3 diffuse;
	vec3 specular;
	float maximum_ndotl;
	float maximum_light_specular;
	float distribution;
	float visibility;
	float fresnel;
	float ndotv;
	float ndoth;
	float ldoth;
};

LightContribution evaluate_light(
		LightData p_light,
		vec3 p_world_position,
		vec3 p_normal,
		vec3 p_view_direction,
		vec3 p_f0,
		vec3 p_energy_compensation,
		float p_roughness,
		float p_metallic,
		float p_ndotv,
		float p_shadow_visibility) {
	LightContribution contribution;
	contribution.diffuse = vec3(0.0);
	contribution.specular = vec3(0.0);
	contribution.maximum_ndotl = 0.0;
	contribution.maximum_light_specular = 0.0;
	contribution.distribution = 0.0;
	contribution.visibility = 0.0;
	contribution.fresnel = 0.0;
	contribution.ndotv = 0.0;
	contribution.ndoth = 0.0;
	contribution.ldoth = 0.0;

	vec3 light_direction;
	float attenuation = p_light.attenuation;
	if (p_light.type == 1U) {
		light_direction = normalize(p_light.direction.xyz);
	} else {
		vec3 light_delta = p_light.position.xyz - p_world_position;
		float distance_to_light = length(light_delta);
		if (distance_to_light <= 0.0001 ||
				distance_to_light >= p_light.range) {
			return contribution;
		}
		light_direction = light_delta / distance_to_light;
		attenuation *= get_omni_attenuation(
				distance_to_light,
				1.0 / max(p_light.range, 0.001),
				p_light.attenuation);
		if (p_light.type == 3U) {
			float spot_cos = dot(
					normalize(p_light.direction.xyz), -light_direction);
			if (spot_cos <= p_light.cos_outer) {
				return contribution;
			}
			float spot_rim = max(
					0.0001,
					(1.0 - spot_cos) /
							max(1.0 - p_light.cos_outer, 0.0001));
			attenuation *= 1.0 -
					pow(spot_rim, p_light.spot_attenuation);
		}
	}

	float ndotl = dot(p_normal, light_direction);
	if (ndotl <= 0.0 || attenuation <= 0.000001) {
		return contribution;
	}
	contribution.maximum_ndotl = ndotl;
	contribution.maximum_light_specular = p_light.direction.w;

	vec3 half_vector = normalize(p_view_direction + light_direction);
	float ndoth = clamp(dot(p_normal, half_vector), 0.0, 1.0);
	float ldoth = clamp(dot(light_direction, half_vector), 0.0, 1.0);
	vec3 radiance = p_light.color.rgb * p_light.color.a *
			attenuation * p_shadow_visibility;
	float alpha_ggx = p_roughness * p_roughness;
	float distribution = D_GGX(ndoth, alpha_ggx);
	float visibility = V_GGX(ndotl, p_ndotv, alpha_ggx);
	float f90 = clamp(50.0 * p_f0.g, p_metallic, 1.0);
	vec3 fresnel =
			p_f0 + (f90 - p_f0) * schlick_fresnel(ldoth);
	contribution.distribution = distribution;
	contribution.visibility = visibility;
	contribution.fresnel = fresnel.g;
	contribution.ndotv = ndotl;
	contribution.ndoth = ndoth;
	contribution.ldoth = ldoth;
	contribution.specular =
			p_energy_compensation * ndotl * distribution * fresnel *
			visibility * radiance * p_light.direction.w;

	if (p_metallic < 1.0) {
		float fd90_minus_1 =
				2.0 * ldoth * ldoth * p_roughness - 0.5;
		float fdv =
				1.0 + fd90_minus_1 * schlick_fresnel(p_ndotv);
		float fdl =
				1.0 + fd90_minus_1 * schlick_fresnel(ndotl);
		float diffuse_brdf_nl =
				(1.0 / PI) * fdv * fdl * ndotl;
		contribution.diffuse = radiance * diffuse_brdf_nl;
	}
	return contribution;
}

float sample_shadow_pcf(
		sampler2D p_shadow_texture,
		vec2 p_uv,
		float p_depth,
		float p_bias,
		float p_texel_size,
		float p_radius) {
	if (any(lessThan(p_uv, vec2(0.0))) ||
			any(greaterThan(p_uv, vec2(1.0)))) {
		return 1.0;
	}
	float visibility = 0.0;
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			vec2 offset = vec2(float(x), float(y)) *
					p_texel_size * p_radius;
			float stored_depth = textureLod(
					p_shadow_texture, p_uv + offset, 0.0).r;
			visibility += p_depth + p_bias >= stored_depth ? 1.0 : 0.0;
		}
	}
	return visibility / 9.0;
}

float debug_pcss_blockers = 0.0;
float debug_pcss_penumbra = 0.0;
float debug_shadow_receiver_depth = 0.0;
float debug_shadow_blocker_depth = 0.0;

float sample_shadow_pcss(
		sampler2D p_shadow_texture,
		vec2 p_uv,
		float p_depth,
		float p_bias,
		float p_texel_size,
		float p_size,
		float p_blur) {
	float search_radius = max(1.0, p_blur * 6.0 + p_size);
	vec2 search_step = vec2(p_texel_size * search_radius);
	float blocker_depth = 0.0;
	float blocker_count = 0.0;
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			float sampled = textureLod(
					p_shadow_texture,
					p_uv + vec2(float(x), float(y)) * search_step,
					0.0).r;
			if (sampled > p_depth + p_bias) {
				blocker_depth += sampled;
				blocker_count += 1.0;
			}
		}
	}
	if (blocker_count <= 0.0) {
		debug_pcss_blockers = 0.0;
		debug_pcss_penumbra = 0.0;
		debug_shadow_receiver_depth = p_depth;
		debug_shadow_blocker_depth = 0.0;
		return 1.0;
	}
	blocker_depth /= blocker_count;
	float penumbra = clamp(
			(blocker_depth - p_depth - p_bias) /
					max(1.0 - blocker_depth, 0.0001),
			0.0,
			1.0);
	debug_pcss_blockers = blocker_count / 9.0;
	debug_pcss_penumbra = penumbra;
	debug_shadow_receiver_depth = p_depth;
	debug_shadow_blocker_depth = blocker_depth;
	return sample_shadow_pcf(
			p_shadow_texture,
			p_uv,
			p_depth,
			p_bias,
			p_texel_size,
			max(1.0, search_radius * penumbra));
}

float sample_omni_shadow(
		sampler2D p_shadow_texture,
		vec2 p_coordinate,
		vec4 p_uv_rect,
		vec2 p_flip_offset,
		float p_depth,
		float p_bias,
		float p_texel_size) {
	float visibility = 0.0;
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			vec2 sample_coordinate =
					p_coordinate +
					vec2(float(x), float(y)) * p_texel_size;
			bool flip = dot(
					sample_coordinate,
					sample_coordinate) > 1.0;
			if (flip) {
				float length_squared =
						dot(sample_coordinate, sample_coordinate);
				sample_coordinate *= 2.0 /
						sqrt(length_squared) - 1.0;
			}
			vec2 uv = sample_coordinate * 0.5 + 0.5;
			uv = p_uv_rect.xy + uv * p_uv_rect.zw;
			if (flip) {
				uv += p_flip_offset;
			}
			float stored_depth = textureLod(
					p_shadow_texture, uv, 0.0).r;
			visibility +=
					p_depth + p_bias >= stored_depth ? 1.0 : 0.0;
		}
	}
	return visibility / 9.0;
}

float sample_shadow_filtered(
		sampler2D p_shadow_texture,
		vec2 p_uv,
		float p_depth,
		float p_bias,
		float p_texel_size,
		ShadowViewRecord p_record) {
	if (camera_data.cluster_depth.w > 0.5) {
		return sample_shadow_pcss(
				p_shadow_texture,
				p_uv,
				p_depth,
				p_bias,
				p_texel_size,
				p_record.soft.x,
				p_record.soft.y);
	}
	return sample_shadow_pcf(
			p_shadow_texture,
			p_uv,
			p_depth,
			p_bias,
			p_texel_size,
			1.0);
}

float sample_light_shadow(
		LightData p_light,
		vec3 p_world_position,
		vec3 p_normal) {
	if ((p_light.flags & 1U) == 0U ||
			p_light.shadow_index == 0xFFFFFFFFU) {
		return 1.0;
	}
	vec4 camera_position =
			camera_data.view_matrix * vec4(p_world_position, 1.0);
	vec3 camera_normal =
			mat3(camera_data.view_matrix) * p_normal;
	if (p_light.type == 1U) {
		ShadowViewRecord selected = shadow_views.records[
				p_light.shadow_index];
		float view_depth = -(
				camera_data.view_matrix *
				vec4(p_world_position, 1.0)).z;
		for (uint cascade = 1U; cascade < 4U; cascade++) {
			ShadowViewRecord candidate = shadow_views.records[
					p_light.shadow_index + cascade];
			if (candidate.extra.w <= 0.5 ||
					view_depth <= selected.parameters.w) {
				break;
			}
			selected = candidate;
		}
		if (selected.extra.w <= 0.5) {
			return 1.0;
		}
		vec3 light_direction = normalize(p_light.direction.xyz);
		vec3 biased_world_position =
				p_world_position +
				light_direction * selected.parameters.x;
		vec3 base_normal_bias =
				p_normal *
				(1.0 - max(0.0, dot(light_direction, -p_normal)));
		vec3 normal_bias =
				base_normal_bias * selected.parameters.y;
		normal_bias -=
				light_direction * dot(light_direction, normal_bias);
		biased_world_position += normal_bias;
		vec4 clip = selected.view_projection *
				(camera_data.view_matrix *
						vec4(biased_world_position, 1.0));
		if (clip.w <= 0.0001) {
			return 1.0;
		}
		vec3 coordinate = clip.xyz / clip.w;
		float visibility = sample_shadow_filtered(
				directional_shadow_texture,
				coordinate.xy,
				coordinate.z,
				0.0,
				selected.parameters.z,
				selected);
		return mix(1.0, visibility, selected.extra.z);
	}
	if (p_light.type == 3U) {
		ShadowViewRecord record =
				shadow_views.records[p_light.shadow_index];
		if (record.extra.w <= 0.5) {
			return 1.0;
		}
		vec3 light_delta =
				p_light.position.xyz - p_world_position;
		float light_length = length(light_delta);
		vec3 light_direction =
				light_delta / max(light_length, 0.0001);
		vec3 normal_bias =
				p_normal * light_length * record.parameters.y *
				(1.0 - abs(dot(p_normal, light_direction)));
		vec4 clip = record.view_projection *
				(camera_data.view_matrix *
						vec4(p_world_position + normal_bias, 1.0));
		if (clip.w <= 0.0001) {
			return 1.0;
		}
		vec3 coordinate = clip.xyz / clip.w;
		vec2 local_uv = clamp(
				coordinate.xy,
				vec2(0.0),
				vec2(1.0));
		vec2 uv = record.atlas_rect.xy +
				local_uv * record.atlas_rect.zw;
		float visibility = sample_shadow_filtered(
				positional_shadow_texture,
				uv,
				coordinate.z,
				record.parameters.x,
				record.parameters.z,
				record);
		return mix(1.0, visibility, record.extra.z);
	}
	if (p_light.type == 2U) {
		ShadowViewRecord record =
				shadow_views.records[p_light.shadow_index];
		if (record.extra.w <= 0.5) {
			return 1.0;
		}
		vec3 local_position = (
				record.view_projection *
				camera_position).xyz;
		float shadow_length = length(local_position);
		if (shadow_length <= 0.0001) {
			return 1.0;
		}
		vec3 local_direction = local_position / shadow_length;
		vec3 local_normal = normalize(
				mat3(record.view_projection) * camera_normal);
		vec3 biased_direction = normalize(
				local_direction +
				local_normal * record.parameters.y *
						(1.0 - abs(dot(local_normal, local_direction))));
		vec2 dual_offset = record.extra.xy;
		vec4 uv_rect = record.atlas_rect;
		uv_rect.xy += vec2(record.parameters.z);
		uv_rect.zw -= vec2(record.parameters.z * 2.0);
		vec2 flip_offset = dual_offset;
		if (biased_direction.z >= 0.0) {
			uv_rect.xy += dual_offset;
			flip_offset *= -1.0;
		}
		biased_direction.z = 1.0 + abs(biased_direction.z);
		vec2 coordinate = biased_direction.xy / biased_direction.z;
		float depth = 1.0 -
				(shadow_length - record.parameters.x) /
						max(p_light.range, 0.001);
		float visibility = sample_omni_shadow(
				positional_shadow_texture,
				coordinate,
				uv_rect,
				flip_offset,
				depth,
				0.0,
				record.parameters.z / max(uv_rect.z, 0.0001) * 2.0);
		return mix(1.0, visibility, record.extra.z);
	}
	return 1.0;
}

bool light_affects_surface(
		LightData p_light,
		vec3 p_world_position,
		vec3 p_normal) {
	if (p_light.type == 1U) {
		return dot(p_normal, normalize(p_light.direction.xyz)) > 0.0;
	}
	vec3 light_delta = p_light.position.xyz - p_world_position;
	float distance_to_light = length(light_delta);
	if (distance_to_light <= 0.0001 ||
			distance_to_light >= p_light.range) {
		return false;
	}
	vec3 light_direction = light_delta / distance_to_light;
	if (p_light.type == 3U) {
		float spot_cos = dot(
				normalize(p_light.direction.xyz), -light_direction);
		if (spot_cos <= p_light.cos_outer) {
			return false;
		}
	}
	return dot(p_normal, light_direction) > 0.0;
}

)glsl"
														 R"glsl(
uint cluster_depth_slice(vec3 p_world_position) {
	float depth = max(
			-(camera_data.view_matrix *
					vec4(p_world_position, 1.0)).z,
			0.0001);
	float near_plane = max(camera_data.cluster_depth.x, 0.0001);
	float far_plane =
			max(camera_data.cluster_depth.y, near_plane + 0.0001);
	float normalized_depth;
	if (camera_data.cluster_params.w > 0.5) {
		normalized_depth =
				(depth - near_plane) / (far_plane - near_plane);
	} else {
		normalized_depth = log(max(depth, near_plane) / near_plane) /
				log(far_plane / near_plane);
	}
	return uint(clamp(
			floor(normalized_depth *
					camera_data.cluster_params.z),
			0.0,
			camera_data.cluster_params.z - 1.0));
}

struct SurfaceSample {
	bool covered;
	vec3 world_position;
	vec3 normal;
	vec3 albedo;
	vec3 emission;
	float roughness;
	float metallic;
	float ao;
	float specular;
};

SurfaceSample load_surface(ivec2 p_pixel) {
	SurfaceSample surface;
	vec4 material = texelFetch(material_texture, p_pixel, 0);
	surface.covered = material.z >= 0.5;
	if (!surface.covered) {
		return surface;
	}
	surface.world_position = texelFetch(world_position_texture, p_pixel, 0).xyz;
	vec4 normal_roughness = texelFetch(normal_roughness_texture, p_pixel, 0);
	surface.normal = oct_decode(normal_roughness.xy);
	surface.roughness = clamp(normal_roughness.z, 0.04, 1.0);
	surface.albedo = texelFetch(albedo_texture, p_pixel, 0).rgb;
	surface.emission = texelFetch(emission_texture, p_pixel, 0).rgb;
	surface.metallic = material.x;
	surface.ao = material.y;
	surface.specular = material.w;
	return surface;
}

void main() {
	ivec2 pixel = ivec2(gl_FragCoord.xy);
	SurfaceSample surface = load_surface(pixel);
	if (!surface.covered) {
		frag_color = camera_data.clear_color;
		return;
	}

	vec3 world_position = surface.world_position;
	vec3 normal = surface.normal;
	float roughness = surface.roughness;
	vec3 albedo = surface.albedo;
	float metallic = surface.metallic;
	float ao = surface.ao;
	float material_specular = surface.specular;
	vec3 emission = surface.emission;
	if (camera_data.padding_0 == 1U) {
		frag_color = vec4(albedo, 1.0);
		return;
	}
	if (camera_data.padding_0 == 2U) {
		frag_color = vec4(normal * 0.5 + 0.5, 1.0);
		return;
	}
	if (camera_data.padding_0 == 3U) {
		frag_color = vec4(roughness, metallic, ao, 1.0);
		return;
	}
	if (camera_data.padding_0 == 4U) {
		frag_color = vec4(fract(world_position), 1.0);
		return;
	}

	vec3 view_direction = normalize(camera_data.camera_position.xyz - world_position);
	float NdotV = clamp(dot(normal, view_direction), 0.0001, 1.0);
	vec3 f0 = F0(metallic, material_specular, albedo);
	if (camera_data.padding_0 == 5U) {
		frag_color = vec4(f0, 1.0);
		return;
	}
	vec2 environment_brdf = prefiltered_dfg(roughness, NdotV);
	vec3 energy_compensation =
			get_energy_compensation(f0, environment_brdf.y);
	vec3 diffuse_light = vec3(0.0);
	vec3 specular_light = vec3(0.0);
	float debug_max_ndotl = 0.0;
	float debug_max_light_specular = 0.0;
	float debug_distribution = 0.0;
	float debug_visibility = 0.0;
	float debug_fresnel = 0.0;
	float debug_ndoth = 0.0;
	float debug_ldoth = 0.0;
	float debug_shadow_visibility = 1.0;

	uint tile_count_x = max(uint(camera_data.cluster_params.x), 1U);
	uint tile_count_y = max(uint(camera_data.cluster_params.y), 1U);
	uint tile_size = max(camera_data.cluster_tile_size, 1U);
	uint tile_x = min(uint(gl_FragCoord.x) / tile_size, tile_count_x - 1U);
	uint tile_y = min(uint(gl_FragCoord.y) / tile_size, tile_count_y - 1U);
	uint depth_slice = min(
			cluster_depth_slice(world_position),
			uint(camera_data.cluster_params.z) - 1U);
	uint cluster_cell =
			(depth_slice * tile_count_y + tile_y) * tile_count_x + tile_x;
	uint local_count =
			min(cluster_counts.counts[cluster_cell], 256U);
	uint unclustered_fallback =
			cluster_runtime.fallback != 0U ||
			camera_data.cluster_depth.z > 0.5
			? 1U
			: 0U;
	uint global_count = min(
			cluster_runtime.global_light_count, 16384U);
	uint light_iterations = unclustered_fallback != 0U
			? camera_data.light_count
			: global_count + local_count;
	for (uint light_index = 0U;
			light_index < light_iterations; light_index++) {
		uint slot = 0xFFFFFFFFU;
		if (unclustered_fallback != 0U) {
			slot = visible_lights.record_indices[light_index];
		} else if (light_index < global_count) {
			slot = global_light_indices.indices[light_index];
		} else {
			uint local_index = light_index - global_count;
			slot = local_light_indices.indices[
					cluster_offsets.offsets[cluster_cell] + local_index];
		}
		if (slot == 0xFFFFFFFFU) {
			continue;
		}
		LightData light = lights.records[slot];
		if (!light_affects_surface(
					light, world_position, normal)) {
			continue;
		}
		float shadow_visibility = sample_light_shadow(
				light,
				world_position,
				normal);
		LightContribution contribution = evaluate_light(
				light,
				world_position,
				normal,
				view_direction,
				f0,
				energy_compensation,
				roughness,
				metallic,
				NdotV,
				shadow_visibility);
		debug_shadow_visibility = min(
				debug_shadow_visibility,
				shadow_visibility);
		diffuse_light += contribution.diffuse;
		specular_light += contribution.specular;
		debug_max_ndotl =
				max(debug_max_ndotl, contribution.maximum_ndotl);
		debug_max_light_specular = max(
				debug_max_light_specular,
				contribution.maximum_light_specular);
		debug_distribution = contribution.distribution;
		debug_visibility = contribution.visibility;
		debug_fresnel = contribution.fresnel;
		debug_ndoth = contribution.ndoth;
		debug_ldoth = contribution.ldoth;
	}

	diffuse_light *= albedo * (1.0 - metallic);
	diffuse_light *= ao;
	specular_light *= ao;
	if (camera_data.padding_0 == 6U) {
		frag_color = vec4(vec3(debug_max_ndotl), 1.0);
		return;
	}
	if (camera_data.padding_0 == 7U) {
		frag_color = vec4(specular_light, 1.0);
		return;
	}
	if (camera_data.padding_0 == 8U) {
		frag_color = vec4(diffuse_light, 1.0);
		return;
	}
	if (camera_data.padding_0 == 9U) {
		frag_color = vec4(vec3(debug_max_light_specular), 1.0);
		return;
	}
	if (camera_data.padding_0 == 10U) {
		frag_color = vec4(vec3(debug_distribution), 1.0);
		return;
	}
	if (camera_data.padding_0 == 11U) {
		frag_color = vec4(vec3(debug_visibility), 1.0);
		return;
	}
	if (camera_data.padding_0 == 12U) {
		frag_color = vec4(vec3(debug_fresnel), 1.0);
		return;
	}
	if (camera_data.padding_0 == 13U) {
		frag_color = vec4(vec3(debug_ndoth, debug_ldoth, roughness), 1.0);
		return;
	}
	if (camera_data.padding_0 == 14U) {
		frag_color = vec4(vec3(debug_shadow_visibility), 1.0);
		return;
	}
	if (camera_data.padding_0 == 15U) {
		frag_color = vec4(vec3(camera_data.cluster_depth.w), 1.0);
		return;
	}
	if (camera_data.padding_0 == 16U) {
		frag_color = vec4(vec3(debug_pcss_blockers), 1.0);
		return;
	}
	if (camera_data.padding_0 == 17U) {
		frag_color = vec4(vec3(debug_pcss_penumbra), 1.0);
		return;
	}
	if (camera_data.padding_0 == 18U) {
		frag_color = vec4(vec3(debug_shadow_receiver_depth), 1.0);
		return;
	}
	if (camera_data.padding_0 == 19U) {
		frag_color = vec4(vec3(debug_shadow_blocker_depth), 1.0);
		return;
	}
	if (camera_data.padding_0 == 20U) {
		frag_color = vec4(
				vec3((debug_shadow_blocker_depth -
						debug_shadow_receiver_depth) * 10.0),
				1.0);
		return;
	}
	if (camera_data.padding_0 == 21U) {
		frag_color = vec4(
				vec3(1.0 - debug_shadow_blocker_depth), 1.0);
		return;
	}
	if (camera_data.padding_0 == 22U) {
		frag_color = vec4(emission, 1.0);
		return;
	}
	frag_color = vec4(emission + diffuse_light + specular_light, 1.0);
}
)glsl";

static const char clustered_deferred_dfg_shader[] = R"glsl(
#[compute]
#version 450

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rg16f, set = 0, binding = 0) uniform restrict writeonly image2D current_image;

#define M_PI 3.14159265359
#define SAMPLE_COUNT 1024
#define SIZE 128

#define saturate(x) clamp(x, 0, 1)

float radical_inverse_vdc(uint bits) {
	bits = (bits << 16u) | (bits >> 16u);
	bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
	bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
	bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
	bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
	return float(bits) * 2.3283064365386963e-10;
}

vec2 hammersley(uint i, float n) {
	return vec2(float(i) / n, radical_inverse_vdc(i));
}

vec3 importance_sample_ggx(vec2 Xi, vec3 N, float roughness) {
	float a = roughness * roughness;
	float phi = 2.0 * M_PI * Xi.x;
	float cosTheta = sqrt((1.0 - Xi.y) / (1.0 + (a * a - 1.0) * Xi.y));
	float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
	vec3 H = vec3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
	vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
	vec3 tangent = normalize(cross(up, N));
	vec3 bitangent = cross(N, tangent);
	return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

float geometry_schlick_ggx(float NdotV, float roughness) {
	float k = roughness * roughness / 2.0;
	return NdotV / max(NdotV * (1.0 - k) + k, 0.000001);
}

float geometry_smith(vec3 N, vec3 V, vec3 L, float roughness) {
	return geometry_schlick_ggx(saturate(dot(N, V)), roughness) *
			geometry_schlick_ggx(saturate(dot(N, L)), roughness);
}

vec2 integrate_brdf(float NdotV, float roughness) {
	vec3 V = vec3(sqrt(1.0 - NdotV * NdotV), 0.0, NdotV);
	vec3 N = vec3(0.0, 0.0, 1.0);
	float A = 0.0;
	float B = 0.0;
	for (uint i = 0U; i < SAMPLE_COUNT; ++i) {
		vec2 Xi = hammersley(i, SAMPLE_COUNT);
		vec3 H = importance_sample_ggx(Xi, N, roughness);
		vec3 L = normalize(2.0 * dot(V, H) * H - V);
		float NdotL = saturate(L.z);
		float NdotH = saturate(H.z);
		float VdotH = saturate(dot(V, H));
		if (NdotL > 0.0) {
			float G = geometry_smith(N, V, L, roughness);
			float GVis = (G * VdotH) / max(NdotH * NdotV, 0.000001);
			float Fc = pow(1.0 - VdotH, 5.0);
			A += Fc * GVis;
			B += GVis;
		}
	}
	return vec2(A, B) / float(SAMPLE_COUNT);
}

void main() {
	ivec2 position = ivec2(gl_GlobalInvocationID.xy);
	float roughness = (float(SIZE - position.y) + 0.5) / SIZE;
	float NdotV = (float(position.x) + 0.5) / SIZE;
	imageStore(current_image, position, vec4(integrate_brdf(NdotV, roughness), 0.0, 1.0));
}
)glsl";

#endif // CLUSTERED_DEFERRED_SHADERS_H
