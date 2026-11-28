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

layout(set = 0, binding = 1) uniform sampler2D albedo_texture;
layout(set = 0, binding = 2) uniform sampler2D normal_texture;
layout(set = 0, binding = 3) uniform sampler2D roughness_texture;
layout(set = 0, binding = 4) uniform sampler2D metallic_texture;
layout(set = 0, binding = 5) uniform sampler2D emission_texture;
layout(set = 0, binding = 6) uniform sampler2D ao_texture;

const uint MATERIAL_FLAG_HAS_ALBEDO_TEXTURE = 1U << 0;
const uint MATERIAL_FLAG_HAS_NORMAL_TEXTURE = 1U << 1;
const uint MATERIAL_FLAG_DOUBLE_SIDED = 1U << 2;
const uint MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE = 1U << 3;
const uint MATERIAL_FLAG_HAS_METALLIC_TEXTURE = 1U << 4;
const uint MATERIAL_FLAG_HAS_AO_TEXTURE = 1U << 5;
const uint MATERIAL_FLAG_HAS_EMISSION_TEXTURE = 1U << 6;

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

void main() {
	MaterialData material = materials.records[material_index_interp];
	vec4 albedo = material.albedo;
	if ((material.flags & MATERIAL_FLAG_HAS_ALBEDO_TEXTURE) != 0U) {
		albedo *= texture(albedo_texture, uv_interp);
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
				texture(normal_texture, uv_interp).xy * 2.0 - 1.0;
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
		roughness *= texture(roughness_texture, uv_interp).g;
	}
	float metallic = material.metallic;
	if ((material.flags & MATERIAL_FLAG_HAS_METALLIC_TEXTURE) != 0U) {
		metallic *= texture(metallic_texture, uv_interp).b;
	}
	float ao = material.ao;
	if ((material.flags & MATERIAL_FLAG_HAS_AO_TEXTURE) != 0U) {
		const uint channel = (material.flags >> 14U) & 7U;
		ao *= sample_texture_channel(
				texture(ao_texture, uv_interp), channel);
	}
	vec3 emission = material.emission.rgb;
	if ((material.flags & MATERIAL_FLAG_HAS_EMISSION_TEXTURE) != 0U) {
		emission *= texture(emission_texture, uv_interp).rgb;
	}

	world_position_out = vec4(world_position_interp, 1.0);
	normal_roughness_out = vec4(normalize(normal) * 0.5 + 0.5, clamp(roughness, 0.04, 1.0));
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
	uint padding_1;
	uint padding_2;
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

const float PI = 3.14159265359;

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

void main() {
	ivec2 pixel = ivec2(gl_FragCoord.xy);
	vec4 material = texelFetch(material_texture, pixel, 0);
	if (material.z < 0.5) {
		frag_color = camera_data.clear_color;
		return;
	}

	vec3 world_position = texelFetch(world_position_texture, pixel, 0).xyz;
	vec4 normal_roughness = texelFetch(normal_roughness_texture, pixel, 0);
	vec3 normal = normalize(normal_roughness.xyz * 2.0 - 1.0);
	float roughness = clamp(normal_roughness.w, 0.04, 1.0);
	vec3 albedo = texelFetch(albedo_texture, pixel, 0).rgb;
	float metallic = material.x;
	float ao = material.y;
	float material_specular = material.w;
	vec3 emission = texelFetch(emission_texture, pixel, 0).rgb;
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

	for (uint light_index = 0U; light_index < camera_data.light_count; ++light_index) {
		LightData light = lights.records[light_index];
		vec3 light_direction;
		float attenuation = light.attenuation;
		if (light.type == 1U) {
			light_direction = normalize(light.direction.xyz);
		} else {
			vec3 light_delta = light.position.xyz - world_position;
			float distance_to_light = length(light_delta);
			if (distance_to_light <= 0.0001 || distance_to_light >= light.range) {
				continue;
			}
			light_direction = light_delta / distance_to_light;
			attenuation *= get_omni_attenuation(
					distance_to_light, 1.0 / max(light.range, 0.001), light.attenuation);
			if (light.type == 3U) {
				float spot_cos = dot(normalize(light.direction.xyz), -light_direction);
				if (spot_cos <= light.cos_outer) {
					continue;
				}
				float spot_rim = max(
						0.0001,
						(1.0 - spot_cos) / max(1.0 - light.cos_outer, 0.0001));
				attenuation *= 1.0 - pow(spot_rim, light.spot_attenuation);
			}
		}

		float NdotL = dot(normal, light_direction);
		if (NdotL <= 0.0 || attenuation <= 0.000001) {
			continue;
		}
		debug_max_ndotl = max(debug_max_ndotl, NdotL);
		debug_max_light_specular = max(
				debug_max_light_specular, light.direction.w);
		vec3 half_vector = normalize(view_direction + light_direction);
		float NdotH = clamp(dot(normal, half_vector), 0.0, 1.0);
		float LdotH = clamp(dot(light_direction, half_vector), 0.0, 1.0);
		vec3 radiance = light.color.rgb * attenuation;
		float alpha_ggx = roughness * roughness;
		float distribution = D_GGX(NdotH, alpha_ggx);
		float visibility = V_GGX(NdotL, NdotV, alpha_ggx);
		float f90 = clamp(50.0 * f0.g, metallic, 1.0);
		vec3 fresnel = f0 + (f90 - f0) * schlick_fresnel(LdotH);
		debug_distribution = distribution;
		debug_visibility = visibility;
		debug_fresnel = fresnel.g;
		debug_ndoth = NdotH;
		debug_ldoth = LdotH;
		vec3 specular_brdf_nl =
				energy_compensation * NdotL * distribution * fresnel * visibility;
		specular_light += specular_brdf_nl * radiance *
				light.direction.w;

		if (metallic < 1.0) {
			float fd90_minus_1 = 2.0 * LdotH * LdotH * roughness - 0.5;
			float fdv = 1.0 + fd90_minus_1 * schlick_fresnel(NdotV);
			float fdl = 1.0 + fd90_minus_1 * schlick_fresnel(NdotL);
			float diffuse_brdf_nl = (1.0 / PI) * fdv * fdl * NdotL;
			diffuse_light += radiance * diffuse_brdf_nl;
		}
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
