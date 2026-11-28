/**************************************************************************/
/*  base_color_shading_strategy.cpp                                       */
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

#include "base_color_shading_strategy.h"

#include "batching_feasibility_spike.h"
#include "clustered_deferred_shaders.h"
#include "custom_geometry_instance.h"
#include "custom_renderer_profiling.h"
#include "direct_path_statistics.h"
#include "shaders/base_color.glsl.gen.h"
#include "shaders/batch_base_color.glsl.gen.h"
#include "shaders/page_base_color.glsl.gen.h"

#include "core/os/os.h"
#include "core/templates/hashfuncs.h"
#include "core/templates/hash_set.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/rendering_device_binds.h"
#include "servers/rendering/rendering_server_globals.h"

#include <cstring>

namespace {

struct alignas(16) CameraData {
	float view_projection[16];
	float clear_color[4];
	float camera_position[4];
	uint32_t light_count = 0;
	uint32_t padding_0 = 0;
	uint32_t padding_1 = 0;
	uint32_t padding_2 = 0;
};

struct alignas(16) DirectDrawData {
	float transform[12];
	float albedo[4];
	uint32_t sampler_class = 5;
	uint32_t flags = 0;
	uint32_t padding_0 = 0;
	uint32_t padding_1 = 0;
};

struct BatchDrawIndex {
	uint32_t instance_index = 0;
};

static_assert(sizeof(DirectDrawData) == 80);
static_assert(sizeof(CameraData) == 112);
static_assert(sizeof(ClusteredDeferred::LightRecord) == 80);

void store_projection(const Projection &p_projection, float *r_matrix) {
	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			r_matrix[column * 4 + row] = p_projection.columns[column][row];
		}
	}
}

void store_affine_transform(const Transform3D &p_transform, float *r_matrix) {
	for (int row = 0; row < 3; row++) {
		r_matrix[row * 4 + 0] = p_transform.basis.rows[row][0];
		r_matrix[row * 4 + 1] = p_transform.basis.rows[row][1];
		r_matrix[row * 4 + 2] = p_transform.basis.rows[row][2];
		r_matrix[row * 4 + 3] = p_transform.origin[row];
	}
}

RD::RenderPrimitive get_render_primitive(RSE::PrimitiveType p_primitive) {
	switch (p_primitive) {
		case RSE::PRIMITIVE_POINTS:
			return RD::RENDER_PRIMITIVE_POINTS;
		case RSE::PRIMITIVE_LINES:
			return RD::RENDER_PRIMITIVE_LINES;
		case RSE::PRIMITIVE_LINE_STRIP:
			return RD::RENDER_PRIMITIVE_LINESTRIPS;
		case RSE::PRIMITIVE_TRIANGLES:
			return RD::RENDER_PRIMITIVE_TRIANGLES;
		case RSE::PRIMITIVE_TRIANGLE_STRIP:
			return RD::RENDER_PRIMITIVE_TRIANGLE_STRIPS;
		default:
			return RD::RENDER_PRIMITIVE_MAX;
	}
}

} // namespace

BaseColorShadingStrategy::BaseColorShadingStrategy() {
	batching_enabled = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING") != "0";
	deferred_enabled = OS::get_singleton()->get_environment("CUSTOM_RENDERER_DEFERRED") != "0";
	force_single_indirect = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_SINGLE_INDIRECT") == "1";
	force_first_instance_unavailable = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE") == "1";
	force_order_split = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_ORDER_SPLIT") == "1";
	force_batch_pipeline_failure = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_BATCH_PIPELINE_FAILURE") == "1";
}

BaseColorShadingStrategy::~BaseColorShadingStrategy() {
	release();
}

void BaseColorShadingStrategy::_initialize() {
	if (initialized) {
		return;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	Error err = shader_file->parse_versions_from_text(base_color_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the custom base color shader.");

	shader = rd->shader_create_from_spirv(shader_file->get_spirv_stages(), "CustomBaseColorStrategy");
	ERR_FAIL_COND(shader.is_null());
	shader_semantic_hash = String(base_color_shader_glsl).hash64();

	Ref<RDShaderFile> page_shader_file;
	page_shader_file.instantiate();
	err = page_shader_file->parse_versions_from_text(page_base_color_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the material-page base color shader.");
	page_shader = rd->shader_create_from_spirv(page_shader_file->get_spirv_stages(), "CustomBaseColorPageStrategy");
	ERR_FAIL_COND(page_shader.is_null());
	page_shader_semantic_hash = String(page_base_color_shader_glsl).hash64();

	Ref<RDShaderFile> batch_shader_file;
	batch_shader_file.instantiate();
	err = batch_shader_file->parse_versions_from_text(batch_base_color_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the indirect batching base color shader.");
	batch_shader = rd->shader_create_from_spirv(batch_shader_file->get_spirv_stages(), "CustomBaseColorBatchStrategy");
	ERR_FAIL_COND(batch_shader.is_null());
	batch_shader_semantic_hash = String(batch_base_color_shader_glsl).hash64();

	bool deferred_shaders_valid = true;
	Ref<RDShaderFile> deferred_surface_shader_file;
	deferred_surface_shader_file.instantiate();
	err = deferred_surface_shader_file->parse_versions_from_text(clustered_deferred_surface_shader);
	if (err == OK) {
		deferred_surface_shader = rd->shader_create_from_spirv(
				deferred_surface_shader_file->get_spirv_stages(),
				"CustomClusteredDeferredSurface");
		deferred_surface_shader_semantic_hash = String(clustered_deferred_surface_shader).hash64();
	} else {
		deferred_shaders_valid = false;
	}

	Ref<RDShaderFile> deferred_lighting_shader_file;
	deferred_lighting_shader_file.instantiate();
	err = deferred_lighting_shader_file->parse_versions_from_text(clustered_deferred_lighting_shader);
	if (err == OK) {
		deferred_lighting_shader = rd->shader_create_from_spirv(
				deferred_lighting_shader_file->get_spirv_stages(),
				"CustomClusteredDeferredLighting");
		deferred_lighting_shader_semantic_hash = String(clustered_deferred_lighting_shader).hash64();
	} else {
		deferred_shaders_valid = false;
	}
	deferred_shaders_valid = deferred_shaders_valid &&
			deferred_surface_shader.is_valid() && deferred_lighting_shader.is_valid();

	camera_uniform_buffer = rd->uniform_buffer_create(sizeof(CameraData));
	deferred_light_buffer = rd->storage_buffer_create(
			sizeof(ClusteredDeferred::LightRecord) *
			ClusteredDeferred::MAX_LIGHT_RECORDS);
	const RSE::CanvasItemTextureFilter filter_modes[6] = {
		RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC,
	};
	bool samplers_valid = true;
	for (int i = 0; i < 6; i++) {
		samplers[i] = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(
				filter_modes[i],
				RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
		samplers_valid = samplers_valid && samplers[i].is_valid();
	}
	white_texture = RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	deferred_dfg_sampler =
			RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(
					RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR,
					RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	Ref<RDShaderFile> dfg_shader_file;
	dfg_shader_file.instantiate();
	err = dfg_shader_file->parse_versions_from_text(clustered_deferred_dfg_shader);
	if (err == OK) {
		deferred_dfg_shader = rd->shader_create_from_spirv(
				dfg_shader_file->get_spirv_stages(), "CustomDeferredDFG");
	}
	if (deferred_dfg_shader.is_valid()) {
		deferred_dfg_pipeline = rd->compute_pipeline_create(deferred_dfg_shader);
	}
	if (deferred_dfg_pipeline.is_valid()) {
		RD::TextureFormat dfg_format;
		dfg_format.width = 128;
		dfg_format.height = 128;
		dfg_format.depth = 1;
		dfg_format.array_layers = 1;
		dfg_format.mipmaps = 1;
		dfg_format.texture_type = RD::TEXTURE_TYPE_2D;
		dfg_format.format = RD::DATA_FORMAT_R16G16_SFLOAT;
		dfg_format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT |
				RD::TEXTURE_USAGE_STORAGE_BIT;
		deferred_dfg_texture = rd->texture_create(
				dfg_format, RD::TextureView());
	}
	if (deferred_dfg_texture.is_valid()) {
		Vector<RD::Uniform> dfg_uniforms;
		RD::Uniform dfg_image;
		dfg_image.uniform_type = RD::UNIFORM_TYPE_IMAGE;
		dfg_image.binding = 0;
		dfg_image.append_id(deferred_dfg_texture);
		dfg_uniforms.push_back(dfg_image);
		deferred_dfg_uniform_set = rd->uniform_set_create(
				dfg_uniforms, deferred_dfg_shader, 0);
		if (deferred_dfg_uniform_set.is_valid()) {
			const RD::ComputeListID compute_list = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(
					compute_list, deferred_dfg_pipeline);
			rd->compute_list_bind_uniform_set(
					compute_list, deferred_dfg_uniform_set, 0);
			rd->compute_list_dispatch_threads(compute_list, 128, 128, 1);
			rd->compute_list_end();
		}
	}

	initialized = shader.is_valid() && page_shader.is_valid() && batch_shader.is_valid() &&
			camera_uniform_buffer.is_valid() && deferred_light_buffer.is_valid() &&
			samplers_valid && white_texture.is_valid();
	deferred_enabled = deferred_enabled && deferred_shaders_valid;
	deferred_enabled = deferred_enabled && deferred_dfg_texture.is_valid() &&
			deferred_dfg_sampler.is_valid();
	if (!deferred_shaders_valid) {
		WARN_PRINT("[CustomRenderer] deferred shaders are unavailable; using the base-color path");
	}
	if (initialized && !pipeline_cache) {
		pipeline_cache = memnew(CustomPipelineCache);
	}
	if (initialized && !gpu_storage) {
		gpu_storage = memnew(BatchingGPUStorage);
	}
	if (initialized && !geometry_pool) {
		geometry_pool = memnew(BatchingGeometryPool);
	}
	if (initialized && !material_page_pool) {
		material_page_pool = memnew(BatchingMaterialPagePool);
		String page_error;
		if (!material_page_pool->initialize(page_error)) {
			ERR_PRINT(vformat("[BatchingMaterialPages] initialization failed: %s", page_error));
			initialized = false;
		}
	}
	if (initialized && OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING_STORAGE_SELFTEST") == "1") {
		String error;
		if (!BatchingGPUStorage::run_self_test(error)) {
			ERR_PRINT(vformat("[BatchingGPUStorage] self-test failed: %s", error));
		} else {
			print_line("[BatchingGPUStorage] frame-ring and dirty-update self-test passed");
		}
	}
	if (initialized && OS::get_singleton()->get_environment("CUSTOM_RENDERER_GEOMETRY_POOL_SELFTEST") == "1") {
		String error;
		if (!BatchingGeometryPool::run_self_test(error)) {
			ERR_PRINT(vformat("[BatchingGeometryPool] self-test failed: %s", error));
		} else {
			print_line("[BatchingGeometryPool] allocation, growth and delayed reuse self-test passed");
		}
	}
	if (initialized && OS::get_singleton()->get_environment("CUSTOM_RENDERER_MATERIAL_PAGE_SELFTEST") == "1") {
		String error;
		if (!BatchingMaterialPagePool::run_self_test(error)) {
			ERR_PRINT(vformat("[BatchingMaterialPages] self-test failed: %s", error));
		} else {
			print_line("[BatchingMaterialPages] compatibility, layer assignment, growth and fallback self-test passed");
		}
	}
}

RID BaseColorShadingStrategy::_get_texture_uniform_set(RID p_texture, uint32_t p_frame_slot) {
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

	for (int i = 0; i < 6; i++) {
		RD::Uniform albedo_uniform;
		albedo_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		albedo_uniform.binding = 1 + i;
		albedo_uniform.append_id(samplers[i]);
		albedo_uniform.append_id(texture);
		uniforms.push_back(albedo_uniform);
	}

	const RID uniform_set = rd->uniform_set_create(uniforms, shader, 0);
	if (uniform_set.is_valid()) {
		texture_uniform_sets[key] = uniform_set;
	}
	return uniform_set;
}

RID BaseColorShadingStrategy::_get_deferred_texture_uniform_set(
		const MaterialResolution &p_material,
		uint32_t p_frame_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());

	DeferredTextureUniformSetKey key;
	key.albedo = p_material.texture.is_valid() ? p_material.texture : white_texture;
	key.normal = p_material.normal_texture.is_valid() ? p_material.normal_texture : white_texture;
	key.roughness = p_material.roughness_texture.is_valid() ? p_material.roughness_texture : white_texture;
	key.metallic = p_material.metallic_texture.is_valid() ? p_material.metallic_texture : white_texture;
	key.emission = p_material.emission_texture.is_valid() ? p_material.emission_texture : white_texture;
	key.ao = p_material.ao_texture.is_valid() ? p_material.ao_texture : white_texture;
	key.frame_slot = p_frame_slot;
	if (deferred_texture_uniform_sets.has(key)) {
		const RID cached = deferred_texture_uniform_sets[key];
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

	const RID textures[6] = {
		key.albedo,
		key.normal,
		key.roughness,
		key.metallic,
		key.emission,
		key.ao,
	};
	for (uint32_t texture = 0; texture < 6; texture++) {
		RD::Uniform texture_uniform;
		texture_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		texture_uniform.binding = 1 + texture;
		texture_uniform.append_id(samplers[p_material.sampler_class]);
		texture_uniform.append_id(textures[texture]);
		uniforms.push_back(texture_uniform);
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

	const RID uniform_set = rd->uniform_set_create(
			uniforms, deferred_surface_shader, 0);
	if (uniform_set.is_valid()) {
		deferred_texture_uniform_sets[key] = uniform_set;
	}
	return uniform_set;
}

RID BaseColorShadingStrategy::_get_page_uniform_set(uint32_t p_frame_slot) {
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

RID BaseColorShadingStrategy::_get_batch_uniform_set(uint32_t p_frame_slot) {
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

CustomPipelineCache::Identity BaseColorShadingStrategy::_build_pipeline_identity(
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
		uint32_t p_color_attachment_count) const {
	CustomPipelineCache::Identity identity;
	identity.shader = p_shader;
	identity.framebuffer_format = p_framebuffer_format;
	identity.vertex_format = p_vertex_format;
	identity.render_pass = 0;
	identity.primitive = get_render_primitive(p_primitive);
	identity.rasterization.cull_mode = p_cull_mode;
	identity.multisample.sample_count = p_samples;
	identity.depth_stencil.enable_depth_test = true;
	identity.depth_stencil.enable_depth_write = !p_transparent;
	identity.depth_stencil.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	identity.color_blend = p_transparent
			? RD::PipelineColorBlendState::create_blend()
			: RD::PipelineColorBlendState::create_disabled(p_color_attachment_count);
	identity.dynamic_state_flags = 0;
	identity.view_count = p_view_count;
	identity.input_mask = p_input_mask;
	identity.shader_semantic_hash = p_shader_semantic_hash;
	identity.color_format = p_color_format;
	identity.depth_format = p_depth_format;
	identity.vrs_enabled = p_vrs_enabled;
	return identity;
}

Color BaseColorShadingStrategy::_get_material_color(RID p_material) const {
	return _get_material_color_param(
			p_material, SNAME("albedo"), Color(0.75f, 0.75f, 0.75f));
}

Color BaseColorShadingStrategy::_get_material_color_param(
		RID p_material,
		const StringName &p_name,
		const Color &p_default) const {
	if (p_material.is_null()) {
		return p_default;
	}

	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	const Variant value = material_storage->material_get_param(p_material, p_name);
	if (value.get_type() == Variant::COLOR) {
		return value;
	}
	return p_default;
}

float BaseColorShadingStrategy::_get_material_float_param(
		RID p_material,
		const StringName &p_name,
		float p_default) const {
	if (p_material.is_null()) {
		return p_default;
	}
	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(
			p_material, p_name);
	if (value.get_type() == Variant::FLOAT) {
		return value;
	}
	if (value.get_type() == Variant::INT) {
		return int(value);
	}
	return p_default;
}

uint32_t BaseColorShadingStrategy::_get_material_texture_channel(
		RID p_material,
		const StringName &p_name) const {
	if (p_material.is_null()) {
		return 0;
	}
	const Variant value =
			RendererRD::MaterialStorage::get_singleton()->material_get_param(
					p_material, p_name);
	if (value.get_type() == Variant::INT) {
		return uint32_t(CLAMP(int(value), 0, 4));
	}
	if (value.get_type() != Variant::VECTOR4) {
		return 0;
	}
	const Vector4 mask = value;
	if (mask.w >= 0.5f) {
		return 3;
	}
	if (mask.z >= 0.5f) {
		return 2;
	}
	if (mask.y >= 0.5f) {
		return 1;
	}
	if (mask.x >= 0.25f) {
		return 0;
	}
	return 4;
}

RID BaseColorShadingStrategy::_get_material_texture(
		RID p_material,
		const StringName &p_name,
		bool p_srgb,
		uint64_t *r_revision,
		bool *r_render_target) {
	if (p_material.is_null()) {
		return RID();
	}

	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(
			p_material, p_name);
	if (value.get_type() != Variant::RID) {
		return RID();
	}
	const RID texture = value;
	if (texture.is_null()) {
		return RID();
	}
	if (r_revision) {
		*r_revision = RendererRD::TextureStorage::get_singleton()->texture_get_revision(texture);
	}
	if (r_render_target) {
		*r_render_target = RendererRD::TextureStorage::get_singleton()->texture_is_render_target(texture);
	}
	return RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(
			texture, p_srgb);
}

BaseColorShadingStrategy::MaterialResolution BaseColorShadingStrategy::_resolve_material(RID p_material) {
	HashMap<RID, MaterialResolution>::Iterator existing = material_resolutions.find(p_material);
	if (existing != material_resolutions.end()) {
		return existing->value;
	}

	MaterialResolution resolution;
	resolution.albedo = _get_material_color(p_material);
	Variant albedo_value = p_material.is_null()
			? Variant()
			: RendererRD::MaterialStorage::get_singleton()->material_get_param(
					p_material, SNAME("albedo"));
	if (albedo_value.get_type() != Variant::COLOR) {
		const Color albedo_color = _get_material_color_param(
				p_material, SNAME("albedo_color"), resolution.albedo);
		resolution.albedo = albedo_color;
	}
	resolution.emission = _get_material_color_param(
			p_material, SNAME("emission"), Color(0.0f, 0.0f, 0.0f, 1.0f));
	const float emission_energy = _get_material_float_param(
			p_material, SNAME("emission_energy_multiplier"), 1.0f);
	resolution.emission.r *= emission_energy;
	resolution.emission.g *= emission_energy;
	resolution.emission.b *= emission_energy;
	resolution.texture = _get_material_texture(
			p_material, SNAME("texture_albedo"),
			true,
			&resolution.texture_revision, &resolution.texture_is_render_target);
	resolution.normal_texture = _get_material_texture(
			p_material, SNAME("texture_normal"), false,
			&resolution.normal_revision);
	resolution.roughness_texture = _get_material_texture(
			p_material, SNAME("texture_roughness"), false,
			&resolution.roughness_revision);
	resolution.metallic_texture = _get_material_texture(
			p_material, SNAME("texture_metallic"), false,
			&resolution.metallic_revision);
	resolution.emission_texture = _get_material_texture(
			p_material, SNAME("texture_emission"), true,
			&resolution.emission_revision);
	resolution.ao_texture = _get_material_texture(
			p_material, SNAME("texture_ambient_occlusion"), false,
			&resolution.ao_revision);
	resolution.material_id = _get_material_id(p_material);
	resolution.sampler_class = 5;
	resolution.roughness = CLAMP(
			_get_material_float_param(p_material, SNAME("roughness"), 1.0f),
			0.04f, 1.0f);
	resolution.metallic = CLAMP(
			_get_material_float_param(p_material, SNAME("metallic"), 0.0f),
			0.0f, 1.0f);
	resolution.specular = CLAMP(
			_get_material_float_param(
					p_material, SNAME("specular"), 0.5f),
			0.0f, 1.0f);
	resolution.ao = 1.0f;
	resolution.alpha_scissor_threshold = 0.0f;
	const float cull_mode = _get_material_float_param(
			p_material, SNAME("cull_mode"), 0.0f);
	resolution.cull_mode = int(cull_mode) == 2
			? RD::POLYGON_CULL_DISABLED
			: int(cull_mode) == 1 ? RD::POLYGON_CULL_FRONT
								   : RD::POLYGON_CULL_BACK;
	resolution.material_flags = resolution.texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_ALBEDO_TEXTURE
			: 0;
	resolution.material_flags |= resolution.normal_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_NORMAL_TEXTURE
			: 0;
	resolution.material_flags |= int(cull_mode) == 2
			? GPUBatching::MATERIAL_FLAG_DOUBLE_SIDED
			: 0;
	resolution.material_flags |= resolution.roughness_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE
			: 0;
	resolution.material_flags |= resolution.metallic_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_METALLIC_TEXTURE
			: 0;
	resolution.material_flags |= resolution.ao_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_AO_TEXTURE
			: 0;
	resolution.material_flags |= resolution.emission_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_EMISSION_TEXTURE
			: 0;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material, SNAME("metallic_texture_channel")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_METALLIC_CHANNEL_SHIFT;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material, SNAME("roughness_texture_channel")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_ROUGHNESS_CHANNEL_SHIFT;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material, SNAME("ao_texture_channel")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_AO_CHANNEL_SHIFT;
	const Vector3 uv1_scale = p_material.is_null()
			? Vector3(1.0f, 1.0f, 1.0f)
			: Vector3(RendererRD::MaterialStorage::get_singleton()->material_get_param(
					  p_material, SNAME("uv1_scale")));
	const Vector3 uv1_offset = p_material.is_null()
			? Vector3()
			: Vector3(RendererRD::MaterialStorage::get_singleton()->material_get_param(
					  p_material, SNAME("uv1_offset")));
	resolution.deferred_compatible =
			uv1_scale.is_equal_approx(Vector3(1.0f, 1.0f, 1.0f)) &&
			uv1_offset.is_zero_approx();
	resolution.deferred_compatible =
			resolution.deferred_compatible &&
			int(_get_material_float_param(
						p_material, SNAME("diffuse_mode"), 0.0f)) == 0 &&
			int(_get_material_float_param(
						p_material, SNAME("specular_mode"), 0.0f)) == 0;
	resolution.page = material_page_pool->get_fallback();
	if (!p_material.is_null()) {
		const Variant transparency = RendererRD::MaterialStorage::get_singleton()->material_get_param(
				p_material, SNAME("transparency"));
		resolution.transparent = transparency.get_type() == Variant::INT && int(transparency) > 0;
		resolution.alpha_scissor_threshold = _get_material_float_param(
				p_material, SNAME("alpha_scissor_threshold"), 0.5f);
		const int transparency_mode = transparency.get_type() == Variant::INT
				? int(transparency)
				: 0;
		if (transparency_mode != 1) {
			resolution.alpha_scissor_threshold = 0.0f;
		}
	}
	if (!resolution.transparent) {
		resolution.transparent = resolution.albedo.a < 0.999f;
	}
	if (resolution.texture.is_valid()) {
		String page_reason;
		resolution.page_rendering = material_page_pool->ensure_texture(
				resolution.texture, resolution.texture_revision, resolution.texture_is_render_target,
				5, resolution.page, page_reason);
	}
	material_resolutions.insert(p_material, resolution);
	return resolution;
}

uint32_t BaseColorShadingStrategy::_get_material_id(RID p_material) const {
	if (p_material.is_null()) {
		return 0;
	}
	return hash_murmur3_one_64(p_material.get_id());
}

uint32_t BaseColorShadingStrategy::_get_object_id(const CustomGeometryInstance *p_instance) const {
	if (!p_instance) {
		return 0;
	}
	return hash_murmur3_one_64(uint64_t(reinterpret_cast<uintptr_t>(p_instance)));
}

uint32_t BaseColorShadingStrategy::get_surface_pass_index(
		const RenderDataRD *p_render_data,
		const CustomGeometryInstance *p_instance,
		uint32_t p_surface_index) const {
	if (!force_order_split) {
		return 0;
	}
	return (_get_object_id(p_instance) + p_surface_index) & 1;
}

int32_t BaseColorShadingStrategy::get_surface_order_priority(
		const RenderDataRD *p_render_data,
		const CustomGeometryInstance *p_instance,
		uint32_t p_surface_index) const {
	if (!force_order_split) {
		return 0;
	}
	return int32_t((_get_object_id(p_instance) >> 1) & 1);
}

void BaseColorShadingStrategy::_publish_batching_statistics() const {
	if (!gpu_storage) {
		return;
	}
	const BatchingGPUStorage::Snapshot snapshot = gpu_storage->get_snapshot();
	DirectPathStatistics::get_singleton().set_batching_storage_snapshot(
			snapshot.frame_slot,
			snapshot.instance_record_count,
			snapshot.material_record_count,
			snapshot.instance_records_updated,
			snapshot.material_records_updated,
			snapshot.instance_update_ranges,
			snapshot.material_update_ranges,
			snapshot.invalid_instance_indices + snapshot.invalid_material_indices,
			snapshot.stable_instance_keys,
			snapshot.stable_material_keys);
}

void BaseColorShadingStrategy::_publish_geometry_statistics() const {
	if (!geometry_pool) {
		return;
	}
	const BatchingGeometryPool::Stats stats = geometry_pool->get_stats();
	DirectPathStatistics::get_singleton().set_geometry_pool_snapshot(
			stats.page_count,
			stats.active_ranges,
			stats.range_reuses,
			stats.conversion_fallbacks,
			stats.lod0_ranges,
			stats.generated_lod_ranges,
			stats.vertex_reserved_bytes,
			stats.index_reserved_bytes,
			stats.source_bytes,
			stats.destination_bytes,
			stats.conversion_usec,
			stats.upload_usec,
			stats.pending_conversions,
			stats.completed_conversions,
			stats.failed_conversions);
}

void BaseColorShadingStrategy::_publish_material_page_statistics() const {
	if (!material_page_pool) {
		return;
	}
	const BatchingMaterialPagePool::Stats stats = material_page_pool->get_stats();
	DirectPathStatistics::get_singleton().set_material_page_snapshot(
			stats.page_count,
			stats.material_layers,
			stats.texture_count,
			stats.rejected_textures,
			stats.page_growths,
			stats.source_bytes,
			stats.page_bytes,
			stats.duplicate_bytes,
			stats.upload_usec);
}

bool BaseColorShadingStrategy::_ensure_deferred_targets(RenderDataRD *p_render_data) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	ERR_FAIL_NULL_V(p_render_data, false);
	ERR_FAIL_COND_V(p_render_data->render_buffers.is_null(), false);

	Ref<RenderSceneBuffersRD> render_buffers = p_render_data->render_buffers;
	if (render_buffers->get_view_count() != 1 ||
			render_buffers->get_texture_samples() != RD::TEXTURE_SAMPLES_1) {
		return false;
	}
	const Vector2i size = render_buffers->get_internal_size();
	if (size.x <= 0 || size.y <= 0) {
		return false;
	}
	const RID depth_texture = render_buffers->get_depth_texture();
	if (depth_texture.is_null()) {
		return false;
	}
	if (deferred_framebuffer.is_valid() && deferred_size == size &&
			deferred_depth_texture == depth_texture) {
		return true;
	}

	_free_deferred_targets();
	auto create_texture = [&](RD::DataFormat p_format) {
		RD::TextureFormat format;
		format.width = size.x;
		format.height = size.y;
		format.depth = 1;
		format.array_layers = 1;
		format.mipmaps = 1;
		format.texture_type = RD::TEXTURE_TYPE_2D;
		format.format = p_format;
		format.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT |
				RD::TEXTURE_USAGE_SAMPLING_BIT;
		return rd->texture_create(format, RD::TextureView());
	};

	deferred_position_texture = create_texture(RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
	deferred_normal_roughness_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	deferred_albedo_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	deferred_material_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	deferred_emission_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	if (deferred_position_texture.is_null() ||
			deferred_normal_roughness_texture.is_null() ||
			deferred_albedo_texture.is_null() ||
			deferred_material_texture.is_null() ||
			deferred_emission_texture.is_null()) {
		_free_deferred_targets();
		return false;
	}

	deferred_framebuffer = FramebufferCacheRD::get_singleton()->get_cache(
			deferred_position_texture,
			deferred_normal_roughness_texture,
			deferred_albedo_texture,
			deferred_material_texture,
			deferred_emission_texture,
			depth_texture);
	if (deferred_framebuffer.is_null()) {
		_free_deferred_targets();
		return false;
	}

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	const RID textures[5] = {
		deferred_position_texture,
		deferred_normal_roughness_texture,
		deferred_albedo_texture,
		deferred_material_texture,
		deferred_emission_texture,
	};
	for (uint32_t texture = 0; texture < 5; texture++) {
		RD::Uniform texture_uniform;
		texture_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		texture_uniform.binding = 1 + texture;
		texture_uniform.append_id(samplers[5]);
		texture_uniform.append_id(textures[texture]);
		uniforms.push_back(texture_uniform);
	}

	RD::Uniform light_uniform;
	light_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	light_uniform.binding = 6;
	light_uniform.append_id(deferred_light_buffer);
	uniforms.push_back(light_uniform);
	RD::Uniform dfg_uniform;
	dfg_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	dfg_uniform.binding = 7;
	dfg_uniform.append_id(deferred_dfg_sampler);
	dfg_uniform.append_id(deferred_dfg_texture);
	uniforms.push_back(dfg_uniform);
	deferred_lighting_uniform_set = rd->uniform_set_create(
			uniforms, deferred_lighting_shader, 0);
	if (deferred_lighting_uniform_set.is_null()) {
		_free_deferred_targets();
		return false;
	}

	deferred_size = size;
	deferred_depth_texture = depth_texture;
	return true;
}

void BaseColorShadingStrategy::_free_deferred_targets() {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		return;
	}
	if (deferred_lighting_uniform_set.is_valid() &&
			rd->uniform_set_is_valid(deferred_lighting_uniform_set)) {
		if (OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
			print_line(vformat(
					"[ClusteredDeferred] free uniform_set=0x%x",
					deferred_lighting_uniform_set.get_id()));
		}
		rd->free_rid(deferred_lighting_uniform_set);
	}
	deferred_lighting_uniform_set = RID();
	deferred_framebuffer = RID();
	const RID textures[5] = {
		deferred_position_texture,
		deferred_normal_roughness_texture,
		deferred_albedo_texture,
		deferred_material_texture,
		deferred_emission_texture,
	};
	for (const RID &texture : textures) {
		if (texture.is_valid()) {
			if (OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
				print_line(vformat(
						"[ClusteredDeferred] free texture=0x%x",
						texture.get_id()));
			}
			rd->free_rid(texture);
		}
	}
	deferred_position_texture = RID();
	deferred_normal_roughness_texture = RID();
	deferred_albedo_texture = RID();
	deferred_material_texture = RID();
	deferred_emission_texture = RID();
	deferred_depth_texture = RID();
	deferred_size = Vector2i();
}

void BaseColorShadingStrategy::_collect_deferred_lights(RenderDataRD *p_render_data) {
	deferred_light_count = 0;
	if (!p_render_data || !p_render_data->lights) {
		return;
	}
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	ERR_FAIL_NULL(light_storage);

	Vector<ClusteredDeferred::LightRecord> records;
	const uint32_t light_total = MIN(
			p_render_data->lights->size(),
			ClusteredDeferred::MAX_LIGHT_RECORDS);
	records.resize(light_total);
	for (uint32_t index = 0; index < light_total; index++) {
		const RID light_instance = (*p_render_data->lights)[index];
		const RID light = light_storage->light_instance_get_base_light(light_instance);
		if (light.is_null()) {
			continue;
		}
		const RSE::LightType type = light_storage->light_instance_get_type(light_instance);
		const Transform3D transform = light_storage->light_instance_get_base_transform(light_instance);
		const Color color = light_storage->light_get_color(light).srgb_to_linear();
		float energy = light_storage->light_get_param(
				light, RSE::LIGHT_PARAM_ENERGY);
		if (RendererSceneRenderRD::get_singleton()->is_using_physical_light_units()) {
			energy *= light_storage->light_get_param(
					light, RSE::LIGHT_PARAM_INTENSITY);
			if (type == RSE::LIGHT_OMNI) {
				energy *= 1.0f / (Math::PI * 4.0f);
			} else if (type == RSE::LIGHT_SPOT) {
				energy *= 1.0f / Math::PI;
			}
		} else {
			energy *= Math::PI;
		}
		if (p_render_data->camera_attributes.is_valid()) {
			energy *= RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(
					p_render_data->camera_attributes);
		}
		ClusteredDeferred::LightRecord record;
		record.position[0] = transform.origin.x;
		record.position[1] = transform.origin.y;
		record.position[2] = transform.origin.z;
		record.position[3] = 1.0f;
		const Vector3 direction = type == RSE::LIGHT_DIRECTIONAL
				? transform.basis.get_column(Vector3::AXIS_Z)
				: -transform.basis.get_column(Vector3::AXIS_Z);
		record.direction[0] = direction.x;
		record.direction[1] = direction.y;
		record.direction[2] = direction.z;
		record.direction[3] = light_storage->light_get_param(
				light, RSE::LIGHT_PARAM_SPECULAR);
		if (type != RSE::LIGHT_DIRECTIONAL) {
			record.direction[3] *= 2.0f;
		}
		record.color[0] = color.r * energy;
		record.color[1] = color.g * energy;
		record.color[2] = color.b * energy;
		record.color[3] = 1.0f;
		switch (type) {
			case RSE::LIGHT_DIRECTIONAL:
				record.type = ClusteredDeferred::LIGHT_TYPE_DIRECTIONAL;
				record.range = 1.0e30f;
				break;
			case RSE::LIGHT_OMNI:
				record.type = ClusteredDeferred::LIGHT_TYPE_OMNI;
				record.range = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_RANGE);
				break;
			case RSE::LIGHT_SPOT:
				record.type = ClusteredDeferred::LIGHT_TYPE_SPOT;
				record.range = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_RANGE);
				break;
			default:
				continue;
		}
		record.attenuation = light_storage->light_get_param(
				light, RSE::LIGHT_PARAM_ATTENUATION);
		if (record.type == ClusteredDeferred::LIGHT_TYPE_SPOT) {
			const float spot_angle = light_storage->light_get_param(
					light, RSE::LIGHT_PARAM_SPOT_ANGLE);
			record.cos_outer = Math::cos(Math::deg_to_rad(spot_angle));
			record.spot_attenuation = light_storage->light_get_param(
					light, RSE::LIGHT_PARAM_SPOT_ATTENUATION);
		}
		record.flags = light_storage->light_has_shadow(light)
				? ClusteredDeferred::LIGHT_FLAG_SHADOWED
				: 0;
		record.revision = uint32_t(light_storage->light_get_version(light));
		records.write[deferred_light_count++] = record;
	}
	if (deferred_light_count > 0) {
		RD::get_singleton()->buffer_update(
				deferred_light_buffer,
				0,
				deferred_light_count * sizeof(ClusteredDeferred::LightRecord),
				records.ptr());
	}
}

bool BaseColorShadingStrategy::prepare(RenderDataRD *p_render_data, RID p_framebuffer) {
	CUSTOM_RENDERER_PROFILE_STAGE("Initialize Shading Strategy");
	DirectPathStatistics::get_singleton().begin_frame();
	if (pipeline_cache) {
		pipeline_cache->refresh_statistics();
	}

	ERR_FAIL_NULL_V(p_render_data, false);
	ERR_FAIL_COND_V(p_render_data->render_buffers.is_null(), false);
	ERR_FAIL_NULL_V(p_render_data->scene_data, false);

	_initialize();
	if (!initialized) {
		return false;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();

	draw_items.clear();
	material_resolutions.clear();
	gpu_storage->begin_frame();
	geometry_pool->begin_frame();
	const uint32_t frame_slot = gpu_storage->get_current_slot();
	const RD::FramebufferFormatID framebuffer_format = rd->framebuffer_get_format(p_framebuffer);
	const RD::TextureSamples samples = p_render_data->render_buffers->get_texture_samples();
	const uint64_t input_mask = (1ULL << RSE::ARRAY_VERTEX) | (1ULL << RSE::ARRAY_TEX_UV);
	const uint32_t view_count = p_render_data->render_buffers->get_view_count();
	const RD::DataFormat color_format = p_render_data->render_buffers->get_base_data_format();
	const RD::DataFormat depth_format = RenderSceneBuffersRD::get_depth_format(false, samples != RD::TEXTURE_SAMPLES_1, false);
	const bool vrs_enabled = p_render_data->render_buffers->has_texture(RB_SCOPE_VRS, RB_TEXTURE);
	const bool batching_spike_enabled = BatchingFeasibilitySpike::is_enabled();
	const bool first_instance_supported = !force_first_instance_unavailable &&
			rd->has_feature(RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE);
	const bool batching_active = batching_enabled && first_instance_supported;
	if (batching_enabled && !first_instance_supported && !first_instance_diagnostic_printed) {
		first_instance_diagnostic_printed = true;
		WARN_PRINT("[CustomRenderer] drawIndirectFirstInstance is unavailable; using per-surface draws");
	}
	const Vector3 camera_origin = p_render_data->scene_data->cam_transform.origin;
	const Vector3 camera_forward = -p_render_data->scene_data->cam_transform.basis.get_column(2);
	deferred_active = deferred_enabled && _ensure_deferred_targets(p_render_data);
	if (deferred_enabled && !deferred_active && !deferred_fallback_diagnostic_printed) {
		deferred_fallback_diagnostic_printed = true;
		WARN_PRINT("[CustomRenderer] deferred targets are unavailable; using the base-color path");
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Collect Draw Items");

	uint32_t transparent_count = 0;
	uint32_t skinned_count = 0;
	uint32_t pooled_surface_count = 0;
	uint32_t geometry_direct_fallback_count = 0;
	uint32_t skinned_surface_count = 0;
	uint32_t blend_shape_surface_count = 0;
	uint32_t unsupported_layout_count = 0;
	Vector<RID> batching_spike_meshes;
	Vector<BatchingFeasibilitySpike::SurfaceObservation> batching_spike_observations;
	HashSet<RID> batching_spike_mesh_set;
	for (uint32_t instance_index = 0; instance_index < p_render_data->instances->size(); instance_index++) {
		RenderGeometryInstance *base_instance = (*p_render_data->instances)[instance_index];
		CustomGeometryInstance *instance = static_cast<CustomGeometryInstance *>(base_instance);
		if (!instance || !instance->data || instance->data->base_type != RSE::INSTANCE_MESH) {
			continue;
		}

		const RID mesh = instance->data->base;
		if (!batching_spike_completed && batching_spike_enabled && !batching_spike_mesh_set.has(mesh)) {
			batching_spike_mesh_set.insert(mesh);
			batching_spike_meshes.push_back(mesh);
		}
		uint32_t surface_count = 0;
		const RID *mesh_materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
		const bool skinned = instance->mesh_instance.is_valid();
		const bool blend_shape = mesh_storage->mesh_get_blend_shape_count(mesh) > 0;
		const uint32_t object_id = _get_object_id(instance);
		const uint64_t object_identity = uint64_t(reinterpret_cast<uintptr_t>(instance));
		const float instance_depth = (instance->transform.origin - camera_origin).dot(camera_forward);

		for (uint32_t surface_index = 0; surface_index < surface_count; surface_index++) {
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

			const RSE::PrimitiveType primitive = mesh_storage->mesh_surface_get_primitive(surface);
			const uint64_t source_format = mesh_storage->mesh_surface_get_format(surface);
			const bool source_has_normal =
					(source_format & RSE::ARRAY_FORMAT_NORMAL) != 0;
			const bool source_has_tangent =
					(source_format & RSE::ARRAY_FORMAT_TANGENT) != 0;
			const MaterialResolution material_resolution = _resolve_material(material);
			const bool transparent = material_resolution.transparent;

			RID vertex_array;
			RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
			RID index_array;
			uint32_t draw_vertex_count = 0;
			bool pooled_geometry = false;
			uint32_t geometry_page = UINT32_MAX;
			GPUBatching::GeometryRange geometry_range;
			if (!transparent && !skinned && !blend_shape) {
				BatchingGeometryPool::Allocation allocation;
				String reason;
				if (geometry_pool->ensure_surface(mesh, surface_index, allocation, reason)) {
					vertex_array = geometry_pool->get_page_vertex_array(allocation.page);
					vertex_format = RD::VertexFormatID(geometry_pool->get_canonical_vertex_format());
					index_array = allocation.index_array;
					draw_vertex_count = allocation.range.vertex_count;
					pooled_geometry = true;
					geometry_page = allocation.page;
					geometry_range = allocation.range;
					pooled_surface_count++;
				} else {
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
							instance->mesh_instance, surface_index, input_mask, false, false, vertex_array, vertex_format);
				} else {
					mesh_storage->mesh_surface_get_vertex_arrays_and_format(
							surface, input_mask, false, false, vertex_array, vertex_format);
				}
				index_array = mesh_storage->mesh_surface_get_index_array(surface, 0);
				geometry_direct_fallback_count++;
			}
			if (vertex_array.is_null() || vertex_format == RD::INVALID_FORMAT_ID) {
				continue;
			}

			if (!batching_spike_completed && batching_spike_enabled) {
				BatchingFeasibilitySpike::SurfaceObservation observation;
				observation.mesh = mesh;
				observation.material = material;
				observation.surface_index = surface_index;
				observation.format = mesh_storage->mesh_surface_get_format(surface);
				observation.primitive = primitive;
				observation.vertex_count = mesh_storage->mesh_surface_get_vertex_count(surface);
				observation.index_count = mesh_storage->mesh_surface_get_index_count(surface);
				observation.index_stride = observation.index_count > 0
						? mesh_storage->mesh_surface_get_index_buffer_size(surface) / observation.index_count
						: 0;
				observation.lod_count = mesh_storage->mesh_surface_get_lod_count(surface);
				observation.dynamic_mesh = skinned;
				observation.transparent = transparent;
				batching_spike_observations.push_back(observation);
			}

			const float alpha = material_resolution.albedo.a * instance->force_alpha;
			const bool page_rendering = material_resolution.page_rendering;

			GPUBatching::MaterialRecord material_record;
			material_record.albedo[0] = material_resolution.albedo.r;
			material_record.albedo[1] = material_resolution.albedo.g;
			material_record.albedo[2] = material_resolution.albedo.b;
			material_record.albedo[3] = alpha;
			material_record.albedo_page = material_resolution.page.page;
			material_record.albedo_layer = material_resolution.page.layer;
			material_record.sampler_class = material_resolution.sampler_class;
			material_record.flags = material_resolution.material_flags;
			material_record.emission[0] = material_resolution.emission.r;
			material_record.emission[1] = material_resolution.emission.g;
			material_record.emission[2] = material_resolution.emission.b;
			material_record.emission[3] = material_resolution.specular;
			material_record.roughness = material_resolution.roughness;
			material_record.metallic = material_resolution.metallic;
			material_record.ao = material_resolution.ao;
			material_record.alpha_scissor_threshold = material_resolution.alpha_scissor_threshold;

			BatchingGPUStorage::MaterialKey material_key;
			material_key.material = material;
			memcpy(&material_key.alpha_bits, &alpha, sizeof(float));
			const uint32_t material_index = gpu_storage->write_material(material_key, material_record);

			GPUBatching::InstanceRecord instance_record;
			store_affine_transform(instance->transform, instance_record.transform);
			instance_record.material_index = material_index;
			instance_record.object_id = object_id;
			instance_record.flags = transparent ? 0 : GPUBatching::INSTANCE_FLAG_OPAQUE;
			instance_record.padding = 0;

			BatchingGPUStorage::InstanceKey instance_key;
			instance_key.object_identity = object_identity;
			instance_key.surface_index = surface_index;
			const uint32_t instance_record_index = material_index == BatchingGPUStorage::INVALID_RECORD_INDEX
					? BatchingGPUStorage::INVALID_RECORD_INDEX
					: gpu_storage->write_instance(instance_key, instance_record);
			const bool storage_records_valid = gpu_storage->validate_indices(instance_record_index, material_index);
			if (!storage_records_valid) {
				gpu_storage->record_invalid_indices(instance_record_index, material_index);
			}

			RID uniform_set;
			if (!page_rendering || !storage_records_valid) {
				uniform_set = _get_texture_uniform_set(material_resolution.texture, frame_slot);
				if (uniform_set.is_null()) {
					continue;
				}
			}

			DrawItem item;
			item.pipeline_key.vertex_format = vertex_format;
			item.pipeline_key.primitive = primitive;
			item.pipeline_key.transparent = transparent;
			item.pipeline_key.cull_mode = material_resolution.cull_mode;
			item.vertex_array = vertex_array;
			item.material_uniform_set = uniform_set;
			item.texture = material_resolution.texture;
			item.transform = instance->transform;
			item.albedo = material_resolution.albedo;
			item.albedo.a = alpha;
			item.vertex_count = draw_vertex_count;
			item.sampler_class = material_resolution.sampler_class;
			item.material_flags = material_record.flags;
			item.pass_index = transparent
					? (force_order_split ? 2 : 0)
					: get_surface_pass_index(p_render_data, instance, surface_index);
			item.order_priority = transparent
					? 0
					: get_surface_order_priority(p_render_data, instance, surface_index);
			item.transparent = transparent;
			item.index_array = index_array;
			item.instance_index = instance_record_index;
			item.material_index = material_index;
			item.object_id = object_id;
			item.material_id = material_resolution.material_id;
			item.pooled_geometry = pooled_geometry;
			item.page_rendering = page_rendering;
			const bool tangent_space_compatible =
					source_has_normal &&
					(source_has_tangent ||
							!material_resolution.normal_texture.is_valid());
			item.deferred_eligible = deferred_active && pooled_geometry &&
					storage_records_valid && !transparent &&
					material_resolution.deferred_compatible &&
					tangent_space_compatible;
			if (item.deferred_eligible) {
				item.deferred_uniform_set = _get_deferred_texture_uniform_set(
						material_resolution, frame_slot);
				item.deferred_eligible = item.deferred_uniform_set.is_valid();
			}
			item.geometry_page = geometry_page;
			item.geometry_range = geometry_range;
			const bool batch_eligible = storage_records_valid &&
					batching_active && page_rendering && pooled_geometry && !transparent;
			item.pipeline_key.shader_mode = batch_eligible
					? SHADER_MODE_BATCH
					: page_rendering && storage_records_valid ? SHADER_MODE_PAGE
															 : SHADER_MODE_DIRECT;
			item.shader = batch_eligible
					? batch_shader
					: page_rendering && storage_records_valid ? page_shader
															 : shader;
			item.shader_semantic_hash = batch_eligible
					? batch_shader_semantic_hash
					: page_rendering && storage_records_valid ? page_shader_semantic_hash
															 : shader_semantic_hash;
			skinned_count += skinned ? 1 : 0;

			item.depth = instance_depth;
			transparent_count += transparent ? 1 : 0;
			draw_items.push_back(item);
		}
	}

	if (!batching_spike_completed && batching_spike_enabled &&
			!batching_spike_meshes.is_empty() && !batching_spike_observations.is_empty()) {
		batching_spike_completed = true;
		BatchingFeasibilitySpike::run(batching_spike_meshes, batching_spike_observations);
	}

	geometry_pool->end_frame();
	_publish_geometry_statistics();
	const BatchingGeometryPool::Stats geometry_stats = geometry_pool->get_stats();
	if (!geometry_fallback_diagnostic_printed && geometry_stats.conversion_fallbacks > 0) {
		geometry_fallback_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] geometry-pool fallbacks=%d reasons=%s",
				int(geometry_stats.conversion_fallbacks),
				geometry_pool->get_fallback_summary()));
	}
	DirectPathStatistics::get_singleton().set_geometry_surface_counts(
			pooled_surface_count,
			geometry_direct_fallback_count,
			skinned_surface_count,
			blend_shape_surface_count,
			unsupported_layout_count);
	_publish_material_page_statistics();
	const BatchingMaterialPagePool::Stats material_page_stats = material_page_pool->get_stats();
	if (!material_page_failure_diagnostic_printed && material_page_stats.rejected_textures > 0) {
		material_page_failure_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] material-page fallbacks=%d reasons=%s",
				int(material_page_stats.rejected_textures),
				material_page_pool->get_rejection_summary()));
	}

	const RID page_uniform_set = _get_page_uniform_set(frame_slot);
	for (DrawItem &item : draw_items) {
		if (item.pipeline_key.shader_mode != SHADER_MODE_PAGE) {
			continue;
		}
		if (page_uniform_set.is_valid()) {
			item.material_uniform_set = page_uniform_set;
			continue;
		}
		item.material_uniform_set = _get_texture_uniform_set(item.texture, frame_slot);
		if (item.material_uniform_set.is_null()) {
			continue;
		}
		item.page_rendering = false;
		item.pipeline_key.shader_mode = SHADER_MODE_DIRECT;
		item.shader = shader;
		item.shader_semantic_hash = shader_semantic_hash;
	}
	const RID batch_uniform_set = _get_batch_uniform_set(frame_slot);

	CUSTOM_RENDERER_PROFILE_STAGE("Sort Draw Items");
	draw_items.sort_custom<DrawItemComparator>();
	DirectPathStatistics::get_singleton().set_visible_surfaces(draw_items.size());
	DirectPathStatistics::get_singleton().set_skinned_draws(skinned_count);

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
		if (force_batch_pipeline_failure && item.pipeline_key.shader_mode == SHADER_MODE_BATCH) {
			if (!batch_failure_diagnostic_printed) {
				batch_failure_diagnostic_printed = true;
				print_line("[CustomRenderer] batch pipeline unavailable; using the per-surface fallback path");
			}
			resolved_pipelines.insert(item.pipeline_key, RID());
			return RID();
		}
		const CustomPipelineCache::Identity identity = _build_pipeline_identity(
				item.shader,
				item.shader_semantic_hash,
				item.pipeline_key.vertex_format,
				framebuffer_format,
				samples,
				item.pipeline_key.primitive,
				item.pipeline_key.cull_mode,
				item.pipeline_key.transparent,
				view_count,
				uint32_t(input_mask),
				color_format,
				depth_format,
				vrs_enabled);
		const RID pipeline = pipeline_cache->get_pipeline(identity, RSE::PIPELINE_SOURCE_DRAW);
		resolved_pipelines.insert(item.pipeline_key, pipeline);
		return pipeline;
	};

	auto set_item_mode = [&](DrawItem &item, ShaderMode p_mode) {
		item.pipeline_key.shader_mode = p_mode;
		item.page_rendering = p_mode != SHADER_MODE_DIRECT;
		item.shader = p_mode == SHADER_MODE_BATCH
				? batch_shader
				: p_mode == SHADER_MODE_PAGE ? page_shader
											 : shader;
		item.shader_semantic_hash = p_mode == SHADER_MODE_BATCH
				? batch_shader_semantic_hash
				: p_mode == SHADER_MODE_PAGE ? page_shader_semantic_hash
											 : shader_semantic_hash;
	};

	for (DrawItem &item : draw_items) {
		item.pipeline = resolve_item_pipeline(item);
		if (!item.pipeline.is_valid() && item.pipeline_key.shader_mode == SHADER_MODE_BATCH) {
			set_item_mode(item, SHADER_MODE_PAGE);
			item.material_uniform_set = page_uniform_set;
			item.pipeline = resolve_item_pipeline(item);
		}
		if ((!item.pipeline.is_valid() || item.material_uniform_set.is_null()) &&
				item.pipeline_key.shader_mode == SHADER_MODE_PAGE) {
			set_item_mode(item, SHADER_MODE_DIRECT);
			item.material_uniform_set = _get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
		}
	}
	uint32_t deferred_pipeline_failures = 0;
	uint32_t deferred_item_count = 0;
	if (deferred_active && deferred_framebuffer.is_valid() &&
			deferred_lighting_uniform_set.is_valid()) {
		const RD::FramebufferFormatID deferred_framebuffer_format =
				rd->framebuffer_get_format(deferred_framebuffer);
		const uint64_t deferred_input_mask =
				(1ULL << RSE::ARRAY_VERTEX) |
				(1ULL << RSE::ARRAY_NORMAL) |
				(1ULL << RSE::ARRAY_TANGENT) |
				(1ULL << RSE::ARRAY_TEX_UV);
		HashMap<PipelineBucketKey, RID, PipelineBucketKey> deferred_pipelines;
		for (DrawItem &item : draw_items) {
			if (!item.deferred_eligible || item.deferred_uniform_set.is_null()) {
				continue;
			}
			PipelineBucketKey key = item.pipeline_key;
			key.transparent = false;
			key.shader_mode = SHADER_MODE_DIRECT;
			HashMap<PipelineBucketKey, RID, PipelineBucketKey>::Iterator cached =
					deferred_pipelines.find(key);
			if (cached != deferred_pipelines.end()) {
				item.deferred_pipeline = cached->value;
			} else {
				const CustomPipelineCache::Identity identity = _build_pipeline_identity(
						deferred_surface_shader,
						deferred_surface_shader_semantic_hash,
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
						5);
				item.deferred_pipeline = pipeline_cache->get_pipeline(
						identity, RSE::PIPELINE_SOURCE_DRAW);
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
	if (deferred_item_count == 0) {
		deferred_active = false;
	}
	if (deferred_pipeline_failures > 0 && !deferred_fallback_diagnostic_printed) {
		deferred_fallback_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] deferred pipeline fallback surfaces=%d",
				int(deferred_pipeline_failures)));
	}
	if (batch_uniform_set.is_null()) {
		for (DrawItem &item : draw_items) {
			if (item.pipeline_key.shader_mode != SHADER_MODE_BATCH) {
				continue;
			}
			set_item_mode(item, SHADER_MODE_PAGE);
			item.pipeline = resolve_item_pipeline(item);
			item.material_uniform_set = page_uniform_set;
			if (!item.pipeline.is_valid() || item.material_uniform_set.is_null()) {
				set_item_mode(item, SHADER_MODE_DIRECT);
				item.material_uniform_set = _get_texture_uniform_set(item.texture, frame_slot);
				item.pipeline = resolve_item_pipeline(item);
			}
		}
	}

	Vector<DrawItem> resolved_draw_items;
	resolved_draw_items.reserve(draw_items.size());
	for (DrawItem &item : draw_items) {
		if (!item.pipeline.is_valid()) {
			continue;
		}
		if (item.pipeline_key.shader_mode == SHADER_MODE_DIRECT && item.material_uniform_set.is_null()) {
			continue;
		}
		resolved_draw_items.push_back(item);
	}
	draw_items = resolved_draw_items;
	DirectPathStatistics::get_singleton().set_active_pipeline_cache_size(pipeline_cache->get_size());

	auto fallback_item_to_surface = [&](uint32_t p_item_index) {
		DrawItem &item = draw_items.write[p_item_index];
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCH) {
			return;
		}
		set_item_mode(item, SHADER_MODE_PAGE);
		item.material_uniform_set = page_uniform_set;
		item.pipeline = resolve_item_pipeline(item);
		if (!item.pipeline.is_valid() || item.material_uniform_set.is_null()) {
			set_item_mode(item, SHADER_MODE_DIRECT);
			item.material_uniform_set = _get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
		}
	};

	uint32_t remaining_indirect_commands = gpu_storage->get_command_capacity();
	uint32_t capacity_fallbacks = 0;
	for (uint32_t item_index = 0; item_index < uint32_t(draw_items.size()); item_index++) {
		DrawItem &item = draw_items.write[item_index];
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCH) {
			continue;
		}
		if (remaining_indirect_commands > 0) {
			remaining_indirect_commands--;
			continue;
		}
		fallback_item_to_surface(item_index);
		capacity_fallbacks++;
	}
	if (capacity_fallbacks > 0 && !batch_capacity_diagnostic_printed) {
		batch_capacity_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] indirect command capacity exceeded; using per-surface fallback for %d surfaces",
				int(capacity_fallbacks)));
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Build Indirect Groups");
	batch_groups.clear();
	HashMap<BatchGroupKey, uint32_t, BatchGroupKey> batch_group_indices;
	uint32_t batch_eligible_surfaces = 0;
	for (uint32_t item_index = 0; item_index < uint32_t(draw_items.size()); item_index++) {
		const DrawItem &item = draw_items[item_index];
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCH) {
			continue;
		}
		batch_eligible_surfaces++;
		BatchGroupKey key;
		key.pipeline_key = item.pipeline_key;
		key.geometry_page = item.geometry_page;
		key.pass_index = item.pass_index;
		key.order_priority = item.order_priority;
		HashMap<BatchGroupKey, uint32_t, BatchGroupKey>::Iterator existing = batch_group_indices.find(key);
		uint32_t group_index = 0;
		if (existing != batch_group_indices.end()) {
			group_index = existing->value;
		} else {
			group_index = batch_groups.size();
			BatchGroup group;
			group.pipeline_key = item.pipeline_key;
			group.pipeline = item.pipeline;
			group.uniform_set = batch_uniform_set;
			group.vertex_array = geometry_pool->get_page_vertex_array(item.geometry_page);
			group.index_array = geometry_pool->get_page_index_array(item.geometry_page);
			group.geometry_page = item.geometry_page;
			group.pass_index = item.pass_index;
			group.order_priority = item.order_priority;
			group.first_item_index = item_index;
			batch_groups.push_back(group);
			batch_group_indices.insert(key, group_index);
		}
		batch_groups.write[group_index].item_indices.push_back(item_index);
	}

	uint32_t batch_command_count = 0;
	for (BatchGroup &group : batch_groups) {
		group.command_offset = gpu_storage->get_command_count();
		for (uint32_t position = 0; position < uint32_t(group.item_indices.size()); position++) {
			const uint32_t item_index = group.item_indices[position];
			const DrawItem &item = draw_items[item_index];
			GPUBatching::IndirectIndexedCommand command;
			command.index_count = item.geometry_range.index_count;
			command.instance_count = 1;
			command.first_index = item.geometry_range.first_index;
			command.vertex_offset = 0;
			command.first_instance = item.instance_index;
			const uint32_t command_index = gpu_storage->write_indirect_command(command);
			if (command_index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
				batch_eligible_surfaces -= group.item_indices.size() - position;
				for (uint32_t remaining = position; remaining < uint32_t(group.item_indices.size()); remaining++) {
					fallback_item_to_surface(group.item_indices[remaining]);
				}
				break;
			}
			group.command_count++;
			batch_command_count++;
		}
		if (!gpu_storage->validate_command_range(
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
			!force_single_indirect;
	const uint32_t indirect_submissions = native_multi_draw ? batch_groups.size() : batch_command_count;
	DirectPathStatistics::get_singleton().set_batch_snapshot(
			batch_groups.size(),
			batch_eligible_surfaces,
			batch_command_count,
			indirect_submissions,
			native_multi_draw ? 0 : batch_command_count,
			gpu_storage->get_invalid_command_ranges());

	CUSTOM_RENDERER_PROFILE_STAGE("Upload Batching Data");
	gpu_storage->commit();
	_publish_batching_statistics();
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING_COMMAND_DUMP") == "1" &&
			gpu_storage->get_command_count() > 0) {
		const uint32_t dump_count = MIN(gpu_storage->get_command_count(), 8u);
		const Vector<uint8_t> command_data = rd->buffer_get_data(
				gpu_storage->get_command_buffer(),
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
	const BatchingGPUStorage::Snapshot batching_snapshot = gpu_storage->get_snapshot();
	if (!invalid_indices_diagnostic_printed &&
			(batching_snapshot.invalid_instance_indices > 0 || batching_snapshot.invalid_material_indices > 0)) {
		invalid_indices_diagnostic_printed = true;
		ERR_PRINT(vformat(
				"[CustomRenderer] rejected invalid batching indices instances=%d materials=%d",
				int(batching_snapshot.invalid_instance_indices),
				int(batching_snapshot.invalid_material_indices)));
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Upload Camera Data");
	if (deferred_active) {
		_collect_deferred_lights(p_render_data);
	}
	const Projection correction = Projection::create_depth_correction(true);
	const Projection view_projection = correction * p_render_data->scene_data->cam_projection * Projection(p_render_data->scene_data->cam_transform.affine_inverse());
	CameraData camera_data;
	store_projection(view_projection, camera_data.view_projection);
	camera_data.camera_position[0] = camera_origin.x;
	camera_data.camera_position[1] = camera_origin.y;
	camera_data.camera_position[2] = camera_origin.z;
	camera_data.camera_position[3] = 1.0f;
	camera_data.light_count = deferred_light_count;
	const String deferred_debug = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_DEFERRED_DEBUG");
	camera_data.padding_0 = deferred_debug.is_valid_int()
			? uint32_t(CLAMP(deferred_debug.to_int(), 0, 13))
			: 0;
	rd->buffer_update(camera_uniform_buffer, 0, sizeof(CameraData), &camera_data);

	if (last_surface_count != draw_items.size() || last_transparent_count != transparent_count ||
			last_skinned_count != skinned_count || last_deferred_count != deferred_item_count) {
		const uint32_t first_object_id = draw_items.is_empty() ? 0 : draw_items[0].object_id;
		const uint32_t first_material_id = draw_items.is_empty() ? 0 : draw_items[0].material_id;
		const String first_object_id_text = "0x" + String::num_uint64(first_object_id, 16, false);
		const String first_material_id_text = "0x" + String::num_uint64(first_material_id, 16, false);
		const BatchingGeometryPool::Stats geometry_stats = geometry_pool->get_stats();
		print_line(vformat(
				"[CustomRenderer] backend=%s strategy=%s surfaces=%d transparent=%d skinned=%d pipelines=%d "
				"batching_instances=%d batching_materials=%d stable_instance_keys=%d stable_material_keys=%d "
				"invalid_indices=%d geometry_pool=%d geometry_fallbacks=%d geometry_pages=%d geometry_ranges=%d "
				"deferred=%d deferred_lights=%d first_object_id=%s first_material_id=%s",
				rd->get_device_api_name(),
				get_name(),
				draw_items.size(),
				transparent_count,
				skinned_count,
				pipeline_cache->get_size(),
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
				int(deferred_light_count),
				first_object_id_text,
				first_material_id_text));
		last_surface_count = draw_items.size();
		last_deferred_count = deferred_item_count;
		last_transparent_count = transparent_count;
		last_skinned_count = skinned_count;
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Prepare Complete");
	return true;
}

void BaseColorShadingStrategy::render(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) {
	ERR_FAIL_NULL(p_render_data);
	ERR_FAIL_COND(p_framebuffer.is_null());
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	if (deferred_active && deferred_framebuffer.is_valid() &&
			deferred_lighting_uniform_set.is_valid()) {
		const uint64_t final_framebuffer_format = rd->framebuffer_get_format(p_framebuffer);
		if (deferred_lighting_pipeline.is_null() ||
				deferred_lighting_framebuffer_format != final_framebuffer_format) {
			if (deferred_lighting_pipeline.is_valid()) {
				rd->free_rid(deferred_lighting_pipeline);
			}
			deferred_lighting_pipeline = rd->render_pipeline_create(
					deferred_lighting_shader,
					RD::FramebufferFormatID(final_framebuffer_format),
					RD::INVALID_FORMAT_ID,
					RD::RENDER_PRIMITIVE_TRIANGLES,
					RD::PipelineRasterizationState(),
					RD::PipelineMultisampleState(),
					RD::PipelineDepthStencilState(),
					RD::PipelineColorBlendState::create_disabled(1),
					0);
			deferred_lighting_framebuffer_format = final_framebuffer_format;
		}

		if (deferred_lighting_pipeline.is_valid()) {
			CUSTOM_RENDERER_PROFILE_STAGE("Record Opaque Surface Pass");
			Vector<Color> surface_clear_colors;
			surface_clear_colors.push_back(Color(0.0f, 0.0f, 0.0f, 0.0f));
			surface_clear_colors.push_back(Color(0.5f, 0.5f, 1.0f, 1.0f));
			surface_clear_colors.push_back(Color(0.0f, 0.0f, 0.0f, 0.0f));
			surface_clear_colors.push_back(Color(0.0f, 0.0f, 0.0f, 0.0f));
			surface_clear_colors.push_back(Color(0.0f, 0.0f, 0.0f, 0.0f));
			const RD::DrawListID surface_draw_list = rd->draw_list_begin(
					deferred_framebuffer,
					RD::DRAW_CLEAR_ALL,
					surface_clear_colors,
					0.0f,
					0);
			if (surface_draw_list != RD::INVALID_ID) {
				DirectPathStatistics::get_singleton().set_draw_list_active(true);
				for (const DrawItem &item : draw_items) {
					if (!item.deferred_eligible || item.deferred_pipeline.is_null() ||
							item.deferred_uniform_set.is_null()) {
						continue;
					}
					DirectPathStatistics::get_singleton().record_pipeline_bind();
					rd->draw_list_bind_render_pipeline(surface_draw_list, item.deferred_pipeline);
					DirectPathStatistics::get_singleton().record_material_bind();
					rd->draw_list_bind_uniform_set(surface_draw_list, item.deferred_uniform_set, 0);
					DirectPathStatistics::get_singleton().record_vertex_array_bind();
					rd->draw_list_bind_vertex_array(surface_draw_list, item.vertex_array);
					if (item.index_array.is_valid()) {
						rd->draw_list_bind_index_array(surface_draw_list, item.index_array);
					}
					const BatchDrawIndex draw_index = { item.instance_index };
					rd->draw_list_set_push_constant(
							surface_draw_list, &draw_index, sizeof(draw_index));
					if (item.index_array.is_valid()) {
						rd->draw_list_draw(surface_draw_list, true, 1, 0);
					} else {
						rd->draw_list_draw(
								surface_draw_list, false, 1, item.vertex_count);
					}
				}
				rd->draw_list_end();
				DirectPathStatistics::get_singleton().set_draw_list_active(false);
			}

			float clear_color_data[4] = {
				p_clear_color.r,
				p_clear_color.g,
				p_clear_color.b,
				p_clear_color.a,
			};
			rd->buffer_update(
					camera_uniform_buffer,
					offsetof(CameraData, clear_color),
					sizeof(clear_color_data),
					clear_color_data);

			CUSTOM_RENDERER_PROFILE_STAGE("Record Deferred Lighting");
			Vector<Color> final_clear_colors;
			final_clear_colors.push_back(p_clear_color);
			const RD::DrawListID final_draw_list = rd->draw_list_begin(
					p_framebuffer,
					RD::DRAW_CLEAR_COLOR_0,
					final_clear_colors,
					0.0f,
					0);
			if (final_draw_list != RD::INVALID_ID) {
				DirectPathStatistics::get_singleton().set_draw_list_active(true);
				rd->draw_list_bind_render_pipeline(
						final_draw_list, deferred_lighting_pipeline);
				rd->draw_list_bind_uniform_set(
						final_draw_list, deferred_lighting_uniform_set, 0);
				rd->draw_list_draw(final_draw_list, false, 1, 3);

				CUSTOM_RENDERER_PROFILE_STAGE("Record Forward Fallback And Transparent");
				for (const DrawItem &item : draw_items) {
					if (item.deferred_eligible ||
							item.pipeline.is_null() ||
							item.material_uniform_set.is_null()) {
						continue;
					}
					DirectPathStatistics::get_singleton().record_pipeline_bind();
					rd->draw_list_bind_render_pipeline(final_draw_list, item.pipeline);
					DirectPathStatistics::get_singleton().record_material_bind();
					rd->draw_list_bind_uniform_set(
							final_draw_list, item.material_uniform_set, 0);
					DirectPathStatistics::get_singleton().record_vertex_array_bind();
					rd->draw_list_bind_vertex_array(final_draw_list, item.vertex_array);
					if (item.index_array.is_valid()) {
						rd->draw_list_bind_index_array(final_draw_list, item.index_array);
					}
					if (item.pipeline_key.shader_mode == SHADER_MODE_PAGE) {
						const BatchDrawIndex draw_index = { item.instance_index };
						rd->draw_list_set_push_constant(
								final_draw_list, &draw_index, sizeof(draw_index));
					} else {
						DirectDrawData draw_data;
						store_affine_transform(item.transform, draw_data.transform);
						draw_data.albedo[0] = item.albedo.r;
						draw_data.albedo[1] = item.albedo.g;
						draw_data.albedo[2] = item.albedo.b;
						draw_data.albedo[3] = item.albedo.a;
						draw_data.sampler_class = item.sampler_class;
						draw_data.flags = item.material_flags;
						rd->draw_list_set_push_constant(
								final_draw_list, &draw_data, sizeof(draw_data));
					}
					if (item.index_array.is_valid()) {
						rd->draw_list_draw(final_draw_list, true, 1, 0);
					} else {
						rd->draw_list_draw(
								final_draw_list, false, 1, item.vertex_count);
					}
					if (item.transparent) {
						DirectPathStatistics::get_singleton().record_transparent_draw();
					} else {
						DirectPathStatistics::get_singleton().record_opaque_draw();
						DirectPathStatistics::get_singleton().record_direct_fallback_draw();
					}
				}
				rd->draw_list_end();
				DirectPathStatistics::get_singleton().set_draw_list_active(false);
				CUSTOM_RENDERER_PROFILE_STAGE("Deferred Composite Complete");
				pipeline_cache->end_frame();
				return;
			}
			DirectPathStatistics::get_singleton().set_draw_list_active(false);
		}
		deferred_active = false;
	}

	Vector<Color> clear_colors;
	clear_colors.push_back(p_clear_color);
	const RD::DrawListID draw_list = rd->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear_colors, 0.0f, 0);
	DirectPathStatistics::get_singleton().set_draw_list_active(true);

	const bool native_multi_draw = rd->has_feature(RD::SUPPORTS_MULTI_DRAW_INDIRECT) &&
			rd->has_feature(RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) &&
			!force_single_indirect;
	const RID command_buffer = gpu_storage->get_command_buffer();
	Vector<int32_t> group_at_item;
	group_at_item.resize(draw_items.size());
	group_at_item.fill(-1);
	for (uint32_t group_index = 0; group_index < uint32_t(batch_groups.size()); group_index++) {
		const BatchGroup &group = batch_groups[group_index];
		if (group.first_item_index < uint32_t(draw_items.size()) && group.command_count > 0) {
			group_at_item.write[group.first_item_index] = group_index;
		}
	}

	auto draw_batch_group = [&](const BatchGroup &group) {
		if (group.command_count == 0 || group.pipeline.is_null() || group.uniform_set.is_null() ||
				group.vertex_array.is_null() || group.index_array.is_null()) {
			return;
		}
		if (!gpu_storage->validate_command_range(
					group.command_offset * sizeof(GPUBatching::IndirectIndexedCommand),
					group.command_count,
					0)) {
			return;
		}
		DirectPathStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(draw_list, group.pipeline);
		DirectPathStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(draw_list, group.uniform_set, 0);
		DirectPathStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(draw_list, group.vertex_array);
		rd->draw_list_bind_index_array(draw_list, group.index_array);
		if (native_multi_draw) {
			rd->draw_list_draw_indirect(
					draw_list,
					true,
					command_buffer,
					group.command_offset * sizeof(GPUBatching::IndirectIndexedCommand),
					group.command_count,
					sizeof(GPUBatching::IndirectIndexedCommand));
		} else {
			for (uint32_t command = 0; command < group.command_count; command++) {
				rd->draw_list_draw_indirect(
						draw_list,
						true,
						command_buffer,
						(group.command_offset + command) * sizeof(GPUBatching::IndirectIndexedCommand),
						1,
						sizeof(GPUBatching::IndirectIndexedCommand));
			}
		}
		DirectPathStatistics::get_singleton().record_opaque_draw(group.command_count);
	};

	auto draw_direct_item = [&](const DrawItem &item) {
		if (item.pipeline.is_null() || item.material_uniform_set.is_null()) {
			return;
		}
		DirectPathStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(draw_list, item.pipeline);
		DirectPathStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(draw_list, item.material_uniform_set, 0);
		DirectPathStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(draw_list, item.vertex_array);
		if (item.index_array.is_valid()) {
			rd->draw_list_bind_index_array(draw_list, item.index_array);
		}
		if (item.pipeline_key.shader_mode == SHADER_MODE_PAGE) {
			const BatchDrawIndex draw_index = { item.instance_index };
			rd->draw_list_set_push_constant(draw_list, &draw_index, sizeof(BatchDrawIndex));
		} else {
			DirectDrawData draw_data;
			store_affine_transform(item.transform, draw_data.transform);
			draw_data.albedo[0] = item.albedo.r;
			draw_data.albedo[1] = item.albedo.g;
			draw_data.albedo[2] = item.albedo.b;
			draw_data.albedo[3] = item.albedo.a;
			draw_data.sampler_class = item.sampler_class;
			draw_data.flags = item.material_flags;
			rd->draw_list_set_push_constant(draw_list, &draw_data, sizeof(DirectDrawData));
		}
		if (item.index_array.is_valid()) {
			rd->draw_list_draw(draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(draw_list, false, 1, item.vertex_count);
		}
		if (item.transparent) {
			DirectPathStatistics::get_singleton().record_transparent_draw();
		} else {
			DirectPathStatistics::get_singleton().record_opaque_draw();
		}
		DirectPathStatistics::get_singleton().record_direct_fallback_draw();
	};

	for (uint32_t item_index = 0; item_index < uint32_t(draw_items.size()); item_index++) {
		const DrawItem &item = draw_items[item_index];
		if (item.pipeline_key.shader_mode == SHADER_MODE_BATCH) {
			const int32_t group_index = group_at_item[item_index];
			if (group_index >= 0) {
				draw_batch_group(batch_groups[group_index]);
			}
			continue;
		}
		draw_direct_item(item);
	}

	rd->draw_list_end();
	DirectPathStatistics::get_singleton().set_draw_list_active(false);
	pipeline_cache->end_frame();
}

void BaseColorShadingStrategy::release() {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		return;
	}

	if (pipeline_cache) {
		memdelete(pipeline_cache);
		pipeline_cache = nullptr;
	}
	for (const KeyValue<TextureUniformSetKey, RID> &entry : texture_uniform_sets) {
		if (entry.value.is_valid() && rd->uniform_set_is_valid(entry.value)) {
			rd->free_rid(entry.value);
		}
	}
	texture_uniform_sets.clear();
	for (RID &uniform_set : page_uniform_sets) {
		if (uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set)) {
			rd->free_rid(uniform_set);
		}
		uniform_set = RID();
	}
	for (uint32_t &page_count : page_uniform_set_page_counts) {
		page_count = 0;
	}
	for (RID &uniform_set : batch_uniform_sets) {
		if (uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set)) {
			rd->free_rid(uniform_set);
		}
		uniform_set = RID();
	}
	for (uint32_t &page_count : batch_uniform_set_page_counts) {
		page_count = 0;
	}
	for (const KeyValue<DeferredTextureUniformSetKey, RID> &entry :
			deferred_texture_uniform_sets) {
		if (entry.value.is_valid() && rd->uniform_set_is_valid(entry.value)) {
			rd->free_rid(entry.value);
		}
	}
	deferred_texture_uniform_sets.clear();
	_free_deferred_targets();
	if (deferred_lighting_pipeline.is_valid()) {
		if (OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
			print_line(vformat(
					"[ClusteredDeferred] free lighting_pipeline=0x%x",
					deferred_lighting_pipeline.get_id()));
		}
		rd->free_rid(deferred_lighting_pipeline);
		deferred_lighting_pipeline = RID();
	}
	if (deferred_dfg_uniform_set.is_valid() &&
			rd->uniform_set_is_valid(deferred_dfg_uniform_set)) {
		rd->free_rid(deferred_dfg_uniform_set);
	}
	deferred_dfg_uniform_set = RID();
	if (deferred_dfg_pipeline.is_valid()) {
		rd->free_rid(deferred_dfg_pipeline);
		deferred_dfg_pipeline = RID();
	}
	if (deferred_dfg_texture.is_valid()) {
		rd->free_rid(deferred_dfg_texture);
		deferred_dfg_texture = RID();
	}
	if (deferred_dfg_shader.is_valid()) {
		rd->free_rid(deferred_dfg_shader);
		deferred_dfg_shader = RID();
	}
	deferred_lighting_framebuffer_format = UINT64_MAX;

	if (gpu_storage) {
		gpu_storage->release();
		memdelete(gpu_storage);
		gpu_storage = nullptr;
	}
	if (geometry_pool) {
		geometry_pool->release();
		memdelete(geometry_pool);
		geometry_pool = nullptr;
	}
	if (material_page_pool) {
		material_page_pool->release();
		memdelete(material_page_pool);
		material_page_pool = nullptr;
	}
	if (camera_uniform_buffer.is_valid()) {
		rd->free_rid(camera_uniform_buffer);
		camera_uniform_buffer = RID();
	}
	if (deferred_light_buffer.is_valid()) {
		if (OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
			print_line(vformat(
					"[ClusteredDeferred] free light_buffer=0x%x",
					deferred_light_buffer.get_id()));
		}
		rd->free_rid(deferred_light_buffer);
		deferred_light_buffer = RID();
	}
	if (shader.is_valid()) {
		rd->free_rid(shader);
		shader = RID();
	}
	if (page_shader.is_valid()) {
		rd->free_rid(page_shader);
		page_shader = RID();
	}
	if (batch_shader.is_valid()) {
		rd->free_rid(batch_shader);
		batch_shader = RID();
	}
	if (deferred_surface_shader.is_valid()) {
		rd->free_rid(deferred_surface_shader);
		deferred_surface_shader = RID();
	}
	if (deferred_lighting_shader.is_valid()) {
		rd->free_rid(deferred_lighting_shader);
		deferred_lighting_shader = RID();
	}

	draw_items.clear();
	batch_groups.clear();
	deferred_active = false;
	initialized = false;
}
