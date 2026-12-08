/**************************************************************************/
/*  custom_shadow_renderer_surface.cpp                                                    */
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

bool CustomShadowRenderer::_append_surface_draws(
		const CustomGeometryInstance *p_instance,
		const ShadowView &p_view,
		BatchingGeometryPool *p_geometry_pool,
		Vector<ShadowDraw> &r_draws,
		bool p_gpu_fallback_filter,
		Vector<GPUShadowCasterStore::CasterKey> *r_new_caster_keys,
		const ShadowInstanceState *p_entry) {
	if (!p_instance || !p_instance->data || p_instance->data->base_type != RSE::INSTANCE_MESH) {
		return false;
	}
	if ((p_instance->layer_mask & p_view.handoff.caster_mask) == 0) {
		return false;
	}
	const uint64_t instance_identity = p_instance->get_instance_id();
	HashMap<uint64_t, InstanceCandidateSummary>::Iterator instance_summary =
			frame_instance_candidates.find(instance_identity);
	if (allow_gpu_candidates &&
			instance_summary != frame_instance_candidates.end() &&
			instance_summary->value.resolved &&
			!instance_summary->value.requires_cpu) {
		return true;
	}

	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	const RID mesh = p_instance->data->base;
	if (mesh_storage->mesh_get_blend_shape_count(mesh) > 0 &&
			p_instance->mesh_instance.is_null()) {
		stats.skipped_unsupported++;
		return false;
	}

	uint32_t surface_count = 0;
	const RID *mesh_materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
	const uint64_t input_mask = (1ULL << RSE::ARRAY_VERTEX) | (1ULL << RSE::ARRAY_TEX_UV);
	const bool flip_cull = p_view.dual_paraboloid_flip ^ !p_view.flip_y ^ p_view.reverse_cull;
	bool requires_cpu = false;

	for (uint32_t surface_index = 0; surface_index < surface_count; surface_index++) {
		void *surface = mesh_storage->mesh_get_surface(mesh, surface_index);
		if (!surface) {
			continue;
		}

		const RD::RenderPrimitive primitive = get_render_primitive(mesh_storage->mesh_surface_get_primitive(surface));
		if (primitive == RD::RENDER_PRIMITIVE_MAX) {
			stats.skipped_unsupported++;
			continue;
		}

		RID material = p_instance->data->material_override;
		if (material.is_null() && surface_index < uint32_t(p_instance->data->surface_materials.size())) {
			material = p_instance->data->surface_materials[surface_index];
		}
		if (material.is_null() && mesh_materials) {
			material = mesh_materials[surface_index];
		}

		const MaterialShadowInfo material_shadow_info =
				_get_material_shadow_info(material);
		const RendererRD::MaterialStorage::AlphaMode alpha_mode =
				RendererRD::MaterialStorage::AlphaMode(
						material_shadow_info.alpha_mode);
		if (shadow_verbose_diagnostics_enabled) {
			print_line(vformat(
					"[CustomShadowSurface] surface=%d material=%s alpha_mode=%d",
					int(surface_index),
					material,
					int(alpha_mode)));
		}
		const bool alpha_scissor =
				alpha_mode == RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_SCISSOR;
		const bool alpha_hash =
				alpha_mode == RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_HASH;
		const bool depth_prepass =
				alpha_mode == RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_DEPTH_PREPASS;
		if (alpha_mode != RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_OPAQUE &&
				!alpha_scissor && !alpha_hash && !depth_prepass) {
			stats.skipped_unsupported++;
			continue;
		}

		const RID texture = material_shadow_info.texture;
		RID uniform_set = _get_uniform_set(
				p_view.dual_paraboloid ? dual_paraboloid_shader : standard_shader,
				texture);
		if (uniform_set.is_null()) {
			stats.skipped_unsupported++;
			continue;
		}

		float alpha_threshold = 0.0f;
		if (alpha_scissor || depth_prepass) {
			alpha_threshold = material_shadow_info.alpha_threshold;
			const float albedo_alpha = material_shadow_info.albedo_alpha;
			if (!texture.is_valid() && albedo_alpha < alpha_threshold) {
				continue;
			}
			if (texture.is_valid() && albedo_alpha > 0.0001f) {
				alpha_threshold /= albedo_alpha;
			}
		}

		RID vertex_array;
		RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
		RendererRD::MeshStorage::MeshInstanceSurfaceVersionInfo version_info;
		if (p_instance->mesh_instance.is_valid()) {
			mesh_storage->mesh_instance_surface_get_vertex_arrays_and_format(
					p_instance->mesh_instance,
					surface_index,
					input_mask,
					false,
					false,
					vertex_array,
					vertex_format,
					&version_info);
		} else {
			mesh_storage->mesh_surface_get_vertex_arrays_and_format(
					surface, input_mask, false, false, vertex_array, vertex_format);
		}
		if (vertex_array.is_null() || vertex_format == RD::INVALID_FORMAT_ID) {
			stats.skipped_unsupported++;
			continue;
		}

		const RID index_array = mesh_storage->mesh_surface_get_index_array(surface, 0);
		const uint32_t index_count = mesh_storage->mesh_surface_get_index_count(surface);
		const uint32_t vertex_count = mesh_storage->mesh_surface_get_vertex_count(surface);
		if (index_array.is_valid() && index_count == 0) {
			continue;
		}

		RD::PolygonCullMode base_cull_mode = RD::POLYGON_CULL_DISABLED;
		if (!p_instance->data->cast_double_sided_shadows) {
			switch (material_shadow_info.cull_mode) {
				case RSE::CULL_MODE_BACK:
					base_cull_mode = RD::POLYGON_CULL_BACK;
					break;
				case RSE::CULL_MODE_FRONT:
					base_cull_mode = RD::POLYGON_CULL_FRONT;
					break;
				default:
					base_cull_mode = RD::POLYGON_CULL_DISABLED;
					break;
			}
		}
		const RD::PolygonCullMode cull_mode =
				flip_cull_mode(base_cull_mode, flip_cull);

		RID shader = p_view.dual_paraboloid ? dual_paraboloid_shader : standard_shader;
		const RID pipeline = _get_pipeline(
				shader, p_view.handoff.framebuffer, vertex_format, primitive, cull_mode);
		if (pipeline.is_null()) {
			stats.skipped_unsupported++;
			continue;
		}

		ShadowDraw draw;
		draw.pipeline = pipeline;
		draw.uniform_set = uniform_set;
		draw.vertex_array = vertex_array;
		draw.index_array = index_array;
		draw.vertex_count = vertex_count;
		draw.index_count = index_count;
		draw.deformation_revision = version_info.deformation_revision;
		draw.deformation_frame = version_info.last_change;
		draw.deformation_buffer = version_info.current_buffer;
		if (version_info.deformation_revision > 0) {
			CustomGeometryInstance::DeformationSnapshot snapshot;
			snapshot.revision = version_info.deformation_revision;
			snapshot.frame = version_info.last_change;
			snapshot.buffer = version_info.current_buffer;
			p_instance->shadow_deformation_snapshots[surface_index] = snapshot;
		}
		if (version_info.deformation_revision > 0 &&
				dynamic_input_diagnostics_enabled) {
			const uint64_t diagnostic_key =
					uint64_t(p_instance->get_instance_id()) << 32 ^
					uint64_t(surface_index) << 16;
			if (!dynamic_revision_diagnostic_keys.has(diagnostic_key)) {
				dynamic_revision_diagnostic_keys.insert(diagnostic_key);
				print_line(vformat(
						"[CustomRendererDynamicShadow] surface=%d revision=%s "
						"frame=%s buffer=%d active_format=%d",
						int(surface_index),
						itos(version_info.deformation_revision),
						itos(version_info.last_change),
						version_info.current_buffer,
						int(version_info.vertex_format)));
			}
		}
		store_affine_transform(p_instance->transform, draw.push_constant.transform);
		store_projection(p_view.shadow_matrix, draw.push_constant.shadow_matrix);

		draw.push_constant.sampler_class = material_shadow_info.sampler_class;
		draw.push_constant.flags =
				((alpha_scissor || depth_prepass) ? 1U : 0U) |
				(alpha_hash ? 2U : 0U);
		draw.push_constant.alpha_threshold = alpha_threshold;
		draw.push_constant.alpha_hash_scale =
				material_shadow_info.alpha_hash_scale;
		draw.push_constant.albedo_alpha =
				material_shadow_info.albedo_alpha;
		draw.push_constant.depth_scale = p_view.dual_paraboloid_flip
				? -p_view.z_far
				: p_view.z_far;
		if (alpha_scissor) {
			stats.alpha_scissor_surfaces++;
		} else if (alpha_hash) {
			stats.alpha_hash_surfaces++;
		} else if (depth_prepass) {
			stats.depth_prepass_surfaces++;
		} else {
			stats.opaque_surfaces++;
		}
		if (p_instance->data->cast_double_sided_shadows) {
			stats.double_sided_surfaces++;
		}
		if (p_view.reverse_cull) {
			stats.reverse_cull_surfaces++;
		}
		if (p_instance->mesh_instance.is_valid()) {
			stats.mesh_instance_surfaces++;
		}
		GPUShadowCasterStore::CasterKey caster_key;
		caster_key.object_identity = p_instance->get_instance_id();
		caster_key.surface_index = surface_index;
		HashMap<GPUShadowCasterStore::CasterKey, GPUCandidateCache,
				GPUShadowCasterStore::CasterKey>::Iterator candidate_entry =
				frame_gpu_candidates.find(caster_key);
		// An unchanged instance is not seeded into the frame map, so its
		// eligibility comes from the entry it owns.
		const ShadowCasterSlot *entry_slot = nullptr;
		if (p_entry) {
			for (uint32_t slot_index = 0;
					slot_index < MIN(uint32_t(p_entry->caster_keys.size()),
										 uint32_t(p_entry->candidate_values.size()));
					slot_index++) {
				if (p_entry->caster_keys[slot_index].surface_index != surface_index) {
					continue;
				}
				entry_slot = &p_entry->candidate_values[slot_index];
				break;
			}
		}
		if (!allow_gpu_candidates) {
			draw.gpu_eligible = p_gpu_fallback_filter &&
					(entry_slot
									? (entry_slot->eligible &&
											  entry_slot->caster_index !=
													  GPUShadowCasterStore::INVALID_RECORD_INDEX)
									: (candidate_entry != frame_gpu_candidates.end() &&
											  candidate_entry->value.eligible &&
											  candidate_entry->value.caster_index !=
													  GPUShadowCasterStore::INVALID_RECORD_INDEX));
			if (!draw.gpu_eligible) {
				requires_cpu = true;
				r_draws.push_back(draw);
			}
			continue;
		}
		if (candidate_entry == frame_gpu_candidates.end()) {
			GPUCandidateCache candidate_cache;
			candidate_cache.resolved = true;
			candidate_cache.eligible = !alpha_scissor && !alpha_hash &&
					!depth_prepass &&
					p_instance->mesh_instance.is_null() &&
					primitive == RD::RENDER_PRIMITIVE_TRIANGLES &&
					p_geometry_pool;
			if (candidate_cache.eligible) {
				BatchingGeometryPool::Allocation gpu_geometry;
				String gpu_geometry_reason;
				candidate_cache.eligible = p_geometry_pool->ensure_surface(
						mesh, surface_index, gpu_geometry, gpu_geometry_reason);
				static const String watch_instance =
						OS::get_singleton()->get_environment(
								"CUSTOM_RENDERER_SHADOW_WATCH_INSTANCE");
				static const bool watch_first =
						OS::get_singleton()->get_environment(
								"CUSTOM_RENDERER_SHADOW_WATCH_FIRST") == "1";
				if (watch_first) {
					print_line(vformat(
							"[ShadowFirst] instance=%d surface=%d eligible=%d "
							"reason=%s",
							int(p_instance->get_instance_id()),
							int(surface_index),
							int(candidate_cache.eligible ? 1 : 0),
							gpu_geometry_reason));
				}
				if (!watch_instance.is_empty() &&
						watch_instance.to_int() ==
								int(p_instance->get_instance_id())) {
					print_line(vformat(
							"[ShadowWatch] surface=%d eligible=%d reason=%s "
							"page=%d first=%d count=%d",
							int(surface_index),
							int(candidate_cache.eligible ? 1 : 0),
							gpu_geometry_reason,
							int(gpu_geometry.page),
							int(gpu_geometry.range.first_index),
							int(gpu_geometry.range.index_count)));
				}
				if (!candidate_cache.eligible) {
					// A reason that a later frame can turn around is a state of the
					// pool: a conversion in flight, a failed allocation it may
					// recover from, or a page budget that frees up. A layout the
					// pool will refuse again does not make the entry pending, or the
					// entry would be resolved on every frame for nothing.
					// The pool reports a state of the pool with a sentence of its own
					// ("Vertex geometry budget exceeded."), so the test is on what
					// cannot change rather than on an exact string: only the layout
					// refusals are permanent.
					const bool pool_state =
							!gpu_geometry_reason.begins_with("unsupported_");
					if (pool_state) {
						resolve_had_pending = true;
					}
				}
				if (candidate_cache.eligible) {
					candidate_cache.geometry_page = gpu_geometry.page;
					candidate_cache.first_index = gpu_geometry.range.first_index;
					candidate_cache.index_count = gpu_geometry.range.index_count;
				}
			}
			frame_gpu_candidates.insert(caster_key, candidate_cache);
			candidate_entry = frame_gpu_candidates.find(caster_key);
		}

		const bool gpu_input_eligible = !alpha_scissor && !alpha_hash &&
				!depth_prepass &&
				p_instance->mesh_instance.is_null() &&
				primitive == RD::RENDER_PRIMITIVE_TRIANGLES;
		const bool gpu_eligible = candidate_entry->value.eligible;
		if (gpu_input_eligible && !gpu_eligible) {
			stats.gpu_caster_fallbacks++;
		}
		if (gpu_eligible && caster_store && !candidate_entry->value.written) {
			GPUShadow::CasterRecord caster_record;
			store_affine_transform(p_instance->transform, caster_record.transform);
			const AABB &world_bounds = p_instance->transformed_aabb;
			caster_record.bounds_center[0] = world_bounds.position.x + world_bounds.size.x * 0.5f;
			caster_record.bounds_center[1] = world_bounds.position.y + world_bounds.size.y * 0.5f;
			caster_record.bounds_center[2] = world_bounds.position.z + world_bounds.size.z * 0.5f;
			caster_record.bounds_center[3] = 1.0f;
			caster_record.bounds_extent[0] = world_bounds.size.x * 0.5f;
			caster_record.bounds_extent[1] = world_bounds.size.y * 0.5f;
			caster_record.bounds_extent[2] = world_bounds.size.z * 0.5f;
			caster_record.bounds_extent[3] = 0.0f;
			caster_record.layer_mask = p_instance->layer_mask;
			caster_record.caster_mask = UINT32_MAX;
			caster_record.surface_index = surface_index;
			caster_record.geometry_page = candidate_entry->value.geometry_page;
			caster_record.first_index = candidate_entry->value.first_index;
			caster_record.index_count = candidate_entry->value.index_count;
			caster_record.primitive = uint32_t(primitive);
			caster_record.index_format = 0;
			caster_record.pipeline_class = uint32_t(base_cull_mode);
			caster_record.cull_mode = uint32_t(cull_mode);
			caster_record.flags = GPUShadow::CASTER_FLAG_INDEXED |
					GPUShadow::CASTER_FLAG_VISIBLE;
			if (p_instance->data->cast_double_sided_shadows) {
				caster_record.flags |= GPUShadow::CASTER_FLAG_DOUBLE_SIDED;
			}
			if (p_view.reverse_cull) {
				caster_record.flags |= GPUShadow::CASTER_FLAG_REVERSE_CULL;
			}
			caster_record.object_id = fold_revision(p_instance->get_instance_id());

			const uint32_t mesh_revision = fold_revision(
					mesh_storage->mesh_get_structure_revision(mesh));
			const uint32_t material_revision = mix_revision(
					mix_revision(fold_revision(material.get_id()),
							uint32_t(alpha_mode)),
					uint32_t(cull_mode));
			caster_record.transform_revision =
					uint32_t(p_instance->get_dirty_serial());
			caster_record.visibility_revision =
					fold_revision(p_view.handoff.scene_pass);
			caster_record.mask_revision = mix_revision(
					p_instance->layer_mask, p_view.handoff.caster_mask);
			caster_record.light_revision = 0;
			caster_record.mesh_revision = mesh_revision;
			caster_record.surface_revision =
					mix_revision(mesh_revision, surface_index);
			caster_record.material_revision = material_revision;
			caster_record.geometry_revision = mix_revision(
					mix_revision(mesh_revision, surface_index),
					candidate_entry->value.index_count);
			caster_record.pipeline_revision = mix_revision(
					uint32_t(primitive), uint32_t(cull_mode));

			const uint32_t caster_index =
					caster_store->write_caster(caster_key, caster_record);
			if (caster_index != GPUShadowCasterStore::INVALID_RECORD_INDEX) {
				stats.gpu_caster_writes++;
				candidate_entry->value.written = true;
				candidate_entry->value.caster_index = caster_index;
			}
		}
		draw.gpu_eligible = candidate_entry->value.eligible &&
				candidate_entry->value.caster_index !=
						GPUShadowCasterStore::INVALID_RECORD_INDEX;
		draw.caster_index = candidate_entry->value.caster_index;
		draw.geometry_page = candidate_entry->value.geometry_page;
		if (!draw.gpu_eligible) {
			requires_cpu = true;
		} else if (r_new_caster_keys) {
			r_new_caster_keys->push_back(caster_key);
		}
		r_draws.push_back(draw);
	}
	if (allow_gpu_candidates) {
		InstanceCandidateSummary summary;
		summary.resolved = true;
		summary.requires_cpu = requires_cpu;
		frame_instance_candidates[instance_identity] = summary;
	}
	return true;
}

RID CustomShadowRenderer::_surface_material(
		const CustomGeometryInstance &p_instance, uint32_t p_surface_index) {
	const CustomGeometryInstance::Data *data = p_instance.data;
	if (!data) {
		return RID();
	}
	if (data->material_override.is_valid()) {
		return data->material_override;
	}
	if (p_surface_index < uint32_t(data->surface_materials.size()) &&
			data->surface_materials[p_surface_index].is_valid()) {
		return data->surface_materials[p_surface_index];
	}
	// Third fallback: the material the mesh surface itself carries.
	RendererRD::MeshStorage *mesh_storage =
			RendererRD::MeshStorage::get_singleton();
	if (mesh_storage && data->base.is_valid()) {
		return mesh_storage->mesh_surface_get_material(data->base, p_surface_index);
	}
	return RID();
}

MaterialShadowInfo CustomShadowRenderer::_surface_material_shadow_info(
		const CustomGeometryInstance &p_instance, uint32_t p_surface_index) {
	const CustomGeometryInstance::Data *data = p_instance.data;
	if (!data) {
		return MaterialShadowInfo();
	}
	RID material;
	if (data->material_override.is_valid()) {
		material = data->material_override;
	} else if (p_surface_index < uint32_t(data->surface_materials.size()) &&
			data->surface_materials[p_surface_index].is_valid()) {
		material = data->surface_materials[p_surface_index];
	} else {
		// Third fallback, the material the mesh surface itself carries. The
		// instance has no override then, which is the common case.
		RendererRD::MeshStorage *mesh_storage =
				RendererRD::MeshStorage::get_singleton();
		if (mesh_storage && data->base.is_valid()) {
			material = mesh_storage->mesh_surface_get_material(data->base,
					p_surface_index);
		}
	}
	if (material.is_null()) {
		return MaterialShadowInfo();
	}
	// _get_material_shadow_info caches per material for the frame.
	return _get_material_shadow_info(material);
}

MaterialShadowInfo
CustomShadowRenderer::_get_material_shadow_info(RID p_material) {
	HashMap<RID, MaterialShadowInfo>::Iterator existing =
			frame_material_info.find(p_material);
	if (existing != frame_material_info.end()) {
		return existing->value;
	}

	MaterialShadowInfo info;
	RendererRD::MaterialStorage *material_storage =
			RendererRD::MaterialStorage::get_singleton();
	if (p_material.is_valid() && material_storage) {
		info.alpha_mode = uint32_t(
				material_storage->material_get_alpha_mode(p_material));
		info.cull_mode = material_storage->material_get_cull_mode(p_material);
		info.texture = get_material_texture(p_material);

		const Variant filter_value = material_storage->material_get_param(
				p_material, SNAME("texture_filter"));
		if (filter_value.get_type() == Variant::INT) {
			info.sampler_class =
					CLAMP(uint32_t(filter_value), 0U, 5U);
		}

		if (info.alpha_mode ==
				uint32_t(RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_SCISSOR) ||
				info.alpha_mode ==
						uint32_t(RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_DEPTH_PREPASS)) {
			const Variant threshold_value = material_storage->material_get_param(
					p_material, SNAME("alpha_scissor_threshold"));
			if (threshold_value.get_type() == Variant::FLOAT) {
				info.alpha_threshold = float(threshold_value);
			}
		} else if (info.alpha_mode ==
				uint32_t(RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_HASH)) {
			const Variant hash_scale_value = material_storage->material_get_param(
					p_material, SNAME("alpha_hash_scale"));
			if (hash_scale_value.get_type() == Variant::FLOAT) {
				info.alpha_hash_scale = float(hash_scale_value);
			}
		}

		if (info.alpha_mode !=
				uint32_t(RendererRD::MaterialStorage::AlphaMode::ALPHA_MODE_OPAQUE)) {
			Variant albedo_value = material_storage->material_get_param(
					p_material, SNAME("albedo_color"));
			if (albedo_value.get_type() != Variant::COLOR) {
				albedo_value = material_storage->material_get_param(
						p_material, SNAME("albedo"));
			}
			if (albedo_value.get_type() == Variant::COLOR) {
				info.albedo_alpha = Color(albedo_value).a;
			}
		}
	}

	frame_material_info.insert(p_material, info);
	return info;
}
