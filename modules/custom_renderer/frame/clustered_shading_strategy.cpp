/**************************************************************************/
/*  clustered_shading_strategy.cpp                                       */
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

#include "core/custom_geometry_instance.h"
#include "frame/custom_renderer_profiling.h"
#include "tools/direct_path_statistics.h"
#include "shaders/clustered_deferred_dfg.glsl.gen.h"
#include "shaders/clustered_deferred_lighting.glsl.gen.h"
#include "shaders/clustered_deferred_surface.glsl.gen.h"
#include "shaders/clustered_forward_pbr.glsl.gen.h"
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

#include <cstring>

#include "frame/clustered_shading_strategy_internal.h"

class SceneCountReceiver : public RefCounted {
	GDCLASS(SceneCountReceiver, RefCounted)

	ClusteredShadingStrategy *owner = nullptr;

protected:
	static void _bind_methods() {}

public:
	void set_owner(ClusteredShadingStrategy *p_owner) {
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

	ClusteredShadingStrategy *owner = nullptr;

protected:
	static void _bind_methods() {}

public:
	void set_owner(ClusteredShadingStrategy *p_owner) {
		owner = p_owner;
	}

	void receive_statistics(const PackedByteArray &p_data) {
		if (owner) {
			owner->_on_cluster_statistics_readback(p_data);
		}
	}
};

ClusteredShadingStrategy::ClusteredShadingStrategy() {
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

ClusteredShadingStrategy::~ClusteredShadingStrategy() {
	release();
}

void ClusteredShadingStrategy::_initialize() {
	if (initialized) {
		return;
	}
	String feature_error;
	ERR_FAIL_COND_MSG(!render_features.initialize(feature_error), feature_error);
	if (!cluster_statistics_receiver.is_valid()) {
		cluster_statistics_receiver.instantiate();
		cluster_statistics_receiver->set_owner(this);
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	Error err = shader_file->parse_versions_from_text(surface_fallback_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the clustered surface fallback shader.");

	shader = rd->shader_create_from_spirv(shader_file->get_spirv_stages(), "ClusteredSurfaceFallback");
	ERR_FAIL_COND(shader.is_null());
	shader_semantic_hash = material_shader_semantic_hash(surface_fallback_shader_glsl);

	Ref<RDShaderFile> page_shader_file;
	page_shader_file.instantiate();
	err = page_shader_file->parse_versions_from_text(surface_material_page_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the clustered material-page shader.");
	page_shader = rd->shader_create_from_spirv(page_shader_file->get_spirv_stages(), "ClusteredSurfaceMaterialPage");
	ERR_FAIL_COND(page_shader.is_null());
	page_shader_semantic_hash = material_shader_semantic_hash(surface_material_page_shader_glsl);

	Ref<RDShaderFile> batch_shader_file;
	batch_shader_file.instantiate();
	err = batch_shader_file->parse_versions_from_text(surface_batched_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the clustered batched surface shader.");
	batch_shader = rd->shader_create_from_spirv(batch_shader_file->get_spirv_stages(), "ClusteredSurfaceBatched");
	ERR_FAIL_COND(batch_shader.is_null());
	batch_shader_semantic_hash = material_shader_semantic_hash(surface_batched_shader_glsl);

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

	// The same shader compiled for surfaces whose vertices come from MeshStorage's
	// deformed buffers: those carry a packed axis and tangent instead of the SNORM
	// attributes the geometry pool writes.
	// A shader section has to start with its own tag, so the define goes into each
	// section instead of in front of the file.
	String packed_forward_source;
	{
		const String source = clustered_forward_pbr_shader_glsl;
		const Vector<String> source_lines = source.split("\n");
		for (const String &line : source_lines) {
			packed_forward_source += line + "\n";
			// the version and the defines Godot injects have to stay first
			if (line.begins_with("#VERSION_DEFINES")) {
				packed_forward_source += "#define CUSTOM_RENDERER_PACKED_VERTEX 1\n";
			}
		}
	}
	Ref<RDShaderFile> forward_pbr_packed_file;
	forward_pbr_packed_file.instantiate();
	err = forward_pbr_packed_file->parse_versions_from_text(packed_forward_source);
	if (err != OK) {
		forward_pbr_packed_file->print_errors("ClusteredForwardPBRPacked");
	}
	ERR_FAIL_COND_MSG(
			err != OK, "Unable to parse the clustered forward PBR shader.");
	forward_pbr_packed_shader = rd->shader_create_from_spirv(
			forward_pbr_packed_file->get_spirv_stages(),
			"ClusteredForwardPBRPacked");
	ERR_FAIL_COND(forward_pbr_packed_shader.is_null());
	forward_pbr_packed_shader_semantic_hash =
			material_shader_semantic_hash(packed_forward_source.utf8().get_data());

	bool deferred_shaders_valid = true;
	String deferred_surface_source;
	String surface_error;
	ERR_FAIL_COND_MSG(!SurfaceOutputs::assemble_shader(clustered_deferred_surface_shader_glsl,
							  5, {}, deferred_surface_source, surface_error),
			surface_error);
	Ref<RDShaderFile> deferred_surface_shader_file;
	deferred_surface_shader_file.instantiate();
	err = deferred_surface_shader_file->parse_versions_from_text(deferred_surface_source);
	if (err == OK) {
		deferred_surface_shader = rd->shader_create_from_spirv(
				deferred_surface_shader_file->get_spirv_stages(),
				"CustomClusteredDeferredSurface");
		deferred_surface_shader_semantic_hash =
				material_shader_semantic_hash(deferred_surface_source.utf8().get_data());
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
			deferred_surface_source.replace(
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
	err = deferred_lighting_shader_file->parse_versions_from_text(clustered_deferred_lighting_shader_glsl);
	if (err == OK) {
		deferred_lighting_shader = rd->shader_create_from_spirv(
				deferred_lighting_shader_file->get_spirv_stages(),
				"CustomClusteredDeferredLighting");
		deferred_lighting_shader_semantic_hash = String(clustered_deferred_lighting_shader_glsl).hash64();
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
	err = dfg_shader_file->parse_versions_from_text(clustered_deferred_dfg_shader_glsl);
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

void ClusteredShadingStrategy::_collect_deferred_shadow_views(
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

bool ClusteredShadingStrategy::_prepare_scene(RenderDataRD *p_render_data, RID p_framebuffer) {
	CUSTOM_RENDERER_PROFILE_STAGE("Initialize Shading Strategy");
	RendererStatistics::get_singleton().begin_frame();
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
	pipeline_cache->frame_begin();
	gpu_storage->frame_begin();
	geometry_pool->frame_begin();
	material_page_pool->frame_begin();
	clustered_light_builder->frame_begin();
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
				!scene_store->frame_begin() || !scene_culling->frame_begin()) {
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
			// The cache belongs to the geometry pool: what it holds is a pool
			// allocation, so the two are released together.
			BatchingGeometryPool::SurfaceInputs *cached_surface =
					cacheable_surface
					? geometry_pool->find_surface(surface_cache_key)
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
					cached.last_used_frame = material_resolution_frame;
					cached.pooled_geometry = pooled_geometry;
					geometry_pool->store_surface(surface_cache_key, cached);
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
					? SHADER_MODE_BATCHED
					: page_rendering && storage_records_valid ? SHADER_MODE_MATERIAL_PAGE
															  : SHADER_MODE_FALLBACK;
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
		if (!scene_store->frame_end()) {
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
	RendererStatistics::get_singleton().set_scene_snapshot(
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

	if (material_resolution_frame % 120 == 0) {
		geometry_pool->prune_surfaces(material_resolution_frame, 120);
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Collect: Geometry Pool End");
	geometry_pool->frame_end();
	material_page_pool->frame_end();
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
	RendererStatistics::get_singleton().set_geometry_surface_counts(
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
		if (item.pipeline_key.shader_mode != SHADER_MODE_MATERIAL_PAGE) {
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
		item.pipeline_key.shader_mode = SHADER_MODE_FALLBACK;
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
			? _get_forward_pbr_uniform_set(frame_slot, false)
			: RID();
	const RID forward_pbr_packed_uniform_set =
			deferred_active && forward_pbr_enabled
			? _get_forward_pbr_uniform_set(frame_slot, true)
			: RID();
	if (forward_pbr_uniform_set.is_valid()) {
		for (DrawItem &item : draw_items) {
			if (!item.forward_pbr_eligible) {
				continue;
			}
			item.pipeline_key.shader_mode = SHADER_MODE_FORWARD_LIT;
			const bool packed_forward = item.packed_vertex;
			item.shader = packed_forward ? forward_pbr_packed_shader
										 : forward_pbr_shader;
			item.shader_semantic_hash = packed_forward
					? forward_pbr_packed_shader_semantic_hash
					: forward_pbr_shader_semantic_hash;
			item.material_uniform_set = packed_forward
					? forward_pbr_packed_uniform_set
					: forward_pbr_uniform_set;
		}
	}
	if (material_resolution_frame % 120 == 0) {
		material_page_pool->prune_resolutions(material_resolution_frame, 120);
	}
	const RID batch_uniform_set = _get_batch_uniform_set(frame_slot);

	CUSTOM_RENDERER_PROFILE_STAGE("Sort Draw Items");
	draw_items.sort_custom<DrawItemComparator>();
	uint32_t scene_entry_records = 0;
	for (const GPUScene::VisibleInstance &entry : scene_entries) {
		scene_entry_records += entry.record_count;
	}
	RendererStatistics::get_singleton().set_visible_surfaces(
			draw_items.size() + scene_entry_records);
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
		if (force_batch_pipeline_failure && item.pipeline_key.shader_mode == SHADER_MODE_BATCHED) {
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
		item.page_rendering = p_mode != SHADER_MODE_FALLBACK;
		const bool packed_forward =
				p_mode == SHADER_MODE_FORWARD_LIT && item.packed_vertex;
		item.shader = p_mode == SHADER_MODE_BATCHED
				? batch_shader
				: p_mode == SHADER_MODE_MATERIAL_PAGE		? page_shader
				: p_mode == SHADER_MODE_FORWARD_LIT
				? (packed_forward ? forward_pbr_packed_shader : forward_pbr_shader)
				: shader;
		item.shader_semantic_hash = p_mode == SHADER_MODE_BATCHED
				? batch_shader_semantic_hash
				: p_mode == SHADER_MODE_MATERIAL_PAGE ? page_shader_semantic_hash
				: p_mode == SHADER_MODE_FORWARD_LIT
				? (packed_forward ? forward_pbr_packed_shader_semantic_hash
								  : forward_pbr_shader_semantic_hash)
				: shader_semantic_hash;
	};

	for (DrawItem &item : draw_items) {
		item.pipeline = resolve_item_pipeline(item);
		if (!item.pipeline.is_valid() &&
				item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_LIT) {
			set_item_mode(item, SHADER_MODE_MATERIAL_PAGE);
			item.material_uniform_set = page_uniform_set;
			item.pipeline = resolve_item_pipeline(item);
		}
		if (!item.pipeline.is_valid() && item.pipeline_key.shader_mode == SHADER_MODE_BATCHED) {
			set_item_mode(item, SHADER_MODE_MATERIAL_PAGE);
			item.material_uniform_set = page_uniform_set;
			item.pipeline = resolve_item_pipeline(item);
		}
		if ((!item.pipeline.is_valid() || item.material_uniform_set.is_null()) &&
				item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE) {
			set_item_mode(item, SHADER_MODE_FALLBACK);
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
			key.shader_mode = SHADER_MODE_FALLBACK;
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
			if (item.pipeline_key.shader_mode != SHADER_MODE_BATCHED) {
				continue;
			}
			set_item_mode(item, SHADER_MODE_MATERIAL_PAGE);
			item.pipeline = resolve_item_pipeline(item);
			item.material_uniform_set = page_uniform_set;
			if (!item.pipeline.is_valid() || item.material_uniform_set.is_null()) {
				set_item_mode(item, SHADER_MODE_FALLBACK);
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
		if (item.pipeline_key.shader_mode == SHADER_MODE_FALLBACK &&
				item.material_uniform_set.is_null()) {
			continue;
		}
		resolved_draw_items.push_back(item);
	}
	draw_items = resolved_draw_items;
	RendererStatistics::get_singleton().set_active_pipeline_cache_size(pipeline_cache->get_size());

	auto fallback_item_to_surface = [&](uint32_t p_item_index) {
		DrawItem &item = draw_items.write[p_item_index];
		if (item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE) {
			set_item_mode(item, SHADER_MODE_FALLBACK);
			item.material_uniform_set =
					_get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
			return;
		}
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCHED &&
				item.pipeline_key.shader_mode != SHADER_MODE_FORWARD_LIT) {
			return;
		}
		set_item_mode(item, SHADER_MODE_MATERIAL_PAGE);
		item.material_uniform_set = page_uniform_set;
		item.pipeline = resolve_item_pipeline(item);
		if (!item.pipeline.is_valid() || item.material_uniform_set.is_null()) {
			set_item_mode(item, SHADER_MODE_FALLBACK);
			item.material_uniform_set = _get_texture_uniform_set(item.texture, frame_slot);
			item.pipeline = resolve_item_pipeline(item);
		}
	};

	uint32_t remaining_indirect_commands = gpu_storage->get_command_capacity();
	uint32_t capacity_fallbacks = 0;
	for (uint32_t item_index = 0; item_index < uint32_t(draw_items.size()); item_index++) {
		DrawItem &item = draw_items.write[item_index];
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCHED &&
				item.pipeline_key.shader_mode != SHADER_MODE_MATERIAL_PAGE &&
				item.pipeline_key.shader_mode != SHADER_MODE_FORWARD_LIT) {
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
		if (item.pipeline_key.shader_mode != SHADER_MODE_BATCHED &&
				item.pipeline_key.shader_mode != SHADER_MODE_MATERIAL_PAGE &&
				item.pipeline_key.shader_mode != SHADER_MODE_FORWARD_LIT) {
			continue;
		}
		const bool forward_pbr_group =
				item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_LIT;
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
				item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE &&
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
					: item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE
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
		} else if (item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_LIT) {
			forward_pbr_surface_count++;
		} else if (item.transparent) {
			deferred_fallback_surface_count++;
		}
	}
	RendererStatistics::get_singleton().set_deferred_snapshot(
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
	RendererStatistics::get_singleton().set_batch_snapshot(
			batch_groups.size(),
			batch_eligible_surfaces,
			batch_command_count,
			indirect_submissions,
			native_multi_draw ? 0 : batch_command_count,
			gpu_storage->get_invalid_command_ranges());

	CUSTOM_RENDERER_PROFILE_STAGE("Upload Batching Data");
	gpu_storage->frame_end();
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

void ClusteredShadingStrategy::_record_scene(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) {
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
				RendererStatistics::get_singleton().set_draw_list_active(true);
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
					RendererStatistics::get_singleton().record_pipeline_bind();
					rd->draw_list_bind_render_pipeline(surface_draw_list, item.deferred_pipeline);
					RendererStatistics::get_singleton().record_material_bind();
					rd->draw_list_bind_uniform_set(surface_draw_list, item.deferred_uniform_set, 0);
					RendererStatistics::get_singleton().record_vertex_array_bind();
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
				RendererStatistics::get_singleton().set_draw_list_active(false);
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
				RendererStatistics::get_singleton().set_draw_list_active(true);
				rd->draw_list_bind_render_pipeline(
						final_draw_list, deferred_lighting_pipeline);
				rd->draw_list_bind_uniform_set(
						final_draw_list, deferred_lighting_uniform_set, 0);
				CUSTOM_RENDERER_PROFILE_STAGE("Deferred Shadow Sampling");
				rd->draw_command_begin_label("CR: Deferred Shadow Sampling");
				rd->draw_list_draw(final_draw_list, false, 1, 3);
				rd->draw_command_end_label();
				rd->draw_list_end();
				RendererStatistics::get_singleton().set_draw_list_active(false);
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
				RendererStatistics::get_singleton().set_draw_list_active(true);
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
										SHADER_MODE_FORWARD_LIT &&
								group.pipeline_key.shader_mode !=
										SHADER_MODE_MATERIAL_PAGE) ||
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
					RendererStatistics::get_singleton().record_pipeline_bind();
					rd->draw_list_bind_render_pipeline(
							fallback_draw_list, group.pipeline);
					RendererStatistics::get_singleton().record_material_bind();
					rd->draw_list_bind_uniform_set(
							fallback_draw_list, group.uniform_set, 0);
					RendererStatistics::get_singleton().record_vertex_array_bind();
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
							SHADER_MODE_FORWARD_LIT) {
						RendererStatistics::get_singleton()
								.record_transparent_draw();
					} else {
						RendererStatistics::get_singleton()
								.record_opaque_draw(group.command_count);
						RendererStatistics::get_singleton()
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
						RendererStatistics::get_singleton().record_pipeline_bind();
						rd->draw_list_bind_render_pipeline(
								fallback_draw_list, item.pipeline);
						previous_pipeline = item.pipeline;
					}
					if (previous_uniform_set != item.material_uniform_set) {
						RendererStatistics::get_singleton().record_material_bind();
						rd->draw_list_bind_uniform_set(
								fallback_draw_list,
								item.material_uniform_set,
								0);
						previous_uniform_set = item.material_uniform_set;
					}
					if (previous_vertex_array != item.vertex_array) {
						RendererStatistics::get_singleton().record_vertex_array_bind();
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
					if (item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE) {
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
						RendererStatistics::get_singleton().record_transparent_draw();
					} else {
						RendererStatistics::get_singleton().record_opaque_draw();
						RendererStatistics::get_singleton().record_direct_fallback_draw();
					}
				}
				rd->draw_list_end();
				RendererStatistics::get_singleton().set_draw_list_active(false);
				rd->draw_command_end_label();
				CUSTOM_RENDERER_PROFILE_STAGE("Composite And Transparent Complete");
				if (forward_material_compatibility_pass) {
					forward_material_compatibility_pass->render(
							p_render_data, p_framebuffer);
				}
				pipeline_cache->frame_end();
				return;
			}
			RendererStatistics::get_singleton().set_draw_list_active(false);
		}
		deferred_active = false;
	}

	Vector<Color> clear_colors;
	clear_colors.push_back(p_clear_color);
	rd->draw_command_begin_label("CR: Fallback And Editor Overlay");
	const RD::DrawListID draw_list = rd->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear_colors, 0.0f, 0);
	RendererStatistics::get_singleton().set_draw_list_active(true);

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
		RendererStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(draw_list, group.pipeline);
		RendererStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(draw_list, group.uniform_set, 0);
		RendererStatistics::get_singleton().record_vertex_array_bind();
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
		if (group.pipeline_key.shader_mode == SHADER_MODE_FORWARD_LIT) {
			RendererStatistics::get_singleton().record_transparent_draw();
		} else {
			RendererStatistics::get_singleton().record_opaque_draw(
					group.command_count);
		}
	};

	auto draw_direct_item = [&](const DrawItem &item, RD::DrawListID p_draw_list) {
		if (item.pipeline.is_null() || item.material_uniform_set.is_null()) {
			return;
		}
		RendererStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(p_draw_list, item.pipeline);
		RendererStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(p_draw_list, item.material_uniform_set, 0);
		RendererStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(p_draw_list, item.vertex_array);
		if (item.index_array.is_valid()) {
			rd->draw_list_bind_index_array(p_draw_list, item.index_array);
		}
		if (item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE) {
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
			RendererStatistics::get_singleton().record_transparent_draw();
		} else {
			RendererStatistics::get_singleton().record_opaque_draw();
		}
		RendererStatistics::get_singleton().record_direct_fallback_draw();
	};

	for (uint32_t item_index = 0; item_index < uint32_t(draw_items.size()); item_index++) {
		const DrawItem &item = draw_items[item_index];
		if (item.pipeline_key.shader_mode == SHADER_MODE_BATCHED ||
				item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE ||
				item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_LIT) {
			const int32_t group_index = group_at_item[item_index];
			if (group_index >= 0) {
				draw_batch_group(batch_groups[group_index]);
			}
			continue;
		}
		draw_direct_item(item, draw_list);
	}

	rd->draw_list_end();
	RendererStatistics::get_singleton().set_draw_list_active(false);
	rd->draw_command_end_label();
	if (forward_material_compatibility_pass) {
		forward_material_compatibility_pass->render(
				p_render_data, p_framebuffer);
	}
	clustered_light_builder->frame_end();
	pipeline_cache->frame_end();
}

void ClusteredShadingStrategy::release() {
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
	for (RID &uniform_set : forward_pbr_packed_uniform_sets) {
		if (uniform_set.is_valid() && rd->uniform_set_is_valid(uniform_set)) {
			rd->free_rid(uniform_set);
		}
		uniform_set = RID();
	}
	for (ForwardPBRUniformSetState &state : forward_pbr_uniform_set_states) {
		state = ForwardPBRUniformSetState();
	}
	for (ForwardPBRUniformSetState &state :
			forward_pbr_packed_uniform_set_states) {
		state = ForwardPBRUniformSetState();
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
	if (forward_pbr_packed_shader.is_valid()) {
		rd->free_rid(forward_pbr_packed_shader);
		forward_pbr_packed_shader = RID();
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
	// The surface cache lives in the geometry pool and the material resolutions in
	// the page pool; both are cleared when that pool is released, which happens
	// above.
	deferred_active = false;
	initialized = false;
}

void ClusteredShadingStrategy::_on_scene_counts_readback(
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

void ClusteredShadingStrategy::_on_cluster_statistics_readback(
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
