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
#include "forward_pbr_shaders.h"
#include "gpu_scene_culling.h"
#include "shaders/base_color.glsl.gen.h"
#include "shaders/batch_base_color.glsl.gen.h"
#include "shaders/page_base_color.glsl.gen.h"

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

#include <cstring>

namespace {

struct alignas(16) CameraData {
	float view_projection[16];
	float clear_color[4];
	float camera_position[4];
	uint32_t light_count = 0;
	uint32_t padding_0 = 0;
	uint32_t cluster_tile_size = 0;
	uint32_t padding_2 = 0;
	float view_matrix[16];
	float cluster_params[4];
	float cluster_depth[4];
};

struct DirectDrawData {
	float transform[12];
	float albedo[4];
	float uv_transform[4];
	uint32_t sampler_class = 5;
	uint32_t flags = 0;
};

struct BatchDrawIndex {
	uint32_t instance_index = 0;
};

// All documented editor-reserved overlay layers use the same material contract.
constexpr uint32_t EDITOR_OVERLAY_LAYER_MASK =
		(1U << 24) | (1U << 25) | (1U << 26) | (1U << 27) | (1U << 28) |
		(1U << 29) | (1U << 30);

constexpr uint32_t OVERLAY_FLAG_VERTEX_COLOR = 1U << 0;
constexpr uint32_t OVERLAY_FLAG_SRGB_VERTEX_COLOR = 1U << 1;
constexpr uint32_t OVERLAY_FLAG_POINT_SIZE = 1U << 2;
constexpr uint32_t OVERLAY_FLAG_BILLBOARD = 1U << 3;
constexpr uint32_t OVERLAY_FLAG_FIXED_SIZE = 1U << 4;

static_assert(sizeof(DirectDrawData) == 88);
static_assert(sizeof(CameraData) == 208);
static_assert(sizeof(ClusteredDeferred::LightRecord) == 80);
static_assert(sizeof(ClusteredDeferred::ShadowViewRecord) == 128);

uint64_t material_shader_semantic_hash(const char *p_source) {
	return (String(p_source) + "|material_abi=" + itos(GPUBatching::ABI_VERSION)).hash64();
}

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

class SceneCountReceiver : public RefCounted {
	GDCLASS(SceneCountReceiver, RefCounted)

	BaseColorShadingStrategy *owner = nullptr;

protected:
	static void _bind_methods() {}

public:
	void set_owner(BaseColorShadingStrategy *p_owner) {
		owner = p_owner;
	}

	void receive_counts(const PackedByteArray &p_data) {
		if (owner) {
			owner->_on_scene_counts_readback(p_data);
		}
	}
};

class ClusterStatisticsReceiver : public RefCounted {
	GDCLASS(ClusterStatisticsReceiver, RefCounted)

	BaseColorShadingStrategy *owner = nullptr;

protected:
	static void _bind_methods() {}

public:
	void set_owner(BaseColorShadingStrategy *p_owner) {
		owner = p_owner;
	}

	void receive_statistics(const PackedByteArray &p_data) {
		if (owner) {
			owner->_on_cluster_statistics_readback(p_data);
		}
	}
};

BaseColorShadingStrategy::BaseColorShadingStrategy() {
	batching_enabled = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING") != "0";
	deferred_enabled = OS::get_singleton()->get_environment("CUSTOM_RENDERER_DEFERRED") != "0";
	force_single_indirect = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_SINGLE_INDIRECT") == "1";
	force_first_instance_unavailable = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_NO_FIRST_INSTANCE") == "1";
	force_multi_draw_indirect_unavailable =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_FORCE_NO_MULTI_DRAW_INDIRECT") == "1";
	force_order_split = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_ORDER_SPLIT") == "1";
	force_unclustered_lighting = OS::get_singleton()->get_environment(
										 "CUSTOM_RENDERER_UNCLUSTERED_LIGHTING") == "1";
	forward_pbr_enabled = OS::get_singleton()->get_environment(
								  "CUSTOM_RENDERER_FORWARD_PBR") != "0";
	pcss_enabled = OS::get_singleton()->get_environment(
						   "CUSTOM_RENDERER_PCSS") == "1";
	force_batch_pipeline_failure = OS::get_singleton()->get_environment("CUSTOM_RENDERER_FORCE_BATCH_PIPELINE_FAILURE") == "1";
}

BaseColorShadingStrategy::~BaseColorShadingStrategy() {
	release();
}

void BaseColorShadingStrategy::_initialize() {
	if (initialized) {
		return;
	}
	if (!cluster_statistics_receiver.is_valid()) {
		cluster_statistics_receiver.instantiate();
		cluster_statistics_receiver->set_owner(this);
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	Error err = shader_file->parse_versions_from_text(base_color_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the custom base color shader.");

	shader = rd->shader_create_from_spirv(shader_file->get_spirv_stages(), "CustomBaseColorStrategy");
	ERR_FAIL_COND(shader.is_null());
	shader_semantic_hash = material_shader_semantic_hash(base_color_shader_glsl);

	Ref<RDShaderFile> page_shader_file;
	page_shader_file.instantiate();
	err = page_shader_file->parse_versions_from_text(page_base_color_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the material-page base color shader.");
	page_shader = rd->shader_create_from_spirv(page_shader_file->get_spirv_stages(), "CustomBaseColorPageStrategy");
	ERR_FAIL_COND(page_shader.is_null());
	page_shader_semantic_hash = material_shader_semantic_hash(page_base_color_shader_glsl);

	Ref<RDShaderFile> batch_shader_file;
	batch_shader_file.instantiate();
	err = batch_shader_file->parse_versions_from_text(batch_base_color_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the indirect batching base color shader.");
	batch_shader = rd->shader_create_from_spirv(batch_shader_file->get_spirv_stages(), "CustomBaseColorBatchStrategy");
	ERR_FAIL_COND(batch_shader.is_null());
	batch_shader_semantic_hash = material_shader_semantic_hash(batch_base_color_shader_glsl);

	Ref<RDShaderFile> forward_pbr_shader_file;
	forward_pbr_shader_file.instantiate();
	err = forward_pbr_shader_file->parse_versions_from_text(
			clustered_forward_pbr_shader_glsl);
	if (err != OK) {
		forward_pbr_shader_file->print_errors("ClusteredForwardPBR");
	}
	ERR_FAIL_COND_MSG(
			err != OK, "Unable to parse the clustered forward PBR shader.");
	forward_pbr_shader = rd->shader_create_from_spirv(
			forward_pbr_shader_file->get_spirv_stages(),
			"ClusteredForwardPBR");
	ERR_FAIL_COND(forward_pbr_shader.is_null());
	forward_pbr_shader_semantic_hash =
			material_shader_semantic_hash(clustered_forward_pbr_shader_glsl);

	bool deferred_shaders_valid = true;
	Ref<RDShaderFile> deferred_surface_shader_file;
	deferred_surface_shader_file.instantiate();
	err = deferred_surface_shader_file->parse_versions_from_text(clustered_deferred_surface_shader);
	if (err == OK) {
		deferred_surface_shader = rd->shader_create_from_spirv(
				deferred_surface_shader_file->get_spirv_stages(),
				"CustomClusteredDeferredSurface");
		deferred_surface_shader_semantic_hash =
				material_shader_semantic_hash(clustered_deferred_surface_shader);
	} else {
		deferred_shaders_valid = false;
	}

	// The scene path draws with a variant of the deferred surface shader that
	// reads the persistent record at gl_InstanceIndex. It is compiled from the
	// same source so that the shared interpolation and fragment stage cannot
	// drift apart.
	Ref<RDShaderFile> scene_surface_shader_file;
	scene_surface_shader_file.instantiate();
	// The version marker of the shared source is where the variant define has to
	// land, before any declaration of the stage.
	const String scene_surface_source =
			String(clustered_deferred_surface_shader).replace(
					"#VERSION_DEFINES", "#define GPU_SCENE_RECORDS");
	err = scene_surface_shader_file->parse_versions_from_text(scene_surface_source);
	if (err == OK) {
		scene_surface_shader = rd->shader_create_from_spirv(
				scene_surface_shader_file->get_spirv_stages(),
				"CustomClusteredDeferredSceneSurface");
		scene_surface_shader_semantic_hash =
				material_shader_semantic_hash(scene_surface_source.utf8().get_data());
	} else {
		scene_surface_shader_file->print_errors("CustomClusteredDeferredSceneSurface");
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
	deferred_visible_light_buffer = rd->storage_buffer_create(
			sizeof(uint32_t) * ClusteredDeferred::MAX_LIGHT_RECORDS);
	deferred_shadow_view_buffer = rd->storage_buffer_create(
			sizeof(ClusteredDeferred::ShadowViewRecord) *
			ClusteredDeferred::MAX_LIGHT_RECORDS * 4);
	light_record_cache.resize(ClusteredDeferred::MAX_LIGHT_RECORDS);
	light_record_last_used.resize(ClusteredDeferred::MAX_LIGHT_RECORDS);
	light_record_present.resize(ClusteredDeferred::MAX_LIGHT_RECORDS);
	light_record_valid.resize(ClusteredDeferred::MAX_LIGHT_RECORDS);
	for (uint32_t slot = ClusteredDeferred::MAX_LIGHT_RECORDS; slot > 0; slot--) {
		free_light_record_slots.push_back(slot - 1);
	}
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
		samplers[i + 6] = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(
				filter_modes[i],
				RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
		samplers_valid = samplers_valid && samplers[i + 6].is_valid();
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

	if (!clustered_light_builder) {
		clustered_light_builder = memnew(ClusteredLightBuilder);
	}
	const bool cluster_builder_valid = clustered_light_builder->initialize(
			camera_uniform_buffer, deferred_light_buffer,
			deferred_visible_light_buffer);
	initialized = shader.is_valid() && page_shader.is_valid() &&
			batch_shader.is_valid() && forward_pbr_shader.is_valid() &&
			camera_uniform_buffer.is_valid() && deferred_light_buffer.is_valid() &&
			deferred_visible_light_buffer.is_valid() &&
			deferred_shadow_view_buffer.is_valid() &&
			samplers_valid && white_texture.is_valid() &&
			cluster_builder_valid;
	deferred_enabled = deferred_enabled && deferred_shaders_valid;
	deferred_enabled = deferred_enabled && deferred_dfg_texture.is_valid() &&
			deferred_dfg_sampler.is_valid() && cluster_builder_valid;
	deferred_capable = deferred_enabled;
	if (!deferred_shaders_valid) {
		WARN_PRINT("[CustomRenderer] deferred shaders are unavailable; using the base-color path");
	}
	if (!cluster_builder_valid) {
		WARN_PRINT("[CustomRenderer] clustered light builder is unavailable; using the base-color path");
	}
	if (initialized) {
		print_line(vformat(
				"[ClusteredDeferred] shadow-filter=%s "
				"supported-types=directional,spot "
				"fallback-type=omni fallback-filter=pcf "
				"blocker-samples=%d filter-samples=9",
				pcss_enabled ? "pcss" : "pcf",
				pcss_enabled ? 9 : 0));
	}
	if (initialized && OS::get_singleton()->get_environment("CUSTOM_RENDERER_CLUSTER_SELFTEST") == "1") {
		String error;
		if (!ClusteredLightBuilder::run_self_test(error)) {
			ERR_PRINT(vformat(
					"[ClusteredDeferred] cluster self-test failed: %s", error));
		} else {
			print_line(
					"[ClusteredDeferred] orthographic, perspective, resize, and overflow self-test passed");
		}
	}
	if (initialized && !pipeline_cache) {
		pipeline_cache = memnew(CustomPipelineCache);
	}
	if (initialized && !gpu_storage) {
		gpu_storage = memnew(BatchingGPUStorage);
	}
	if (initialized && !scene_store) {
		scene_store = memnew(GPUSceneStore);
	}
	if (initialized && !scene_culling) {
		scene_culling = memnew(GPUSceneCulling);
	}
	GPUScene::active_store = scene_store;
	GPUScene::active_culling = scene_culling;
	// The gate is on unless the variable switches it off. Acceptance of the image
	// comparison is still open, so the off switch stays documented and tested.
	scene_gpu_requested =
			OS::get_singleton()->get_environment("CUSTOM_RENDERER_GPU_SCENE") != "0";
	const String scene_capacity_value =
			OS::get_singleton()->get_environment("CUSTOM_RENDERER_GPU_SCENE_CAPACITY");
	if (scene_capacity_value.is_valid_int()) {
		scene_record_capacity = uint32_t(
				CLAMP(scene_capacity_value.to_int(), 0,
						int(GPUSceneStore::MAX_RECORD_CAPACITY)));
	}
	const String scene_budget_value =
			OS::get_singleton()->get_environment("CUSTOM_RENDERER_GPU_SCENE_BUDGET");
	if (scene_budget_value.is_valid_int()) {
		scene_working_set_budget =
				uint64_t(MAX(scene_budget_value.to_int(), 0));
	}
	// The drawn record counts are read back only while statistics are captured,
	// because the readback stalls the device for the frame it completes in.
	scene_statistics_enabled = OS::get_singleton()->get_environment(
									   "CUSTOM_RENDERER_GPU_SCENE_STATISTICS") == "1";
	// The self-test compares, on every frame, the commands the CPU expects for the
	// visible entries with the commands the pass actually wrote.
	scene_selftest_enabled = OS::get_singleton()->get_environment(
									 "CUSTOM_RENDERER_GPU_SCENE_SELFTEST") == "1";
	if (!scene_count_receiver.is_valid()) {
		scene_count_receiver.instantiate();
		scene_count_receiver->set_owner(this);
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
	if (initialized && OS::get_singleton()->get_environment("CUSTOM_RENDERER_SCENE_CULLING_SELFTEST") == "1") {
		String error;
		if (!GPUSceneStore::run_self_test(error)) {
			ERR_PRINT(vformat("[GPUSceneStore] self-test failed: %s", error));
		} else {
			print_line("[GPUSceneStore] frame-slot record sync and range reuse self-test passed");
		}
		if (!GPUSceneCulling::run_self_test(error)) {
			ERR_PRINT(vformat("[GPUSceneCulling] self-test failed: %s", error));
		} else {
			print_line("[GPUSceneCulling] group table and command generation self-test passed");
		}
	}
}

RID BaseColorShadingStrategy::_get_texture_uniform_set(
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

RID BaseColorShadingStrategy::_get_deferred_page_uniform_set(uint32_t p_frame_slot) {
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

RID BaseColorShadingStrategy::_get_scene_uniform_set(uint32_t p_frame_slot) {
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

bool BaseColorShadingStrategy::_ensure_scene_pipelines(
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
				5);
		scene_group_pipelines[cull_class] = pipeline_cache->get_pipeline(
				identity, RSE::PIPELINE_SOURCE_DRAW);
		if (scene_group_pipelines[cull_class].is_null()) {
			scene_group_pipeline_format = RD::INVALID_FORMAT_ID;
			return false;
		}
	}
	scene_group_pipeline_format = p_framebuffer_format;
	scene_group_pipeline_vertex_format = uint64_t(p_vertex_format);
	return true;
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

RID BaseColorShadingStrategy::_get_forward_pbr_uniform_set(
		uint32_t p_frame_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_COND_V(
			p_frame_slot >= GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID());
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	const uint32_t page_count = material_page_pool->get_page_count();
	const uint32_t generation = clustered_light_builder
			? clustered_light_builder->get_resource_generation()
			: UINT32_MAX;
	const RID directional_shadow_texture = light_storage
			? light_storage->directional_shadow_get_texture()
			: RID();
	const RID positional_shadow_texture =
			deferred_positional_shadow_texture;
	if (forward_pbr_uniform_sets[p_frame_slot].is_valid() &&
			forward_pbr_uniform_set_page_counts[p_frame_slot] == page_count &&
			forward_pbr_uniform_set_generations[p_frame_slot] == generation &&
			forward_pbr_directional_shadows[p_frame_slot] ==
					directional_shadow_texture &&
			forward_pbr_positional_shadows[p_frame_slot] ==
					positional_shadow_texture &&
			rd->uniform_set_is_valid(
					forward_pbr_uniform_sets[p_frame_slot])) {
		return forward_pbr_uniform_sets[p_frame_slot];
	}
	if (forward_pbr_uniform_sets[p_frame_slot].is_valid() &&
			rd->uniform_set_is_valid(
					forward_pbr_uniform_sets[p_frame_slot])) {
		rd->free_rid(forward_pbr_uniform_sets[p_frame_slot]);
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
	forward_pbr_uniform_sets[p_frame_slot] = rd->uniform_set_create(
			uniforms, forward_pbr_shader, 0);
	forward_pbr_uniform_set_page_counts[p_frame_slot] = page_count;
	forward_pbr_uniform_set_generations[p_frame_slot] = generation;
	forward_pbr_directional_shadows[p_frame_slot] =
			directional_shadow_texture;
	forward_pbr_positional_shadows[p_frame_slot] =
			positional_shadow_texture;
	return forward_pbr_uniform_sets[p_frame_slot];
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
		uint32_t p_color_attachment_count,
		uint32_t p_blend_mode,
		bool p_depth_test,
		bool p_depth_write) const {
	CustomPipelineCache::Identity identity;
	identity.shader = p_shader;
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

bool BaseColorShadingStrategy::_get_material_bool_param(
		RID p_material,
		const StringName &p_name,
		bool p_default) const {
	if (p_material.is_null()) {
		return p_default;
	}
	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(
			p_material, p_name);
	if (value.get_type() == Variant::BOOL) {
		return value;
	}
	if (value.get_type() == Variant::INT) {
		return int(value) != 0;
	}
	return p_default;
}

uint32_t BaseColorShadingStrategy::_get_material_texture_channel(
		RID p_material,
		const StringName &p_channel_name,
		const StringName &p_texture_name) const {
	if (p_material.is_null()) {
		return 0;
	}
	RendererRD::MaterialStorage *material_storage =
			RendererRD::MaterialStorage::get_singleton();
	if (p_texture_name == SNAME("texture_roughness")) {
		const uint32_t texture_channel =
				material_storage->material_get_texture_channel(
						p_material, p_texture_name);
		if (texture_channel <= 4) {
			return texture_channel;
		}
	}
	const Variant value = material_storage->material_get_param(
			p_material, p_channel_name);
	if (value.get_type() == Variant::INT) {
		return uint32_t(CLAMP(int(value), 0, 4));
	}
	if (value.get_type() == Variant::VECTOR4) {
		const Vector4 mask = value;
		const float components[4] = { mask.x, mask.y, mask.z, mask.w };
		uint32_t selected = 0;
		for (uint32_t channel = 1; channel < 4; channel++) {
			if (components[channel] > components[selected]) {
				selected = channel;
			}
		}
		if (components[selected] >= 0.999f) {
			return selected;
		}
		for (uint32_t channel = 0; channel < 4; channel++) {
			if (components[channel] > 0.0001f) {
				return 4;
			}
		}
	}

	const uint32_t texture_channel =
			material_storage->material_get_texture_channel(
					p_material, p_texture_name);
	return texture_channel <= 4 ? texture_channel : 0;
}

RID BaseColorShadingStrategy::_get_material_texture(
		RID p_material,
		const StringName &p_name,
		bool p_srgb,
		uint64_t *r_revision,
		bool *r_render_target) const {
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

bool BaseColorShadingStrategy::_material_textures_changed(
		RID p_material,
		const MaterialResolution &p_resolution) const {
	if (RendererRD::MaterialStorage::get_singleton()->material_is_standard_shader(
				p_material) != p_resolution.standard_shader_compatible) {
		return true;
	}
	uint64_t revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_albedo"), true, &revision) !=
					p_resolution.texture ||
			revision != p_resolution.texture_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_normal"), false, &revision) !=
					p_resolution.normal_texture ||
			revision != p_resolution.normal_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_roughness"), false, &revision) !=
					p_resolution.roughness_texture ||
			revision != p_resolution.roughness_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_metallic"), false, &revision) !=
					p_resolution.metallic_texture ||
			revision != p_resolution.metallic_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_emission"), true, &revision) !=
					p_resolution.emission_texture ||
			revision != p_resolution.emission_revision) {
		return true;
	}
	revision = 0;
	return _get_material_texture(
				   p_material, SNAME("texture_ambient_occlusion"), false, &revision) !=
			p_resolution.ao_texture ||
			revision != p_resolution.ao_revision;
}

void BaseColorShadingStrategy::_set_material_texture_placement(
		GPUBatching::MaterialRecord &r_record,
		uint32_t p_channel,
		const BatchingMaterialPagePool::Placement &p_placement) const {
	const uint32_t channel_in_word =
			p_channel % GPUBatching::MATERIAL_TEXTURE_PLACEMENTS_PER_WORD;
	const uint32_t shift =
			channel_in_word * GPUBatching::MATERIAL_TEXTURE_PLACEMENT_BITS;
	uint32_t &word =
			p_channel < GPUBatching::MATERIAL_TEXTURE_PLACEMENTS_PER_WORD
			? r_record.texture_placements_low
			: r_record.texture_placements_high;
	const uint32_t packed =
			(p_placement.page & GPUBatching::MATERIAL_TEXTURE_PAGE_MASK) |
			((p_placement.layer & 0x1FU) << GPUBatching::MATERIAL_TEXTURE_LAYER_SHIFT);
	word = (word & ~(GPUBatching::MATERIAL_TEXTURE_PLACEMENT_MASK << shift)) |
			((packed & GPUBatching::MATERIAL_TEXTURE_PLACEMENT_MASK) << shift);
}

GPUBatching::MaterialRecord BaseColorShadingStrategy::_build_material_record(
		const MaterialResolution &p_resolution, float p_alpha) const {
	// Value-initialized so that the padding bytes are stable for the comparison
	// that decides whether a material record has to be written again.
	GPUBatching::MaterialRecord record = {};
	record.albedo[0] = p_resolution.albedo.r;
	record.albedo[1] = p_resolution.albedo.g;
	record.albedo[2] = p_resolution.albedo.b;
	record.albedo[3] = p_alpha;
	record.texture_placements_low = 0;
	record.texture_placements_high = 0;
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_ALBEDO, p_resolution.page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_NORMAL, p_resolution.normal_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_ROUGHNESS, p_resolution.roughness_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_METALLIC, p_resolution.metallic_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_AO, p_resolution.ao_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_EMISSION, p_resolution.emission_page);
	record.flags = p_resolution.material_flags;
	record.emission[0] = p_resolution.emission.r;
	record.emission[1] = p_resolution.emission.g;
	record.emission[2] = p_resolution.emission.b;
	record.emission[3] = p_resolution.specular;
	record.roughness = p_resolution.roughness;
	record.metallic = p_resolution.metallic;
	record.ao = p_resolution.ao;
	record.alpha_scissor_threshold = p_resolution.alpha_scissor_threshold;
	record.padding = 0;
	record.uv1_scale[0] = p_resolution.uv1_scale.x;
	record.uv1_scale[1] = p_resolution.uv1_scale.y;
	record.uv1_scale[2] = 0.0f;
	record.uv1_scale[3] = 0.0f;
	record.uv1_offset[0] = p_resolution.uv1_offset.x;
	record.uv1_offset[1] = p_resolution.uv1_offset.y;
	record.uv1_offset[2] = 0.0f;
	record.uv1_offset[3] = 0.0f;
	return record;
}

uint32_t BaseColorShadingStrategy::_scene_cull_class(RD::PolygonCullMode p_cull_mode) {
	switch (p_cull_mode) {
		case RD::POLYGON_CULL_FRONT:
			return GPUScene::CULL_CLASS_FRONT;
		case RD::POLYGON_CULL_DISABLED:
			return GPUScene::CULL_CLASS_DISABLED;
		default:
			return GPUScene::CULL_CLASS_BACK;
	}
}

void BaseColorShadingStrategy::_consume_scene_releases() {
	if (!geometry_pool) {
		return;
	}
	const uint64_t serial = geometry_pool->get_release_serial();
	if (serial == scene_release_serial_seen) {
		return;
	}
	const uint64_t first_serial = geometry_pool->get_recent_release_first_serial();
	const Vector<BatchingGeometryPool::ReleasedRange> &releases =
			geometry_pool->get_recent_releases();
	if (scene_release_serial_seen < first_serial) {
		// The window of the pool moved past the last consumed entry, so the
		// released meshes are unknown. Every registration is dropped instead of
		// keeping records that may point into a reused range.
		scene_release_epoch++;
		scene_released_range_count += uint32_t(serial - scene_release_serial_seen);
		scene_release_serial_seen = serial;
		return;
	}
	for (uint64_t entry_serial = scene_release_serial_seen; entry_serial < serial;
			entry_serial++) {
		const int index = int(entry_serial - first_serial);
		if (index < 0 || index >= releases.size()) {
			break;
		}
		scene_mesh_release_serial.insert(releases[index].mesh_id, entry_serial + 1);
		scene_released_range_count++;
	}
	scene_release_serial_seen = serial;
}

void BaseColorShadingStrategy::_rewrite_scene_material_index(
		uint32_t p_previous, uint32_t p_current) {
	if (!scene_store || p_previous == BatchingGPUStorage::INVALID_RECORD_INDEX ||
			p_previous == p_current) {
		return;
	}
	const uint32_t capacity = scene_store->get_capacity();
	for (uint32_t index = 0; index < capacity; index++) {
		if (!scene_store->is_record_allocated(index)) {
			continue;
		}
		const GPUScene::SceneRecord *existing = scene_store->get_record(index);
		if (!existing || existing->material_index != p_previous) {
			continue;
		}
		GPUScene::SceneRecord record = *existing;
		record.material_index = p_current;
		scene_store->write_record(index, record);
	}
}

void BaseColorShadingStrategy::_refresh_scene_materials() {
	if (!scene_store || !gpu_storage || scene_materials.is_empty()) {
		return;
	}
	scene_material_frame++;
	for (KeyValue<BatchingGPUStorage::MaterialKey, SceneMaterialEntry> &iteration :
			scene_materials) {
		const BatchingGPUStorage::MaterialKey &key = iteration.key;
		SceneMaterialEntry &material_entry = iteration.value;
		if (material_entry.last_refreshed_frame == scene_material_frame) {
			continue;
		}
		material_entry.last_refreshed_frame = scene_material_frame;

		// Every entry is visited, including the entries of instances that are not
		// visible in this frame: BatchingGPUStorage recycles a material index that
		// was not written for FRAMES_IN_FLIGHT frames, and a record would then
		// point at the material of another surface.
		const MaterialResolution &resolution = _resolve_material(key.material);
		if (!resolution.deferred_compatible || !resolution.deferred_textures_paged) {
			continue;
		}
		float alpha = 0.0f;
		memcpy(&alpha, &key.alpha_bits, sizeof(float));
		const GPUBatching::MaterialRecord record =
				_build_material_record(resolution, alpha);

		uint32_t index = gpu_storage->get_frame_material_index(key);
		if (index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
			index = gpu_storage->write_material(key, record);
		} else if (memcmp(&record, &material_entry.record,
						   sizeof(GPUBatching::MaterialRecord)) != 0) {
			index = gpu_storage->write_material_forced(key, record);
		}
		if (index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
			continue;
		}
		if (index != material_entry.material_index) {
			if (material_entry.material_index !=
					BatchingGPUStorage::INVALID_RECORD_INDEX) {
				scene_material_keys_by_index.erase(material_entry.material_index);
			}
			_rewrite_scene_material_index(material_entry.material_index, index);
			scene_material_keys_by_index.insert(index, key);
			material_entry.material_index = index;
		}
		material_entry.record = record;
	}
}

uint64_t BaseColorShadingStrategy::_scene_working_set_bytes(
		uint32_t p_records, uint32_t p_groups) const {
	// One record buffer and one command per record per slot, one entry per
	// record, and one count plus one table pair per group.
	const uint64_t per_slot = uint64_t(p_records) * sizeof(GPUScene::SceneRecord) +
			uint64_t(p_records) * sizeof(GPUBatching::IndirectIndexedCommand) +
			uint64_t(p_records) * sizeof(GPUScene::VisibleInstance) +
			uint64_t(p_groups) * sizeof(uint32_t) * 3;
	return per_slot * GPUBatching::Budgets::FRAMES_IN_FLIGHT;
}

void BaseColorShadingStrategy::_withdraw_ineligible_scene_materials() {
	if (scene_materials.is_empty() || !scene_store) {
		return;
	}
	scene_material_withdrawals = 0;
	for (KeyValue<BatchingGPUStorage::MaterialKey, SceneMaterialEntry> &iteration :
			scene_materials) {
		SceneMaterialEntry &material_entry = iteration.value;
		if (material_entry.material_index ==
				BatchingGPUStorage::INVALID_RECORD_INDEX) {
			continue;
		}
		const MaterialResolution &resolution =
				_resolve_material(iteration.key.material);
		if (resolution.deferred_compatible &&
				resolution.deferred_textures_paged && !resolution.transparent) {
			continue;
		}
		// Dropping the index makes the scan of this same frame reject the records
		// that reference it, so the surfaces fall back to the CPU path immediately
		// instead of drawing in the opaque pass with a recycled material.
		scene_material_keys_by_index.erase(material_entry.material_index);
		material_entry.material_index = BatchingGPUStorage::INVALID_RECORD_INDEX;
		material_entry.record = GPUBatching::MaterialRecord();
		scene_material_withdrawals++;
	}
}

bool BaseColorShadingStrategy::_scene_gpu_gate() {
	scene_gate_reason = "active";
	scene_gate_reason_code = 0;
	if (!scene_gpu_requested) {
		scene_gate_reason = "switched off";
	scene_gate_reason_code = 1;
		return false;
	}
	if (!deferred_active) {
		scene_gate_reason = "deferred path inactive";
	scene_gate_reason_code = 2;
		return false;
	}
	if (force_first_instance_unavailable) {
		scene_gate_reason = "first instance unsupported";
	scene_gate_reason_code = 3;
		return false;
	}
	// Editor viewports churn registrations and keep the overlay layer on its
	// own path, so the GPU path is limited to game processes.
	if (Engine::get_singleton()->is_editor_hint()) {
		scene_gate_reason = "editor viewport";
	scene_gate_reason_code = 4;
		return false;
	}
	if (!geometry_pool || !gpu_storage || !scene_store || !scene_culling) {
		scene_gate_reason = "buffers missing";
	scene_gate_reason_code = 5;
		return false;
	}
	// A finite retention releases the pooled range of a registered surface that
	// nothing touches, which the records cannot observe.
	if (geometry_pool->get_retention_frames() != UINT32_MAX) {
		scene_gate_reason = "geometry pool retention is finite";
	scene_gate_reason_code = 6;
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	// Every group draws with a device written count above one and the whole
	// command buffer is issued as one multi draw.
	const bool multi_draw_available =
			!force_multi_draw_indirect_unavailable && rd &&
			rd->has_feature(RenderingDevice::SUPPORTS_MULTI_DRAW_INDIRECT);
	if (!rd || !rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_COUNT) ||
			!rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) ||
			!multi_draw_available) {
		scene_gate_reason = "device features missing";
		scene_gate_reason_code = 7;
		return false;
	}
	if (!scene_surface_shader.is_valid()) {
		scene_gate_reason = "scene shader variant missing";
	scene_gate_reason_code = 8;
		return false;
	}
	if (scene_record_capacity == 0) {
		scene_gate_reason = "record capacity is zero";
	scene_gate_reason_code = 9;
		return false;
	}
	const uint32_t pages = MAX(1u, geometry_pool->get_page_count());
	scene_working_set_bytes = _scene_working_set_bytes(
			scene_record_capacity, pages * GPUScene::CULL_CLASS_COUNT);
	if (scene_working_set_bytes > scene_working_set_budget) {
		scene_gate_reason = "working set exceeds the budget";
	scene_gate_reason_code = 10;
		return false;
	}
	return true;
}

void BaseColorShadingStrategy::_release_scene_registration(
		CustomGeometryInstance *p_instance) {
	CustomGeometryInstance::SceneRegistration &registration =
			p_instance->get_scene_registration();
	if (!registration.valid) {
		return;
	}
	if (scene_culling) {
		for (uint32_t position = 0;
				position < uint32_t(registration.group_indices.size()); position++) {
			scene_culling->remove_group_records(
					registration.group_indices[position],
					registration.group_counts[position]);
		}
	}
	if (scene_store &&
			registration.first_record != GPUSceneStore::INVALID_RECORD_INDEX) {
		for (uint32_t offset = 0; offset < registration.record_count; offset++) {
			const GPUScene::SceneRecord *record =
					scene_store->get_record(registration.first_record + offset);
			if (!record) {
				continue;
			}
			HashMap<uint32_t, BatchingGPUStorage::MaterialKey>::Iterator key =
					scene_material_keys_by_index.find(record->material_index);
			if (key == scene_material_keys_by_index.end()) {
				continue;
			}
			HashMap<BatchingGPUStorage::MaterialKey, SceneMaterialEntry,
					BatchingGPUStorage::MaterialKey>::Iterator entry =
					scene_materials.find(key->value);
			if (entry == scene_materials.end()) {
				continue;
			}
			if (entry->value.reference_count > 1) {
				entry->value.reference_count--;
			} else {
				scene_material_keys_by_index.remove(key);
				scene_materials.remove(entry);
			}
		}
		scene_store->free_records(registration.first_record, registration.record_count);
	}
	registration = CustomGeometryInstance::SceneRegistration();
	scene_live_instances = scene_live_instances > 0 ? scene_live_instances - 1 : 0;
}

bool BaseColorShadingStrategy::_validate_scene_registration(
		CustomGeometryInstance *p_instance, uint64_t p_mesh_revision,
		const RID *p_mesh_materials, uint32_t p_surface_count) {
	CustomGeometryInstance::SceneRegistration &registration =
			p_instance->get_scene_registration();
	if (!registration.valid || !p_instance->data) {
		return false;
	}

	const uint32_t change_mask = p_instance->take_scene_change_mask();
	if ((change_mask & (CustomGeometryInstance::SCENE_CHANGE_SKELETON |
							   CustomGeometryInstance::SCENE_CHANGE_MATERIAL_OVERRIDE |
							   CustomGeometryInstance::SCENE_CHANGE_MATERIAL_OVERLAY |
							   CustomGeometryInstance::SCENE_CHANGE_SURFACE_MATERIALS)) != 0) {
		return false;
	}
	if (registration.mesh_id != p_instance->data->base.get_id() ||
			registration.mesh_revision != p_mesh_revision) {
		return false;
	}
	// The pool releases a range when the generation of its surface changes, which
	// the mesh revision does not report.
	if (registration.release_epoch != scene_release_epoch) {
		return false;
	}
	const HashMap<uint64_t, uint64_t>::ConstIterator release_entry =
			scene_mesh_release_serial.find(registration.mesh_id);
	if (release_entry != scene_mesh_release_serial.end() &&
			release_entry->value > registration.mesh_release_serial) {
		return false;
	}
	// A material that left the opaque paged path drops its index from the set
	// before the scan, so the records of this registration no longer own one.
	// The check only runs in a frame that withdrew something: otherwise the set
	// is the one the records were built against.
	if (scene_material_withdrawals > 0) {
		if (!scene_store) {
			return false;
		}
		for (uint32_t offset = 0; offset < registration.record_count; offset++) {
			const GPUScene::SceneRecord *existing =
					scene_store->get_record(registration.first_record + offset);
			if (!existing ||
					!scene_material_keys_by_index.has(existing->material_index)) {
				return false;
			}
		}
	}
	// mesh_surface_set_material() does not notify the instance, so compare the
	// material sum of the covered surfaces against the one at registration. The
	// array comes from the scan, so this costs one loop and no engine call.
	const uint32_t covered_surfaces =
			MIN(uint32_t(registration.surface_covered.size()), p_surface_count);
	uint64_t surface_material_sum = 0;
	for (uint32_t surface = 0; surface < covered_surfaces; surface++) {
		if (!registration.surface_covered[surface]) {
			continue;
		}
		surface_material_sum += p_mesh_materials[surface].get_id();
	}
	if (surface_material_sum != registration.surface_material_sum) {
		return false;
	}
	uint32_t alpha_bits = 0;
	uint32_t stored_alpha_bits = 0;
	memcpy(&alpha_bits, &p_instance->force_alpha, sizeof(float));
	memcpy(&stored_alpha_bits, &registration.force_alpha, sizeof(float));
	if (alpha_bits != stored_alpha_bits) {
		return false;
	}

	if ((change_mask & CustomGeometryInstance::SCENE_CHANGE_TRANSFORM) != 0) {
		if (!scene_store) {
			return false;
		}
		for (uint32_t offset = 0; offset < registration.record_count; offset++) {
			const GPUScene::SceneRecord *existing =
					scene_store->get_record(registration.first_record + offset);
			if (!existing) {
				return false;
			}
			GPUScene::SceneRecord record = *existing;
			store_affine_transform(p_instance->transform, record.transform_0);
			scene_store->write_record(registration.first_record + offset, record);
		}
	}
	return true;
}

bool BaseColorShadingStrategy::_register_scene_instance(
		CustomGeometryInstance *p_instance,
		uint64_t p_mesh_revision,
		const Vector<uint8_t> &p_surface_covered,
		const Vector<GPUScene::SceneRecord> &p_records,
		const Vector<BatchingGPUStorage::MaterialKey> &p_keys,
		const Vector<GPUBatching::MaterialRecord> &p_material_records,
		uint32_t &r_first_record) {
	r_first_record = GPUSceneStore::INVALID_RECORD_INDEX;
	if (!scene_store || !scene_culling || !gpu_storage || !p_instance->data ||
			p_records.is_empty() || p_keys.size() != p_records.size() ||
			p_material_records.size() != p_records.size() ||
			p_surface_covered.is_empty()) {
		return false;
	}

	uint32_t first_record = GPUSceneStore::INVALID_RECORD_INDEX;
	if (!scene_store->allocate_records(p_records.size(), first_record)) {
		scene_overflow_count++;
		return false;
	}

	CustomGeometryInstance::SceneRegistration &registration =
			p_instance->get_scene_registration();
	registration.group_indices.clear();
	registration.group_counts.clear();

	for (uint32_t index = 0; index < uint32_t(p_records.size()); index++) {
		const BatchingGPUStorage::MaterialKey &key = p_keys[index];
		HashMap<BatchingGPUStorage::MaterialKey, SceneMaterialEntry,
				BatchingGPUStorage::MaterialKey>::Iterator entry =
				scene_materials.find(key);
		if (entry == scene_materials.end()) {
			const uint32_t material_index = gpu_storage->write_material(
					key, p_material_records[index]);
			if (material_index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
				scene_store->free_records(first_record, p_records.size());
				scene_overflow_count++;
				return false;
			}
			SceneMaterialEntry created;
			created.material_index = material_index;
			created.record = p_material_records[index];
			created.reference_count = 1;
			scene_materials.insert(key, created);
			scene_material_keys_by_index.insert(material_index, key);
			entry = scene_materials.find(key);
		} else {
			entry->value.reference_count++;
		}

		GPUScene::SceneRecord record = p_records[index];
		record.material_index = entry->value.material_index;
		scene_store->write_record(first_record + index, record);

		const uint32_t group = record.geometry_page * GPUScene::CULL_CLASS_COUNT +
				record.cull_class;
		bool group_found = false;
		for (uint32_t position = 0;
				position < uint32_t(registration.group_indices.size()); position++) {
			if (registration.group_indices[position] == group) {
				registration.group_counts.write[position] += 1;
				group_found = true;
				break;
			}
		}
		if (!group_found) {
			registration.group_indices.push_back(group);
			registration.group_counts.push_back(1);
		}
	}
	for (uint32_t position = 0;
			position < uint32_t(registration.group_indices.size()); position++) {
		scene_culling->add_group_records(
				registration.group_indices[position],
				registration.group_counts[position]);
	}

	uint64_t surface_material_sum = 0;
	if (RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton()) {
		const RID registered_mesh = p_instance->data->base;
		for (uint32_t surface = 0;
				surface < uint32_t(p_surface_covered.size()); surface++) {
			if (!p_surface_covered[surface]) {
				continue;
			}
			surface_material_sum +=
					mesh_storage->mesh_surface_get_material(registered_mesh, surface)
							.get_id();
		}
	}
	registration.surface_material_sum = surface_material_sum;
	registration.valid = true;
	registration.first_record = first_record;
	registration.record_count = p_records.size();
	registration.mesh_id = p_instance->data->base.get_id();
	registration.mesh_revision = p_mesh_revision;
	registration.release_epoch = scene_release_epoch;
	const HashMap<uint64_t, uint64_t>::ConstIterator release_entry =
			scene_mesh_release_serial.find(registration.mesh_id);
	registration.mesh_release_serial = release_entry != scene_mesh_release_serial.end()
			? release_entry->value
			: 0;
	registration.force_alpha = p_instance->force_alpha;
	registration.surface_covered = p_surface_covered;
	p_instance->take_scene_change_mask();
	scene_registered_instances++;
	scene_live_instances++;
	scene_registered_records += p_records.size();
	r_first_record = first_record;
	return true;
}

const BaseColorShadingStrategy::MaterialResolution &BaseColorShadingStrategy::_resolve_material(RID p_material) {
	HashMap<RID, MaterialResolution>::Iterator existing = material_resolutions.find(p_material);
	if (existing != material_resolutions.end()) {
		existing->value.last_used_frame = material_resolution_frame;
		if (existing->value.last_resolved_frame ==
				material_resolution_frame) {
			return existing->value;
		}
	}
	const uint64_t material_revision =
			RendererRD::MaterialStorage::get_singleton()->material_get_version(p_material);
	if (existing != material_resolutions.end()) {
		if (existing->value.material_revision == material_revision) {
			if (existing->value.revision_check_serial ==
					material_resolution_check_serial) {
				existing->value.last_resolved_frame =
						material_resolution_frame;
				return existing->value;
			}
			if (!_material_textures_changed(p_material, existing->value)) {
				existing->value.revision_check_serial =
						material_resolution_check_serial;
				existing->value.last_resolved_frame =
						material_resolution_frame;
				return existing->value;
			}
		}
		material_resolutions.remove(existing);
	}

	MaterialResolution resolution;
	resolution.last_used_frame = material_resolution_frame;
	resolution.last_resolved_frame = material_resolution_frame;
	resolution.material_revision = material_revision;
	resolution.revision_check_serial = material_resolution_check_serial;
	resolution.albedo =
			_get_material_color(p_material).srgb_to_linear();
	Variant albedo_value = p_material.is_null()
			? Variant()
			: RendererRD::MaterialStorage::get_singleton()->material_get_param(
					  p_material, SNAME("albedo"));
	if (albedo_value.get_type() != Variant::COLOR) {
		const Color albedo_color = _get_material_color_param(
				p_material, SNAME("albedo_color"), resolution.albedo);
		resolution.albedo = albedo_color.srgb_to_linear();
	}
	resolution.emission = _get_material_color_param(
			p_material,
			SNAME("emission"),
			Color(0.0f, 0.0f, 0.0f, 1.0f))
								  .srgb_to_linear();
	const float emission_energy = _get_material_float_param(
			p_material, SNAME("emission_energy_multiplier"), 1.0f);
	resolution.emission.r *= emission_energy;
	resolution.emission.g *= emission_energy;
	resolution.emission.b *= emission_energy;
	bool normal_is_render_target = false;
	bool roughness_is_render_target = false;
	bool metallic_is_render_target = false;
	bool emission_is_render_target = false;
	bool ao_is_render_target = false;
	resolution.texture = _get_material_texture(
			p_material, SNAME("texture_albedo"),
			true,
			&resolution.texture_revision, &resolution.texture_is_render_target);
	resolution.normal_texture = _get_material_texture(
			p_material, SNAME("texture_normal"), false,
			&resolution.normal_revision, &normal_is_render_target);
	resolution.roughness_texture = _get_material_texture(
			p_material, SNAME("texture_roughness"), false,
			&resolution.roughness_revision, &roughness_is_render_target);
	resolution.metallic_texture = _get_material_texture(
			p_material, SNAME("texture_metallic"), false,
			&resolution.metallic_revision, &metallic_is_render_target);
	resolution.emission_texture = _get_material_texture(
			p_material, SNAME("texture_emission"), true,
			&resolution.emission_revision, &emission_is_render_target);
	resolution.ao_texture = _get_material_texture(
			p_material, SNAME("texture_ambient_occlusion"), false,
			&resolution.ao_revision, &ao_is_render_target);
	resolution.material_id = _get_material_id(p_material);
	resolution.sampler_class = CLAMP(
			RendererRD::MaterialStorage::get_singleton()->material_get_sampler_class(
					p_material),
			0U, SAMPLER_CLASS_COUNT - 1);
	resolution.roughness = CLAMP(
			_get_material_float_param(p_material, SNAME("roughness"), 1.0f),
			0.04f, 1.0f);
	resolution.metallic = CLAMP(
			_get_material_float_param(p_material, SNAME("metallic"), 0.0f),
			0.0f, 1.0f);
	resolution.blend_mode = RendererRD::MaterialStorage::get_singleton()
									->material_get_standard_blend_mode(p_material);
	resolution.render_priority =
			RendererRD::MaterialStorage::get_singleton()
					->material_get_render_priority(p_material);
	const String material_shader_code =
			RendererRD::MaterialStorage::get_singleton()
					->material_get_shader_code(p_material);
	if (RendererRD::MaterialStorage::get_singleton()
					->material_is_standard_shader(p_material)) {
		if (!material_shader_code.contains("Emission: Enabled")) {
			resolution.emission = Color(0.0f, 0.0f, 0.0f, 1.0f);
			resolution.emission_texture = RID();
		}
		if (!material_shader_code.contains("Normal Map: Enabled")) {
			resolution.normal_texture = RID();
		}
		if (!material_shader_code.contains(
					"Ambient Occlusion: Enabled")) {
			resolution.ao_texture = RID();
		}
	}
	const int billboard_mode = int(_get_material_float_param(
			p_material, SNAME("params_billboard_mode"),
			_get_material_float_param(
					p_material, SNAME("billboard_mode"), 0.0f)));
	resolution.unshaded = material_shader_code.contains("unshaded");
	resolution.depth_test = !material_shader_code.contains(
			"depth_test_disabled");
	resolution.depth_write =
			resolution.depth_test &&
			!material_shader_code.contains("depth_draw_never");
	resolution.use_vertex_color =
			material_shader_code.contains(
					"Vertex Color Use as Albedo: Enabled");
	resolution.vertex_color_srgb =
			material_shader_code.contains(
					"Vertex Color is sRGB: Enabled");
	resolution.use_point_size =
			material_shader_code.contains("Use Point Size: Enabled");
	resolution.point_size = MAX(
			_get_material_float_param(
					p_material,
					SNAME("params_point_size"),
					_get_material_float_param(
							p_material, SNAME("point_size"), 1.0f)),
			1.0f);
	resolution.billboard = billboard_mode != 0;
	resolution.fixed_size =
			material_shader_code.contains("Fixed Size: Enabled");
	resolution.overlay_flags = 0;
	resolution.overlay_flags |= resolution.use_vertex_color
			? OVERLAY_FLAG_VERTEX_COLOR
			: 0;
	resolution.overlay_flags |= resolution.vertex_color_srgb
			? OVERLAY_FLAG_SRGB_VERTEX_COLOR
			: 0;
	resolution.overlay_flags |= resolution.use_point_size
			? OVERLAY_FLAG_POINT_SIZE
			: 0;
	resolution.overlay_flags |= resolution.billboard
			? OVERLAY_FLAG_BILLBOARD
			: 0;
	resolution.overlay_flags |= resolution.fixed_size
			? OVERLAY_FLAG_FIXED_SIZE
			: 0;
	resolution.specular = CLAMP(
			_get_material_float_param(
					p_material, SNAME("specular"), 0.5f),
			0.0f, 1.0f);
	resolution.ao = 1.0f;
	resolution.alpha_scissor_threshold = 0.0f;
	// The cull mode is a fixed pipeline state of the standard material, not a
	// shader uniform, and its enum is not the BaseMaterial3D property order:
	// RSE::CullMode is disabled/front/back. Reading the parameter returned NIL
	// and every surface ended up back face culled.
	const RSE::CullMode cull_mode =
			p_material.is_valid()
			? RendererRD::MaterialStorage::get_singleton()
					->material_get_cull_mode(p_material)
			: RSE::CULL_MODE_BACK;
	resolution.cull_mode = cull_mode == RSE::CULL_MODE_DISABLED
			? RD::POLYGON_CULL_DISABLED
			: cull_mode == RSE::CULL_MODE_FRONT
			? RD::POLYGON_CULL_FRONT
			: RD::POLYGON_CULL_BACK;
	resolution.material_flags = resolution.texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_ALBEDO_TEXTURE
			: 0;
	resolution.material_flags |= resolution.normal_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_NORMAL_TEXTURE
			: 0;
	resolution.material_flags |= cull_mode == RSE::CULL_MODE_DISABLED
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
			material_shader_code.contains("Emission Operator: Multiply")
			? GPUBatching::MATERIAL_FLAG_EMISSION_OP_MULTIPLY
			: 0;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material,
					 SNAME("metallic_texture_channel"),
					 SNAME("texture_metallic")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_METALLIC_CHANNEL_SHIFT;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material,
					 SNAME("roughness_texture_channel"),
					 SNAME("texture_roughness")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_ROUGHNESS_CHANNEL_SHIFT;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material,
					 SNAME("ao_texture_channel"),
					 SNAME("texture_ambient_occlusion")) &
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
	resolution.uv1_scale = Vector2(uv1_scale.x, uv1_scale.y);
	resolution.uv1_offset = Vector2(uv1_offset.x, uv1_offset.y);
	resolution.standard_shader_compatible =
			RendererRD::MaterialStorage::get_singleton()->material_is_standard_shader(
					p_material);
	resolution.deferred_parameter_compatible =
			RendererRD::MaterialStorage::get_singleton()
					->material_is_standard_shader_deferred_compatible(p_material);
	resolution.deferred_compatible =
			resolution.standard_shader_compatible &&
			resolution.deferred_parameter_compatible;
	if (!resolution.standard_shader_compatible) {
		resolution.use_vertex_color =
				resolution.use_vertex_color ||
				material_shader_code.contains("COLOR.");
		resolution.vertex_color_srgb =
				resolution.vertex_color_srgb ||
				material_shader_code.contains("OUTPUT_IS_SRGB");
		resolution.overlay_flags |= resolution.use_vertex_color
				? OVERLAY_FLAG_VERTEX_COLOR
				: 0;
		resolution.overlay_flags |= resolution.vertex_color_srgb
				? OVERLAY_FLAG_SRGB_VERTEX_COLOR
				: 0;
		if (material_shader_code.contains("ALPHA")) {
			resolution.transparent = true;
			resolution.depth_write = false;
		}
	}
	const BatchingMaterialPagePool::Placement fallback =
			material_page_pool->get_fallback();
	resolution.page = fallback;
	resolution.normal_page = fallback;
	resolution.roughness_page = fallback;
	resolution.metallic_page = fallback;
	resolution.ao_page = fallback;
	resolution.emission_page = fallback;
	if (!p_material.is_null()) {
		const Variant transparency = RendererRD::MaterialStorage::get_singleton()->material_get_param(
				p_material, SNAME("transparency"));
		resolution.transparent =
				resolution.transparent ||
				(transparency.get_type() == Variant::INT &&
						(int(transparency) == 1 ||
								int(transparency) >= 3));
		resolution.alpha_scissor_threshold = _get_material_float_param(
				p_material, SNAME("alpha_scissor_threshold"), 0.5f);
		const int transparency_mode = transparency.get_type() == Variant::INT
				? int(transparency)
				: 0;
		if (transparency_mode != 2) {
			resolution.alpha_scissor_threshold = 0.0f;
		}
	}
	if (!resolution.transparent) {
		resolution.transparent = resolution.albedo.a < 0.999f;
	}
	if (resolution.transparent) {
		resolution.depth_write = false;
	}
	String page_reason;
	auto ensure_page = [&](RID p_texture, uint64_t p_revision, bool p_render_target,
							   BatchingMaterialPagePool::BudgetClass p_budget_class,
							   BatchingMaterialPagePool::Placement &r_page) {
		if (p_texture.is_null()) {
			return true;
		}
		return material_page_pool->ensure_texture(
				p_texture, p_revision, p_render_target,
				resolution.sampler_class, p_budget_class,
				r_page, page_reason);
	};
	resolution.page_rendering = ensure_page(
			resolution.texture, resolution.texture_revision,
			resolution.texture_is_render_target,
			BatchingMaterialPagePool::BUDGET_CLASS_ALBEDO,
			resolution.page);
	resolution.deferred_textures_paged = resolution.page_rendering;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.normal_texture, resolution.normal_revision,
					normal_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_NORMAL,
					resolution.normal_page) &&
			resolution.deferred_textures_paged;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.roughness_texture,
					resolution.roughness_revision,
					roughness_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_PBR,
					resolution.roughness_page) &&
			resolution.deferred_textures_paged;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.metallic_texture,
					resolution.metallic_revision,
					metallic_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_PBR,
					resolution.metallic_page) &&
			resolution.deferred_textures_paged;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.ao_texture, resolution.ao_revision,
					ao_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_PBR,
					resolution.ao_page) &&
			resolution.deferred_textures_paged;
	const bool emission_page_ready = ensure_page(
			resolution.emission_texture,
			resolution.emission_revision,
			emission_is_render_target,
			BatchingMaterialPagePool::BUDGET_CLASS_EMISSION,
			resolution.emission_page);
	resolution.deferred_textures_paged =
			emission_page_ready && resolution.deferred_textures_paged;
	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_EMISSION_DIAGNOSTICS") == "1" &&
			resolution.emission_texture.is_valid()) {
		print_line(vformat(
				"[CustomRendererEmission] material=0x%x texture=0x%x "
				"page=%d layer=%d ready=%d reason=%s flags=0x%x "
				"color=%s specular=%f",
				p_material.get_id(),
				resolution.emission_texture.get_id(),
				resolution.emission_page.page,
				resolution.emission_page.layer,
				emission_page_ready ? 1 : 0,
				page_reason,
				resolution.material_flags,
				resolution.emission,
				resolution.specular));
	}
	return material_resolutions.insert(p_material, resolution)->value;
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

	deferred_size = size;
	deferred_depth_texture = depth_texture;
	deferred_lighting_uniform_set = RID();
	return true;
}

bool BaseColorShadingStrategy::_create_deferred_lighting_uniform_set(
		RenderDataRD *p_render_data) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	ERR_FAIL_NULL_V(p_render_data, false);
	if (!clustered_light_builder || !clustered_light_builder->is_ready()) {
		return false;
	}
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	const RID directional_shadow_texture = light_storage
			? light_storage->directional_shadow_get_texture()
			: RID();
	const RID positional_shadow_texture =
			light_storage && p_render_data->shadow_atlas.is_valid()
			? light_storage->shadow_atlas_get_texture(
					  p_render_data->shadow_atlas)
			: RID();
	if (deferred_lighting_uniform_set.is_valid() &&
			deferred_lighting_uniform_generation ==
					clustered_light_builder->get_resource_generation() &&
			deferred_directional_shadow_texture == directional_shadow_texture &&
			deferred_positional_shadow_texture == positional_shadow_texture) {
		return true;
	}
	if (deferred_lighting_uniform_set.is_valid() &&
			rd->uniform_set_is_valid(deferred_lighting_uniform_set)) {
		rd->free_rid(deferred_lighting_uniform_set);
	}
	deferred_lighting_uniform_set = RID();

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
	RD::Uniform visible_light_uniform;
	visible_light_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	visible_light_uniform.binding = 8;
	visible_light_uniform.append_id(deferred_visible_light_buffer);
	uniforms.push_back(visible_light_uniform);
	RD::Uniform dfg_uniform;
	dfg_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	dfg_uniform.binding = 7;
	dfg_uniform.append_id(deferred_dfg_sampler);
	dfg_uniform.append_id(deferred_dfg_texture);
	uniforms.push_back(dfg_uniform);
	RD::Uniform cluster_offsets;
	cluster_offsets.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_offsets.binding = 9;
	cluster_offsets.append_id(clustered_light_builder->get_offsets_buffer());
	uniforms.push_back(cluster_offsets);
	RD::Uniform cluster_counts;
	cluster_counts.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_counts.binding = 10;
	cluster_counts.append_id(clustered_light_builder->get_counts_buffer());
	uniforms.push_back(cluster_counts);
	RD::Uniform local_indices;
	local_indices.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	local_indices.binding = 11;
	local_indices.append_id(clustered_light_builder->get_local_index_buffer());
	uniforms.push_back(local_indices);
	RD::Uniform global_indices;
	global_indices.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	global_indices.binding = 12;
	global_indices.append_id(clustered_light_builder->get_global_index_buffer());
	uniforms.push_back(global_indices);
	RD::Uniform cluster_runtime;
	cluster_runtime.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_runtime.binding = 13;
	cluster_runtime.append_id(clustered_light_builder->get_runtime_state_buffer());
	uniforms.push_back(cluster_runtime);
	RD::Uniform directional_shadow;
	directional_shadow.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	directional_shadow.binding = 14;
	directional_shadow.append_id(samplers[5]);
	directional_shadow.append_id(
			directional_shadow_texture.is_valid()
					? directional_shadow_texture
					: white_texture);
	uniforms.push_back(directional_shadow);
	RD::Uniform positional_shadow;
	positional_shadow.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	positional_shadow.binding = 15;
	positional_shadow.append_id(samplers[5]);
	positional_shadow.append_id(
			positional_shadow_texture.is_valid()
					? positional_shadow_texture
					: white_texture);
	uniforms.push_back(positional_shadow);
	RD::Uniform shadow_records;
	shadow_records.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	shadow_records.binding = 16;
	shadow_records.append_id(deferred_shadow_view_buffer);
	uniforms.push_back(shadow_records);
	deferred_lighting_uniform_set = rd->uniform_set_create(
			uniforms, deferred_lighting_shader, 0);
	deferred_directional_shadow_texture = directional_shadow_texture;
	deferred_positional_shadow_texture = positional_shadow_texture;
	deferred_lighting_uniform_generation =
			clustered_light_builder->get_resource_generation();
	return deferred_lighting_uniform_set.is_valid();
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
	deferred_unsupported_light_count = 0;
	deferred_shadowed_light_count = 0;
	light_records_updated = 0;
	light_records_recycled = 0;
	deferred_visible_light_indices.clear();
	light_frame_serial++;
	for (const KeyValue<RID, uint32_t> &entry : light_record_slots) {
		light_record_present.write[entry.value] = 0;
	}
	if (!p_render_data || !p_render_data->lights) {
		return;
	}
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	ERR_FAIL_NULL(light_storage);

	const uint32_t light_total = MIN(
			p_render_data->lights->size(),
			ClusteredDeferred::MAX_LIGHT_RECORDS);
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
		record.color[0] = color.r;
		record.color[1] = color.g;
		record.color[2] = color.b;
		record.color[3] = energy;
		switch (type) {
			case RSE::LIGHT_DIRECTIONAL:
				record.type = ClusteredDeferred::LIGHT_TYPE_DIRECTIONAL;
				record.range = 1.0e30f;
				break;
			case RSE::LIGHT_OMNI:
				record.type = ClusteredDeferred::LIGHT_TYPE_OMNI;
				record.range = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_RANGE);
				// The shaders start from `light.attenuation` and multiply the
				// distance falloff into it, so leaving it at zero dropped every
				// punctual light before it could contribute.
				record.attenuation = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_ATTENUATION);
				break;
			case RSE::LIGHT_SPOT:
				record.type = ClusteredDeferred::LIGHT_TYPE_SPOT;
				record.range = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_RANGE);
				record.attenuation = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_ATTENUATION);
				break;
			default:
				deferred_unsupported_light_count++;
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
		const bool shadows_disabled =
				OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_DISABLE_SHADOWS") == "1";
		record.flags = !shadows_disabled &&
						light_storage->light_has_shadow(light)
				? ClusteredDeferred::LIGHT_FLAG_SHADOWED
				: 0;
		if ((record.flags & ClusteredDeferred::LIGHT_FLAG_SHADOWED) != 0) {
			deferred_shadowed_light_count++;
		}
		record.revision = uint32_t(light_storage->light_get_version(light));

		HashMap<RID, uint32_t>::Iterator existing =
				light_record_slots.find(light_instance);
		uint32_t slot = UINT32_MAX;
		if (existing != light_record_slots.end()) {
			slot = existing->value;
		} else if (!free_light_record_slots.is_empty()) {
			slot = free_light_record_slots[free_light_record_slots.size() - 1];
			free_light_record_slots.remove_at(free_light_record_slots.size() - 1);
			light_record_slots.insert(light_instance, slot);
			light_record_valid.write[slot] = 0;
		}
		if (slot == UINT32_MAX) {
			continue;
		}
		record.shadow_index = (record.flags &
									  ClusteredDeferred::LIGHT_FLAG_SHADOWED) != 0
				? slot * 4
				: UINT32_MAX;
		light_record_present.write[slot] = 1;
		light_record_last_used.write[slot] = light_frame_serial;
		if (light_record_valid[slot] == 0 ||
				memcmp(&light_record_cache[slot], &record,
						sizeof(ClusteredDeferred::LightRecord)) != 0) {
			light_record_cache.write[slot] = record;
			light_record_valid.write[slot] = 1;
			light_records_updated++;
			RD::get_singleton()->buffer_update(
					deferred_light_buffer,
					slot * sizeof(ClusteredDeferred::LightRecord),
					sizeof(ClusteredDeferred::LightRecord),
					&record);
		}
		deferred_visible_light_indices.push_back(slot);
	}
	deferred_light_count = deferred_visible_light_indices.size();
	if (deferred_light_count > 0) {
		RD::get_singleton()->buffer_update(
				deferred_visible_light_buffer,
				0,
				deferred_light_count * sizeof(uint32_t),
				deferred_visible_light_indices.ptr());
	}

	Vector<RID> expired;
	for (const KeyValue<RID, uint32_t> &entry : light_record_slots) {
		const uint32_t slot = entry.value;
		if (light_record_present[slot] != 0 ||
				light_frame_serial - light_record_last_used[slot] <
						GPUBatching::Budgets::FRAMES_IN_FLIGHT) {
			continue;
		}
		light_record_valid.write[slot] = 0;
		free_light_record_slots.push_back(slot);
		light_records_recycled++;
		expired.push_back(entry.key);
	}
	for (const RID &light_instance : expired) {
		light_record_slots.erase(light_instance);
	}
}

void BaseColorShadingStrategy::_collect_deferred_shadow_views(
		RenderDataRD *p_render_data) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	ERR_FAIL_NULL(p_render_data);
	deferred_shadow_record_count = 0;
	if (!p_render_data->scene_data) {
		return;
	}
	const uint32_t shadow_slot_capacity = ClusteredDeferred::MAX_LIGHT_RECORDS * 4;
	rd->buffer_clear(
			deferred_shadow_view_buffer,
			0,
			shadow_slot_capacity *
					sizeof(ClusteredDeferred::ShadowViewRecord));
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	ERR_FAIL_NULL(light_storage);
	// Directional maps depend on the current editor camera and scene. They
	// cannot be reconstructed from a clean prior frame like positional maps.
	HashMap<RID, uint32_t> current_directional_shadow_passes;
	for (int shadow_index = 0;
			shadow_index < p_render_data->render_shadow_count;
			shadow_index++) {
		const RendererSceneRender::RenderShadowData &shadow_data =
				p_render_data->render_shadows[shadow_index];
		if (!light_storage->owns_light_instance(shadow_data.light) ||
				light_storage->light_instance_get_type(shadow_data.light) !=
						RSE::LIGHT_DIRECTIONAL ||
				shadow_data.pass < 0 || shadow_data.pass >= 4) {
			continue;
		}
		uint32_t &pass_mask =
				current_directional_shadow_passes.insert(shadow_data.light, 0)
						->value;
		pass_mask |= 1U << uint32_t(shadow_data.pass);
	}
	HashSet<uint32_t> shadow_record_slots;

	for (const KeyValue<RID, uint32_t> &light_entry : light_record_slots) {
		const uint32_t stable_light_slot = light_entry.value;
		if (light_record_present[stable_light_slot] == 0 ||
				(light_record_cache[stable_light_slot].flags &
						ClusteredDeferred::LIGHT_FLAG_SHADOWED) == 0) {
			continue;
		}
		const RSE::LightType light_type =
				light_storage->light_instance_get_type(light_entry.key);
		uint32_t pass_count = 1;
		if (light_type == RSE::LIGHT_DIRECTIONAL) {
			HashMap<RID, uint32_t>::ConstIterator current_passes =
					current_directional_shadow_passes.find(light_entry.key);
			if (current_passes == current_directional_shadow_passes.end()) {
				continue;
			}
			const RID light =
					light_storage->light_instance_get_base_light(
							light_entry.key);
			const RSE::LightDirectionalShadowMode shadow_mode =
					light_storage->light_directional_get_shadow_mode(
							light);
			if (shadow_mode ==
					RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS) {
				pass_count = 2;
			} else if (shadow_mode ==
					RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS) {
				pass_count = 4;
			}
		}
		for (uint32_t pass = 0; pass < pass_count; pass++) {
			if (light_type == RSE::LIGHT_DIRECTIONAL) {
				const uint32_t pass_mask =
						current_directional_shadow_passes[light_entry.key];
				if ((pass_mask & (1U << pass)) == 0) {
					continue;
				}
			}
			RendererSceneRender::RenderShadowData shadow_data;
			shadow_data.light = light_entry.key;
			shadow_data.pass = int(pass);
			if (!deferred_shadow_mapping_diagnostic_printed &&
					OS::get_singleton()->get_environment(
							"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") ==
							"1") {
				deferred_shadow_mapping_diagnostic_printed = true;
				const RID diagnostic_light =
						light_storage->light_instance_get_base_light(
								shadow_data.light);
				RID first_record_instance;
				RID first_record_light;
				if (!light_record_slots.is_empty()) {
					first_record_instance = light_record_slots.begin()->key;
					first_record_light =
							light_storage->light_instance_get_base_light(
									first_record_instance);
				}
				print_line(vformat(
						"[ClusteredDeferred] shadow mapping shadow_instance=0x%x shadow_light=0x%x first_instance=0x%x first_light=0x%x",
						shadow_data.light.get_id(),
						diagnostic_light.get_id(),
						first_record_instance.get_id(),
						first_record_light.get_id()));
			}
			HashMap<RID, uint32_t>::Iterator light_slot =
					light_record_slots.find(shadow_data.light);
			const RID light = light_storage->light_instance_get_base_light(
					shadow_data.light);
			uint32_t stable_light_slot = UINT32_MAX;
			if (light_slot != light_record_slots.end()) {
				stable_light_slot = light_slot->value;
			} else if (light.is_valid()) {
				for (const KeyValue<RID, uint32_t> &entry :
						light_record_slots) {
					if (light_storage->light_instance_get_base_light(
								entry.key) == light) {
						stable_light_slot = entry.value;
						break;
					}
				}
			}
			if (stable_light_slot == UINT32_MAX) {
				continue;
			}
			if (light.is_null() ||
					!light_storage->light_has_shadow(light)) {
				continue;
			}
			const uint32_t base_slot = stable_light_slot * 4;
			const RSE::LightType type =
					light_storage->light_instance_get_type(shadow_data.light);
			ClusteredDeferred::ShadowViewRecord record = {};
			uint32_t record_slot = base_slot;
			const float shadow_opacity = light_storage->light_get_param(
					light, RSE::LIGHT_PARAM_SHADOW_OPACITY);

			if (type == RSE::LIGHT_DIRECTIONAL) {
				if (shadow_data.pass < 0 || shadow_data.pass >= 4) {
					continue;
				}
				record_slot += uint32_t(shadow_data.pass);
				const Projection light_camera =
						light_storage->light_instance_get_shadow_camera(
								shadow_data.light, shadow_data.pass);
				const Transform3D light_transform =
						light_storage->light_instance_get_shadow_transform(
								shadow_data.light, shadow_data.pass);
				const Rect2 atlas_rect =
						light_storage->light_instance_get_directional_shadow_atlas_rect(
								shadow_data.light, shadow_data.pass);
				Projection correction;
				correction.set_depth_correction(false, true, false);
				Projection bias;
				bias.set_light_bias();
				Projection atlas;
				atlas.set_light_atlas_rect(atlas_rect);
				const Projection projection_prefix =
						atlas * bias * correction * light_camera *
						Projection(light_transform.affine_inverse());
				const Projection shadow_projection =
						projection_prefix *
						Projection(p_render_data->scene_data->cam_transform);
				store_projection(
						shadow_projection, record.view_projection);
				record.atlas_rect[0] = atlas_rect.position.x;
				record.atlas_rect[1] = atlas_rect.position.y;
				record.atlas_rect[2] = atlas_rect.size.width;
				record.atlas_rect[3] = atlas_rect.size.height;
				const float texel_size =
						light_storage->light_instance_get_directional_shadow_texel_size(
								shadow_data.light, shadow_data.pass);
				const int directional_shadow_size =
						light_storage->directional_shadow_get_size();
				const float split =
						light_storage->light_instance_get_directional_shadow_split(
								shadow_data.light, shadow_data.pass);
				const float bias_scale =
						light_storage->light_instance_get_shadow_bias_scale(
								shadow_data.light, shadow_data.pass);
				const float blur = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_SHADOW_BLUR);
				record.parameters[0] =
						light_storage->light_get_param(
								light, RSE::LIGHT_PARAM_SHADOW_BIAS) /
						100.0f * bias_scale * MAX(blur, 1.0f);
				record.parameters[1] =
						light_storage->light_get_param(
								light, RSE::LIGHT_PARAM_SHADOW_NORMAL_BIAS) *
						texel_size;
				record.parameters[2] =
						1.0f / MAX(float(directional_shadow_size), 1.0f);
				record.parameters[3] = split;
				record.extra[2] = shadow_opacity;
				record.extra[3] = 1.0f;
				record.soft[0] = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_SIZE);
				record.soft[1] = blur;
			} else if (type == RSE::LIGHT_SPOT ||
					type == RSE::LIGHT_OMNI) {
				if (type == RSE::LIGHT_OMNI && shadow_data.pass != 0) {
					continue;
				}
				const uint32_t pass = MAX(shadow_data.pass, 0);
				const Projection light_camera =
						light_storage->light_instance_get_shadow_camera(
								shadow_data.light, pass);
				const Transform3D light_transform =
						light_storage->light_instance_get_shadow_transform(
								shadow_data.light, pass);
				Vector2i omni_offset;
				const Rect2 atlas_rect =
						light_storage->light_instance_get_shadow_atlas_rect(
								shadow_data.light,
								p_render_data->shadow_atlas,
								omni_offset);
				const float shadow_texel_size =
						light_storage->light_instance_get_shadow_texel_size(
								shadow_data.light,
								p_render_data->shadow_atlas);
				const float shadow_atlas_size = float(
						light_storage->shadow_atlas_get_size(
								p_render_data->shadow_atlas));
				const float atlas_texel_size =
						1.0f / MAX(shadow_atlas_size, 1.0f);
				record.atlas_rect[0] = atlas_rect.position.x;
				record.atlas_rect[1] = atlas_rect.position.y;
				record.atlas_rect[2] = atlas_rect.size.width;
				record.atlas_rect[3] = atlas_rect.size.height;
				record.parameters[1] =
						light_storage->light_get_param(
								light, RSE::LIGHT_PARAM_SHADOW_NORMAL_BIAS) *
						shadow_texel_size * 10.0f;
				record.parameters[2] = atlas_texel_size;
				record.extra[2] = shadow_opacity;
				record.extra[3] = 1.0f;
				record.soft[0] = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_SIZE);
				record.soft[1] = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_SHADOW_BLUR);
				if (type == RSE::LIGHT_SPOT) {
					Projection correction;
					correction.set_depth_correction(false, true, false);
					Projection bias;
					bias.set_light_bias();
					const Projection corrected =
							correction * light_camera;
					const Projection projection_prefix =
							bias * corrected *
							Projection(light_transform.affine_inverse());
					const Projection shadow_projection =
							projection_prefix *
							Projection(p_render_data->scene_data->cam_transform);
					store_projection(
							shadow_projection, record.view_projection);
					const float blur = light_storage->light_get_param(
							light, RSE::LIGHT_PARAM_SHADOW_BLUR);
					record.parameters[0] =
							light_storage->light_get_param(
									light, RSE::LIGHT_PARAM_SHADOW_BIAS) /
							100.0f * MAX(blur, 1.0f);
				} else {
					const Projection projection_prefix =
							Projection(
									light_storage->light_instance_get_base_transform(
														 shadow_data.light)
											.affine_inverse());
					const Projection shadow_projection =
							projection_prefix *
							Projection(p_render_data->scene_data->cam_transform);
					RendererRD::MaterialStorage::store_transform(
							shadow_projection, record.view_projection);
					record.parameters[0] =
							light_storage->light_get_param(
									light, RSE::LIGHT_PARAM_SHADOW_BIAS);
					const bool cube_shadow =
							light_storage->light_omni_get_shadow_mode(light) ==
							RSE::LIGHT_OMNI_SHADOW_CUBE;
					const Vector2 dual_rect_size = cube_shadow
							? atlas_rect.size
							: atlas_rect.size - Vector2(atlas_texel_size * 2.0f, atlas_texel_size * 2.0f);
					record.extra[0] =
							omni_offset.x * dual_rect_size.width;
					record.extra[1] =
							omni_offset.y * dual_rect_size.height;
					if (OS::get_singleton()->get_environment(
								"CUSTOM_RENDERER_DEBUG_LIGHT_STORAGE") == "1") {
						static bool custom_omni_printed = false;
						if (!custom_omni_printed) {
							custom_omni_printed = true;
							print_line(vformat(
									"[CustomLightStorageRecord] atlas=%s dual=(%f,%f) origin=%s",
									atlas_rect,
									record.extra[0],
									record.extra[1],
									light_storage->light_instance_get_base_transform(
														 shadow_data.light)
											.origin));
						}
					}
				}
			} else {
				continue;
			}
			if (OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_DEBUG_LIGHT_STORAGE") == "1") {
				static HashSet<uint32_t> printed_shadow_types;
				if (!printed_shadow_types.has(uint32_t(type))) {
					printed_shadow_types.insert(uint32_t(type));
					print_line(vformat(
							"[CustomLightStorageRecord] type=%d soft=%s bias=%f "
							"normal_bias=%f atlas_texel=%f split=%f",
							int(type),
							Vector4(record.soft[0], record.soft[1],
									record.soft[2], record.soft[3]),
							record.parameters[0],
							record.parameters[1],
							record.parameters[2],
							record.parameters[3]));
				}
			}
			rd->buffer_update(
					deferred_shadow_view_buffer,
					record_slot *
							sizeof(ClusteredDeferred::ShadowViewRecord),
					sizeof(ClusteredDeferred::ShadowViewRecord),
					&record);
			shadow_record_slots.insert(stable_light_slot);
			deferred_shadow_record_count++;
		}
	}
	if (shadow_record_slots.size() < deferred_shadowed_light_count &&
			!deferred_missing_shadow_diagnostic_printed) {
		deferred_missing_shadow_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] missing deferred shadow data lights=%d/%d",
				int(deferred_shadowed_light_count - shadow_record_slots.size()),
				int(deferred_shadowed_light_count)));
	}
}

bool BaseColorShadingStrategy::prepare(RenderDataRD *p_render_data, RID p_framebuffer) {
	CUSTOM_RENDERER_PROFILE_STAGE("Initialize Shading Strategy");
	DirectPathStatistics::get_singleton().begin_frame();
	material_resolution_check_serial++;
	material_resolution_frame++;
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
	deferred_enabled = deferred_capable &&
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DEFERRED") != "0";
	if (cluster_statistics_read_pending &&
			!cluster_statistics_read_in_flight &&
			clustered_light_builder &&
			cluster_statistics_receiver.is_valid()) {
		cluster_statistics_read_pending = false;
		const Error error = rd->buffer_get_data_async(
				clustered_light_builder->get_runtime_state_buffer(),
				callable_mp(
						cluster_statistics_receiver.ptr(),
						&ClusterStatisticsReceiver::receive_statistics),
				0,
				4 * sizeof(uint32_t));
		cluster_statistics_read_in_flight = error == OK;
	}

	draw_items.clear();
	gpu_storage->begin_frame();
	geometry_pool->begin_frame();
	// Releases happen on the CPU path and on the shadow path of a frame, so the
	// counter is consumed on every frame, whether the GPU path is selected or
	// not. A frame that skips it would reopen with stale records.
	_consume_scene_releases();
	const uint32_t frame_slot = gpu_storage->get_current_slot();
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
	const bool batching_spike_enabled = BatchingFeasibilitySpike::is_enabled();
	const bool dynamic_input_diagnostics =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DYNAMIC_DIAGNOSTICS") == "1";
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
	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
		print_line(vformat(
				"[ClusteredDeferred] lifecycle enabled=%d active=%d samples=%d views=%d size=%s",
				deferred_enabled ? 1 : 0,
				deferred_active ? 1 : 0,
				int(p_render_data->render_buffers->get_texture_samples()),
				int(p_render_data->render_buffers->get_view_count()),
				p_render_data->render_buffers->get_internal_size()));
	}
	if (deferred_enabled && !deferred_active && !deferred_fallback_diagnostic_printed) {
		deferred_fallback_diagnostic_printed = true;
		WARN_PRINT("[CustomRenderer] deferred targets are unavailable; using the base-color path");
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Collect Draw Items");
	forward_material_items.clear();
	scene_entries.clear();
	scene_registered_instances = 0;
	scene_registered_records = 0;
	scene_overflow_count = 0;
	scene_gpu_active = _scene_gpu_gate();
	if (scene_gpu_active) {
		_withdraw_ineligible_scene_materials();
		const uint32_t geometry_pages = MAX(1u, geometry_pool->get_page_count());
		if (!scene_store->set_capacity(scene_record_capacity) ||
				!scene_culling->set_page_count(geometry_pages) ||
				!scene_culling->set_record_capacity(scene_record_capacity) ||
				!scene_store->begin_frame() || !scene_culling->begin_frame()) {
			scene_gpu_active = false;
			if (!scene_gate_diagnostic_printed) {
				scene_gate_diagnostic_printed = true;
				WARN_PRINT("[CustomRendererGPU Scene] scene buffers are unavailable; using the CPU path");
			}
		}
	}
	Vector<GPUScene::SceneRecord> pending_scene_records;
	Vector<BatchingGPUStorage::MaterialKey> pending_scene_keys;
	Vector<GPUBatching::MaterialRecord> pending_scene_material_records;
	Vector<uint32_t> scene_covered_item_indices;
	Vector<uint32_t> scene_covered_surfaces;
	draw_items.reserve(
			draw_items.size() + p_render_data->instances->size());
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
	Vector<RID> batching_spike_meshes;
	Vector<BatchingFeasibilitySpike::SurfaceObservation> batching_spike_observations;
	HashSet<RID> batching_spike_mesh_set;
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

		if (!multimesh.is_valid() &&
				!batching_spike_completed && batching_spike_enabled &&
				!batching_spike_mesh_set.has(mesh)) {
			batching_spike_mesh_set.insert(mesh);
			batching_spike_meshes.push_back(mesh);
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
		const uint32_t object_id = _get_object_id(instance);
		const uint64_t object_identity = uint64_t(reinterpret_cast<uintptr_t>(instance));
		const float instance_depth = (instance->transform.origin - camera_origin).dot(camera_forward);

		bool scene_registerable = scene_gpu_active &&
				base_type == RSE::INSTANCE_MESH && !skinned && !blend_shape &&
				!editor_overlay && !multimesh.is_valid();
		const CustomGeometryInstance::SceneRegistration *scene_registration = nullptr;
		if (scene_registerable) {
			if (_validate_scene_registration(instance, mesh_structure_revision,
					mesh_materials, surface_count)) {
				const CustomGeometryInstance::SceneRegistration &registration =
						instance->get_scene_registration();
				GPUScene::VisibleInstance entry;
				entry.first_record = registration.first_record;
				entry.record_count = registration.record_count;
				scene_entries.push_back(entry);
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
				_release_scene_registration(instance);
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
				forward_material_items.push_back(item);
				(void)primitive;
				(void)source_format;
				continue;
			}
			const bool source_has_normal =
					(source_format & RSE::ARRAY_FORMAT_NORMAL) != 0;
			const bool source_has_tangent =
					(source_format & RSE::ARRAY_FORMAT_TANGENT) != 0;
			const MaterialResolution &material_resolution =
					_resolve_material(material);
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
			HashMap<uint64_t, CachedSurfaceInputs>::Iterator cached_surface =
					cacheable_surface
					? cached_surface_inputs.find(surface_cache_key)
					: HashMap<uint64_t, CachedSurfaceInputs>::Iterator();
			bool surface_cache_hit = cacheable_surface &&
					cached_surface != cached_surface_inputs.end() &&
					cached_surface->value.mesh == mesh &&
					cached_surface->value.material == material &&
					cached_surface->value.structure_revision ==
							mesh_structure_revision &&
					cached_surface->value.surface_generation ==
							mesh_storage->mesh_surface_get_generation(
									surface);
			if (surface_cache_hit) {
				CachedSurfaceInputs &cached = cached_surface->value;
				cached.last_used_frame = material_resolution_frame;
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
					CachedSurfaceInputs cached;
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
					cached.last_used_frame = material_resolution_frame;
					cached.pooled_geometry = pooled_geometry;
					cached_surface_inputs.insert(
							surface_cache_key, cached);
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
				if (!dynamic_input_diagnostic_keys.has(diagnostic_key)) {
					dynamic_input_diagnostic_keys.insert(diagnostic_key);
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
					if (!dynamic_fallback_diagnostic_keys.has(fallback_key)) {
						dynamic_fallback_diagnostic_keys.insert(fallback_key);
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
			const bool page_rendering =
					material_resolution.page_rendering &&
					active_dynamic_version_valid &&
					dynamic_material_basis_valid &&
					shadow_revision_matches;

			BatchingGPUStorage::MaterialKey material_key;
			material_key.material = material;
			memcpy(&material_key.alpha_bits, &alpha, sizeof(float));
			uint32_t material_index =
					gpu_storage->get_frame_material_index(material_key);
			if (material_index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
				const GPUBatching::MaterialRecord material_record =
						_build_material_record(material_resolution, alpha);
				material_index =
						gpu_storage->write_material(material_key, material_record);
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
						: gpu_storage->write_instance(
								  instance_key, instance_record);
				storage_records_valid = gpu_storage->validate_indices(
						instance_record_index, material_index);
				if (!storage_records_valid) {
					gpu_storage->record_invalid_indices(
							instance_record_index, material_index);
				}
			}

			RID uniform_set;
			if (!page_rendering || !storage_records_valid) {
				uniform_set = _get_texture_uniform_set(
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
					? (force_order_split ? 2 : 0)
					: get_surface_pass_index(p_render_data, instance, surface_index);
			item.order_priority = transparent
					? 0
					: get_surface_order_priority(p_render_data, instance, surface_index);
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
			item.deferred_eligible = deferred_active && pooled_geometry &&
					storage_records_valid && !transparent &&
					material_resolution.deferred_textures_paged &&
					material_resolution.deferred_compatible &&
					tangent_space_compatible;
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
				if (!dynamic_fallback_diagnostic_keys.has(fallback_key)) {
					dynamic_fallback_diagnostic_keys.insert(fallback_key);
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

			if (scene_registerable && item.deferred_eligible && item.pooled_geometry) {
				GPUScene::SceneRecord record;
				memset(&record, 0, sizeof(record));
				store_affine_transform(instance->transform, record.transform_0);
				record.first_index = item.geometry_range.first_index;
				record.index_count = item.geometry_range.index_count;
				record.vertex_offset = item.geometry_range.vertex_offset;
				record.vertex_count = item.geometry_range.vertex_count;
				record.geometry_page = item.geometry_page;
				record.cull_class = _scene_cull_class(item.pipeline_key.cull_mode);
				pending_scene_records.push_back(record);
				pending_scene_keys.push_back(material_key);
				pending_scene_material_records.push_back(
						_build_material_record(material_resolution, alpha));
				scene_covered_item_indices.push_back(draw_items.size() - 1);
				scene_covered_surfaces.push_back(surface_index);
			}
		}

		if (scene_registerable && !pending_scene_records.is_empty()) {
			Vector<uint8_t> surface_covered;
			surface_covered.resize(surface_count);
			surface_covered.fill(0);
			for (const uint32_t surface : scene_covered_surfaces) {
				surface_covered.write[surface] = 1;
			}
			uint32_t first_record = GPUSceneStore::INVALID_RECORD_INDEX;
			if (_register_scene_instance(instance, mesh_structure_revision,
						surface_covered, pending_scene_records, pending_scene_keys,
						pending_scene_material_records, first_record)) {
				GPUScene::VisibleInstance entry;
				entry.first_record = first_record;
				entry.record_count = pending_scene_records.size();
				scene_entries.push_back(entry);
				// Drop only the items whose surface the GPU path now draws.
				for (int position = scene_covered_item_indices.size() - 1;
						position >= 0; position--) {
					draw_items.remove_at(scene_covered_item_indices[position]);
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
	if (scene_gpu_active) {
		CUSTOM_RENDERER_PROFILE_STAGE("Collect: Material Refresh");
		_refresh_scene_materials();
		CUSTOM_RENDERER_PROFILE_STAGE("Collect: Scene Commit");
		if (!scene_store->commit()) {
			scene_gpu_active = false;
		}
	}

	// Geometry pages can be created during the scan, so the group storage is
	// resized with the page count of this frame before the table is built.
	if (scene_gpu_active &&
			!scene_culling->set_page_count(MAX(1u, geometry_pool->get_page_count()))) {
		scene_gpu_active = false;
	}
	if (scene_gpu_active && !scene_culling->build_group_table()) {
		scene_gpu_active = false;
		if (!scene_gate_diagnostic_printed) {
			scene_gate_diagnostic_printed = true;
			WARN_PRINT("[CustomRendererGPU Scene] the group table could not be built; using the CPU path");
		}
	}
	if (!scene_gpu_active) {
		scene_cpu_frames++;
	}
	DirectPathStatistics::get_singleton().set_scene_snapshot(
			scene_live_instances,
			scene_culling->get_registered_records(),
			scene_drawn_records,
			scene_culling->get_group_count(),
			scene_registered_instances,
			scene_overflow_count,
			scene_cpu_frames,
			scene_gate_reason_code);
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_GPU_SCENE_DIAGNOSTICS") == "1") {
		const uint32_t active_records = scene_gpu_active
				? scene_store->get_snapshot().active_records
				: 0;
		const uint32_t group_sum = scene_gpu_active
				? scene_culling->get_group_count_sum()
				: 0;
		print_line(vformat(
				"[CustomRendererGPU Scene] active=%d entries=%d registrations=%d "
				"records=%d active_records=%d group_sum=%d dropped=%d underflow=%d "
				"overflow=%d groups=%d releases=%d materials=%d draw_items=%d "
				"gate=%s working_set=%d drawn=%d",
				int(scene_gpu_active),
				int(scene_entries.size()),
				int(scene_registered_instances),
				int(scene_registered_records),
				int(active_records),
				int(group_sum),
				int(scene_culling->get_dropped_group_counts()),
				int(scene_culling->get_group_underflow_count()),
				int(scene_overflow_count),
				int(scene_culling->get_group_count()),
				int(scene_released_range_count),
				int(scene_materials.size()),
				int(draw_items.size()),
				scene_gate_reason,
				int(scene_working_set_bytes),
				int(scene_drawn_records)));
		if (scene_gpu_active && active_records != group_sum) {
			WARN_PRINT(vformat(
					"[CustomRendererGPU Scene] group counts do not match the registered records: %d != %d",
					int(group_sum),
					int(active_records)));
		}
	}

	if (!batching_spike_completed && batching_spike_enabled &&
			!batching_spike_meshes.is_empty() && !batching_spike_observations.is_empty()) {
		batching_spike_completed = true;
		BatchingFeasibilitySpike::run(batching_spike_meshes, batching_spike_observations);
	}
	if (material_resolution_frame % 120 == 0) {
		Vector<uint64_t> expired_surface_inputs;
		for (const KeyValue<uint64_t, CachedSurfaceInputs> &entry :
				cached_surface_inputs) {
			if (material_resolution_frame - entry.value.last_used_frame >
					120) {
				expired_surface_inputs.push_back(entry.key);
			}
		}
		for (uint64_t key : expired_surface_inputs) {
			cached_surface_inputs.erase(key);
		}
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Collect: Geometry Pool End");
	geometry_pool->end_frame();
	_publish_geometry_statistics();
	const BatchingGeometryPool::Stats geometry_stats = geometry_pool->get_stats();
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
	if (!deferred_material_fallback_diagnostic_printed &&
			(deferred_custom_shader_fallbacks > 0 ||
					deferred_parameter_fallbacks > 0)) {
		deferred_material_fallback_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] deferred material fallbacks custom_shader=%d unsupported_parameters=%d",
				int(deferred_custom_shader_fallbacks),
				int(deferred_parameter_fallbacks)));
	}
	_publish_material_page_statistics();
	const BatchingMaterialPagePool::Stats material_page_stats = material_page_pool->get_stats();
	if (!material_page_failure_diagnostic_printed && material_page_stats.rejected_textures > 0) {
		material_page_failure_diagnostic_printed = true;
		WARN_PRINT(vformat(
				"[CustomRenderer] material-page fallbacks=%d reasons=%s "
				"source_bytes=%d page_bytes=%d albedo_bytes=%d normal_bytes=%d "
				"pbr_bytes=%d emission_bytes=%d",
				int(material_page_stats.rejected_textures),
				material_page_pool->get_rejection_summary(),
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
	if (!material_page_diagnostics_printed &&
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_MATERIAL_PAGE_DIAGNOSTICS") == "1") {
		material_page_diagnostics_printed = true;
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
	if (deferred_active) {
		const RID deferred_page_uniform_set = _get_deferred_page_uniform_set(frame_slot);
		for (DrawItem &item : draw_items) {
			if (!item.deferred_eligible) {
				continue;
			}
			item.deferred_uniform_set = deferred_page_uniform_set;
			item.deferred_eligible = deferred_page_uniform_set.is_valid();
		}
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Upload Light Records");
	if (deferred_active) {
		_collect_deferred_lights(p_render_data);
		if (deferred_unsupported_light_count > 0 &&
				!deferred_unsupported_light_diagnostic_printed) {
			deferred_unsupported_light_diagnostic_printed = true;
			WARN_PRINT(vformat(
					"[CustomRenderer] unsupported deferred lights=%d; area lights are excluded from deferred response",
					int(deferred_unsupported_light_count)));
		}
	}
	const Projection correction = Projection::create_depth_correction(true);
	const Projection view_projection = correction * p_render_data->scene_data->cam_projection * Projection(p_render_data->scene_data->cam_transform.affine_inverse());
	const Projection view_matrix =
			Projection(p_render_data->scene_data->cam_transform.affine_inverse());
	CameraData camera_data;
	store_projection(view_projection, camera_data.view_projection);
	store_projection(view_matrix, camera_data.view_matrix);
	camera_data.camera_position[0] = camera_origin.x;
	camera_data.camera_position[1] = camera_origin.y;
	camera_data.camera_position[2] = camera_origin.z;
	camera_data.camera_position[3] = 1.0f;
	camera_data.light_count = deferred_light_count;
	camera_data.cluster_tile_size = ClusteredDeferred::TILE_SIZE;
	const String deferred_debug = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_DEFERRED_DEBUG");
	camera_data.padding_0 = deferred_debug.is_valid_int()
			? uint32_t(CLAMP(deferred_debug.to_int(), 0, 22))
			: 0;
	const uint32_t tile_count_x = Math::division_round_up(
			uint32_t(deferred_size.x), ClusteredDeferred::TILE_SIZE);
	const uint32_t tile_count_y = Math::division_round_up(
			uint32_t(deferred_size.y), ClusteredDeferred::TILE_SIZE);
	const bool orthogonal =
			p_render_data->scene_data->cam_projection.is_orthogonal();
	camera_data.cluster_params[0] = tile_count_x;
	camera_data.cluster_params[1] = tile_count_y;
	camera_data.cluster_params[2] = ClusteredDeferred::DEPTH_SLICES;
	camera_data.cluster_params[3] = orthogonal ? 1.0f : 0.0f;
	camera_data.cluster_depth[0] =
			p_render_data->scene_data->cam_projection.get_z_near();
	camera_data.cluster_depth[1] =
			p_render_data->scene_data->cam_projection.get_z_far();
	camera_data.cluster_depth[2] = force_unclustered_lighting ? 1.0f : 0.0f;
	camera_data.cluster_depth[3] = pcss_enabled ? 1.0f : 0.0f;
	rd->buffer_update(camera_uniform_buffer, 0, sizeof(CameraData), &camera_data);
	if (deferred_active) {
		CUSTOM_RENDERER_PROFILE_STAGE("Build Light Clusters");
		const bool clusters_built =
				clustered_light_builder &&
				clustered_light_builder->build(
						deferred_size,
						deferred_light_count,
						view_projection,
						orthogonal,
						camera_data.cluster_depth[0],
						camera_data.cluster_depth[1]);
		if (!clusters_built ||
				!_create_deferred_lighting_uniform_set(p_render_data)) {
			deferred_active = false;
			if (!deferred_cluster_fallback_diagnostic_printed) {
				deferred_cluster_fallback_diagnostic_printed = true;
				WARN_PRINT(
						"[CustomRenderer] clustered light resources are unavailable; using the unclustered base-color path");
			}
		} else {
			if (material_resolution_frame % 60 == 0) {
				cluster_statistics_read_pending = true;
			}
			if (OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
				print_line(vformat(
						"[ClusteredDeferred] clusters ready cells=%d lights=%d tile_grid=%dx%d "
						"global=%d fallback=%d references=%d max_cell=%d",
						int(clustered_light_builder->get_cell_count()),
						int(deferred_light_count),
						int(clustered_light_builder->get_tile_count_x()),
						int(clustered_light_builder->get_tile_count_y()),
						int(cluster_global_light_count),
						int(cluster_overflow),
						int(cluster_reference_count),
						int(cluster_maximum_cell)));
			}
		}
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Upload Camera Data");
	const RID forward_pbr_uniform_set =
			deferred_active && forward_pbr_enabled
			? _get_forward_pbr_uniform_set(frame_slot)
			: RID();
	if (forward_pbr_uniform_set.is_valid()) {
		for (DrawItem &item : draw_items) {
			if (!item.forward_pbr_eligible) {
				continue;
			}
			item.pipeline_key.shader_mode = SHADER_MODE_FORWARD_PBR;
			item.shader = forward_pbr_shader;
			item.shader_semantic_hash =
					forward_pbr_shader_semantic_hash;
			item.material_uniform_set = forward_pbr_uniform_set;
		}
	}
	if (material_resolution_frame % 120 == 0) {
		Vector<RID> expired_materials;
		for (const KeyValue<RID, MaterialResolution> &entry : material_resolutions) {
			if (material_resolution_frame - entry.value.last_used_frame > 120) {
				expired_materials.push_back(entry.key);
			}
		}
		for (const RID &material : expired_materials) {
			material_resolutions.erase(material);
		}
	}
	const RID batch_uniform_set = _get_batch_uniform_set(frame_slot);

	CUSTOM_RENDERER_PROFILE_STAGE("Sort Draw Items");
	draw_items.sort_custom<DrawItemComparator>();
	uint32_t scene_entry_records = 0;
	for (const GPUScene::VisibleInstance &entry : scene_entries) {
		scene_entry_records += entry.record_count;
	}
	DirectPathStatistics::get_singleton().set_visible_surfaces(
			draw_items.size() + scene_entry_records);
	DirectPathStatistics::get_singleton().set_skinned_draws(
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
				uint32_t(item.input_mask),
				color_format,
				depth_format,
				vrs_enabled,
				1,
				item.pipeline_key.blend_mode,
				item.pipeline_key.depth_test,
				item.pipeline_key.depth_write);
		const RID pipeline = pipeline_cache->get_pipeline(identity, RSE::PIPELINE_SOURCE_DRAW);
		resolved_pipelines.insert(item.pipeline_key, pipeline);
		return pipeline;
	};

	auto set_item_mode = [&](DrawItem &item, ShaderMode p_mode) {
		item.pipeline_key.shader_mode = p_mode;
		item.page_rendering = p_mode != SHADER_MODE_DIRECT;
		item.shader = p_mode == SHADER_MODE_BATCH
				? batch_shader
				: p_mode == SHADER_MODE_PAGE		? page_shader
				: p_mode == SHADER_MODE_FORWARD_PBR ? forward_pbr_shader
													: shader;
		item.shader_semantic_hash = p_mode == SHADER_MODE_BATCH
				? batch_shader_semantic_hash
				: p_mode == SHADER_MODE_PAGE ? page_shader_semantic_hash
				: p_mode == SHADER_MODE_FORWARD_PBR
				? forward_pbr_shader_semantic_hash
				: shader_semantic_hash;
	};

	for (DrawItem &item : draw_items) {
		item.pipeline = resolve_item_pipeline(item);
		if (!item.pipeline.is_valid() &&
				item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_PBR) {
			set_item_mode(item, SHADER_MODE_PAGE);
			item.material_uniform_set = page_uniform_set;
			item.pipeline = resolve_item_pipeline(item);
		}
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
	// Surfaces that moved into the GPU scene table leave the draw item list, so
	// "no deferred draw items" no longer means "nobody renders through the
	// deferred targets": the scene records are drawn and composited inside the
	// same branch. Turning it off here emptied every frame whose opaque geometry
	// was all registered with the scene.
	if (deferred_item_count == 0 && scene_entries.is_empty()) {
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
		if (item.pipeline_key.shader_mode == SHADER_MODE_DIRECT &&
				item.material_uniform_set.is_null()) {
			continue;
		}
		resolved_draw_items.push_back(item);
	}
	draw_items = resolved_draw_items;
	DirectPathStatistics::get_singleton().set_active_pipeline_cache_size(pipeline_cache->get_size());

	auto fallback_item_to_surface = [&](uint32_t p_item_index) {
		DrawItem &item = draw_items.write[p_item_index];
		if (item.pipeline_key.shader_mode == SHADER_MODE_PAGE) {
			set_item_mode(item, SHADER_MODE_DIRECT);
			item.material_uniform_set =
					_get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
			return;
		}
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCH &&
				item.pipeline_key.shader_mode != SHADER_MODE_FORWARD_PBR) {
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
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCH &&
				item.pipeline_key.shader_mode != SHADER_MODE_PAGE &&
				item.pipeline_key.shader_mode != SHADER_MODE_FORWARD_PBR) {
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
	uint32_t next_group_index = 0;
	HashMap<BatchGroupKey, uint32_t, BatchGroupKey> batch_group_indices;
	uint32_t batch_eligible_surfaces = 0;
	for (uint32_t item_index = 0; item_index < uint32_t(draw_items.size()); item_index++) {
		const DrawItem &item = draw_items[item_index];
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCH &&
				item.pipeline_key.shader_mode != SHADER_MODE_PAGE &&
				item.pipeline_key.shader_mode != SHADER_MODE_FORWARD_PBR) {
			continue;
		}
		const bool forward_pbr_group =
				item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_PBR;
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
				item.pipeline_key.shader_mode == SHADER_MODE_PAGE &&
				item.pooled_geometry &&
				next_group_index > 0) {
			const BatchGroup &last_group =
					batch_groups[next_group_index - 1];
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
			if (group_index >= uint32_t(batch_groups.size())) {
				batch_groups.push_back(BatchGroup());
			}
			BatchGroup &group = batch_groups.write[group_index];
			group.item_indices.resize(0);
			group.pipeline_key = item.pipeline_key;
			group.pipeline = item.pipeline;
			group.uniform_set = forward_pbr_group
					? item.material_uniform_set
					: item.pipeline_key.shader_mode == SHADER_MODE_PAGE
					? page_uniform_set
					: batch_uniform_set;
			group.vertex_array = item.pooled_geometry
					? geometry_pool->get_page_vertex_array(item.geometry_page)
					: item.vertex_array;
			group.index_array = item.pooled_geometry
					? geometry_pool->get_page_index_array(item.geometry_page)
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
		batch_groups.write[group_index].item_indices.push_back(
				item_index);
	}
	batch_groups.resize(next_group_index);

	for (const BatchGroup &group : batch_groups) {
		if (group.item_indices.size() <= 1) {
			continue;
		}
		for (uint32_t member_index : group.item_indices) {
			const DrawItem &member = draw_items[member_index];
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
	for (BatchGroup &group : batch_groups) {
		group.command_offset = gpu_storage->get_command_count();
		for (uint32_t position = 0;
				position < uint32_t(group.item_indices.size());
				position++) {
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
	uint32_t deferred_surface_count = 0;
	uint32_t forward_pbr_surface_count = 0;
	uint32_t deferred_fallback_surface_count = 0;
	for (const DrawItem &item : draw_items) {
		if (item.deferred_eligible) {
			deferred_surface_count++;
		} else if (item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_PBR) {
			forward_pbr_surface_count++;
		} else if (item.transparent) {
			deferred_fallback_surface_count++;
		}
	}
	DirectPathStatistics::get_singleton().set_deferred_snapshot(
			deferred_surface_count,
			forward_pbr_surface_count,
			deferred_fallback_surface_count,
			deferred_shadowed_light_count,
			clustered_light_builder
					? clustered_light_builder->get_cell_count()
					: 0,
			cluster_global_light_count,
			cluster_overflow,
			cluster_reference_count,
			cluster_maximum_cell,
			clustered_light_builder
					? clustered_light_builder->get_resource_bytes()
					: 0);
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

	const bool statistics_changed =
			last_surface_count != draw_items.size() ||
			last_transparent_count != transparent_count ||
			last_skinned_count != skinned_count ||
			last_deferred_count != deferred_item_count;
	const bool statistics_logging_enabled =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_FRAME_STATISTICS") == "1";
	const uint64_t statistics_now = OS::get_singleton()->get_ticks_msec();
	const bool initial_statistics =
			!statistics_log_initialized && !draw_items.is_empty();
	const bool periodic_statistics =
			statistics_logging_enabled && statistics_changed &&
			statistics_now - statistics_log_last_msec >= 1000;
	if (initial_statistics || periodic_statistics) {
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
		print_line(vformat(
				"[ClusteredDeferredStats] deferred=%d forward_pbr=%d fallbacks=%d "
				"lights=%d shadowed=%d cluster_cells=%d global=%d overflow=%d "
				"references=%d max_cell=%d memory_bytes=%d",
				int(deferred_surface_count),
				int(forward_pbr_surface_count),
				int(deferred_fallback_surface_count),
				int(deferred_light_count),
				int(deferred_shadowed_light_count),
				int(clustered_light_builder
								? clustered_light_builder->get_cell_count()
								: 0),
				int(cluster_global_light_count),
				int(cluster_overflow),
				int(cluster_reference_count),
				int(cluster_maximum_cell),
				int64_t(clustered_light_builder
								? clustered_light_builder->get_resource_bytes()
								: 0)));
		last_surface_count = draw_items.size();
		last_deferred_count = deferred_item_count;
		last_transparent_count = transparent_count;
		last_skinned_count = skinned_count;
		statistics_log_initialized = true;
		statistics_log_last_msec = statistics_now;
	}
	if (forward_material_compatibility_pass) {
		if (!forward_material_compatibility_pass->prepare(
					p_render_data, p_framebuffer, forward_material_items) &&
				!forward_material_items.is_empty()) {
			WARN_PRINT(
					"[CustomRendererForwardMaterial] compatibility preparation failed");
		}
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
		CUSTOM_RENDERER_PROFILE_STAGE("Upload Deferred Shadows");
		_collect_deferred_shadow_views(p_render_data);
		if (OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
			print_line(vformat(
					"[ClusteredDeferred] shadow records=%d",
					int(deferred_shadow_record_count)));
		}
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
			// The command pass runs before the G-buffer pass. It clears the group
			// counts in prepare(), so the dispatch only has to expand the entries.
			const uint32_t scene_frame_slot = gpu_storage->get_current_slot();
			const RID scene_uniform_set = scene_gpu_active
					? _get_scene_uniform_set(scene_frame_slot)
					: RID();
			bool scene_draw_active = false;
			if (scene_uniform_set.is_valid() && !scene_entries.is_empty()) {
				const uint64_t scene_input_mask =
						(1ULL << RSE::ARRAY_VERTEX) | (1ULL << RSE::ARRAY_NORMAL) |
						(1ULL << RSE::ARRAY_TANGENT) | (1ULL << RSE::ARRAY_TEX_UV);
				if (_ensure_scene_pipelines(
							rd->framebuffer_get_format(deferred_framebuffer),
							RD::VertexFormatID(geometry_pool->get_canonical_vertex_format()),
							scene_input_mask)) {
					CUSTOM_RENDERER_PROFILE_STAGE("Record Scene Commands");
					rd->draw_command_begin_label("CR: Scene Commands");
					if (scene_statistics_enabled) {
						rd->capture_timestamp("CR: Scene Commands GPU Begin");
					}
					scene_draw_active = scene_culling->cull(
							scene_store->get_record_buffer(), scene_entries);
					if (scene_statistics_enabled) {
						rd->capture_timestamp("CR: Scene Commands GPU End");
					}
					rd->draw_command_end_label();
					if (scene_draw_active &&
							(scene_statistics_enabled || scene_selftest_enabled) &&
							!scene_count_read_pending && scene_count_receiver.is_valid()) {
						const uint32_t scene_groups = scene_culling->get_group_count();
						// Snapshot what the CPU expects for the frame whose counts
						// this request returns, so the comparison is per frame.
						scene_expected_counts.resize(scene_groups);
						for (uint32_t group = 0; group < scene_groups; group++) {
							scene_expected_counts.write[group] = 0;
						}
						if (scene_selftest_enabled) {
							uint32_t stale_materials = 0;
							for (const GPUScene::VisibleInstance &entry : scene_entries) {
								for (uint32_t offset = 0; offset < entry.record_count; offset++) {
									const GPUScene::SceneRecord *record =
											scene_store->get_record(entry.first_record + offset);
									if (!record) {
										continue;
									}
									const uint32_t group =
											record->geometry_page * GPUScene::CULL_CLASS_COUNT +
											record->cull_class;
									if (group < scene_groups) {
										scene_expected_counts.write[group] += 1;
									}
									// A record whose material index is no longer owned by
									// the material set would sample the material of
									// another surface.
									if (!scene_material_keys_by_index.has(record->material_index)) {
										stale_materials++;
									}
								}
							}
							if (stale_materials > 0) {
								ERR_PRINT(vformat(
										"[CustomRendererGPU Scene] self-test: %d records "
										"hold a material index the set does not own",
										int(stale_materials)));
							}
							if (scene_groups > 0 &&
									OS::get_singleton()->get_environment(
											"CUSTOM_RENDERER_GPU_SCENE_SELFTEST_CORRUPT") == "1") {
								// Test hook: the expectation no longer matches what the
								// pass writes, so the self-test has to report it.
								scene_expected_counts.write[0] += 1;
							}
						}
						scene_count_read_pending = true;
						scene_count_request_frame = Engine::get_singleton()->get_frames_drawn();
						const Error error = rd->buffer_get_data_async(
								scene_culling->get_count_buffer(),
								callable_mp(scene_count_receiver.ptr(),
										&SceneCountReceiver::receive_counts),
								0, scene_groups * sizeof(uint32_t));
						if (error != OK) {
							scene_count_read_pending = false;
						}
					}
				}
			}
			rd->draw_command_begin_label("CR: Deferred Surface");
			const RD::DrawListID surface_draw_list = rd->draw_list_begin(
					deferred_framebuffer,
					RD::DRAW_CLEAR_ALL,
					surface_clear_colors,
					0.0f,
					0);
			if (surface_draw_list != RD::INVALID_ID) {
				DirectPathStatistics::get_singleton().set_draw_list_active(true);
				if (scene_draw_active) {
					const uint32_t scene_group_count = scene_culling->get_group_count();
					for (uint32_t scene_group = 0; scene_group < scene_group_count;
							scene_group++) {
						const uint32_t scene_capacity =
								scene_culling->get_group_capacity(scene_group);
						if (scene_capacity == 0) {
							continue;
						}
						const uint32_t scene_page =
								scene_group / GPUScene::CULL_CLASS_COUNT;
						const uint32_t scene_cull_class =
								scene_group % GPUScene::CULL_CLASS_COUNT;
						const RID scene_vertex_array =
								geometry_pool->get_page_vertex_array(scene_page);
						const RID scene_index_array =
								geometry_pool->get_page_index_array(scene_page);
						if (scene_group_pipelines[scene_cull_class].is_null() ||
								scene_vertex_array.is_null() || scene_index_array.is_null()) {
							continue;
						}
						rd->draw_list_bind_render_pipeline(surface_draw_list,
								scene_group_pipelines[scene_cull_class]);
						rd->draw_list_bind_uniform_set(surface_draw_list,
								scene_uniform_set, 0);
						rd->draw_list_bind_vertex_array(surface_draw_list,
								scene_vertex_array);
						rd->draw_list_bind_index_array(surface_draw_list,
								scene_index_array);
						rd->draw_list_draw_indirect_count(surface_draw_list, true,
								scene_culling->get_command_buffer(),
								scene_culling->get_group_offset(scene_group) *
										sizeof(GPUBatching::IndirectIndexedCommand),
								scene_culling->get_count_buffer(),
								scene_group * sizeof(uint32_t),
								scene_capacity,
								sizeof(GPUBatching::IndirectIndexedCommand));
					}
				}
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
			rd->draw_command_end_label();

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
			rd->draw_command_begin_label("CR: Deferred Lighting");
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
				CUSTOM_RENDERER_PROFILE_STAGE("Deferred Shadow Sampling");
				rd->draw_command_begin_label("CR: Deferred Shadow Sampling");
				rd->draw_list_draw(final_draw_list, false, 1, 3);
				rd->draw_command_end_label();
				rd->draw_list_end();
				DirectPathStatistics::get_singleton().set_draw_list_active(false);
			}
			rd->draw_command_end_label();
			if (final_draw_list != RD::INVALID_ID) {
				CUSTOM_RENDERER_PROFILE_STAGE("Record Transparent Lighting");
				rd->draw_command_begin_label("CR: Forward Clustered PBR");
				const RD::DrawListID fallback_draw_list =
						rd->draw_list_begin(p_framebuffer);
				if (fallback_draw_list == RD::INVALID_ID) {
					ERR_PRINT("[ClusteredDeferred] unable to begin the forward fallback draw list");
					rd->draw_command_end_label();
					deferred_active = false;
					return;
				}
				DirectPathStatistics::get_singleton().set_draw_list_active(true);
				Vector<int32_t> forward_group_at_item;
				forward_group_at_item.resize(draw_items.size());
				forward_group_at_item.fill(-1);
				Vector<uint8_t> grouped_forward_items;
				grouped_forward_items.resize(draw_items.size());
				grouped_forward_items.fill(0);
				for (uint32_t group_index = 0;
						group_index < uint32_t(batch_groups.size());
						group_index++) {
					const BatchGroup &group = batch_groups[group_index];
					if ((group.pipeline_key.shader_mode !=
										SHADER_MODE_FORWARD_PBR &&
								group.pipeline_key.shader_mode !=
										SHADER_MODE_PAGE) ||
							group.command_count == 0 ||
							group.first_item_index >=
									uint32_t(draw_items.size())) {
						continue;
					}
					forward_group_at_item.write[group.first_item_index] =
							int32_t(group_index);
					for (const uint32_t item_index :
							group.item_indices) {
						grouped_forward_items.write[item_index] = 1;
					}
				}
				const bool native_multi_draw =
						rd->has_feature(RD::SUPPORTS_MULTI_DRAW_INDIRECT) &&
						rd->has_feature(
								RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) &&
						!force_single_indirect;
				auto draw_forward_group = [&](const BatchGroup &group) {
					if (group.pipeline.is_null() ||
							group.uniform_set.is_null() ||
							group.vertex_array.is_null() ||
							group.index_array.is_null() ||
							group.command_count == 0) {
						return;
					}
					DirectPathStatistics::get_singleton().record_pipeline_bind();
					rd->draw_list_bind_render_pipeline(
							fallback_draw_list, group.pipeline);
					DirectPathStatistics::get_singleton().record_material_bind();
					rd->draw_list_bind_uniform_set(
							fallback_draw_list, group.uniform_set, 0);
					DirectPathStatistics::get_singleton().record_vertex_array_bind();
					rd->draw_list_bind_vertex_array(
							fallback_draw_list, group.vertex_array);
					rd->draw_list_bind_index_array(
							fallback_draw_list, group.index_array);
					const uint32_t command_size =
							sizeof(GPUBatching::IndirectIndexedCommand);
					if (native_multi_draw) {
						rd->draw_list_draw_indirect(
								fallback_draw_list,
								true,
								gpu_storage->get_command_buffer(),
								group.command_offset * command_size,
								group.command_count,
								command_size);
					} else {
						for (uint32_t command = 0;
								command < group.command_count;
								command++) {
							rd->draw_list_draw_indirect(
									fallback_draw_list,
									true,
									gpu_storage->get_command_buffer(),
									(group.command_offset + command) *
											command_size,
									1,
									command_size);
						}
					}
					if (group.pipeline_key.shader_mode ==
							SHADER_MODE_FORWARD_PBR) {
						DirectPathStatistics::get_singleton()
								.record_transparent_draw();
					} else {
						DirectPathStatistics::get_singleton()
								.record_opaque_draw(group.command_count);
						DirectPathStatistics::get_singleton()
								.record_direct_fallback_draw();
					}
				};
				RID previous_pipeline;
				RID previous_uniform_set;
				RID previous_vertex_array;
				RID previous_index_array;
				for (uint32_t item_index = 0;
						item_index < uint32_t(draw_items.size());
						item_index++) {
					const DrawItem &item = draw_items[item_index];
					if (grouped_forward_items[item_index] != 0) {
						const int32_t group_index =
								forward_group_at_item[item_index];
						if (group_index >= 0) {
							draw_forward_group(
									batch_groups[group_index]);
						}
						continue;
					}
					if (item.deferred_eligible ||
							item.pipeline.is_null() ||
							item.material_uniform_set.is_null()) {
						continue;
					}
					if (previous_pipeline != item.pipeline) {
						DirectPathStatistics::get_singleton().record_pipeline_bind();
						rd->draw_list_bind_render_pipeline(
								fallback_draw_list, item.pipeline);
						previous_pipeline = item.pipeline;
					}
					if (previous_uniform_set != item.material_uniform_set) {
						DirectPathStatistics::get_singleton().record_material_bind();
						rd->draw_list_bind_uniform_set(
								fallback_draw_list,
								item.material_uniform_set,
								0);
						previous_uniform_set = item.material_uniform_set;
					}
					if (previous_vertex_array != item.vertex_array) {
						DirectPathStatistics::get_singleton().record_vertex_array_bind();
						rd->draw_list_bind_vertex_array(
								fallback_draw_list, item.vertex_array);
						previous_vertex_array = item.vertex_array;
					}
					if (item.index_array.is_valid() &&
							previous_index_array != item.index_array) {
						rd->draw_list_bind_index_array(
								fallback_draw_list, item.index_array);
						previous_index_array = item.index_array;
					}
					if (item.pipeline_key.shader_mode == SHADER_MODE_PAGE) {
						const BatchDrawIndex draw_index = { item.instance_index };
						rd->draw_list_set_push_constant(
								fallback_draw_list,
								&draw_index,
								sizeof(draw_index));
					} else {
						DirectDrawData draw_data;
						store_affine_transform(item.transform, draw_data.transform);
						draw_data.albedo[0] = item.albedo.r;
						draw_data.albedo[1] = item.albedo.g;
						draw_data.albedo[2] = item.albedo.b;
						draw_data.albedo[3] = item.albedo.a;
						draw_data.sampler_class = item.sampler_class;
						draw_data.flags = item.material_flags;
						draw_data.uv_transform[0] = item.uv1_scale.x;
						draw_data.uv_transform[1] = item.uv1_scale.y;
						draw_data.uv_transform[2] = item.uv1_offset.x;
						draw_data.uv_transform[3] = item.uv1_offset.y;
						rd->draw_list_set_push_constant(
								fallback_draw_list,
								&draw_data,
								sizeof(draw_data));
					}
					if (item.point_size_emulated) {
						rd->draw_list_draw(
								fallback_draw_list,
								false,
								item.vertex_count,
								6);
					} else if (item.index_array.is_valid()) {
						rd->draw_list_draw(
								fallback_draw_list, true, 1, 0);
					} else {
						rd->draw_list_draw(
								fallback_draw_list,
								false,
								1,
								item.vertex_count);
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
				rd->draw_command_end_label();
				CUSTOM_RENDERER_PROFILE_STAGE("Composite And Transparent Complete");
				if (forward_material_compatibility_pass) {
					forward_material_compatibility_pass->render(
							p_render_data, p_framebuffer);
				}
				pipeline_cache->end_frame();
				return;
			}
			DirectPathStatistics::get_singleton().set_draw_list_active(false);
		}
		deferred_active = false;
	}

	Vector<Color> clear_colors;
	clear_colors.push_back(p_clear_color);
	rd->draw_command_begin_label("CR: Base Color And Editor Overlay");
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
		if (group.pipeline_key.shader_mode == SHADER_MODE_FORWARD_PBR) {
			DirectPathStatistics::get_singleton().record_transparent_draw();
		} else {
			DirectPathStatistics::get_singleton().record_opaque_draw(
					group.command_count);
		}
	};

	auto draw_direct_item = [&](const DrawItem &item, RD::DrawListID p_draw_list) {
		if (item.pipeline.is_null() || item.material_uniform_set.is_null()) {
			return;
		}
		DirectPathStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(p_draw_list, item.pipeline);
		DirectPathStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(p_draw_list, item.material_uniform_set, 0);
		DirectPathStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(p_draw_list, item.vertex_array);
		if (item.index_array.is_valid()) {
			rd->draw_list_bind_index_array(p_draw_list, item.index_array);
		}
		if (item.pipeline_key.shader_mode == SHADER_MODE_PAGE) {
			if (OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_PUSH_DIAGNOSTICS") == "1") {
				static bool direct_page_printed = false;
				if (!direct_page_printed) {
					direct_page_printed = true;
					print_line(vformat(
							"[CustomPush] direct_page pipeline=0x%x shader=0x%x shader_mode=%d",
							item.pipeline.get_id(),
							item.shader.get_id(),
							int(item.pipeline_key.shader_mode)));
				}
			}
			const BatchDrawIndex draw_index = { item.instance_index };
			rd->draw_list_set_push_constant(p_draw_list, &draw_index, sizeof(BatchDrawIndex));
		} else {
			DirectDrawData draw_data;
			store_affine_transform(item.transform, draw_data.transform);
			draw_data.albedo[0] = item.albedo.r;
			draw_data.albedo[1] = item.albedo.g;
			draw_data.albedo[2] = item.albedo.b;
			draw_data.albedo[3] = item.albedo.a;
			draw_data.sampler_class = item.sampler_class;
			draw_data.flags = item.material_flags;
			draw_data.uv_transform[0] = item.uv1_scale.x;
			draw_data.uv_transform[1] = item.uv1_scale.y;
			draw_data.uv_transform[2] = item.uv1_offset.x;
			draw_data.uv_transform[3] = item.uv1_offset.y;
			rd->draw_list_set_push_constant(p_draw_list, &draw_data, sizeof(DirectDrawData));
		}
		if (item.point_size_emulated) {
			rd->draw_list_draw(p_draw_list, false, item.vertex_count, 6);
		} else if (item.index_array.is_valid()) {
			rd->draw_list_draw(p_draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(p_draw_list, false, 1, item.vertex_count);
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
		if (item.pipeline_key.shader_mode == SHADER_MODE_BATCH ||
				item.pipeline_key.shader_mode == SHADER_MODE_PAGE ||
				item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_PBR) {
			const int32_t group_index = group_at_item[item_index];
			if (group_index >= 0) {
				draw_batch_group(batch_groups[group_index]);
			}
			continue;
		}
		draw_direct_item(item, draw_list);
	}

	rd->draw_list_end();
	DirectPathStatistics::get_singleton().set_draw_list_active(false);
	rd->draw_command_end_label();
	if (forward_material_compatibility_pass) {
		forward_material_compatibility_pass->render(
				p_render_data, p_framebuffer);
	}
	pipeline_cache->end_frame();
}

void BaseColorShadingStrategy::release() {
	if (cluster_statistics_receiver.is_valid()) {
		cluster_statistics_receiver->set_owner(nullptr);
	}
	cluster_statistics_read_in_flight = false;
	cluster_statistics_read_pending = false;
	cluster_statistics_receiver.unref();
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
	for (uint32_t slot = 0; slot < GPUBatching::Budgets::FRAMES_IN_FLIGHT; slot++) {
		if (scene_uniform_sets[slot].is_valid() && rd->uniform_set_is_valid(scene_uniform_sets[slot])) {
			rd->free_rid(scene_uniform_sets[slot]);
		}
		scene_uniform_sets[slot] = RID();
		scene_uniform_set_page_counts[slot] = 0;
		scene_uniform_set_record_buffers[slot] = RID();
	}
	// The pipelines belong to the pipeline cache.
	for (uint32_t cull_class = 0; cull_class < GPUScene::CULL_CLASS_COUNT; cull_class++) {
		scene_group_pipelines[cull_class] = RID();
	}
	scene_group_pipeline_format = RD::INVALID_FORMAT_ID;
	scene_group_pipeline_vertex_format = 0;
	for (RID &uniform_set : batch_uniform_sets) {
		if (uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set)) {
			rd->free_rid(uniform_set);
		}
		uniform_set = RID();
	}
	for (uint32_t &page_count : batch_uniform_set_page_counts) {
		page_count = 0;
	}
	for (RID &uniform_set : forward_pbr_uniform_sets) {
		if (uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set)) {
			rd->free_rid(uniform_set);
		}
		uniform_set = RID();
	}
	for (uint32_t &page_count : forward_pbr_uniform_set_page_counts) {
		page_count = 0;
	}
	for (uint32_t &generation : forward_pbr_uniform_set_generations) {
		generation = 0;
	}
	for (RID &texture : forward_pbr_directional_shadows) {
		texture = RID();
	}
	for (RID &texture : forward_pbr_positional_shadows) {
		texture = RID();
	}
	for (RID &uniform_set : deferred_page_uniform_sets) {
		if (uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set)) {
			rd->free_rid(uniform_set);
		}
		uniform_set = RID();
	}
	for (uint32_t &page_count : deferred_page_uniform_set_page_counts) {
		page_count = 0;
	}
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
	if (scene_culling) {
		scene_culling->release();
		memdelete(scene_culling);
		scene_culling = nullptr;
	}
	GPUScene::active_culling = nullptr;
	if (scene_store) {
		scene_store->release();
		memdelete(scene_store);
		scene_store = nullptr;
	}
	GPUScene::active_store = nullptr;
	scene_materials.clear();
	scene_material_keys_by_index.clear();
	if (scene_count_receiver.is_valid()) {
		scene_count_receiver->set_owner(nullptr);
	}
	scene_count_read_pending = false;
	scene_count_receiver.unref();
	scene_drawn_records = 0;
	scene_cpu_frames = 0;
	scene_live_instances = 0;
	scene_entries.clear();
	scene_mesh_release_serial.clear();
	scene_release_serial_seen = 0;
	scene_release_epoch = 0;
	scene_released_range_count = 0;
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
	if (clustered_light_builder) {
		clustered_light_builder->release();
		memdelete(clustered_light_builder);
		clustered_light_builder = nullptr;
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
	if (deferred_visible_light_buffer.is_valid()) {
		rd->free_rid(deferred_visible_light_buffer);
		deferred_visible_light_buffer = RID();
	}
	if (deferred_shadow_view_buffer.is_valid()) {
		rd->free_rid(deferred_shadow_view_buffer);
		deferred_shadow_view_buffer = RID();
	}
	light_record_slots.clear();
	light_record_cache.clear();
	light_record_last_used.clear();
	light_record_present.clear();
	light_record_valid.clear();
	free_light_record_slots.clear();
	deferred_visible_light_indices.clear();
	light_frame_serial = 1;
	light_records_updated = 0;
	light_records_recycled = 0;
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
	if (forward_pbr_shader.is_valid()) {
		rd->free_rid(forward_pbr_shader);
		forward_pbr_shader = RID();
	}
	if (deferred_surface_shader.is_valid()) {
		rd->free_rid(deferred_surface_shader);
		deferred_surface_shader = RID();
	}
	if (scene_surface_shader.is_valid()) {
		rd->free_rid(scene_surface_shader);
		scene_surface_shader = RID();
		scene_surface_shader_semantic_hash = 0;
	}
	if (deferred_lighting_shader.is_valid()) {
		rd->free_rid(deferred_lighting_shader);
		deferred_lighting_shader = RID();
	}

	draw_items.clear();
	batch_groups.clear();
	cached_surface_inputs.clear();
	material_resolutions.clear();
	deferred_active = false;
	initialized = false;
}

void BaseColorShadingStrategy::_on_scene_counts_readback(
		const PackedByteArray &p_data) {
	scene_count_read_pending = false;
	if (p_data.size() < int(sizeof(uint32_t))) {
		return;
	}
	const uint32_t *counts = reinterpret_cast<const uint32_t *>(p_data.ptr());
	const uint32_t group_count = p_data.size() / sizeof(uint32_t);
	uint32_t drawn = 0;
	for (uint32_t group = 0; group < group_count; group++) {
		drawn += counts[group];
	}
	scene_drawn_records = drawn;

	if (scene_selftest_enabled) {
		uint32_t expected = 0;
		int first_mismatch = -1;
		uint32_t mismatch_expected = 0;
		uint32_t mismatch_drawn = 0;
		for (uint32_t group = 0; group < group_count; group++) {
			const uint32_t wanted = group < uint32_t(scene_expected_counts.size())
					? scene_expected_counts[group]
					: 0;
			expected += wanted;
			if (first_mismatch < 0 && counts[group] != wanted) {
				first_mismatch = int(group);
				mismatch_expected = wanted;
				mismatch_drawn = counts[group];
			}
		}
		if (first_mismatch >= 0 || expected != drawn) {
			scene_selftest_mismatches++;
			ERR_PRINT(vformat(
					"[CustomRendererGPU Scene] self-test mismatch: drawn=%d expected=%d "
					"group=%d group_drawn=%d group_expected=%d frames=%d",
					int(drawn),
					int(expected),
					first_mismatch,
					int(mismatch_drawn),
					int(mismatch_expected),
					int(scene_selftest_mismatches)));
		}
	}
}

void BaseColorShadingStrategy::_on_cluster_statistics_readback(
		const PackedByteArray &p_data) {
	cluster_statistics_read_in_flight = false;
	if (p_data.size() < int(4 * sizeof(uint32_t))) {
		return;
	}
	const uint32_t *runtime =
			reinterpret_cast<const uint32_t *>(p_data.ptr());
	cluster_global_light_count = runtime[0];
	cluster_overflow = runtime[1];
	cluster_reference_count = runtime[2];
	cluster_maximum_cell = runtime[3];
}
