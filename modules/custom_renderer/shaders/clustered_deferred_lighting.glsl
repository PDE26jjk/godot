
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
layout(set = CR_INDIRECT_SET, binding = 0) uniform sampler2D cr_indirect_lighting;
vec3 read_indirect_lighting() {
	ivec2 size = textureSize(cr_indirect_lighting, 0);
	return texelFetch(cr_indirect_lighting, min(ivec2(gl_FragCoord.xy), size - 1), 0).rgb;
}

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

#include "include/brdf.glsl"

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

float debug_pcss_blockers = 0.0;
float debug_pcss_penumbra = 0.0;
float debug_shadow_receiver_depth = 0.0;
float debug_shadow_blocker_depth = 0.0;

#define CUSTOM_RENDERER_SHADOW_UV_BOUNDS
#define CUSTOM_RENDERER_SHADOW_DEBUG_STATE
#include "include/shadow_sampling.glsl"
#include "include/light_shadow.glsl"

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
	frag_color = vec4(emission + diffuse_light + specular_light + read_indirect_lighting(), 1.0);
}
