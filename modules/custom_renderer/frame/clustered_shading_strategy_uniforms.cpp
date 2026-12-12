/**************************************************************************/
/*  clustered_shading_strategy_uniforms.cpp                                         */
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

#include "frame/clustered_shading_strategy.h"
#include "frame/clustered_shading_strategy_internal.h"

#include "core/custom_geometry_instance.h"
#include "frame/custom_renderer_profiling.h"
#include "tools/direct_path_statistics.h"
#include "gpu/gpu_scene_culling.h"
#include "shaders/surface_fallback.glsl.gen.h"
#include "shaders/surface_batched.glsl.gen.h"
#include "shaders/surface_material_page.glsl.gen.h"

#include "core/config/engine.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "core/templates/hash_set.h"
#include "core/templates/hashfuncs.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device_binds.h"
#include "servers/rendering/rendering_server_globals.h"


RID ClusteredSurfaceResources::_get_texture_uniform_set(
		RID p_texture,
		uint32_t p_frame_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());

	const RID texture = p_texture.is_valid() ? p_texture : white_texture;
	TextureUniformSetKey key;
	key.texture = texture;
	key.frame_slot = p_frame_slot;
	if (texture_uniform_sets.has(key)) {
		const RID cached = texture_uniform_sets[key];
		if (rd->uniform_set_is_valid(cached)) {
			return cached;
		}
	}

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	for (uint32_t i = 0; i < SAMPLER_CLASS_COUNT; i++) {
		RD::Uniform albedo_uniform;
		albedo_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		albedo_uniform.binding = 1 + i;
		albedo_uniform.append_id(samplers[i]);
		albedo_uniform.append_id(texture);
		uniforms.push_back(albedo_uniform);
	}

	const RID uniform_set = rd->uniform_set_create(
			uniforms,
			shader,
			0);
	if (uniform_set.is_valid()) {
		texture_uniform_sets[key] = uniform_set;
	}
	return uniform_set;
}

RID ClusteredSurfaceResources::_get_deferred_page_uniform_set(uint32_t p_frame_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_COND_V(p_frame_slot >= GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID());

	const uint32_t page_count = material_page_pool->get_page_count();
	if (deferred_page_uniform_sets[p_frame_slot].is_valid() &&
			deferred_page_uniform_set_page_counts[p_frame_slot] == page_count &&
			rd->uniform_set_is_valid(deferred_page_uniform_sets[p_frame_slot])) {
		return deferred_page_uniform_sets[p_frame_slot];
	}
	if (deferred_page_uniform_sets[p_frame_slot].is_valid() &&
			rd->uniform_set_is_valid(deferred_page_uniform_sets[p_frame_slot])) {
		rd->free_rid(deferred_page_uniform_sets[p_frame_slot]);
	}

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	const BatchingMaterialPagePool::Placement fallback = material_page_pool->get_fallback();
	const RID fallback_texture = material_page_pool->get_page_texture(fallback.page);
	for (uint32_t page = 0; page < GPUBatching::Budgets::MAX_MATERIAL_PAGES; page++) {
		RD::Uniform page_uniform;
		page_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		page_uniform.binding = 1 + page;
		if (page < page_count) {
			page_uniform.append_id(samplers[material_page_pool->get_page_sampler_class(page)]);
			page_uniform.append_id(material_page_pool->get_page_texture(page));
		} else {
			page_uniform.append_id(samplers[5]);
			page_uniform.append_id(fallback_texture);
		}
		uniforms.push_back(page_uniform);
	}

	RD::Uniform instance_uniform;
	instance_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	instance_uniform.binding = 17;
	instance_uniform.append_id(gpu_storage->get_instance_buffer());
	uniforms.push_back(instance_uniform);

	RD::Uniform material_uniform;
	material_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	material_uniform.binding = 18;
	material_uniform.append_id(gpu_storage->get_material_buffer());
	uniforms.push_back(material_uniform);

	deferred_page_uniform_sets[p_frame_slot] = rd->uniform_set_create(
			uniforms, deferred_surface_shader, 0);
	deferred_page_uniform_set_page_counts[p_frame_slot] = page_count;
	return deferred_page_uniform_sets[p_frame_slot];
}

RID ClusteredSurfaceResources::_get_scene_uniform_set(uint32_t p_frame_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_COND_V(p_frame_slot >= GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID());
	if (!scene_surface_shader.is_valid() || !scene_store) {
		return RID();
	}
	const RID record_buffer = scene_store->get_record_buffer();
	if (record_buffer.is_null()) {
		return RID();
	}

	const uint32_t page_count = material_page_pool->get_page_count();
	if (scene_uniform_sets[p_frame_slot].is_valid() &&
			scene_uniform_set_page_counts[p_frame_slot] == page_count &&
			scene_uniform_set_record_buffers[p_frame_slot] == record_buffer &&
			rd->uniform_set_is_valid(scene_uniform_sets[p_frame_slot])) {
		return scene_uniform_sets[p_frame_slot];
	}
	if (scene_uniform_sets[p_frame_slot].is_valid() &&
			rd->uniform_set_is_valid(scene_uniform_sets[p_frame_slot])) {
		rd->free_rid(scene_uniform_sets[p_frame_slot]);
	}

	// Identical to the deferred page set except for binding 17, which addresses
	// the persistent scene record buffer instead of the frame instance buffer.
	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	const BatchingMaterialPagePool::Placement fallback = material_page_pool->get_fallback();
	const RID fallback_texture = material_page_pool->get_page_texture(fallback.page);
	for (uint32_t page = 0; page < GPUBatching::Budgets::MAX_MATERIAL_PAGES; page++) {
		RD::Uniform page_uniform;
		page_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		page_uniform.binding = 1 + page;
		if (page < page_count) {
			page_uniform.append_id(samplers[material_page_pool->get_page_sampler_class(page)]);
			page_uniform.append_id(material_page_pool->get_page_texture(page));
		} else {
			page_uniform.append_id(samplers[5]);
			page_uniform.append_id(fallback_texture);
		}
		uniforms.push_back(page_uniform);
	}

	RD::Uniform instance_uniform;
	instance_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	instance_uniform.binding = 17;
	instance_uniform.append_id(record_buffer);
	uniforms.push_back(instance_uniform);

	RD::Uniform material_uniform;
	material_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	material_uniform.binding = 18;
	material_uniform.append_id(gpu_storage->get_material_buffer());
	uniforms.push_back(material_uniform);

	scene_uniform_sets[p_frame_slot] = rd->uniform_set_create(
			uniforms, scene_surface_shader, 0);
	scene_uniform_set_page_counts[p_frame_slot] = page_count;
	scene_uniform_set_record_buffers[p_frame_slot] =
			scene_uniform_sets[p_frame_slot].is_valid() ? record_buffer : RID();
	return scene_uniform_sets[p_frame_slot];
}

bool ClusteredSurfaceResources::_ensure_scene_pipelines(
		RD::FramebufferFormatID p_framebuffer_format,
		RD::VertexFormatID p_vertex_format,
		uint64_t p_input_mask) {
	if (!scene_surface_shader.is_valid() || !pipeline_cache) {
		return false;
	}
	bool all_valid = true;
	for (uint32_t cull_class = 0; cull_class < GPUScene::CULL_CLASS_COUNT; cull_class++) {
		all_valid = all_valid && scene_group_pipelines[cull_class].is_valid();
	}
	if (all_valid && scene_group_pipeline_format == p_framebuffer_format &&
			scene_group_pipeline_vertex_format == uint64_t(p_vertex_format)) {
		return true;
	}

	const RD::PolygonCullMode cull_modes[GPUScene::CULL_CLASS_COUNT] = {
		RD::POLYGON_CULL_BACK,
		RD::POLYGON_CULL_FRONT,
		RD::POLYGON_CULL_DISABLED,
	};
	// The variant carries its own shader, so the pipeline cache keeps it apart
	// from the push-constant pipeline of a draw item.
	for (uint32_t cull_class = 0; cull_class < GPUScene::CULL_CLASS_COUNT; cull_class++) {
		const CustomPipelineCache::Identity identity = _build_pipeline_identity(
				scene_surface_shader,
				scene_surface_shader_semantic_hash,
				p_vertex_format,
				p_framebuffer_format,
				RD::TEXTURE_SAMPLES_1,
				RSE::PRIMITIVE_TRIANGLES,
				cull_modes[cull_class],
				false,
				1,
				uint32_t(p_input_mask),
				RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
				RenderSceneBuffersRD::get_depth_format(false, false, false),
				false,
				color_count());
		String error;
		scene_group_pipelines[cull_class] = surface_variants.get_pipeline(
				records_variant, identity, RSE::PIPELINE_SOURCE_DRAW, error).pipeline;
		ERR_FAIL_COND_V_MSG(!error.is_empty(), false, error);
		if (scene_group_pipelines[cull_class].is_null()) {
			scene_group_pipeline_format = RD::INVALID_FORMAT_ID;
			return false;
		}
	}
	scene_group_pipeline_format = p_framebuffer_format;
	scene_group_pipeline_vertex_format = uint64_t(p_vertex_format);
	return true;
}

RID ClusteredSurfaceResources::_get_page_uniform_set(uint32_t p_frame_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_COND_V(p_frame_slot >= GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID());

	const uint32_t page_count = material_page_pool->get_page_count();
	if (page_uniform_sets[p_frame_slot].is_valid() &&
			page_uniform_set_page_counts[p_frame_slot] == page_count &&
			rd->uniform_set_is_valid(page_uniform_sets[p_frame_slot])) {
		return page_uniform_sets[p_frame_slot];
	}
	if (page_uniform_sets[p_frame_slot].is_valid() && rd->uniform_set_is_valid(page_uniform_sets[p_frame_slot])) {
		rd->free_rid(page_uniform_sets[p_frame_slot]);
	}

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	const BatchingMaterialPagePool::Placement fallback = material_page_pool->get_fallback();
	const RID fallback_texture = material_page_pool->get_page_texture(fallback.page);
	for (uint32_t page = 0; page < GPUBatching::Budgets::MAX_MATERIAL_PAGES; page++) {
		RD::Uniform page_uniform;
		page_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		page_uniform.binding = 1 + page;
		if (page < page_count) {
			page_uniform.append_id(samplers[material_page_pool->get_page_sampler_class(page)]);
			page_uniform.append_id(material_page_pool->get_page_texture(page));
		} else {
			page_uniform.append_id(samplers[5]);
			page_uniform.append_id(fallback_texture);
		}
		uniforms.push_back(page_uniform);
	}

	RD::Uniform instance_uniform;
	instance_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	instance_uniform.binding = 17;
	instance_uniform.append_id(gpu_storage->get_instance_buffer());
	uniforms.push_back(instance_uniform);

	RD::Uniform material_uniform;
	material_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	material_uniform.binding = 18;
	material_uniform.append_id(gpu_storage->get_material_buffer());
	uniforms.push_back(material_uniform);

	page_uniform_sets[p_frame_slot] = rd->uniform_set_create(uniforms, page_shader, 0);
	page_uniform_set_page_counts[p_frame_slot] = page_count;
	return page_uniform_sets[p_frame_slot];
}

RID ClusteredSurfaceResources::_get_forward_pbr_uniform_set(
		uint32_t p_frame_slot, bool p_packed) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_COND_V(
			p_frame_slot >= GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID());
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	ForwardPBRUniformSetState &state = p_packed
			? forward_pbr_packed_uniform_set_states[p_frame_slot]
			: forward_pbr_uniform_set_states[p_frame_slot];
	const uint32_t page_count = material_page_pool->get_page_count();
	const uint32_t generation = clustered_light_builder
			? clustered_light_builder->get_resource_generation()
			: UINT32_MAX;
	const RID directional_shadow_texture = light_storage
			? light_storage->directional_shadow_get_texture()
			: RID();
	const RID positional_shadow_texture =
			deferred_positional_shadow_texture;
	if ((p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot].is_valid() &&
			state.page_count == page_count &&
			state.generation == generation &&
			state.directional_shadow ==
					directional_shadow_texture &&
			state.positional_shadow ==
					positional_shadow_texture &&
			rd->uniform_set_is_valid(
					(p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot])) {
		return (p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot];
	}
	if ((p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot].is_valid() &&
			rd->uniform_set_is_valid(
					(p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot])) {
		rd->free_rid((p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot]);
	}

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);
	const BatchingMaterialPagePool::Placement fallback =
			material_page_pool->get_fallback();
	const RID fallback_texture =
			material_page_pool->get_page_texture(fallback.page);
	for (uint32_t page = 0;
			page < GPUBatching::Budgets::MAX_MATERIAL_PAGES; page++) {
		RD::Uniform page_uniform;
		page_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		page_uniform.binding = 1 + page;
		if (page < page_count) {
			page_uniform.append_id(samplers[material_page_pool->get_page_sampler_class(page)]);
			page_uniform.append_id(
					material_page_pool->get_page_texture(page));
		} else {
			page_uniform.append_id(samplers[5]);
			page_uniform.append_id(fallback_texture);
		}
		uniforms.push_back(page_uniform);
	}
	RD::Uniform instance_uniform;
	instance_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	instance_uniform.binding = 17;
	instance_uniform.append_id(gpu_storage->get_instance_buffer());
	uniforms.push_back(instance_uniform);
	RD::Uniform material_uniform;
	material_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	material_uniform.binding = 18;
	material_uniform.append_id(gpu_storage->get_material_buffer());
	uniforms.push_back(material_uniform);
	RD::Uniform light_uniform;
	light_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	light_uniform.binding = 19;
	light_uniform.append_id(deferred_light_buffer);
	uniforms.push_back(light_uniform);
	RD::Uniform visible_light_uniform;
	visible_light_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	visible_light_uniform.binding = 20;
	visible_light_uniform.append_id(deferred_visible_light_buffer);
	uniforms.push_back(visible_light_uniform);
	RD::Uniform directional_shadow;
	directional_shadow.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	directional_shadow.binding = 21;
	directional_shadow.append_id(samplers[5]);
	directional_shadow.append_id(
			directional_shadow_texture.is_valid()
					? directional_shadow_texture
					: white_texture);
	uniforms.push_back(directional_shadow);
	RD::Uniform positional_shadow;
	positional_shadow.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	positional_shadow.binding = 22;
	positional_shadow.append_id(samplers[5]);
	positional_shadow.append_id(
			positional_shadow_texture.is_valid()
					? positional_shadow_texture
					: white_texture);
	uniforms.push_back(positional_shadow);
	RD::Uniform shadow_records;
	shadow_records.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	shadow_records.binding = 23;
	shadow_records.append_id(deferred_shadow_view_buffer);
	uniforms.push_back(shadow_records);
	RD::Uniform cluster_offsets;
	cluster_offsets.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_offsets.binding = 24;
	cluster_offsets.append_id(
			clustered_light_builder->get_offsets_buffer());
	uniforms.push_back(cluster_offsets);
	RD::Uniform cluster_counts;
	cluster_counts.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_counts.binding = 25;
	cluster_counts.append_id(
			clustered_light_builder->get_counts_buffer());
	uniforms.push_back(cluster_counts);
	RD::Uniform local_indices;
	local_indices.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	local_indices.binding = 26;
	local_indices.append_id(
			clustered_light_builder->get_local_index_buffer());
	uniforms.push_back(local_indices);
	RD::Uniform global_indices;
	global_indices.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	global_indices.binding = 27;
	global_indices.append_id(
			clustered_light_builder->get_global_index_buffer());
	uniforms.push_back(global_indices);
	RD::Uniform cluster_runtime;
	cluster_runtime.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_runtime.binding = 28;
	cluster_runtime.append_id(
			clustered_light_builder->get_runtime_state_buffer());
	uniforms.push_back(cluster_runtime);
	(p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot] = rd->uniform_set_create(
			uniforms,
			p_packed ? forward_pbr_packed_shader : forward_pbr_shader,
			0);
	state.page_count = page_count;
	state.generation = generation;
	state.directional_shadow =
			directional_shadow_texture;
	state.positional_shadow =
			positional_shadow_texture;
	return (p_packed ? forward_pbr_packed_uniform_sets : forward_pbr_uniform_sets)[p_frame_slot];
}

RID ClusteredSurfaceResources::_get_batch_uniform_set(uint32_t p_frame_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_COND_V(p_frame_slot >= GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID());

	const uint32_t page_count = material_page_pool->get_page_count();
	if (batch_uniform_sets[p_frame_slot].is_valid() &&
			batch_uniform_set_page_counts[p_frame_slot] == page_count &&
			rd->uniform_set_is_valid(batch_uniform_sets[p_frame_slot])) {
		return batch_uniform_sets[p_frame_slot];
	}
	if (batch_uniform_sets[p_frame_slot].is_valid() && rd->uniform_set_is_valid(batch_uniform_sets[p_frame_slot])) {
		rd->free_rid(batch_uniform_sets[p_frame_slot]);
	}

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	const BatchingMaterialPagePool::Placement fallback = material_page_pool->get_fallback();
	const RID fallback_texture = material_page_pool->get_page_texture(fallback.page);
	for (uint32_t page = 0; page < GPUBatching::Budgets::MAX_MATERIAL_PAGES; page++) {
		RD::Uniform page_uniform;
		page_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		page_uniform.binding = 1 + page;
		if (page < page_count) {
			page_uniform.append_id(samplers[material_page_pool->get_page_sampler_class(page)]);
			page_uniform.append_id(material_page_pool->get_page_texture(page));
		} else {
			page_uniform.append_id(samplers[5]);
			page_uniform.append_id(fallback_texture);
		}
		uniforms.push_back(page_uniform);
	}

	RD::Uniform instance_uniform;
	instance_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	instance_uniform.binding = 17;
	instance_uniform.append_id(gpu_storage->get_instance_buffer());
	uniforms.push_back(instance_uniform);

	RD::Uniform material_uniform;
	material_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	material_uniform.binding = 18;
	material_uniform.append_id(gpu_storage->get_material_buffer());
	uniforms.push_back(material_uniform);

	batch_uniform_sets[p_frame_slot] = rd->uniform_set_create(uniforms, batch_shader, 0);
	batch_uniform_set_page_counts[p_frame_slot] = page_count;
	return batch_uniform_sets[p_frame_slot];
}

CustomPipelineCache::Identity ClusteredSurfaceResources::_build_pipeline_identity(
		RID p_shader,
		uint64_t p_shader_semantic_hash,
		RD::VertexFormatID p_vertex_format,
		RD::FramebufferFormatID p_framebuffer_format,
		RD::TextureSamples p_samples,
		RSE::PrimitiveType p_primitive,
		RD::PolygonCullMode p_cull_mode,
		bool p_transparent,
		uint32_t p_view_count,
		uint32_t p_input_mask,
		RD::DataFormat p_color_format,
		RD::DataFormat p_depth_format,
		bool p_vrs_enabled,
		uint32_t p_color_attachment_count,
		uint32_t p_blend_mode,
		bool p_depth_test,
		bool p_depth_write) const {
	CustomPipelineCache::Identity identity;
	identity.shader = p_shader;
	if (p_shader == forward_pbr_shader || p_shader == forward_pbr_packed_shader ||
			p_shader == deferred_surface_shader || p_shader == scene_surface_shader) {
		identity.shading_features = registry.get_shading_mask();
	}
	identity.framebuffer_format = p_framebuffer_format;
	identity.vertex_format = p_vertex_format;
	identity.render_pass = 0;
	identity.primitive = get_render_primitive(p_primitive);
	identity.rasterization.cull_mode = p_cull_mode;
	identity.multisample.sample_count = p_samples;
	identity.depth_stencil.enable_depth_test = p_depth_test;
	identity.depth_stencil.enable_depth_write = p_depth_test && p_depth_write;
	identity.depth_stencil.depth_compare_operator =
			p_depth_test ? RD::COMPARE_OP_GREATER_OR_EQUAL
						 : RD::COMPARE_OP_ALWAYS;
	if (p_transparent) {
		identity.color_blend = RD::PipelineColorBlendState::create_blend();
		if (p_blend_mode == 1) {
			for (RD::PipelineColorBlendState::Attachment &attachment :
					identity.color_blend.attachments) {
				attachment.dst_color_blend_factor =
						RD::BLEND_FACTOR_ONE;
				attachment.dst_alpha_blend_factor =
						RD::BLEND_FACTOR_ONE;
			}
		}
	} else {
		identity.color_blend =
				RD::PipelineColorBlendState::create_disabled(
						p_color_attachment_count);
	}
	identity.dynamic_state_flags = 0;
	identity.view_count = p_view_count;
	identity.input_mask = p_input_mask;
	identity.shader_semantic_hash = p_shader_semantic_hash;
	identity.color_format = p_color_format;
	identity.depth_format = p_depth_format;
	identity.vrs_enabled = p_vrs_enabled;
	return identity;
}
