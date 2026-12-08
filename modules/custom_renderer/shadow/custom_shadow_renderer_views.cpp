/**************************************************************************/
/*  custom_shadow_renderer_views.cpp                                                      */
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

#include "shadow/custom_shadow_renderer_internal.h"

bool CustomShadowRenderer::_build_view(
		const RenderDataRD *p_render_data,
		const RendererSceneRender::RenderShadowData &p_shadow_data,
		uint64_t p_scene_pass,
		ShadowView &r_view) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	if (!light_storage || !light_storage->owns_light_instance(p_shadow_data.light)) {
		return false;
	}

	const RID base_light = light_storage->light_instance_get_base_light(p_shadow_data.light);
	const RSE::LightType light_type = light_storage->light_get_type(base_light);
	r_view.handoff = ShadowViewHandoff();
	r_view.handoff.light = p_shadow_data.light;
	r_view.handoff.pass = p_shadow_data.pass;
	r_view.handoff.scene_pass = p_scene_pass;
	// The handoff list is authoritative exactly while the scene cull fills it
	// instead of the per-pass array, so the two switch together.
	const Vector<RenderGeometryInstance *> *handoff_candidates =
			RendererSceneRenderShadowHandoff::are_scene_candidates_required()
			? RendererSceneRenderShadowHandoff::get_candidate_instances()
			: nullptr;
	if (handoff_candidates != nullptr) {
		r_view.handoff.handoff_instances = handoff_candidates;
		r_view.handoff.candidate_count = handoff_candidates->size();
	} else {
		r_view.handoff.cpu_instances = &p_shadow_data.instances;
		r_view.handoff.candidate_count = p_shadow_data.instances.size();
	}
	r_view.handoff.caster_mask =
			light_storage->light_get_shadow_caster_mask(base_light);
	r_view.reverse_cull = light_storage->light_get_reverse_cull_face_mode(base_light);

	if (light_type == RSE::LIGHT_DIRECTIONAL) {
		const uint64_t last_scene_shadow_pass =
				light_storage->light_instance_get_shadow_pass(p_shadow_data.light);
		if (last_scene_shadow_pass != p_scene_pass) {
			light_storage->light_instance_set_directional_rect(
					p_shadow_data.light, light_storage->get_directional_shadow_rect());
			light_storage->directional_shadow_increase_current_light();
			light_storage->light_instance_set_shadow_pass(
					p_shadow_data.light, p_scene_pass);
		}

		r_view.handoff.type = ViewType::DIRECTIONAL_CASCADE;
		r_view.handoff.view_id = make_view_id(
				r_view.handoff.light, r_view.handoff.type, r_view.handoff.pass);
		r_view.handoff.framebuffer = light_storage->direction_shadow_get_fb();
		r_view.handoff.target_rect =
				light_storage->light_instance_get_directional_rect(p_shadow_data.light);
		const RSE::LightDirectionalShadowMode shadow_mode =
				light_storage->light_directional_get_shadow_mode(base_light);
		if (shadow_mode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS) {
			r_view.handoff.target_rect.size.width /= 2;
			r_view.handoff.target_rect.size.height /= 2;
			if (p_shadow_data.pass == 1) {
				r_view.handoff.target_rect.position.x += r_view.handoff.target_rect.size.width;
			} else if (p_shadow_data.pass == 2) {
				r_view.handoff.target_rect.position.y += r_view.handoff.target_rect.size.height;
			} else if (p_shadow_data.pass == 3) {
				r_view.handoff.target_rect.position += r_view.handoff.target_rect.size;
			}
		} else if (shadow_mode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS) {
			r_view.handoff.target_rect.size.height /= 2;
			if (p_shadow_data.pass == 1) {
				r_view.handoff.target_rect.position.y += r_view.handoff.target_rect.size.height;
			}
		}

		const int directional_size = light_storage->directional_shadow_get_size();
		Rect2 atlas_rect_norm = r_view.handoff.target_rect;
		atlas_rect_norm.position /= float(directional_size);
		atlas_rect_norm.size /= float(directional_size);
		light_storage->light_instance_set_directional_shadow_atlas_rect(
				p_shadow_data.light, p_shadow_data.pass, atlas_rect_norm);

		const Projection light_projection = light_storage->light_instance_get_shadow_camera(
				p_shadow_data.light, p_shadow_data.pass);
		const Transform3D light_transform = light_storage->light_instance_get_shadow_transform(
				p_shadow_data.light, p_shadow_data.pass);
		Projection correction;
		correction.set_depth_correction(false);
		r_view.shadow_matrix =
				correction * light_projection * Projection(light_transform.affine_inverse());
		r_view.z_far = light_projection.get_z_far();
		r_view.handoff.range = r_view.z_far;
		r_view.handoff.world_to_light = r_view.shadow_matrix;
		r_view.handoff.view_revision = make_view_revision(r_view.handoff);
		r_view.flip_y = false;
		return r_view.handoff.framebuffer.is_valid() &&
				r_view.handoff.target_rect.size.width > 0;
	}

	if (light_type != RSE::LIGHT_OMNI && light_type != RSE::LIGHT_SPOT) {
		return false;
	}

	const RID shadow_atlas = p_render_data->shadow_atlas;
	if (!shadow_atlas.is_valid() || !light_storage->owns_shadow_atlas(shadow_atlas) ||
			!light_storage->shadow_atlas_owns_light_instance(shadow_atlas, p_shadow_data.light)) {
		return false;
	}

	const uint32_t key = light_storage->shadow_atlas_get_light_instance_key(
			shadow_atlas, p_shadow_data.light);
	const uint32_t quadrant = (key >> RendererRD::LightStorage::QUADRANT_SHIFT) & 0x3;
	const uint32_t shadow_index = key & RendererRD::LightStorage::SHADOW_INDEX_MASK;
	const uint32_t subdivision = light_storage->shadow_atlas_get_quadrant_subdivision(
			shadow_atlas, quadrant);
	const uint32_t atlas_size = light_storage->shadow_atlas_get_size(shadow_atlas);
	const uint32_t quadrant_size = atlas_size >> 1;
	if (subdivision == 0) {
		return false;
	}
	const uint32_t shadow_size = quadrant_size / subdivision;
	if (shadow_size == 0) {
		return false;
	}

	Rect2i atlas_rect;
	atlas_rect.position.x = (quadrant & 1) * quadrant_size +
			(shadow_index % subdivision) * shadow_size;
	atlas_rect.position.y = (quadrant >> 1) * quadrant_size +
			(shadow_index / subdivision) * shadow_size;
	atlas_rect.size = Size2i(shadow_size, shadow_size);

	r_view.z_far = light_storage->light_get_param(base_light, RSE::LIGHT_PARAM_RANGE);

	if (light_type == RSE::LIGHT_OMNI) {
		const bool wrap = (shadow_index + 1) % subdivision == 0;
		const Vector2i dual_paraboloid_offset = wrap
				? Vector2i(1 - int(subdivision), 1)
				: Vector2i(1, 0);

		if (light_storage->light_omni_get_shadow_mode(base_light) ==
				RSE::LIGHT_OMNI_SHADOW_CUBE) {
			const int cube_size = shadow_size / 2;
			r_view.handoff.type = ViewType::OMNI_CUBE;
			r_view.handoff.view_id = make_view_id(
					r_view.handoff.light, r_view.handoff.type, r_view.handoff.pass);
			r_view.handoff.framebuffer =
					light_storage->get_cubemap_fb(cube_size, p_shadow_data.pass);
			const RID cube_texture = light_storage->get_cubemap(cube_size);
			r_view.copy_source = cube_texture;
			r_view.copy_destination = light_storage->shadow_atlas_get_fb(shadow_atlas);
			r_view.copy_rect.position = Vector2(atlas_rect.position) / float(atlas_size);
			r_view.copy_rect.size = Vector2(atlas_rect.size) / float(atlas_size);
			r_view.copy_rect_second = r_view.copy_rect;
			r_view.copy_rect_second.position +=
					Vector2(dual_paraboloid_offset) * r_view.copy_rect_second.size;
			r_view.copy_size = atlas_rect.size;
			r_view.copy_cube_to_dp = p_shadow_data.pass == 5;
			r_view.copy_z_near = light_storage->light_instance_get_shadow_camera(
					p_shadow_data.light,
					p_shadow_data.pass)
										 .get_z_near();
		} else {
			r_view.handoff.type = ViewType::OMNI_DUAL_PARABOLOID;
			r_view.handoff.view_id = make_view_id(
					r_view.handoff.light, r_view.handoff.type, r_view.handoff.pass);
			atlas_rect.position += Vector2i(1, 1);
			atlas_rect.size -= Vector2i(2, 2);
			atlas_rect.position += p_shadow_data.pass * atlas_rect.size * dual_paraboloid_offset;
			r_view.handoff.framebuffer = light_storage->shadow_atlas_get_fb(shadow_atlas);
			r_view.handoff.target_rect = atlas_rect;
			r_view.dual_paraboloid = true;
			r_view.dual_paraboloid_flip = p_shadow_data.pass == 1;
			r_view.flip_y = false;
			const Transform3D light_transform = light_storage->light_instance_get_shadow_transform(
					p_shadow_data.light, 0);
			const real_t z = p_shadow_data.pass == 0 ? -1 : 1;
			const real_t radius = r_view.z_far;
			r_view.handoff.planes[0] = light_transform.xform(
					Plane(Vector3(0, 0, -z), -radius));
			r_view.handoff.planes[1] = light_transform.xform(
					Plane(Vector3(-1, 0, -z).normalized(), -radius));
			r_view.handoff.planes[2] = light_transform.xform(
					Plane(Vector3(1, 0, -z).normalized(), -radius));
			r_view.handoff.planes[3] = light_transform.xform(
					Plane(Vector3(0, -1, -z).normalized(), -radius));
			r_view.handoff.planes[4] = light_transform.xform(
					Plane(Vector3(0, 1, -z).normalized(), -radius));
			r_view.handoff.planes[5] = light_transform.xform(
					Plane(Vector3(0, 0, z), 0));
			r_view.handoff.plane_count = 6;
			r_view.shadow_matrix = Projection(light_transform.affine_inverse());
			r_view.handoff.range = r_view.z_far;
			r_view.handoff.world_to_light = r_view.shadow_matrix;
			r_view.handoff.view_revision = make_view_revision(r_view.handoff);
			return r_view.handoff.framebuffer.is_valid() &&
					r_view.handoff.target_rect.size.width > 0;
		}
	} else {
		r_view.handoff.type = ViewType::SPOT;
		r_view.handoff.view_id = make_view_id(
				r_view.handoff.light, r_view.handoff.type, r_view.handoff.pass);
		r_view.handoff.framebuffer = light_storage->shadow_atlas_get_fb(shadow_atlas);
		r_view.handoff.target_rect = atlas_rect;
	}

	const Projection light_projection = light_storage->light_instance_get_shadow_camera(
			p_shadow_data.light, p_shadow_data.pass);
	const Transform3D light_transform = light_storage->light_instance_get_shadow_transform(
			p_shadow_data.light, p_shadow_data.pass);
	Projection correction;
	correction.set_depth_correction(light_type == RSE::LIGHT_OMNI);
	r_view.shadow_matrix =
			correction * light_projection * Projection(light_transform.affine_inverse());
	r_view.flip_y = light_type == RSE::LIGHT_OMNI;
	r_view.handoff.range = r_view.z_far;
	r_view.handoff.world_to_light = r_view.shadow_matrix;
	r_view.handoff.view_revision = make_view_revision(r_view.handoff);
	return r_view.handoff.framebuffer.is_valid() &&
			(r_view.handoff.target_rect.size.width > 0 ||
					r_view.copy_source.is_valid() ||
					r_view.copy_cube_to_dp);
}

void CustomShadowRenderer::_render_view(
		const ShadowView &p_view,
		Vector<ShadowDraw> &p_draws,
		RendererRD::CopyEffects *p_copy_effects,
		const Vector<IndirectShadowDraw> &p_indirect_draws) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	if (!p_view.handoff.framebuffer.is_valid()) {
		return;
	}

	const Rect2 region = p_view.handoff.target_rect.size.width > 0
			? Rect2(p_view.handoff.target_rect.position, p_view.handoff.target_rect.size)
			: Rect2();
	if (shadow_verbose_diagnostics_enabled) {
		print_line(vformat(
				"[CustomShadowView] framebuffer_size=%s region=%s cube_copy=%s",
				rd->framebuffer_get_size(p_view.handoff.framebuffer),
				region,
				p_view.copy_cube_to_dp ? "yes" : "no"));
	}
	rd->draw_command_begin_label("CR: Shadow Depth");
	RD::DrawListID draw_list = rd->draw_list_begin(
			p_view.handoff.framebuffer,
			RD::DRAW_CLEAR_DEPTH,
			Vector<Color>(),
			0.0f,
			0,
			region);
	if (draw_list == RD::INVALID_ID) {
		ERR_PRINT(vformat(
				"[CustomShadow] failed to begin view framebuffer_size=%s region=%s cube_copy=%s",
				rd->framebuffer_get_size(p_view.handoff.framebuffer),
				region,
				p_view.copy_cube_to_dp ? "yes" : "no"));
		rd->draw_command_end_label();
		return;
	}

	RID previous_pipeline;
	RID previous_uniform_set;
	RID previous_vertex_array;
	RID previous_index_array;
	for (const ShadowDraw &draw : p_draws) {
		if (draw.pipeline != previous_pipeline) {
			rd->draw_list_bind_render_pipeline(draw_list, draw.pipeline);
			previous_pipeline = draw.pipeline;
		}
		if (draw.uniform_set != previous_uniform_set) {
			rd->draw_list_bind_uniform_set(draw_list, draw.uniform_set, 0);
			previous_uniform_set = draw.uniform_set;
		}
		if (draw.vertex_array != previous_vertex_array) {
			rd->draw_list_bind_vertex_array(draw_list, draw.vertex_array);
			previous_vertex_array = draw.vertex_array;
		}
		if (draw.index_array != previous_index_array) {
			previous_index_array = draw.index_array;
		}
		if (draw.index_array.is_valid()) {
			rd->draw_list_bind_index_array(draw_list, draw.index_array);
		}
		rd->draw_list_set_push_constant(
				draw_list, &draw.push_constant, sizeof(PushConstant));
		if (draw.index_array.is_valid()) {
			rd->draw_list_draw(draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(draw_list, false, 1, draw.vertex_count);
		}
	}
	for (const IndirectShadowDraw &indirect : p_indirect_draws) {
		if (!indirect.enabled || indirect.max_draw_count == 0 ||
				indirect.commands.is_null() || indirect.count.is_null() ||
				indirect.vertex_array.is_null() ||
				indirect.index_array.is_null() ||
				indirect.pipeline.is_null() || indirect.uniform_set.is_null()) {
			continue;
		}
		rd->draw_list_bind_render_pipeline(draw_list, indirect.pipeline);
		rd->draw_list_bind_uniform_set(draw_list, indirect.uniform_set, 0);
		rd->draw_list_bind_vertex_array(draw_list, indirect.vertex_array);
		rd->draw_list_bind_index_array(draw_list, indirect.index_array);
		rd->draw_list_set_push_constant(
				draw_list, &indirect.push_constant, sizeof(IndirectPushConstant));
		rd->draw_list_draw_indirect_count(
				draw_list,
				true,
				indirect.commands,
				indirect.command_offset,
				indirect.count,
				indirect.count_offset,
				indirect.max_draw_count,
				sizeof(GPUShadow::IndirectIndexedCommand));
	}
	rd->draw_list_end();
	rd->draw_command_end_label();

	if (p_view.copy_cube_to_dp && p_copy_effects && p_view.copy_source.is_valid() &&
			p_view.copy_destination.is_valid()) {
		const Rect2 atlas_bounds(0.0f, 0.0f, 1.0f, 1.0f);
		if (shadow_verbose_diagnostics_enabled) {
			print_line(vformat(
					"[CustomShadowCopy] destination_size=%s first=%s second=%s copy_size=%s",
					rd->framebuffer_get_size(p_view.copy_destination),
					p_view.copy_rect,
					p_view.copy_rect_second,
					p_view.copy_size));
		}
		if (!atlas_bounds.encloses(p_view.copy_rect) ||
				!atlas_bounds.encloses(p_view.copy_rect_second)) {
			ERR_PRINT(vformat(
					"[CustomShadow] invalid cube-to-DP rects first=%s second=%s",
					p_view.copy_rect,
					p_view.copy_rect_second));
			return;
		}
		p_copy_effects->copy_cubemap_to_dp(
				p_view.copy_source,
				p_view.copy_destination,
				p_view.copy_rect,
				p_view.copy_size,
				p_view.copy_z_near,
				p_view.z_far,
				false);
		p_copy_effects->copy_cubemap_to_dp(
				p_view.copy_source,
				p_view.copy_destination,
				p_view.copy_rect_second,
				p_view.copy_size,
				p_view.copy_z_near,
				p_view.z_far,
				true);
	}
}

bool CustomShadowRenderer::_warm_shadow_geometry_pool(
		const Vector<RenderGeometryInstance *> *p_instances,
		BatchingGeometryPool *p_geometry_pool) {
	if (!p_instances || !p_geometry_pool) {
		return false;
	}

	RendererRD::MeshStorage *mesh_storage =
			RendererRD::MeshStorage::get_singleton();
	if (!mesh_storage) {
		return false;
	}
	if (p_geometry_pool->get_stats().pending_conversions >=
			p_geometry_pool->get_max_conversion_jobs()) {
		return false;
	}

	uint32_t eligible_surfaces = 0;
	uint32_t ready_surfaces = 0;
	for (uint64_t instance_index = 0;
			instance_index < uint64_t(p_instances->size()); instance_index++) {
		const CustomGeometryInstance *instance =
				static_cast<const CustomGeometryInstance *>((*p_instances)[instance_index]);
		if (!instance || !instance->data ||
				instance->data->base_type != RSE::INSTANCE_MESH ||
				instance->mesh_instance.is_valid()) {
			continue;
		}

		const RID mesh = instance->data->base;
		String eligibility_reason;
		if (!BatchingGeometryPool::can_batch_static_surface(
					mesh, false, eligibility_reason)) {
			continue;
		}

		uint32_t surface_count = 0;
		mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
		for (uint32_t surface_index = 0; surface_index < surface_count;
				surface_index++) {
			BatchingGeometryPool::Allocation allocation;
			String reason;
			if (p_geometry_pool->ensure_surface(
						mesh, surface_index, allocation, reason)) {
				eligible_surfaces++;
				ready_surfaces++;
			} else if (reason == "geometry_pending") {
				eligible_surfaces++;
			}
		}
	}
	return eligible_surfaces > 0 && ready_surfaces == eligible_surfaces;
}
