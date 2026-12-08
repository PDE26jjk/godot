/**************************************************************************/
/*  forward_pbr_shaders.h                                                 */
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

#ifndef FORWARD_PBR_SHADERS_H
#define FORWARD_PBR_SHADERS_H

static const char clustered_forward_pbr_shader_glsl[] = R"glsl(
#[vertex]
#version 450
#VERSION_DEFINES

#ifdef CUSTOM_RENDERER_PACKED_VERTEX
// MeshStorage's deformed buffers pack the axis and the tangent into one
// attribute and carry the angle that orients the tangent in position.w.
layout(location = 0) in vec4 vertex_angle_attrib;
layout(location = 1) in vec4 axis_tangent_attrib;
#else
// The geometry pool writes position, then the normal and the tangent as SNORM
// bytes, with the binormal sign in tangent.w.
layout(location = 0) in vec3 vertex_position_attrib;
layout(location = 1) in vec4 vertex_normal_attrib;
layout(location = 2) in vec4 vertex_tangent_attrib;
#endif
layout(location = 4) in vec2 vertex_uv;
layout(location = 0) out vec3 world_position_interp;
layout(location = 1) out vec3 normal_interp;
layout(location = 2) out vec4 tangent_interp;
layout(location = 3) out vec2 uv_interp;
layout(location = 4) flat out uint material_index_interp;

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
	vec4 clear_color;
	vec4 camera_position;
	uint light_count;
	uint debug_mode;
	uint cluster_tile_size;
	uint padding_2;
	mat4 view_matrix;
	vec4 cluster_params;
	vec4 cluster_depth;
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


#ifdef CUSTOM_RENDERER_PACKED_VERTEX
const float VERTEX_PI = 3.14159265359;

vec3 oct_to_vec3(vec2 p_octahedral) {
	vec3 value = vec3(
			p_octahedral,
			1.0 - abs(p_octahedral.x) - abs(p_octahedral.y));
	float mirror = max(-value.z, 0.0);
	value.xy += mirror * -sign(value.xy);
	return normalize(value);
}

void axis_angle_to_tbn(
		vec3 p_axis,
		float p_angle,
		out vec3 r_tangent,
		out vec3 r_binormal,
		out vec3 r_normal) {
	float cosine = cos(p_angle);
	float sine = sin(p_angle);
	vec3 one_minus_cosine_axis = (1.0 - cosine) * p_axis;
	vec3 sine_axis = sine * p_axis;
	r_tangent =
			one_minus_cosine_axis.xxx * p_axis +
			vec3(cosine, -sine_axis.z, sine_axis.y);
	r_binormal =
			one_minus_cosine_axis.yyy * p_axis +
			vec3(sine_axis.z, cosine, -sine_axis.x);
	r_normal =
			one_minus_cosine_axis.zzz * p_axis +
			vec3(-sine_axis.y, sine_axis.x, cosine);
}

void unpack_tbn(
		vec4 p_axis_tangent,
		float p_position_angle,
		out vec3 r_normal,
		out vec3 r_tangent,
		out float r_binormal_sign) {
	r_normal = oct_to_vec3(p_axis_tangent.xy * 2.0 - 1.0);
	if (p_axis_tangent.z > 0.0 || p_axis_tangent.w < 1.0) {
		vec2 signed_tangent = p_axis_tangent.zw * 2.0 - 1.0;
		r_tangent = oct_to_vec3(vec2(
				signed_tangent.x,
				abs(signed_tangent.y) * 2.0 - 1.0));
		r_binormal_sign = sign(signed_tangent.y);
	} else {
		r_binormal_sign = p_position_angle > 0.5 ? 1.0 : -1.0;
		float angle =
				abs(p_position_angle * 2.0 - 1.0) * VERTEX_PI;
		vec3 binormal;
		axis_angle_to_tbn(
				r_normal, angle, r_tangent, binormal, r_normal);
	}
}
#endif // CUSTOM_RENDERER_PACKED_VERTEX

layout(set = 0, binding = 17, std430) readonly buffer Instances {
	InstanceData records[];
} instances;

void main() {
	InstanceData instance = instances.records[uint(gl_InstanceIndex)];
	mat4 model = transpose(mat4(
			instance.transform_0,
			instance.transform_1,
			instance.transform_2,
			vec4(0.0, 0.0, 0.0, 1.0)));
#ifdef CUSTOM_RENDERER_PACKED_VERTEX
	vec3 unpacked_normal;
	vec3 unpacked_tangent;
	float binormal_sign;
	unpack_tbn(
			axis_tangent_attrib,
			vertex_angle_attrib.w,
			unpacked_normal,
			unpacked_tangent,
			binormal_sign);
#else
	const vec3 unpacked_normal = normalize(vertex_normal_attrib.xyz);
	const vec3 unpacked_tangent = normalize(vertex_tangent_attrib.xyz);
	const float binormal_sign = sign(vertex_tangent_attrib.w);
#endif
#ifdef CUSTOM_RENDERER_PACKED_VERTEX
	vec4 world_position = model * vec4(vertex_angle_attrib.xyz, 1.0);
#else
	vec4 world_position = model * vec4(vertex_position_attrib, 1.0);
#endif
	mat3 normal_matrix = transpose(inverse(mat3(model)));
	world_position_interp = world_position.xyz;
	normal_interp = normalize(normal_matrix * unpacked_normal);
	tangent_interp = vec4(
			normalize(mat3(model) * unpacked_tangent),
			binormal_sign);
	uv_interp = vertex_uv;
	material_index_interp = instance.material_index;
	gl_Position = camera_data.view_projection * world_position;
}

#[fragment]
#version 450
#VERSION_DEFINES

layout(location = 0) in vec3 world_position_interp;
layout(location = 1) in vec3 normal_interp;
layout(location = 2) in vec4 tangent_interp;
layout(location = 3) in vec2 uv_interp;
layout(location = 4) flat in uint material_index_interp;
layout(location = 0) out vec4 frag_color;

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
	vec4 clear_color;
	vec4 camera_position;
	uint light_count;
	uint debug_mode;
	uint cluster_tile_size;
	uint padding_2;
	mat4 view_matrix;
	vec4 cluster_params;
	vec4 cluster_depth;
} camera_data;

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

layout(set = 0, binding = 19, std430) readonly buffer Lights {
	LightData records[];
} lights;

layout(set = 0, binding = 20, std430) readonly buffer VisibleLights {
	uint record_indices[];
} visible_lights;

struct ShadowViewRecord {
	mat4 view_projection;
	vec4 atlas_rect;
	vec4 parameters;
	vec4 extra;
	vec4 soft;
};

layout(set = 0, binding = 21) uniform sampler2D directional_shadow_texture;
layout(set = 0, binding = 22) uniform sampler2D positional_shadow_texture;
layout(set = 0, binding = 23, std430) readonly buffer ShadowViews {
	ShadowViewRecord records[];
} shadow_views;

layout(set = 0, binding = 24, std430) readonly buffer ClusterOffsets {
	uint offsets[];
} cluster_offsets;

layout(set = 0, binding = 25, std430) readonly buffer ClusterCounts {
	uint counts[];
} cluster_counts;

layout(set = 0, binding = 26, std430) readonly buffer LocalIndices {
	uint indices[];
} local_light_indices;

layout(set = 0, binding = 27, std430) readonly buffer GlobalIndices {
	uint indices[];
} global_light_indices;

layout(set = 0, binding = 28, std430) readonly buffer ClusterRuntime {
	uint global_light_count;
	uint fallback;
	uint local_reference_count;
	uint maximum_cell_count;
} cluster_runtime;

const float PI = 3.14159265359;
const uint PLACEMENTS_PER_WORD = 3U;
const uint PLACEMENT_BITS = 9U;
const uint PLACEMENT_MASK = (1U << PLACEMENT_BITS) - 1U;
const uint PAGE_MASK = 0x0FU;
const uint LAYER_SHIFT = 4U;
// LOCAL: encodes shadow, ndotl and attenuation into the frame for one read-back.
const bool OS_FORWARD_PBR_DEBUG = false;
float debug_shadow = -1.0;
float debug_ndotl = -1.0;
float debug_attenuation = -1.0;
const uint MATERIAL_FLAG_HAS_ALBEDO_TEXTURE = 1U << 0;
// These two have to match `MaterialFlags` in `gpu_batching_abi.h` and the
// constants in `clustered_deferred_shaders.h`. They were swapped until now: a
// double sided material without a normal texture was read as single sided with
// one, so its back faces kept the front normal and the shader sampled the white
// fallback page as a normal map.
const uint MATERIAL_FLAG_HAS_NORMAL_TEXTURE = 1U << 1;
const uint MATERIAL_FLAG_DOUBLE_SIDED = 1U << 2;
const uint MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE = 1U << 3;
const uint MATERIAL_FLAG_HAS_METALLIC_TEXTURE = 1U << 4;
const uint MATERIAL_FLAG_HAS_AO_TEXTURE = 1U << 5;
const uint MATERIAL_FLAG_HAS_EMISSION_TEXTURE = 1U << 6;
const uint MATERIAL_FLAG_EMISSION_OP_MULTIPLY = 1U << 25;
const uint MATERIAL_TEXTURE_ALBEDO = 0U;
const uint MATERIAL_TEXTURE_NORMAL = 1U;
const uint MATERIAL_TEXTURE_ROUGHNESS = 2U;
const uint MATERIAL_TEXTURE_METALLIC = 3U;
const uint MATERIAL_TEXTURE_AO = 4U;
const uint MATERIAL_TEXTURE_EMISSION = 5U;
const uint MATERIAL_METALLIC_CHANNEL_SHIFT = 8U;
const uint MATERIAL_ROUGHNESS_CHANNEL_SHIFT = 11U;
const uint MATERIAL_AO_CHANNEL_SHIFT = 14U;
const uint MATERIAL_CHANNEL_MASK = 0x7U;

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
		case 0: return texture(material_page_0, uv_layer);
		case 1: return texture(material_page_1, uv_layer);
		case 2: return texture(material_page_2, uv_layer);
		case 3: return texture(material_page_3, uv_layer);
		case 4: return texture(material_page_4, uv_layer);
		case 5: return texture(material_page_5, uv_layer);
		case 6: return texture(material_page_6, uv_layer);
		case 7: return texture(material_page_7, uv_layer);
		case 8: return texture(material_page_8, uv_layer);
		case 9: return texture(material_page_9, uv_layer);
		case 10: return texture(material_page_10, uv_layer);
		case 11: return texture(material_page_11, uv_layer);
		case 12: return texture(material_page_12, uv_layer);
		case 13: return texture(material_page_13, uv_layer);
		case 14: return texture(material_page_14, uv_layer);
		default: return texture(material_page_15, uv_layer);
	}
}

float texture_channel(vec4 p_value, uint p_channel) {
	if (p_channel == 0U) {
		return p_value.r;
	}
	if (p_channel == 1U) {
		return p_value.g;
	}
	if (p_channel == 2U) {
		return p_value.b;
	}
	if (p_channel == 3U) {
		return p_value.a;
	}
	return dot(p_value.rgb, vec3(0.333333));
}

float D_GGX(float p_ndoth, float p_roughness) {
	float a = p_ndoth * p_roughness;
	float k = p_roughness /
			(1.0 - p_ndoth * p_ndoth + a * a);
	float distribution = k * k / PI;
	return clamp(distribution, 0.0, 1.0);
}

float V_GGX(float p_ndotl, float p_ndotv, float p_alpha) {
	float visibility = 0.5 / mix(
			2.0 * p_ndotl * p_ndotv,
			p_ndotl + p_ndotv,
			p_alpha);
	return clamp(visibility, 0.0, 1.0);
}

float schlick_fresnel(float p_cosine) {
	float m = 1.0 - p_cosine;
	float m2 = m * m;
	return m2 * m2 * m;
}

float omni_attenuation(
		float p_distance,
		float p_inv_range,
		float p_decay) {
	float normalized_distance = p_distance * p_inv_range;
	normalized_distance *= normalized_distance;
	normalized_distance *= normalized_distance;
	normalized_distance = max(1.0 - normalized_distance, 0.0);
	normalized_distance *= normalized_distance;
	return normalized_distance * pow(max(p_distance, 0.0001), -p_decay);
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
			floor(normalized_depth * camera_data.cluster_params.z),
			0.0,
			camera_data.cluster_params.z - 1.0));
}

)glsl"
														R"glsl(
float sample_shadow_pcf(
		sampler2D p_texture,
		vec2 p_uv,
		float p_depth,
		float p_bias,
		float p_texel_size,
		float p_radius) {
	float visibility = 0.0;
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			vec2 offset = vec2(float(x), float(y)) *
					p_texel_size * p_radius;
			float stored_depth =
					textureLod(p_texture, p_uv + offset, 0.0).r;
			visibility += p_depth + p_bias >= stored_depth ? 1.0 : 0.0;
		}
	}
	return visibility / 9.0;
}

float sample_shadow_pcss(
		sampler2D p_texture,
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
					p_texture,
					p_uv + vec2(float(x), float(y)) * search_step,
					0.0).r;
			if (sampled > p_depth + p_bias) {
				blocker_depth += sampled;
				blocker_count += 1.0;
			}
		}
	}
	if (blocker_count <= 0.0) {
		return 1.0;
	}
	blocker_depth /= blocker_count;
	float penumbra = clamp(
			(blocker_depth - p_depth - p_bias) /
					max(1.0 - blocker_depth, 0.0001),
			0.0,
			1.0);
	return sample_shadow_pcf(
			p_texture,
			p_uv,
			p_depth,
			p_bias,
			p_texel_size,
			max(1.0, search_radius * penumbra));
}

float sample_omni_shadow(
		sampler2D p_texture,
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
				sample_coordinate *= 2.0 /
						sqrt(dot(
								sample_coordinate,
								sample_coordinate)) - 1.0;
			}
			vec2 uv = sample_coordinate * 0.5 + 0.5;
			uv = p_uv_rect.xy + uv * p_uv_rect.zw;
			if (flip) {
				uv += p_flip_offset;
			}
			float stored_depth =
					textureLod(p_texture, uv, 0.0).r;
			visibility +=
					p_depth + p_bias >= stored_depth ? 1.0 : 0.0;
		}
	}
	return visibility / 9.0;
}

float sample_shadow_filtered(
		sampler2D p_texture,
		vec2 p_uv,
		float p_depth,
		float p_bias,
		float p_texel_size,
		ShadowViewRecord p_record) {
	if (camera_data.cluster_depth.w > 0.5) {
		return sample_shadow_pcss(
				p_texture,
				p_uv,
				p_depth,
				p_bias,
				p_texel_size,
				p_record.soft.x,
				p_record.soft.y);
	}
	return sample_shadow_pcf(
			p_texture,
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
		ShadowViewRecord selected =
				shadow_views.records[p_light.shadow_index];
		float view_depth =
				-(camera_data.view_matrix *
						vec4(p_world_position, 1.0)).z;
		for (uint cascade = 1U; cascade < 4U; cascade++) {
			ShadowViewRecord candidate =
					shadow_views.records[p_light.shadow_index + cascade];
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
		vec4 clip =
				selected.view_projection *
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
		vec4 clip =
				record.view_projection *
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
						(1.0 - abs(dot(
								local_normal,
								local_direction))));
		vec2 dual_offset = record.extra.xy;
		vec4 uv_rect = record.atlas_rect;
		uv_rect.xy += vec2(record.parameters.z);
		uv_rect.zw -= vec2(record.parameters.z * 2.0);
		vec2 flip_offset = dual_offset;
		if (biased_direction.z >= 0.0) {
			uv_rect.xy += dual_offset;
			flip_offset *= -1.0;
		}
		biased_direction.z =
				1.0 + abs(biased_direction.z);
		vec2 coordinate = biased_direction.xy /
				biased_direction.z;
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
				record.parameters.z /
						max(uv_rect.z, 0.0001) * 2.0);
		return mix(1.0, visibility, record.extra.z);
	}
	return 1.0;
}

)glsl"
														R"glsl(
void main() {
	MaterialData material =
			materials.records[material_index_interp];
	vec2 uv = uv_interp * material.uv1_scale.xy +
			material.uv1_offset.xy;
	vec4 albedo = material.albedo;
	if ((material.flags & MATERIAL_FLAG_HAS_ALBEDO_TEXTURE) != 0U) {
		albedo *= sample_material_page(
				material, MATERIAL_TEXTURE_ALBEDO, uv);
	}
	if (material.alpha_scissor_threshold > 0.0 &&
			albedo.a < material.alpha_scissor_threshold) {
		discard;
	}
	vec3 normal = normalize(normal_interp);
	vec3 tangent = tangent_interp.xyz;
	if (!gl_FrontFacing &&
			(material.flags & MATERIAL_FLAG_DOUBLE_SIDED) != 0U) {
		// Both have to flip. Flipping only the normal mirrors the basis the
		// normal map is applied in, so the green channel of the map pushes the
		// shaded normal to the wrong side of the surface on every back face.
		normal = -normal;
		tangent = -tangent;
	}
	if ((material.flags & MATERIAL_FLAG_HAS_NORMAL_TEXTURE) != 0U) {
		vec2 normal_xy = sample_material_page(
				material, MATERIAL_TEXTURE_NORMAL, uv).xy * 2.0 - 1.0;
		tangent = normalize(tangent - normal * dot(normal, tangent));
		vec3 bitangent = normalize(cross(normal, tangent)) *
				sign(tangent_interp.w);
		normal = normalize(
				tangent * normal_xy.x +
				bitangent * normal_xy.y +
				normal * sqrt(max(
						0.0, 1.0 - dot(normal_xy, normal_xy))));
	}
	float roughness = material.roughness;
	if ((material.flags & MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE) != 0U) {
		float channel = float((material.flags >>
				MATERIAL_ROUGHNESS_CHANNEL_SHIFT) &
				MATERIAL_CHANNEL_MASK);
		roughness *= texture_channel(
				sample_material_page(
						material, MATERIAL_TEXTURE_ROUGHNESS, uv),
				uint(channel));
	}
	float metallic = material.metallic;
	if ((material.flags & MATERIAL_FLAG_HAS_METALLIC_TEXTURE) != 0U) {
		float channel = float((material.flags >>
				MATERIAL_METALLIC_CHANNEL_SHIFT) &
				MATERIAL_CHANNEL_MASK);
		metallic *= texture_channel(
				sample_material_page(
						material, MATERIAL_TEXTURE_METALLIC, uv),
				uint(channel));
	}
	float ao = material.ao;
	if ((material.flags & MATERIAL_FLAG_HAS_AO_TEXTURE) != 0U) {
		float channel = float((material.flags >>
				MATERIAL_AO_CHANNEL_SHIFT) &
				MATERIAL_CHANNEL_MASK);
		ao *= texture_channel(
				sample_material_page(
						material, MATERIAL_TEXTURE_AO, uv),
				uint(channel));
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
	roughness = clamp(roughness, 0.04, 1.0);
	metallic = clamp(metallic, 0.0, 1.0);
	vec3 view_direction = normalize(
			camera_data.camera_position.xyz - world_position_interp);
	float ndotv = clamp(
			dot(normal, view_direction), 0.0001, 1.0);
	float dielectric = 0.16 * material.emission.a * material.emission.a;
	vec3 f0 = mix(vec3(dielectric), albedo.rgb, vec3(metallic));
	vec3 diffuse_light = vec3(0.0);
	vec3 specular_light = vec3(0.0);
	uint tile_count_x = max(uint(camera_data.cluster_params.x), 1U);
	uint tile_count_y = max(uint(camera_data.cluster_params.y), 1U);
	uint tile_size = max(camera_data.cluster_tile_size, 1U);
	uint tile_x = min(uint(gl_FragCoord.x) / tile_size, tile_count_x - 1U);
	uint tile_y = min(uint(gl_FragCoord.y) / tile_size, tile_count_y - 1U);
	uint depth_slice = min(
			cluster_depth_slice(world_position_interp),
			uint(camera_data.cluster_params.z) - 1U);
	uint cluster_cell =
			(depth_slice * tile_count_y + tile_y) * tile_count_x + tile_x;
	uint local_count = min(cluster_counts.counts[cluster_cell], 256U);
	uint unclustered_fallback =
			cluster_runtime.fallback != 0U ||
			camera_data.cluster_depth.z > 0.5
			? 1U
			: 0U;
	uint global_count = min(cluster_runtime.global_light_count, 16384U);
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
		if (OS_FORWARD_PBR_DEBUG) {
			debug_attenuation = light.attenuation;
			debug_shadow = light.range;
			debug_ndotl = light.color.a;
		}
		vec3 light_direction;
		float attenuation = light.attenuation;
		if (light.type == 1U) {
			light_direction = normalize(light.direction.xyz);
		} else {
			vec3 delta = light.position.xyz - world_position_interp;
			float distance_to_light = length(delta);
			if (distance_to_light <= 0.0001 ||
					distance_to_light >= light.range) {
				continue;
			}
			light_direction = delta / distance_to_light;
			attenuation *= omni_attenuation(
					distance_to_light,
					1.0 / max(light.range, 0.001),
					light.attenuation);
			if (light.type == 3U) {
				float spot_cos = dot(
						normalize(light.direction.xyz),
						-light_direction);
				if (spot_cos <= light.cos_outer) {
					continue;
				}
				float rim = max(
						0.0001,
						(1.0 - spot_cos) /
								max(1.0 - light.cos_outer, 0.0001));
				attenuation *= 1.0 -
						pow(rim, light.spot_attenuation);
			}
		}
		float ndotl = dot(normal, light_direction);
		if (OS_FORWARD_PBR_DEBUG) {
			debug_ndotl = ndotl;
			debug_shadow = normal.z;
			debug_attenuation = attenuation;
		}
		if (ndotl <= 0.0 || attenuation <= 0.000001) {
			continue;
		}
		vec3 half_vector = normalize(view_direction + light_direction);
		float ndoth = clamp(dot(normal, half_vector), 0.0, 1.0);
		float ldoth = clamp(dot(light_direction, half_vector), 0.0, 1.0);
		float alpha = roughness * roughness;
		float distribution = D_GGX(ndoth, alpha);
		float visibility = V_GGX(ndotl, ndotv, alpha);
		float f90 = clamp(50.0 * f0.g, metallic, 1.0);
		vec3 fresnel = f0 + (f90 - f0) * schlick_fresnel(ldoth);
		float shadow = sample_light_shadow(
				light, world_position_interp, normal);
		vec3 radiance = light.color.rgb * light.color.a *
				attenuation * shadow;
		specular_light += radiance * ndotl *
				distribution * fresnel * visibility *
				light.direction.w;
		if (metallic < 1.0) {
			float fd90 = 2.0 * ldoth * ldoth * roughness - 0.5;
			float diffuse_brdf =
					(1.0 / PI) *
					(1.0 + fd90 * schlick_fresnel(ndotv)) *
					(1.0 + fd90 * schlick_fresnel(ndotl)) *
					ndotl;
			diffuse_light += radiance *
					albedo.rgb * diffuse_brdf;
		}
	}
	diffuse_light *= (1.0 - metallic) * ao;
	specular_light *= ao;
	if (OS_FORWARD_PBR_DEBUG) {
		frag_color = vec4(clamp(debug_ndotl, 0.0, 1.0),
				clamp(debug_attenuation, 0.0, 1.0),
				clamp(debug_shadow, 0.0, 1.0), 1.0);
		return;
	}
	frag_color = vec4(
			emission + diffuse_light + specular_light,
			albedo.a);
}
)glsl";

#endif // FORWARD_PBR_SHADERS_H
