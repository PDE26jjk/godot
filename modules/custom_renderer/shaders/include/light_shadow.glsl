// Shared by the forward and the deferred lighting shader.
// Expanded at build time by glsl_builders; see SCsub.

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
