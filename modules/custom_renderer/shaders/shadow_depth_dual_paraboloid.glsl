#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 vertex_position;
layout(location = 4) in vec2 vertex_uv;
layout(location = 0) out vec2 uv_interp;
layout(location = 1) out vec3 object_position_interp;
layout(location = 2) out float dp_clip;

layout(push_constant, std430) uniform ShadowDrawData {
	vec4 transform_0;
	vec4 transform_1;
	vec4 transform_2;
	mat4 shadow_matrix;
	uint sampler_class;
	uint flags;
	float alpha_threshold;
	float signed_z_far;
	float alpha_hash_scale;
	float albedo_alpha;
	uint padding[2];
}
draw_data;

void main() {
	uv_interp = vertex_uv;
	object_position_interp = vertex_position;
	mat4 model = transpose(mat4(
			draw_data.transform_0,
			draw_data.transform_1,
			draw_data.transform_2,
			vec4(0.0, 0.0, 0.0, 1.0)));
	vec4 view_position = draw_data.shadow_matrix * model * vec4(vertex_position, 1.0);
	float z_far = abs(draw_data.signed_z_far);
	float side = draw_data.signed_z_far < 0.0 ? -1.0 : 1.0;
	view_position.z *= side;
	dp_clip = view_position.z;
	float distance = length(view_position.xyz);
	vec3 projected = normalize(view_position.xyz);
	projected.xy /= 1.0 - projected.z;
	projected.z = distance / z_far * 2.0 - 1.0;
	gl_Position = vec4(
			projected.xy,
			0.5 - 0.5 * projected.z,
			1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec2 uv_interp;
layout(location = 1) in vec3 object_position_interp;
layout(location = 2) in float dp_clip;

layout(push_constant, std430) uniform ShadowDrawData {
	vec4 transform_0;
	vec4 transform_1;
	vec4 transform_2;
	mat4 shadow_matrix;
	uint sampler_class;
	uint flags;
	float alpha_threshold;
	float signed_z_far;
	float alpha_hash_scale;
	float albedo_alpha;
	uint padding[2];
}
draw_data;

layout(set = 0, binding = 1) uniform sampler2D albedo_filter_0;
layout(set = 0, binding = 2) uniform sampler2D albedo_filter_1;
layout(set = 0, binding = 3) uniform sampler2D albedo_filter_2;
layout(set = 0, binding = 4) uniform sampler2D albedo_filter_3;
layout(set = 0, binding = 5) uniform sampler2D albedo_filter_4;
layout(set = 0, binding = 6) uniform sampler2D albedo_filter_5;

float sample_albedo_alpha(vec2 p_uv) {
	switch (draw_data.sampler_class) {
		case 0:
			return texture(albedo_filter_0, p_uv).a;
		case 1:
			return texture(albedo_filter_1, p_uv).a;
		case 2:
			return texture(albedo_filter_2, p_uv).a;
		case 3:
			return texture(albedo_filter_3, p_uv).a;
		case 4:
			return texture(albedo_filter_4, p_uv).a;
		default:
			return texture(albedo_filter_5, p_uv).a;
	}
}

float hash_2d(vec2 p) {
	return fract(1.0e4 * sin(17.0 * p.x + 0.1 * p.y) *
			(0.1 + abs(sin(13.0 * p.y + p.x))));
}

float hash_3d(vec3 p) {
	return hash_2d(vec2(hash_2d(p.xy), p.z));
}

float compute_alpha_hash_threshold(vec3 pos, float hash_scale) {
	vec3 dx = dFdx(pos);
	vec3 dy = dFdy(pos);
	float delta_max_sqr = max(length(dx), length(dy));
	float pix_scale = 1.0 / max(hash_scale * delta_max_sqr, 0.00001);
	vec2 pix_scales =
			vec2(exp2(floor(log2(pix_scale))), exp2(ceil(log2(pix_scale))));
	vec2 thresholds = vec2(
			hash_3d(floor(pix_scales.x * pos.xyz)),
			hash_3d(floor(pix_scales.y * pos.xyz)));
	float lerp_factor = fract(log2(pix_scale));
	float interpolated = mix(thresholds.x, thresholds.y, lerp_factor);
	float min_lerp = min(lerp_factor, 1.0 - lerp_factor);
	vec3 cases = vec3(
			interpolated * interpolated /
					(2.0 * min_lerp * (1.0 - min_lerp)),
			(interpolated - 0.5 * min_lerp) / (1.0 - min_lerp),
			1.0 - ((1.0 - interpolated) * (1.0 - interpolated) /
						   (2.0 * min_lerp * (1.0 - min_lerp))));
	float threshold = interpolated < (1.0 - min_lerp)
			? (interpolated < min_lerp ? cases.x : cases.y)
			: cases.z;
	return clamp(threshold, 0.00001, 1.0);
}

void main() {
	if (dp_clip > 0.0) {
		discard;
	}
	float sampled_alpha =
			sample_albedo_alpha(uv_interp) * draw_data.albedo_alpha;
	if ((draw_data.flags & 1u) != 0u &&
			sampled_alpha < draw_data.alpha_threshold) {
		discard;
	}
	if ((draw_data.flags & 2u) != 0u &&
			sampled_alpha < compute_alpha_hash_threshold(
					object_position_interp,
					draw_data.alpha_hash_scale)) {
		discard;
	}
}
