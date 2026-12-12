/**************************************************************************/
/*  surface_routing_feature.cpp                                               */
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
/* The above copyright notice and this permission notice shall be         */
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


#include "frame/features/surface_routing_feature.h"

#include "frame/clustered_shading_strategy.h"

#include "core/config/engine.h"
#include "core/custom_geometry_instance.h"
#include "core/os/os.h"
#include "frame/clustered_shading_strategy_internal.h"
#include "frame/custom_renderer_profiling.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_server_globals.h"
#include "tools/direct_path_statistics.h"

#include <cstring>

void SurfaceRoutingFeature::prepare_resources(SceneContext &p_scene) {
	RenderDataRD *p_render_data = p_scene.get_render_data();
	const RID p_framebuffer = passes.frame->framebuffer;
	using ShaderMode = ClusteredSurfaceResources::ShaderMode;
	using PipelineBucketKey = ClusteredSurfaceResources::PipelineBucketKey;
	using DrawItem = ClusteredSurfaceResources::DrawItem;
	using DrawItemComparator = ClusteredSurfaceResources::DrawItemComparator;
	using BatchGroup = ClusteredSurfaceResources::BatchGroup;
	using BatchGroupKey = ClusteredSurfaceResources::BatchGroupKey;
	using MaterialResolution = ClusteredSurfaceResources::MaterialResolution;

	RenderingDevice *rd = RD::get_singleton();
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	// Releases happen on the CPU path and on the shadow path of a frame, so the
	// counter is consumed on every frame, whether the GPU path is selected or
	// not. A frame that skips it would reopen with stale records.
	resources._consume_scene_releases();
	const uint32_t frame_slot = p_scene.get_frame_slot();
	const RD::FramebufferFormatID framebuffer_format = rd->framebuffer_get_format(p_framebuffer);
	const RD::TextureSamples samples = p_render_data->render_buffers->get_texture_samples();
	const uint64_t scene_input_mask =
			(1ULL << RSE::ARRAY_VERTEX) |
			(1ULL << RSE::ARRAY_NORMAL) |
			(1ULL << RSE::ARRAY_TANGENT) |
			(1ULL << RSE::ARRAY_TEX_UV);
	const uint32_t view_count = p_render_data->render_buffers->get_view_count();
	const RD::DataFormat color_format = p_render_data->render_buffers->get_base_data_format();
	const RD::DataFormat depth_format = RenderSceneBuffersRD::get_depth_format(false, samples != RD::TEXTURE_SAMPLES_1, false);
	const bool vrs_enabled = p_render_data->render_buffers->has_texture(RB_SCOPE_VRS, RB_TEXTURE);
	const bool dynamic_input_diagnostics =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DYNAMIC_DIAGNOSTICS") == "1";
	const bool first_instance_supported = !resources.force_first_instance_unavailable &&
			rd->has_feature(RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE);
	const bool batching_active = resources.batching_enabled && first_instance_supported;
	if (resources.batching_enabled && !first_instance_supported && !resources.first_instance_diagnostic_printed) {
		resources.first_instance_diagnostic_printed = true;
		WARN_PRINT("[CustomRenderer] drawIndirectFirstInstance is unavailable; using per-surface draws");
	}
	const Vector3 camera_origin = p_scene.get_camera_transform().origin;
	const Vector3 camera_forward = -p_scene.get_camera_transform().basis.get_column(2);
	resources.deferred_active = resources.deferred_enabled && resources._ensure_deferred_targets(p_render_data);
	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
		print_line(vformat(
				"[ClusteredDeferred] lifecycle enabled=%d active=%d samples=%d views=%d size=%s",
				resources.deferred_enabled ? 1 : 0,
				resources.deferred_active ? 1 : 0,
				int(p_render_data->render_buffers->get_texture_samples()),
				int(p_render_data->render_buffers->get_view_count()),
				p_render_data->render_buffers->get_internal_size()));
	}
	if (resources.deferred_enabled && !resources.deferred_active && !resources.deferred_fallback_diagnostic_printed) {
		resources.deferred_fallback_diagnostic_printed = true;
		WARN_PRINT("[CustomRenderer] deferred targets are unavailable; using the base-color path");
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Collect Draw Items");
	resources.forward_material_items.clear();
	resources.scene_store->registrations.scene_entries.clear();
	resources.scene_store->registrations.scene_registered_instances = 0;
	resources.scene_store->registrations.scene_registered_records = 0;
	resources.scene_store->registrations.scene_overflow_count = 0;
	resources.scene_gpu_active = resources._scene_gpu_gate();
	if (resources.scene_gpu_active) {
		resources._withdraw_ineligible_scene_materials();
		const uint32_t geometry_pages = MAX(1u, resources.geometry_pool->get_page_count());
		if (!resources.scene_store->set_capacity(resources.scene_record_capacity) ||
				!resources.scene_culling->set_page_count(geometry_pages) ||
				!resources.scene_culling->set_record_capacity(resources.scene_record_capacity) ||
				!resources.scene_store->frame_begin() || !resources.scene_culling->frame_begin()) {
			resources.scene_gpu_active = false;
			if (!resources.scene_gate_diagnostic_printed) {
				resources.scene_gate_diagnostic_printed = true;
				WARN_PRINT("[CustomRendererGPU Scene] scene buffers are unavailable; using the CPU path");
			}
		}
	}
	Vector<GPUScene::SceneRecord> pending_scene_records;
	Vector<BatchingGPUStorage::MaterialKey> pending_scene_keys;
	Vector<GPUBatching::MaterialRecord> pending_scene_material_records;
	Vector<uint32_t> scene_covered_item_indices;
	Vector<uint32_t> scene_covered_surfaces;
	resources.draw_items.reserve(
			resources.draw_items.size() + p_render_data->instances->size());
	const bool force_editor_overlay_test =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_TEST_EDITOR_OVERLAYS") == "1";

	uint32_t transparent_count = 0;
	uint32_t skinned_count = 0;
	uint32_t pooled_surface_count = 0;
	uint32_t geometry_direct_fallback_count = 0;
	uint32_t skinned_surface_count = 0;
	uint32_t blend_shape_surface_count = 0;
	uint32_t unsupported_layout_count = 0;
	uint32_t deferred_custom_shader_fallbacks = 0;
	uint32_t deferred_parameter_fallbacks = 0;
	// A profile stage is timed from its own marker to the next one, so every
	// marker names the segment that starts at it.
	CUSTOM_RENDERER_PROFILE_STAGE("Collect: Instance Loop");
	for (uint32_t instance_index = 0; instance_index < p_render_data->instances->size(); instance_index++) {
		RenderGeometryInstance *base_instance = (*p_render_data->instances)[instance_index];
		CustomGeometryInstance *instance = static_cast<CustomGeometryInstance *>(base_instance);
		if (!instance || !instance->data) {
			continue;
		}

		const RSE::InstanceType base_type = instance->data->base_type;
		const bool editor_overlay =
				(Engine::get_singleton()->is_editor_hint() ||
						force_editor_overlay_test) &&
				(instance->layer_mask & EDITOR_OVERLAY_LAYER_MASK) != 0;
		if (base_type != RSE::INSTANCE_MESH &&
				(base_type != RSE::INSTANCE_MULTIMESH || !editor_overlay)) {
			continue;
		}

		const RID multimesh =
				base_type == RSE::INSTANCE_MULTIMESH ? instance->data->base : RID();
		const RID mesh = multimesh.is_valid()
				? mesh_storage->multimesh_get_mesh(multimesh)
				: instance->data->base;
		if (mesh.is_null()) {
			continue;
		}
		const uint32_t instance_count = multimesh.is_valid()
				? mesh_storage->multimesh_get_instances_to_draw(multimesh)
				: 1;
		if (instance_count == 0) {
			continue;
		}

		uint32_t surface_count = 0;
		const RID *mesh_materials =
				mesh_storage->mesh_get_surface_count_and_materials(
						mesh, surface_count);
		const uint64_t mesh_structure_revision =
				mesh_storage->mesh_get_structure_revision(mesh);
		const bool skinned =
				base_type == RSE::INSTANCE_MESH &&
				instance->mesh_instance.is_valid();
		const bool blend_shape =
				base_type == RSE::INSTANCE_MESH &&
				mesh_storage->mesh_get_blend_shape_count(mesh) > 0;
		const uint32_t object_id = resources._get_object_id(instance);
		const uint64_t object_identity = uint64_t(reinterpret_cast<uintptr_t>(instance));
		const float instance_depth = (instance->transform.origin - camera_origin).dot(camera_forward);

		bool conversion_pending = false;
		bool scene_registerable = resources.scene_gpu_active &&
				base_type == RSE::INSTANCE_MESH && !skinned && !blend_shape &&
				!editor_overlay && !multimesh.is_valid();
		const CustomGeometryInstance::SceneRegistration *scene_registration = nullptr;
		if (scene_registerable) {
			if (resources._validate_scene_registration(instance, mesh_structure_revision,
					mesh_materials, surface_count)) {
				const CustomGeometryInstance::SceneRegistration &registration =
						instance->get_scene_registration();
				GPUScene::VisibleInstance entry;
				entry.first_record = registration.first_record;
				entry.record_count = registration.record_count;
				resources.scene_store->registrations.scene_entries.push_back(entry);
				bool all_covered = uint32_t(registration.surface_covered.size()) == surface_count;
				for (uint32_t surface = 0; all_covered && surface < surface_count; surface++) {
					all_covered = registration.surface_covered[surface] != 0;
				}
				if (all_covered) {
					continue;
				}
				// Partly registered: the covered surfaces are drawn by the GPU
				// path and the rest is collected below.
				scene_registration = &registration;
				scene_registerable = false;
			} else {
				resources._release_scene_registration(instance);
			}
			pending_scene_records.clear();
			pending_scene_keys.clear();
			pending_scene_material_records.clear();
			scene_covered_item_indices.clear();
		}
		for (uint32_t surface_index = 0; surface_index < surface_count; surface_index++) {
			if (scene_registration &&
					scene_registration->surface_covered[surface_index]) {
				continue;
			}
			void *surface = mesh_storage->mesh_get_surface(mesh, surface_index);
			if (!surface) {
				continue;
			}

			RID material = instance->data->material_override;
			if (material.is_null() && surface_index < instance->data->surface_materials.size()) {
				material = instance->data->surface_materials[surface_index];
			}
			if (material.is_null() && mesh_materials) {
				material = mesh_materials[surface_index];
			}

			const RSE::PrimitiveType primitive =
					mesh_storage->mesh_surface_get_primitive(surface);
			const uint64_t source_format =
					mesh_storage->mesh_surface_get_format(surface);
			if (editor_overlay) {
				uint32_t instance_flags = instance->base_flags;
				if (instance->non_uniform_scale) {
					instance_flags |=
							SceneShaderForwardClustered::
									INSTANCE_DATA_FLAG_NON_UNIFORM_SCALE;
				}
				float fade_alpha = 1.0f;
				if (instance->fade_near || instance->fade_far) {
					const float fade_distance =
							instance->transformed_aabb.get_center().distance_to(
									camera_origin);
					if (instance->fade_far &&
							fade_distance > instance->fade_far_begin) {
						fade_alpha = Math::smoothstep(
								0.0f,
								1.0f,
								1.0f -
										(fade_distance -
												instance->fade_far_begin) /
												(instance->fade_far_end -
														instance->fade_far_begin));
					} else if (instance->fade_near &&
							fade_distance < instance->fade_near_end) {
						fade_alpha = Math::smoothstep(
								0.0f,
								1.0f,
								(fade_distance - instance->fade_near_begin) /
										(instance->fade_near_end -
												instance->fade_near_begin));
					}
				}
				fade_alpha *= instance->force_alpha * instance->parent_fade_alpha;
				constexpr uint32_t fade_shift =
						ForwardSceneMaterialPass::INSTANCE_DATA_FLAGS_FADE_SHIFT;
				constexpr uint32_t fade_mask =
						ForwardSceneMaterialPass::INSTANCE_DATA_FLAGS_FADE_MASK;
				instance_flags =
						(instance_flags & ~fade_mask) |
						(uint32_t(CLAMP(fade_alpha, 0.0f, 1.0f) * 255.0f)
								<< fade_shift);

				ForwardSceneMaterialPass::DrawItem item;
				item.mesh = mesh;
				item.multimesh = multimesh;
				item.surface_index = surface_index;
				item.instance_count = instance_count;
				item.material = material;
				item.mesh_instance = instance->mesh_instance;
				item.skeleton = instance->data->skeleton;
				item.transform = instance->transform;
				item.layer_mask = instance->layer_mask;
				item.instance_flags = instance_flags;
				item.shader_uniforms_offset =
						instance->shader_uniforms_offset;
				item.mirror = instance->mirror;
				item.non_uniform_scale = instance->non_uniform_scale;
				item.depth = instance_depth;
				item.render_priority =
						RendererRD::MaterialStorage::get_singleton()
								->material_get_render_priority(material);
				resources.forward_material_items.push_back(item);
				(void)primitive;
				(void)source_format;
				continue;
			}
			const bool source_has_normal =
					(source_format & RSE::ARRAY_FORMAT_NORMAL) != 0;
			const bool source_has_tangent =
					(source_format & RSE::ARRAY_FORMAT_TANGENT) != 0;
			const MaterialResolution &material_resolution =
					resources._resolve_material(material);
			const bool transparent = material_resolution.transparent;
			const uint64_t input_mask = scene_input_mask;
			const bool point_size_emulated = false;
			if (!transparent && !material_resolution.standard_shader_compatible) {
				deferred_custom_shader_fallbacks++;
			} else if (!transparent &&
					!material_resolution.deferred_parameter_compatible) {
				deferred_parameter_fallbacks++;
			}

			RID vertex_array;
			RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
			RendererRD::MeshStorage::MeshInstanceSurfaceVersionInfo
					version_info;
			RID index_array;
			uint32_t draw_vertex_count = 0;
			bool pooled_geometry = false;
			uint32_t geometry_page = UINT32_MAX;
			GPUBatching::GeometryRange geometry_range;
			const bool cacheable_surface = !skinned && !blend_shape;
			const uint64_t surface_cache_key =
					object_identity ^
					(uint64_t(surface_index + 1) *
							0x9E3779B97F4A7C15ULL);
			// The cache belongs to the geometry pool: what it holds is a pool
			// allocation, so the two are released together.
			BatchingGeometryPool::SurfaceInputs *cached_surface =
					cacheable_surface
					? resources.geometry_pool->find_surface(surface_cache_key)
					: nullptr;
			bool surface_cache_hit = cacheable_surface &&
					cached_surface != nullptr &&
					cached_surface->mesh == mesh &&
					cached_surface->material == material &&
					cached_surface->structure_revision ==
							mesh_structure_revision &&
					cached_surface->surface_generation ==
							mesh_storage->mesh_surface_get_generation(
									surface);
			if (surface_cache_hit) {
				BatchingGeometryPool::SurfaceInputs &cached = *cached_surface;
				cached.last_used_frame = resources.material_resolution_frame;
				vertex_array = cached.vertex_array;
				vertex_format = cached.vertex_format;
				index_array = cached.index_array;
				draw_vertex_count = cached.vertex_count;
				pooled_geometry = cached.pooled_geometry;
				geometry_page = cached.geometry_page;
				geometry_range = cached.geometry_range;
				if (pooled_geometry) {
					pooled_surface_count++;
				} else {
					geometry_direct_fallback_count++;
				}
			} else {
				if (!skinned && !blend_shape) {
					BatchingGeometryPool::Allocation allocation;
					String reason;
					if (resources.geometry_pool->ensure_surface(mesh, surface_index, allocation, reason)) {
						vertex_array = resources.geometry_pool->get_page_vertex_array(allocation.page);
						vertex_format = RD::VertexFormatID(resources.geometry_pool->get_canonical_vertex_format());
						index_array = allocation.index_array;
						draw_vertex_count = allocation.range.vertex_count;
						pooled_geometry = true;
						geometry_page = allocation.page;
						geometry_range = allocation.range;
						pooled_surface_count++;
					} else {
						conversion_pending |= reason == "geometry_pending";
						unsupported_layout_count += reason == "unsupported_geometry_layout" ? 1 : 0;
					}
				} else {
					skinned_surface_count += skinned ? 1 : 0;
					blend_shape_surface_count += blend_shape ? 1 : 0;
				}

				if (!pooled_geometry) {
					draw_vertex_count = mesh_storage->mesh_surface_get_vertex_count(surface);
					if (skinned) {
						mesh_storage->mesh_instance_surface_get_vertex_arrays_and_format(
								instance->mesh_instance,
								surface_index,
								input_mask,
								false,
								point_size_emulated,
								vertex_array,
								vertex_format,
								&version_info);
					} else {
						mesh_storage->mesh_surface_get_vertex_arrays_and_format(
								surface, input_mask, false, point_size_emulated, vertex_array, vertex_format);
					}
					index_array = mesh_storage->mesh_surface_get_index_array(surface, 0);
					geometry_range.first_index = 0;
					geometry_range.index_count =
							mesh_storage->mesh_surface_get_index_count(surface);
					geometry_direct_fallback_count++;
				}
				if (cacheable_surface && pooled_geometry &&
						!vertex_array.is_null() &&
						vertex_format != RD::INVALID_FORMAT_ID) {
					BatchingGeometryPool::SurfaceInputs cached;
					cached.mesh = mesh;
					cached.material = material;
					cached.vertex_array = vertex_array;
					cached.index_array = index_array;
					cached.vertex_format = vertex_format;
					cached.geometry_range = geometry_range;
					cached.structure_revision =
							mesh_structure_revision;
					cached.surface_generation =
							mesh_storage->mesh_surface_get_generation(
									surface);
					cached.vertex_count = draw_vertex_count;
					cached.geometry_page = geometry_page;
					cached.last_used_frame = resources.material_resolution_frame;
					cached.pooled_geometry = pooled_geometry;
					resources.geometry_pool->store_surface(surface_cache_key, cached);
				}
			}
			if (vertex_array.is_null() || vertex_format == RD::INVALID_FORMAT_ID) {
				continue;
			}
			if (dynamic_input_diagnostics &&
					(skinned || blend_shape)) {
				const uint64_t diagnostic_key =
						uint64_t(object_id) << 32 ^
						uint64_t(surface_index) << 16 ^
						uint64_t(instance->mesh_instance.get_id());
				if (!resources.dynamic_input_diagnostic_keys.has(diagnostic_key)) {
					resources.dynamic_input_diagnostic_keys.insert(diagnostic_key);
					print_line(vformat(
							"[CustomRendererDynamicInput] surface=%d skinned=%d "
							"blend_shape=%d source_format=0x%016x "
							"active_mask=0x%016x active_format=%d "
							"buffer=%d previous_buffer=%d revision=%s "
							"frame=%s source_normal=%d source_tangent=%d",
							int(surface_index),
							skinned ? 1 : 0,
							blend_shape ? 1 : 0,
							source_format,
							version_info.input_mask,
							int(version_info.vertex_format),
							version_info.current_buffer,
							version_info.previous_buffer,
							itos(version_info.deformation_revision),
							itos(version_info.last_change),
							source_has_normal ? 1 : 0,
							source_has_tangent ? 1 : 0));
				}
			}
			const bool active_dynamic_version_valid =
					(!skinned && !blend_shape) ||
					(version_info.deformation_revision > 0 &&
							version_info.input_mask == input_mask &&
							version_info.vertex_format == vertex_format);
			const bool dynamic_material_basis_valid =
					(!skinned && !blend_shape) ||
					(source_has_normal &&
							(source_has_tangent ||
									!material_resolution.normal_texture.is_valid()));
			bool shadow_revision_matches = true;
			CustomGeometryInstance::DeformationSnapshot *shadow_snapshot =
					instance->shadow_deformation_snapshots.getptr(surface_index);
			if (skinned || blend_shape) {
				if (shadow_snapshot != nullptr &&
						shadow_snapshot->frame == version_info.last_change) {
					shadow_revision_matches =
							shadow_snapshot->revision ==
									version_info.deformation_revision &&
							shadow_snapshot->buffer ==
									version_info.current_buffer;
				}
				if (!shadow_revision_matches) {
					const uint64_t fallback_key =
							uint64_t(object_id) << 32 ^
							uint64_t(surface_index) << 16 ^
							0x53484457U;
					if (!resources.dynamic_fallback_diagnostic_keys.has(fallback_key)) {
						resources.dynamic_fallback_diagnostic_keys.insert(fallback_key);
						WARN_PRINT(vformat(
								"[CustomRendererDynamicFallback] surface=%d "
								"reason=shadow_revision_mismatch visible=%s "
								"shadow=%s",
								int(surface_index),
								itos(version_info.deformation_revision),
								itos(shadow_snapshot
												? shadow_snapshot->revision
												: 0)));
					}
				}
			}

			const float alpha = material_resolution.albedo.a * instance->force_alpha;
			const bool page_rendering =
					material_resolution.page_rendering &&
					active_dynamic_version_valid &&
					dynamic_material_basis_valid &&
					shadow_revision_matches;

			BatchingGPUStorage::MaterialKey material_key;
			material_key.material = material;
			memcpy(&material_key.alpha_bits, &alpha, sizeof(float));
			uint32_t material_index =
					resources.gpu_storage->get_frame_material_index(material_key);
			if (material_index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
				const GPUBatching::MaterialRecord material_record =
						resources._build_material_record(material_resolution, alpha);
				material_index =
						resources.gpu_storage->write_material(material_key, material_record);
			}

			uint32_t instance_record_index =
					BatchingGPUStorage::INVALID_RECORD_INDEX;
			bool storage_records_valid = true;
			{
				GPUBatching::InstanceRecord instance_record;
				store_affine_transform(
						instance->transform, instance_record.transform);
				instance_record.material_index = material_index;
				instance_record.object_id = object_id;
				instance_record.flags = transparent
						? 0
						: GPUBatching::INSTANCE_FLAG_OPAQUE;
				instance_record.padding = 0;

				BatchingGPUStorage::InstanceKey instance_key;
				instance_key.object_identity = object_identity;
				instance_key.surface_index = surface_index;
				instance_record_index =
						material_index ==
								BatchingGPUStorage::INVALID_RECORD_INDEX
						? BatchingGPUStorage::INVALID_RECORD_INDEX
						: resources.gpu_storage->write_instance(
								  instance_key, instance_record);
				storage_records_valid = resources.gpu_storage->validate_indices(
						instance_record_index, material_index);
				if (!storage_records_valid) {
					resources.gpu_storage->record_invalid_indices(
							instance_record_index, material_index);
				}
			}

			RID uniform_set;
			if (!page_rendering || !storage_records_valid) {
				uniform_set = resources._get_texture_uniform_set(
						material_resolution.texture,
						frame_slot);
				if (uniform_set.is_null()) {
					continue;
				}
			}

			DrawItem item;
			item.pipeline_key.vertex_format = vertex_format;
			item.pipeline_key.primitive = point_size_emulated
					? RSE::PRIMITIVE_TRIANGLES
					: primitive;
			item.pipeline_key.transparent = transparent;
			item.pipeline_key.cull_mode = material_resolution.cull_mode;
			item.pipeline_key.blend_mode = material_resolution.blend_mode;
			item.pipeline_key.depth_test = material_resolution.depth_test;
			item.pipeline_key.depth_write = material_resolution.depth_write;
			item.pipeline_key.overlay_flags = 0;
			item.vertex_array = vertex_array;
			item.texture = material_resolution.texture;
			item.vertex_count = draw_vertex_count;
			item.input_mask = input_mask;
			item.active_vertex_format = vertex_format;
			item.sampler_class = material_resolution.sampler_class;
			item.material_flags = material_resolution.material_flags;
			item.overlay_flags = material_resolution.overlay_flags;
			item.blend_mode = material_resolution.blend_mode;
			item.point_size = material_resolution.point_size;
			item.alpha_scissor_threshold =
					material_resolution.alpha_scissor_threshold;
			item.uv1_scale = material_resolution.uv1_scale;
			item.uv1_offset = material_resolution.uv1_offset;
			item.transparent = transparent;
			item.point_size_emulated = point_size_emulated;
			item.index_array = index_array;
			item.object_id = object_id;
			item.pooled_geometry = pooled_geometry;
			item.geometry_page = geometry_page;
			item.geometry_range = geometry_range;
			item.material_uniform_set = uniform_set;
			item.transform = instance->transform;
			item.albedo = material_resolution.albedo;
			item.albedo.a = alpha;
			item.deformation_revision = version_info.deformation_revision;
			item.deformation_frame = version_info.last_change;
			item.deformation_buffer = version_info.current_buffer;
			item.pass_index = transparent
					? (resources.force_order_split ? 2 : 0)
					: resources.get_surface_pass_index(p_render_data, instance, surface_index);
			item.order_priority = transparent
					? 0
					: resources.get_surface_order_priority(p_render_data, instance, surface_index);
			item.transparent = transparent;
			item.instance_index = instance_record_index;
			item.material_index = material_index;
			item.object_id = object_id;
			item.material_id = material_resolution.material_id;
			item.page_rendering = page_rendering;
			const bool tangent_space_compatible =
					source_has_normal &&
					(source_has_tangent ||
							!material_resolution.normal_texture.is_valid());
			item.deferred_eligible = resources.deferred_active && pooled_geometry &&
					storage_records_valid && !transparent &&
					material_resolution.deferred_textures_paged &&
					material_resolution.deferred_compatible &&
					tangent_space_compatible;
			item.packed_vertex = skinned || blend_shape;
			item.forward_pbr_eligible =
					storage_records_valid && page_rendering &&
					material_resolution.deferred_compatible &&
					active_dynamic_version_valid &&
					shadow_revision_matches &&
					source_has_normal &&
					(source_has_tangent ||
							!material_resolution.normal_texture.is_valid()) &&
					index_array.is_valid() &&
					(transparent || skinned || blend_shape);
			if ((skinned || blend_shape) && !item.forward_pbr_eligible) {
				String fallback_reason;
				if (!active_dynamic_version_valid) {
					fallback_reason = "active_version_mismatch";
				} else if (!source_has_normal) {
					fallback_reason = "missing_source_normal";
				} else if (material_resolution.normal_texture.is_valid() &&
						!source_has_tangent) {
					fallback_reason = "missing_source_tangent";
				} else if (!material_resolution.deferred_compatible) {
					fallback_reason = "unsupported_material";
				} else if (!index_array.is_valid()) {
					fallback_reason = "missing_index_array";
				} else {
					fallback_reason = "forward_pbr_unavailable";
				}
				const uint64_t fallback_key =
						uint64_t(object_id) << 32 ^
						uint64_t(surface_index) << 16 ^
						uint64_t(fallback_reason.hash());
				if (!resources.dynamic_fallback_diagnostic_keys.has(fallback_key)) {
					resources.dynamic_fallback_diagnostic_keys.insert(fallback_key);
					WARN_PRINT(vformat(
							"[CustomRendererDynamicFallback] surface=%d reason=%s "
							"revision=%s buffer=%d active_mask=0x%016x",
							int(surface_index),
							fallback_reason,
							itos(version_info.deformation_revision),
							version_info.current_buffer,
							version_info.input_mask));
				}
			}
			const bool batch_eligible = storage_records_valid &&
					batching_active && page_rendering &&
					pooled_geometry && !transparent;
			item.pipeline_key.shader_mode = batch_eligible
					? ClusteredSurfaceResources::SHADER_MODE_BATCHED
					: page_rendering && storage_records_valid ? ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE
															  : ClusteredSurfaceResources::SHADER_MODE_FALLBACK;
			item.shader = batch_eligible
					? resources.batch_shader
					: page_rendering && storage_records_valid ? resources.page_shader
															  : resources.shader;
			item.shader_semantic_hash = batch_eligible
					? resources.batch_shader_semantic_hash
					: page_rendering && storage_records_valid ? resources.page_shader_semantic_hash
															  : resources.shader_semantic_hash;
			skinned_count += skinned ? 1 : 0;

			item.depth = instance_depth;
			transparent_count += transparent ? 1 : 0;
			resources.draw_items.push_back(item);

			if (scene_registerable && item.deferred_eligible && item.pooled_geometry) {
				GPUScene::SceneRecord record;
				memset(&record, 0, sizeof(record));
				store_affine_transform(instance->transform, record.transform_0);
				record.first_index = item.geometry_range.first_index;
				record.index_count = item.geometry_range.index_count;
				record.vertex_offset = item.geometry_range.vertex_offset;
				record.vertex_count = item.geometry_range.vertex_count;
				record.geometry_page = item.geometry_page;
				record.cull_class = resources._scene_cull_class(item.pipeline_key.cull_mode);
				pending_scene_records.push_back(record);
				pending_scene_keys.push_back(material_key);
				pending_scene_material_records.push_back(
						resources._build_material_record(material_resolution, alpha));
				scene_covered_item_indices.push_back(resources.draw_items.size() - 1);
				scene_covered_surfaces.push_back(surface_index);
			}
		}

		// Partial registrations are persistent. Keep drawing this instance on
		// the CPU until its outstanding conversions have settled, or the timing
		// of worker completion permanently determines its covered surfaces.
		if (scene_registerable && !conversion_pending && !pending_scene_records.is_empty()) {
			Vector<uint8_t> surface_covered;
			surface_covered.resize(surface_count);
			surface_covered.fill(0);
			for (const uint32_t surface : scene_covered_surfaces) {
				surface_covered.write[surface] = 1;
			}
			uint32_t first_record = GPUSceneStore::INVALID_RECORD_INDEX;
			if (resources._register_scene_instance(instance, mesh_structure_revision,
						surface_covered, pending_scene_records, pending_scene_keys,
						pending_scene_material_records, first_record)) {
				GPUScene::VisibleInstance entry;
				entry.first_record = first_record;
				entry.record_count = pending_scene_records.size();
				resources.scene_store->registrations.scene_entries.push_back(entry);
				// Drop only the items whose surface the GPU path now draws.
				for (int position = scene_covered_item_indices.size() - 1;
						position >= 0; position--) {
					resources.draw_items.remove_at(scene_covered_item_indices[position]);
				}
			}
		}
		pending_scene_records.clear();
		pending_scene_keys.clear();
		pending_scene_material_records.clear();
		scene_covered_item_indices.clear();
		scene_covered_surfaces.clear();
	}

	// The material set is refreshed after the collect stage, and the record
	// upload happens after it because a refresh can rewrite a record.
	if (resources.scene_gpu_active) {
		CUSTOM_RENDERER_PROFILE_STAGE("Collect: Material Refresh");
		resources._refresh_scene_materials();
		CUSTOM_RENDERER_PROFILE_STAGE("Collect: Scene Commit");
		if (!resources.scene_store->frame_end()) {
			resources.scene_gpu_active = false;
		}
	}

	// Geometry pages can be created during the scan, so the group storage is
	// resized with the page count of this frame before the table is built.
	if (resources.scene_gpu_active &&
			!resources.scene_culling->set_page_count(MAX(1u, resources.geometry_pool->get_page_count()))) {
		resources.scene_gpu_active = false;
	}
	if (resources.scene_gpu_active && !resources.scene_culling->build_group_table()) {
		resources.scene_gpu_active = false;
		if (!resources.scene_gate_diagnostic_printed) {
			resources.scene_gate_diagnostic_printed = true;
			WARN_PRINT("[CustomRendererGPU Scene] the group table could not be built; using the CPU path");
		}
	}
	if (!resources.scene_gpu_active) {
		resources.scene_cpu_frames++;
	}
	RendererStatistics::get_singleton().set_scene_snapshot(
			resources.scene_store->registrations.scene_live_instances,
			resources.scene_culling->get_registered_records(),
			resources.scene_drawn_records,
			resources.scene_culling->get_group_count(),
			resources.scene_store->registrations.scene_registered_instances,
			resources.scene_store->registrations.scene_overflow_count,
			resources.scene_cpu_frames,
			resources.scene_gate_reason_code);
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_GPU_SCENE_DIAGNOSTICS") == "1") {
		const uint32_t active_records = resources.scene_gpu_active
				? resources.scene_store->get_snapshot().active_records
				: 0;
		const uint32_t group_sum = resources.scene_gpu_active
				? resources.scene_culling->get_group_count_sum()
				: 0;
		print_line(vformat(
				"[CustomRendererGPU Scene] active=%d entries=%d registrations=%d "
				"records=%d active_records=%d group_sum=%d dropped=%d underflow=%d "
				"overflow=%d groups=%d releases=%d materials=%d draw_items=%d "
				"gate=%s working_set=%d drawn=%d",
				int(resources.scene_gpu_active),
				int(resources.scene_store->registrations.scene_entries.size()),
				int(resources.scene_store->registrations.scene_registered_instances),
				int(resources.scene_store->registrations.scene_registered_records),
				int(active_records),
				int(group_sum),
				int(resources.scene_culling->get_dropped_group_counts()),
				int(resources.scene_culling->get_group_underflow_count()),
				int(resources.scene_store->registrations.scene_overflow_count),
				int(resources.scene_culling->get_group_count()),
				int(resources.scene_store->registrations.scene_released_range_count),
				int(resources.scene_store->registrations.scene_materials.size()),
				int(resources.draw_items.size()),
				resources.scene_gate_reason,
				int(resources.scene_store->registrations.scene_working_set_bytes),
				int(resources.scene_drawn_records)));
		if (resources.scene_gpu_active && active_records != group_sum) {
			WARN_PRINT(vformat(
					"[CustomRendererGPU Scene] group counts do not match the registered records: %d != %d",
					int(group_sum),
					int(active_records)));
		}
	}

	if (resources.material_resolution_frame % 120 == 0) {
		resources.geometry_pool->prune_surfaces(resources.material_resolution_frame, 120);
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Collect: Geometry Pool End");
	resources.geometry_pool->frame_end();
	resources.material_page_pool->frame_end();
	resources._publish_geometry_statistics();
	const BatchingGeometryPool::Stats geometry_stats = resources.geometry_pool->get_stats();
	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_GEOMETRY_DIAGNOSTICS_CONTINUOUS") == "1") {
		print_line(vformat(
				"[CustomGeometry] pending=%d completed=%d failed=%d active=%d fallbacks=%d",
				int(geometry_stats.pending_conversions),
				int(geometry_stats.completed_conversions),
				int(geometry_stats.failed_conversions),
				int(geometry_stats.active_ranges),
				int(geometry_stats.conversion_fallbacks)));
	}
	if (!resources.geometry_fallback_diagnostic_printed && geometry_stats.conversion_fallbacks > 0) {
		resources.geometry_fallback_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] geometry-pool fallbacks=%d reasons=%s",
				int(geometry_stats.conversion_fallbacks),
				resources.geometry_pool->get_fallback_summary()));
	}
	RendererStatistics::get_singleton().set_geometry_surface_counts(
			pooled_surface_count,
			geometry_direct_fallback_count,
			skinned_surface_count,
			blend_shape_surface_count,
			unsupported_layout_count);
	if (!resources.deferred_material_fallback_diagnostic_printed &&
			(deferred_custom_shader_fallbacks > 0 ||
					deferred_parameter_fallbacks > 0)) {
		resources.deferred_material_fallback_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] deferred material fallbacks custom_shader=%d unsupported_parameters=%d",
				int(deferred_custom_shader_fallbacks),
				int(deferred_parameter_fallbacks)));
	}
	resources._publish_material_page_statistics();
	const BatchingMaterialPagePool::Stats material_page_stats = resources.material_page_pool->get_stats();
	if (!resources.material_page_failure_diagnostic_printed && material_page_stats.rejected_textures > 0) {
		resources.material_page_failure_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] material-page fallbacks=%d reasons=%s "
				"source_bytes=%d page_bytes=%d albedo_bytes=%d normal_bytes=%d "
				"pbr_bytes=%d emission_bytes=%d",
				int(material_page_stats.rejected_textures),
				resources.material_page_pool->get_rejection_summary(),
				int64_t(material_page_stats.source_bytes),
				int64_t(material_page_stats.page_bytes),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_ALBEDO] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_ALBEDO]),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_NORMAL] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_NORMAL]),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_PBR] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_PBR]),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_EMISSION] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_EMISSION])));
	}
	if (!resources.material_page_diagnostics_printed &&
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_MATERIAL_PAGE_DIAGNOSTICS") == "1") {
		resources.material_page_diagnostics_printed = true;
		print_line(vformat(
				"[CustomRenderer] material-page memory aggregate=%d/%d source=%d page=%d "
				"albedo=%d/%d normal=%d/%d pbr=%d/%d emission=%d/%d",
				int64_t(material_page_stats.source_bytes + material_page_stats.page_bytes),
				int64_t(GPUBatching::Budgets::MATERIAL_AGGREGATE_BYTE_BUDGET),
				int64_t(material_page_stats.source_bytes),
				int64_t(material_page_stats.page_bytes),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_ALBEDO] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_ALBEDO]),
				int64_t(GPUBatching::Budgets::MATERIAL_ALBEDO_BYTE_BUDGET),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_NORMAL] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_NORMAL]),
				int64_t(GPUBatching::Budgets::MATERIAL_NORMAL_BYTE_BUDGET),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_PBR] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_PBR]),
				int64_t(GPUBatching::Budgets::MATERIAL_PBR_BYTE_BUDGET),
				int64_t(material_page_stats.class_source_bytes[BatchingMaterialPagePool::BUDGET_CLASS_EMISSION] +
						material_page_stats.class_page_bytes[BatchingMaterialPagePool::BUDGET_CLASS_EMISSION]),
				int64_t(GPUBatching::Budgets::MATERIAL_EMISSION_BYTE_BUDGET)));
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Prepare Surface Inputs");
	const RID page_uniform_set = resources._get_page_uniform_set(frame_slot);
	for (DrawItem &item : resources.draw_items) {
		if (item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE) {
			continue;
		}
		if (page_uniform_set.is_valid()) {
			item.material_uniform_set = page_uniform_set;
			continue;
		}
		item.material_uniform_set = resources._get_texture_uniform_set(item.texture, frame_slot);
		if (item.material_uniform_set.is_null()) {
			continue;
		}
		item.page_rendering = false;
		item.pipeline_key.shader_mode = ClusteredSurfaceResources::SHADER_MODE_FALLBACK;
		item.shader = resources.shader;
		item.shader_semantic_hash = resources.shader_semantic_hash;
	}
	if (resources.deferred_active) {
		const RID deferred_page_uniform_set = resources._get_deferred_page_uniform_set(frame_slot);
		for (DrawItem &item : resources.draw_items) {
			if (!item.deferred_eligible) {
				continue;
			}
			item.deferred_uniform_set = deferred_page_uniform_set;
			item.deferred_eligible = deferred_page_uniform_set.is_valid();
		}
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Upload Light Records");
	if (resources.deferred_active) {
		resources._collect_deferred_lights(p_render_data);
		if (resources.deferred_unsupported_light_count > 0 &&
				!resources.deferred_unsupported_light_diagnostic_printed) {
			resources.deferred_unsupported_light_diagnostic_printed = true;
			WARN_PRINT(vformat(
					"[CustomRenderer] unsupported deferred lights=%d; area lights are excluded from deferred response",
					int(resources.deferred_unsupported_light_count)));
		}
	}
	const Projection correction = Projection::create_depth_correction(true);
	const Projection view_projection = correction * p_scene.get_view_projection() * Projection(p_scene.get_camera_transform().affine_inverse());
	const Projection view_matrix =
			Projection(p_scene.get_camera_transform().affine_inverse());
	CameraData camera_data;
	store_projection(view_projection, camera_data.view_projection);
	store_projection(view_matrix, camera_data.view_matrix);
	camera_data.camera_position[0] = camera_origin.x;
	camera_data.camera_position[1] = camera_origin.y;
	camera_data.camera_position[2] = camera_origin.z;
	camera_data.camera_position[3] = p_scene.get_exposure_normalization();
	camera_data.light_count = resources.deferred_light_count;
	camera_data.cluster_tile_size = ClusteredDeferred::TILE_SIZE;
	const String deferred_debug = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_DEFERRED_DEBUG");
	camera_data.padding_0 = deferred_debug.is_valid_int()
			? uint32_t(CLAMP(deferred_debug.to_int(), 0, 22))
			: 0;
	const uint32_t tile_count_x = Math::division_round_up(
			uint32_t(resources.deferred_size.x), ClusteredDeferred::TILE_SIZE);
	const uint32_t tile_count_y = Math::division_round_up(
			uint32_t(resources.deferred_size.y), ClusteredDeferred::TILE_SIZE);
	const bool orthogonal =
			p_scene.get_view_projection().is_orthogonal();
	camera_data.cluster_params[0] = tile_count_x;
	camera_data.cluster_params[1] = tile_count_y;
	camera_data.cluster_params[2] = ClusteredDeferred::DEPTH_SLICES;
	camera_data.cluster_params[3] = orthogonal ? 1.0f : 0.0f;
	camera_data.cluster_depth[0] =
			p_scene.get_view_projection().get_z_near();
	camera_data.cluster_depth[1] =
			p_scene.get_view_projection().get_z_far();
	camera_data.cluster_depth[2] = resources.force_unclustered_lighting ? 1.0f : 0.0f;
	camera_data.cluster_depth[3] = resources.pcss_enabled ? 1.0f : 0.0f;
	rd->buffer_update(resources.camera_uniform_buffer, 0, sizeof(CameraData), &camera_data);
	if (resources.deferred_active) {
		CUSTOM_RENDERER_PROFILE_STAGE("Prepare Light Cluster Resources");
		const bool clusters_built =
				resources.clustered_light_builder &&
				resources.clustered_light_builder->prepare(resources.deferred_size, resources.deferred_light_count);
		if (!clusters_built ||
				!resources._create_deferred_lighting_uniform_set(p_render_data)) {
			resources.deferred_active = false;
			if (!resources.deferred_cluster_fallback_diagnostic_printed) {
				resources.deferred_cluster_fallback_diagnostic_printed = true;
				WARN_PRINT(
						"[CustomRenderer] clustered light resources are unavailable; using the unclustered base-color path");
			}
		} else {
			if (resources.material_resolution_frame % 60 == 0) {
				resources.cluster_statistics_read_pending = true;
			}
			if (OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
				print_line(vformat(
						"[ClusteredDeferred] clusters ready cells=%d lights=%d tile_grid=%dx%d "
						"global=%d fallback=%d references=%d max_cell=%d",
						int(resources.clustered_light_builder->get_cell_count()),
						int(resources.deferred_light_count),
						int(resources.clustered_light_builder->get_tile_count_x()),
						int(resources.clustered_light_builder->get_tile_count_y()),
						int(resources.cluster_global_light_count),
						int(resources.cluster_overflow),
						int(resources.cluster_reference_count),
						int(resources.cluster_maximum_cell)));
			}
		}
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Upload Camera Data");
	const RID forward_pbr_uniform_set =
			resources.deferred_active && resources.forward_pbr_enabled
			? resources._get_forward_pbr_uniform_set(frame_slot, false)
			: RID();
	const RID forward_pbr_packed_uniform_set =
			resources.deferred_active && resources.forward_pbr_enabled
			? resources._get_forward_pbr_uniform_set(frame_slot, true)
			: RID();
	if (forward_pbr_uniform_set.is_valid()) {
		for (DrawItem &item : resources.draw_items) {
			if (!item.forward_pbr_eligible) {
				continue;
			}
			item.pipeline_key.shader_mode = ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT;
			const bool packed_forward = item.packed_vertex;
			item.shader = packed_forward ? resources.forward_pbr_packed_shader
										 : resources.forward_pbr_shader;
			item.shader_semantic_hash = packed_forward
					? resources.forward_pbr_packed_shader_semantic_hash
					: resources.forward_pbr_shader_semantic_hash;
			item.material_uniform_set = packed_forward
					? forward_pbr_packed_uniform_set
					: forward_pbr_uniform_set;
		}
	}
	if (resources.material_resolution_frame % 120 == 0) {
		resources.material_page_pool->prune_resolutions(resources.material_resolution_frame, 120);
	}
	const RID batch_uniform_set = resources._get_batch_uniform_set(frame_slot);

	CUSTOM_RENDERER_PROFILE_STAGE("Sort Draw Items");
	resources.draw_items.sort_custom<DrawItemComparator>();
	uint32_t scene_entry_records = 0;
	for (const GPUScene::VisibleInstance &entry : resources.scene_store->registrations.scene_entries) {
		scene_entry_records += entry.record_count;
	}
	RendererStatistics::get_singleton().set_visible_surfaces(
			resources.draw_items.size() + scene_entry_records);
	RendererStatistics::get_singleton().set_skinned_draws(
			skinned_count);

	CUSTOM_RENDERER_PROFILE_STAGE("Resolve Pipelines");
	HashMap<PipelineBucketKey, RID, PipelineBucketKey> resolved_pipelines;
	auto resolve_item_pipeline = [&](DrawItem &item) {
		HashMap<PipelineBucketKey, RID, PipelineBucketKey>::Iterator cached = resolved_pipelines.find(item.pipeline_key);
		if (cached != resolved_pipelines.end()) {
			return cached->value;
		}
		if (get_render_primitive(item.pipeline_key.primitive) == RD::RENDER_PRIMITIVE_MAX) {
			resolved_pipelines.insert(item.pipeline_key, RID());
			return RID();
		}
		if (resources.force_batch_pipeline_failure && item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_BATCHED) {
			if (!resources.batch_failure_diagnostic_printed) {
				resources.batch_failure_diagnostic_printed = true;
				print_line("[CustomRenderer] batch pipeline unavailable; using the per-surface fallback path");
			}
			resolved_pipelines.insert(item.pipeline_key, RID());
			return RID();
		}
		const CustomPipelineCache::Identity identity = resources._build_pipeline_identity(
				item.shader,
				item.shader_semantic_hash,
				item.pipeline_key.vertex_format,
				framebuffer_format,
				samples,
				item.pipeline_key.primitive,
				item.pipeline_key.cull_mode,
				item.pipeline_key.transparent,
				view_count,
				uint32_t(item.input_mask),
				color_format,
				depth_format,
				vrs_enabled,
				1,
				item.pipeline_key.blend_mode,
				item.pipeline_key.depth_test,
				item.pipeline_key.depth_write);
		const RID pipeline = resources.pipeline_cache->get_pipeline(identity, RSE::PIPELINE_SOURCE_DRAW);
		resolved_pipelines.insert(item.pipeline_key, pipeline);
		return pipeline;
	};

	auto set_item_mode = [&](DrawItem &item, ShaderMode p_mode) {
		item.pipeline_key.shader_mode = p_mode;
		item.page_rendering = p_mode != ClusteredSurfaceResources::SHADER_MODE_FALLBACK;
		const bool packed_forward =
				p_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT && item.packed_vertex;
		item.shader = p_mode == ClusteredSurfaceResources::SHADER_MODE_BATCHED
				? resources.batch_shader
				: p_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE		? resources.page_shader
				: p_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT
				? (packed_forward ? resources.forward_pbr_packed_shader : resources.forward_pbr_shader)
				: resources.shader;
		item.shader_semantic_hash = p_mode == ClusteredSurfaceResources::SHADER_MODE_BATCHED
				? resources.batch_shader_semantic_hash
				: p_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE ? resources.page_shader_semantic_hash
				: p_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT
				? (packed_forward ? resources.forward_pbr_packed_shader_semantic_hash
								  : resources.forward_pbr_shader_semantic_hash)
				: resources.shader_semantic_hash;
	};

	for (DrawItem &item : resources.draw_items) {
		item.pipeline = resolve_item_pipeline(item);
		if (!item.pipeline.is_valid() &&
				item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
			set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE);
			item.material_uniform_set = page_uniform_set;
			item.pipeline = resolve_item_pipeline(item);
		}
		if (!item.pipeline.is_valid() && item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_BATCHED) {
			set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE);
			item.material_uniform_set = page_uniform_set;
			item.pipeline = resolve_item_pipeline(item);
		}
		if ((!item.pipeline.is_valid() || item.material_uniform_set.is_null()) &&
				item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE) {
			set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_FALLBACK);
			item.material_uniform_set = resources._get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
		}
	}
	uint32_t deferred_pipeline_failures = 0;
	uint32_t deferred_item_count = 0;
	if (resources.deferred_active && resources.deferred_framebuffer.is_valid() &&
			resources.deferred_lighting_uniform_set.is_valid()) {
		const RD::FramebufferFormatID deferred_framebuffer_format =
				rd->framebuffer_get_format(resources.deferred_framebuffer);
		const uint64_t deferred_input_mask =
				(1ULL << RSE::ARRAY_VERTEX) |
				(1ULL << RSE::ARRAY_NORMAL) |
				(1ULL << RSE::ARRAY_TANGENT) |
				(1ULL << RSE::ARRAY_TEX_UV);
		HashMap<PipelineBucketKey, RID, PipelineBucketKey> deferred_pipelines;
		for (DrawItem &item : resources.draw_items) {
			if (!item.deferred_eligible || item.deferred_uniform_set.is_null()) {
				continue;
			}
			PipelineBucketKey key = item.pipeline_key;
			key.transparent = false;
			key.shader_mode = ClusteredSurfaceResources::SHADER_MODE_FALLBACK;
			HashMap<PipelineBucketKey, RID, PipelineBucketKey>::Iterator cached =
					deferred_pipelines.find(key);
			if (cached != deferred_pipelines.end()) {
				item.deferred_pipeline = cached->value;
			} else {
				const CustomPipelineCache::Identity identity = resources._build_pipeline_identity(
						resources.deferred_surface_shader,
						resources.deferred_surface_shader_semantic_hash,
						item.pipeline_key.vertex_format,
						deferred_framebuffer_format,
						RD::TEXTURE_SAMPLES_1,
						item.pipeline_key.primitive,
						item.pipeline_key.cull_mode,
						false,
						1,
						uint32_t(deferred_input_mask),
						RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
						RenderSceneBuffersRD::get_depth_format(false, false, false),
						false,
						resources.color_count());
				String variant_error;
				item.deferred_pipeline = resources.surface_variants.get_pipeline(
						resources.surface_variant, identity, RSE::PIPELINE_SOURCE_DRAW, variant_error).pipeline;
				if (!variant_error.is_empty()) {
					ERR_PRINT(variant_error);
				}
				deferred_pipelines.insert(key, item.deferred_pipeline);
			}
			if (item.deferred_pipeline.is_valid()) {
				deferred_item_count++;
			} else {
				item.deferred_eligible = false;
				deferred_pipeline_failures++;
			}
		}
	}
	// Surfaces that moved into the GPU scene table leave the draw item list, so
	// "no deferred draw items" no longer means "nobody renders through the
	// deferred targets": the scene records are drawn and composited inside the
	// same branch. Turning it off here emptied every frame whose opaque geometry
	// was all registered with the scene.
	passes.deferred_draws = deferred_item_count;
	if (!OpaqueGBufferFeature::has_work(deferred_item_count, !resources.scene_store->registrations.scene_entries.is_empty())) {
		resources.deferred_active = false;
	}
	if (deferred_pipeline_failures > 0 && !resources.deferred_fallback_diagnostic_printed) {
		resources.deferred_fallback_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] deferred pipeline fallback surfaces=%d",
				int(deferred_pipeline_failures)));
	}
	if (batch_uniform_set.is_null()) {
		for (DrawItem &item : resources.draw_items) {
			if (item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_BATCHED) {
				continue;
			}
			set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE);
			item.pipeline = resolve_item_pipeline(item);
			item.material_uniform_set = page_uniform_set;
			if (!item.pipeline.is_valid() || item.material_uniform_set.is_null()) {
				set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_FALLBACK);
				item.material_uniform_set = resources._get_texture_uniform_set(item.texture, frame_slot);
				item.pipeline = resolve_item_pipeline(item);
			}
		}
	}

	Vector<DrawItem> resolved_draw_items;
	resolved_draw_items.reserve(resources.draw_items.size());
	for (DrawItem &item : resources.draw_items) {
		if (!item.pipeline.is_valid()) {
			continue;
		}
		if (item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_FALLBACK &&
				item.material_uniform_set.is_null()) {
			continue;
		}
		resolved_draw_items.push_back(item);
	}
	resources.draw_items = resolved_draw_items;
	RendererStatistics::get_singleton().set_active_pipeline_cache_size(resources.pipeline_cache->get_size());

	auto fallback_item_to_surface = [&](uint32_t p_item_index) {
		DrawItem &item = resources.draw_items.write[p_item_index];
		if (item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE) {
			set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_FALLBACK);
			item.material_uniform_set =
					resources._get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
			return;
		}
		if (item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_BATCHED &&
				item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
			return;
		}
		set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE);
		item.material_uniform_set = page_uniform_set;
		item.pipeline = resolve_item_pipeline(item);
		if (!item.pipeline.is_valid() || item.material_uniform_set.is_null()) {
			set_item_mode(item, ClusteredSurfaceResources::SHADER_MODE_FALLBACK);
			item.material_uniform_set = resources._get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
		}
	};

	uint32_t remaining_indirect_commands = resources.gpu_storage->get_command_capacity();
	uint32_t capacity_fallbacks = 0;
	for (uint32_t item_index = 0; item_index < uint32_t(resources.draw_items.size()); item_index++) {
		DrawItem &item = resources.draw_items.write[item_index];
		if (item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_BATCHED &&
				item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE &&
				item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
			continue;
		}
		if (remaining_indirect_commands > 0) {
			remaining_indirect_commands--;
			continue;
		}
		fallback_item_to_surface(item_index);
		capacity_fallbacks++;
	}
	if (capacity_fallbacks > 0 && !resources.batch_capacity_diagnostic_printed) {
		resources.batch_capacity_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] indirect command capacity exceeded; using per-surface fallback for %d surfaces",
				int(capacity_fallbacks)));
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Build Indirect Groups");
	uint32_t next_group_index = 0;
	HashMap<BatchGroupKey, uint32_t, BatchGroupKey> batch_group_indices;
	uint32_t batch_eligible_surfaces = 0;
	for (uint32_t item_index = 0; item_index < uint32_t(resources.draw_items.size()); item_index++) {
		const DrawItem &item = resources.draw_items[item_index];
		if (item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_BATCHED &&
				item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE &&
				item.pipeline_key.shader_mode != ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
			continue;
		}
		const bool forward_pbr_group =
				item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT;
		if (!forward_pbr_group) {
			batch_eligible_surfaces++;
		}
		BatchGroupKey key;
		key.pipeline_key = item.pipeline_key;
		// A surface whose conversion is still running has no page range: its
		// geometry is the engine array of that surface alone, so it must not share
		// the arrays of a group with another surface. A key of its own gives it a
		// group that binds its own arrays and keeps the draw path unchanged.
		key.geometry_page = item.pooled_geometry
				? item.geometry_page
				: UINT32_MAX - item_index;
		key.pass_index = item.pass_index;
		key.order_priority = item.order_priority;
		HashMap<BatchGroupKey, uint32_t, BatchGroupKey>::Iterator existing = batch_group_indices.find(key);
		uint32_t group_index = 0;
		bool reuse_group = false;
		if (existing != batch_group_indices.end() && !forward_pbr_group) {
			group_index = existing->value;
			reuse_group = true;
		} else if (!forward_pbr_group &&
				item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE &&
				item.pooled_geometry &&
				next_group_index > 0) {
			const BatchGroup &last_group =
					resources.batch_groups[next_group_index - 1];
			if (last_group.pipeline_key == key.pipeline_key &&
					last_group.geometry_page == key.geometry_page &&
					last_group.pass_index == key.pass_index &&
					last_group.order_priority == key.order_priority &&
					!last_group.item_indices.is_empty() &&
					last_group.item_indices[
							last_group.item_indices.size() - 1] +
									1 ==
							item_index) {
				group_index = next_group_index - 1;
				reuse_group = true;
			}
		}
		if (!reuse_group) {
			group_index = next_group_index;
			if (group_index >= uint32_t(resources.batch_groups.size())) {
				resources.batch_groups.push_back(BatchGroup());
			}
			BatchGroup &group = resources.batch_groups.write[group_index];
			group.item_indices.resize(0);
			group.pipeline_key = item.pipeline_key;
			group.pipeline = item.pipeline;
			group.uniform_set = forward_pbr_group
					? item.material_uniform_set
					: item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE
					? page_uniform_set
					: batch_uniform_set;
			group.vertex_array = item.pooled_geometry
					? resources.geometry_pool->get_page_vertex_array(item.geometry_page)
					: item.vertex_array;
			group.index_array = item.pooled_geometry
					? resources.geometry_pool->get_page_index_array(item.geometry_page)
					: item.index_array;
			group.geometry_page = item.geometry_page;
			group.pass_index = item.pass_index;
			group.order_priority = item.order_priority;
			group.first_item_index = item_index;
			group.command_offset = 0;
			group.command_count = 0;
			next_group_index++;
			if (!forward_pbr_group) {
				batch_group_indices.insert(key, group_index);
			}
		}
		resources.batch_groups.write[group_index].item_indices.push_back(
				item_index);
	}
	resources.batch_groups.resize(next_group_index);

	for (const BatchGroup &group : resources.batch_groups) {
		if (group.item_indices.size() <= 1) {
			continue;
		}
		for (uint32_t member_index : group.item_indices) {
			const DrawItem &member = resources.draw_items[member_index];
			if (!member.pooled_geometry) {
				ERR_PRINT(vformat(
						"[CustomRenderer] group of %d items holds an unpooled surface, "
						"which would draw the geometry of the first member",
						int(group.item_indices.size())));
				break;
			}
		}
	}

	uint32_t batch_command_count = 0;
	for (BatchGroup &group : resources.batch_groups) {
		group.command_offset = resources.gpu_storage->get_command_count();
		for (uint32_t position = 0;
				position < uint32_t(group.item_indices.size());
				position++) {
			const uint32_t item_index = group.item_indices[position];
			const DrawItem &item = resources.draw_items[item_index];
			GPUBatching::IndirectIndexedCommand command;
			command.index_count = item.geometry_range.index_count;
			command.instance_count = 1;
			command.first_index = item.geometry_range.first_index;
			command.vertex_offset = 0;
			command.first_instance = item.instance_index;
			const uint32_t command_index = resources.gpu_storage->write_indirect_command(command);
			if (command_index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
				batch_eligible_surfaces -=
						group.item_indices.size() - position;
				for (uint32_t remaining = position;
						remaining < uint32_t(
								group.item_indices.size());
						remaining++) {
					fallback_item_to_surface(
							group.item_indices[remaining]);
				}
				break;
			}
			group.command_count++;
			batch_command_count++;
		}
		if (!resources.gpu_storage->validate_command_range(
					group.command_offset * sizeof(GPUBatching::IndirectIndexedCommand),
					group.command_count,
					0)) {
			batch_command_count -= group.command_count;
			batch_eligible_surfaces -= group.item_indices.size();
			for (const uint32_t item_index : group.item_indices) {
				fallback_item_to_surface(item_index);
			}
			group.command_count = 0;
		}
	}

	const bool native_multi_draw = rd->has_feature(RD::SUPPORTS_MULTI_DRAW_INDIRECT) &&
			rd->has_feature(RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) &&
			!resources.force_single_indirect;
	const uint32_t indirect_submissions = native_multi_draw ? resources.batch_groups.size() : batch_command_count;
	uint32_t deferred_surface_count = 0;
	uint32_t forward_pbr_surface_count = 0;
	uint32_t deferred_fallback_surface_count = 0;
	for (const DrawItem &item : resources.draw_items) {
		if (item.deferred_eligible) {
			deferred_surface_count++;
		} else if (item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
			forward_pbr_surface_count++;
		} else if (item.transparent) {
			deferred_fallback_surface_count++;
		}
	}
	RendererStatistics::get_singleton().set_deferred_snapshot(
			deferred_surface_count,
			forward_pbr_surface_count,
			deferred_fallback_surface_count,
			resources.deferred_shadowed_light_count,
			resources.clustered_light_builder
					? resources.clustered_light_builder->get_cell_count()
					: 0,
			resources.cluster_global_light_count,
			resources.cluster_overflow,
			resources.cluster_reference_count,
			resources.cluster_maximum_cell,
			resources.clustered_light_builder
					? resources.clustered_light_builder->get_resource_bytes()
					: 0);
	RendererStatistics::get_singleton().set_batch_snapshot(
			resources.batch_groups.size(),
			batch_eligible_surfaces,
			batch_command_count,
			indirect_submissions,
			native_multi_draw ? 0 : batch_command_count,
			resources.gpu_storage->get_invalid_command_ranges());

	CUSTOM_RENDERER_PROFILE_STAGE("Upload Batching Data");
	resources.gpu_storage->frame_end();
	resources._publish_batching_statistics();
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING_COMMAND_DUMP") == "1" &&
			resources.gpu_storage->get_command_count() > 0) {
		const uint32_t dump_count = MIN(resources.gpu_storage->get_command_count(), 8u);
		const Vector<uint8_t> command_data = rd->buffer_get_data(
				resources.gpu_storage->get_command_buffer(),
				0,
				dump_count * sizeof(GPUBatching::IndirectIndexedCommand));
		if (uint32_t(command_data.size()) >= dump_count * sizeof(GPUBatching::IndirectIndexedCommand)) {
			const uint32_t *commands = reinterpret_cast<const uint32_t *>(command_data.ptr());
			for (uint32_t command = 0; command < dump_count; command++) {
				const uint32_t *values = commands + command * 5;
				print_line(vformat(
						"[CustomRenderer] indirect[%d] index_count=%d instance_count=%d first_index=%d base_vertex=%d first_instance=%d",
						int(command),
						int(values[0]),
						int(values[1]),
						int(values[2]),
						int(int32_t(values[3])),
						int(values[4])));
			}
		}
	}
	const BatchingGPUStorage::Snapshot batching_snapshot = resources.gpu_storage->get_snapshot();
	if (!resources.invalid_indices_diagnostic_printed &&
			(batching_snapshot.invalid_instance_indices > 0 || batching_snapshot.invalid_material_indices > 0)) {
		resources.invalid_indices_diagnostic_printed = true;
		ERR_PRINT(vformat(
				"[CustomRenderer] rejected invalid batching indices instances=%d materials=%d",
				int(batching_snapshot.invalid_instance_indices),
				int(batching_snapshot.invalid_material_indices)));
	}

	const bool statistics_changed =
			resources.last_surface_count != resources.draw_items.size() ||
			resources.last_transparent_count != transparent_count ||
			resources.last_skinned_count != skinned_count ||
			resources.last_deferred_count != deferred_item_count;
	const bool statistics_logging_enabled =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_FRAME_STATISTICS") == "1";
	const uint64_t statistics_now = OS::get_singleton()->get_ticks_msec();
	const bool initial_statistics =
			!resources.statistics_log_initialized && !resources.draw_items.is_empty();
	const bool periodic_statistics =
			statistics_logging_enabled && statistics_changed &&
			statistics_now - resources.statistics_log_last_msec >= 1000;
	if (initial_statistics || periodic_statistics) {
		const uint32_t first_object_id = resources.draw_items.is_empty() ? 0 : resources.draw_items[0].object_id;
		const uint32_t first_material_id = resources.draw_items.is_empty() ? 0 : resources.draw_items[0].material_id;
		const String first_object_id_text = "0x" + String::num_uint64(first_object_id, 16, false);
		const String first_material_id_text = "0x" + String::num_uint64(first_material_id, 16, false);
		const BatchingGeometryPool::Stats geometry_stats = resources.geometry_pool->get_stats();
		print_line(vformat(
				"[CustomRenderer] backend=%s strategy=%s surfaces=%d transparent=%d skinned=%d pipelines=%d "
				"batching_instances=%d batching_materials=%d stable_instance_keys=%d stable_material_keys=%d "
				"invalid_indices=%d geometry_pool=%d geometry_fallbacks=%d geometry_pages=%d geometry_ranges=%d "
				"deferred=%d deferred_lights=%d first_object_id=%s first_material_id=%s",
				rd->get_device_api_name(),
				String("clustered"),
				resources.draw_items.size(),
				transparent_count,
				skinned_count,
				resources.pipeline_cache->get_size(),
				int(batching_snapshot.instance_record_count),
				int(batching_snapshot.material_record_count),
				int(batching_snapshot.stable_instance_keys),
				int(batching_snapshot.stable_material_keys),
				int(batching_snapshot.invalid_instance_indices + batching_snapshot.invalid_material_indices),
				int(pooled_surface_count),
				int(geometry_direct_fallback_count),
				int(geometry_stats.page_count),
				int(geometry_stats.active_ranges),
				int(deferred_item_count),
				int(resources.deferred_light_count),
				first_object_id_text,
				first_material_id_text));
		print_line(vformat(
				"[ClusteredDeferredStats] deferred=%d forward_pbr=%d fallbacks=%d "
				"lights=%d shadowed=%d cluster_cells=%d global=%d overflow=%d "
				"references=%d max_cell=%d memory_bytes=%d",
				int(deferred_surface_count),
				int(forward_pbr_surface_count),
				int(deferred_fallback_surface_count),
				int(resources.deferred_light_count),
				int(resources.deferred_shadowed_light_count),
				int(resources.clustered_light_builder
								? resources.clustered_light_builder->get_cell_count()
								: 0),
				int(resources.cluster_global_light_count),
				int(resources.cluster_overflow),
				int(resources.cluster_reference_count),
				int(resources.cluster_maximum_cell),
				int64_t(resources.clustered_light_builder
								? resources.clustered_light_builder->get_resource_bytes()
								: 0)));
		resources.last_surface_count = resources.draw_items.size();
		resources.last_deferred_count = deferred_item_count;
		resources.last_transparent_count = transparent_count;
		resources.last_skinned_count = skinned_count;
		resources.statistics_log_initialized = true;
		resources.statistics_log_last_msec = statistics_now;
	}
	if (resources.forward_material_compatibility_pass) {
		if (!resources.forward_material_compatibility_pass->prepare(
					p_render_data, p_framebuffer, resources.forward_material_items) &&
				!resources.forward_material_items.is_empty()) {
			WARN_PRINT(
					"[CustomRendererForwardMaterial] compatibility preparation failed");
		}
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Prepare Complete");
}

void SurfaceRoutingFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	// CPU collection finishes before pass declaration. Import its storage
	// for this call so recording passes declare the lists they read.
	passes.routed.draws = p_graph.external_list(SNAME("Routed Draw Items"),
			{ SNAME("DrawItem"), sizeof(ClusteredSurfaceResources::DrawItem), uint32_t(resources.draw_items.size()) },
			resources.draw_items.ptr());
	passes.routed.batches = p_graph.external_list(SNAME("Routed Batch Groups"),
			{ SNAME("BatchGroup"), sizeof(ClusteredSurfaceResources::BatchGroup), uint32_t(resources.batch_groups.size()) },
			resources.batch_groups.ptr());
	passes.routed.scene_instances = p_graph.external_list(SNAME("Routed Scene Instances"),
			{ SNAME("VisibleInstance"), sizeof(GPUScene::VisibleInstance), uint32_t(resources.scene_store->registrations.scene_entries.size()) },
			resources.scene_store->registrations.scene_entries.ptr());
}
