// Shared by the forward and the deferred lighting shader.
// Expanded at build time by glsl_builders; see SCsub.

float sample_shadow_pcf(
		sampler2D p_shadow_texture,
		vec2 p_uv,
		float p_depth,
		float p_bias,
		float p_texel_size,
		float p_radius) {
#ifdef CUSTOM_RENDERER_SHADOW_UV_BOUNDS
	if (any(lessThan(p_uv, vec2(0.0))) ||
			any(greaterThan(p_uv, vec2(1.0)))) {
		return 1.0;
	}
#endif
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
#ifdef CUSTOM_RENDERER_SHADOW_DEBUG_STATE
		debug_pcss_blockers = 0.0;
		debug_pcss_penumbra = 0.0;
		debug_shadow_receiver_depth = p_depth;
		debug_shadow_blocker_depth = 0.0;
#endif
		return 1.0;
	}
	blocker_depth /= blocker_count;
	float penumbra = clamp(
			(blocker_depth - p_depth - p_bias) /
					max(1.0 - blocker_depth, 0.0001),
			0.0,
			1.0);
#ifdef CUSTOM_RENDERER_SHADOW_DEBUG_STATE
	debug_pcss_blockers = blocker_count / 9.0;
	debug_pcss_penumbra = penumbra;
	debug_shadow_receiver_depth = p_depth;
	debug_shadow_blocker_depth = blocker_depth;
#endif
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
