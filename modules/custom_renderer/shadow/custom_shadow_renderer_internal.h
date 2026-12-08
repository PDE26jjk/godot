/**************************************************************************/
/*  custom_shadow_renderer_internal.h                                            */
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

#ifndef CUSTOM_SHADOW_RENDERER_INTERNAL_H
#define CUSTOM_SHADOW_RENDERER_INTERNAL_H

#include "shadow/custom_shadow_renderer.h"
#include "core/custom_geometry_instance.h"
#include "frame/custom_renderer_profiling.h"
#include "gpu/batching_geometry_pool.h"
#include "shadow/gpu_shadow_caster_store.h"
#include "shaders/shadow_depth.glsl.gen.h"
#include "shaders/shadow_depth_dual_paraboloid.glsl.gen.h"
#include "core/config/engine.h"
#include "core/io/file_access.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/effects/copy_effects.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device_binds.h"
#include <cstddef>
#include <cstring>
#include <type_traits>

// Helpers shared by the translation units the shadow renderer is split into.
// They hash and pack the same records, so they have to stay in one place.
namespace ShadowRendererInternal {

inline uint64_t make_view_id(const RID &p_light, CustomShadowRenderer::ViewType p_type, uint32_t p_pass) {
	uint64_t hash = uint64_t(p_light.get_id());
	hash ^= uint64_t(p_type) * 0x9E3779B97F4A7C15ULL;
	hash ^= uint64_t(p_pass) * 0xD6E8FEB86659FD93ULL;
	hash ^= hash >> 33;
	return hash != 0 ? hash : 0xA11CE55BAD5EEDULL;
}

inline uint64_t make_view_revision(const CustomShadowRenderer::ShadowViewHandoff &p_view) {
	uint64_t hash = p_view.view_id;
	hash ^= p_view.scene_pass * 0x9E3779B97F4A7C15ULL;
	hash ^= uint64_t(uint32_t(p_view.target_rect.position.x)) << 32;
	hash ^= uint64_t(uint32_t(p_view.target_rect.position.y)) << 16;
	hash ^= uint64_t(uint32_t(p_view.target_rect.size.width));
	hash ^= uint64_t(uint32_t(p_view.target_rect.size.height)) << 48;
	hash ^= hash >> 33;
	return hash != 0 ? hash : 0xC0DEC0DE12345678ULL;
}

inline uint32_t fold_revision(uint64_t p_revision) {
	const uint64_t folded = (p_revision >> 32) ^ uint64_t(uint32_t(p_revision));
	return uint32_t(folded != 0 ? folded : 1);
}

inline uint32_t mix_revision(uint32_t p_revision, uint32_t p_value) {
	uint64_t hash = p_revision;
	hash ^= uint64_t(p_value) * 0x9E3779B97F4A7C15ULL;
	hash ^= hash >> 33;
	return uint32_t(hash != 0 ? hash : 1);
}

inline uint64_t mix_cache_value(uint64_t p_hash, uint64_t p_value) {
	p_value ^= p_value >> 33;
	p_value *= 0xFF51AFD7ED558CCDULL;
	p_value ^= p_value >> 33;
	p_hash ^= p_value + 0x9E3779B97F4A7C15ULL + (p_hash << 6) +
			(p_hash >> 2);
	return p_hash;
}

inline uint64_t read_shadow_culling_budget_bytes() {
	const String value = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_SHADOW_CULLING_BUDGET_MIB");
	if (value.is_empty() || !value.is_valid_int()) {
		return GPUShadow::Budgets::CULLING_WORKING_SET_BYTES;
	}
	const int64_t parsed = value.to_int();
	const uint64_t budget_mib = parsed <= 0
			? 1
			: MIN(uint64_t(parsed),
					GPUShadow::Budgets::CULLING_WORKING_SET_BYTES /
							(1024ULL * 1024ULL));
	return budget_mib * 1024ULL * 1024ULL;
}

inline uint64_t read_shadow_target_budget_bytes(
		const char *p_environment,
		uint64_t p_default_bytes) {
	const String value =
			OS::get_singleton()->get_environment(p_environment);
	if (value.is_empty() || !value.is_valid_int()) {
		return p_default_bytes;
	}
	const int64_t parsed = value.to_int();
	const uint64_t budget_mib = parsed <= 0
			? 1
			: MIN(uint64_t(parsed),
					p_default_bytes / (1024ULL * 1024ULL));
	return budget_mib * 1024ULL * 1024ULL;
}

inline uint32_t read_max_shadowed_positional_lights() {
	const String value = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_MAX_SHADOWED_POSITIONAL_LIGHTS");
	if (value.is_empty() || !value.is_valid_int()) {
		return GPUShadow::Budgets::MAX_SHADOWED_POSITIONAL_LIGHTS;
	}
	return CLAMP(
			value.to_int(),
			1,
			int(GPUShadow::Budgets::MAX_SHADOWED_POSITIONAL_LIGHTS));
}

inline void store_projection(const Projection &p_projection, float *r_matrix) {
	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			r_matrix[column * 4 + row] = p_projection.columns[column][row];
		}
	}
}

inline void store_affine_transform(const Transform3D &p_transform, float *r_matrix) {
	for (int row = 0; row < 3; row++) {
		r_matrix[row * 4 + 0] = p_transform.basis.rows[row][0];
		r_matrix[row * 4 + 1] = p_transform.basis.rows[row][1];
		r_matrix[row * 4 + 2] = p_transform.basis.rows[row][2];
		r_matrix[row * 4 + 3] = p_transform.origin[row];
	}
}

inline RD::RenderPrimitive get_render_primitive(RSE::PrimitiveType p_primitive) {
	switch (p_primitive) {
		case RSE::PRIMITIVE_TRIANGLES:
			return RD::RENDER_PRIMITIVE_TRIANGLES;
		case RSE::PRIMITIVE_TRIANGLE_STRIP:
			return RD::RENDER_PRIMITIVE_TRIANGLE_STRIPS;
		default:
			return RD::RENDER_PRIMITIVE_MAX;
	}
}

inline RD::PolygonCullMode flip_cull_mode(RD::PolygonCullMode p_mode, bool p_flip) {
	if (!p_flip) {
		return p_mode;
	}
	if (p_mode == RD::POLYGON_CULL_BACK) {
		return RD::POLYGON_CULL_FRONT;
	}
	if (p_mode == RD::POLYGON_CULL_FRONT) {
		return RD::POLYGON_CULL_BACK;
	}
	return p_mode;
}

inline RID get_material_texture(RID p_material) {
	if (p_material.is_null()) {
		return RID();
	}
	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(
			p_material, SNAME("texture_albedo"));
	if (value.get_type() != Variant::RID) {
		return RID();
	}
	const RID texture = value;
	if (texture.is_null()) {
		return RID();
	}
	return RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(texture, true);
}

inline RSE::CullMode get_material_cull_mode(RID p_material) {
	if (p_material.is_null()) {
		return RSE::CULL_MODE_BACK;
	}
	return RendererRD::MaterialStorage::get_singleton()->material_get_cull_mode(p_material);
}

} // namespace ShadowRendererInternal

using namespace ShadowRendererInternal;

#endif // CUSTOM_SHADOW_RENDERER_INTERNAL_H
