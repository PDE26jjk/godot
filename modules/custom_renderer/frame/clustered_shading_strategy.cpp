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
	String feature_error;
	ERR_FAIL_COND_MSG(!render_features.add(surface_routing, feature_error), feature_error);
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

bool ClusteredShadingStrategy::_begin_scene(RenderDataRD *p_render_data) {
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
	return true;
}

void ClusteredShadingStrategy::_record_scene(FrameGraph::PassContext &p_pass, RenderDataRD *p_render_data,
		RID p_framebuffer, const Color &p_clear_color) {
	const auto &lists = surface_routing.get_lists();
	const Span<DrawItem> routed_draws = p_pass.read_list<DrawItem>(lists.draws);
	const Span<BatchGroup> routed_batches = p_pass.read_list<BatchGroup>(lists.batches);
	const Span<GPUScene::VisibleInstance> routed_instances =
			p_pass.read_list<GPUScene::VisibleInstance>(lists.scene_instances);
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
			if (scene_uniform_set.is_valid() && !routed_instances.is_empty()) {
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
							scene_store->get_record_buffer(), routed_instances);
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
							for (const GPUScene::VisibleInstance &entry : routed_instances) {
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
				for (const DrawItem &item : routed_draws) {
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
				forward_group_at_item.resize(routed_draws.size());
				forward_group_at_item.fill(-1);
				Vector<uint8_t> grouped_forward_items;
				grouped_forward_items.resize(routed_draws.size());
				grouped_forward_items.fill(0);
				for (uint32_t group_index = 0;
						group_index < uint32_t(routed_batches.size());
						group_index++) {
					const BatchGroup &group = routed_batches[group_index];
					if ((group.pipeline_key.shader_mode !=
										SHADER_MODE_FORWARD_LIT &&
								group.pipeline_key.shader_mode !=
										SHADER_MODE_MATERIAL_PAGE) ||
							group.command_count == 0 ||
							group.first_item_index >=
									uint32_t(routed_draws.size())) {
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
						item_index < uint32_t(routed_draws.size());
						item_index++) {
					const DrawItem &item = routed_draws[item_index];
					if (grouped_forward_items[item_index] != 0) {
						const int32_t group_index =
								forward_group_at_item[item_index];
						if (group_index >= 0) {
							draw_forward_group(
									routed_batches[group_index]);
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
	group_at_item.resize(routed_draws.size());
	group_at_item.fill(-1);
	for (uint32_t group_index = 0; group_index < uint32_t(routed_batches.size()); group_index++) {
		const BatchGroup &group = routed_batches[group_index];
		if (group.first_item_index < uint32_t(routed_draws.size()) && group.command_count > 0) {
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

	for (uint32_t item_index = 0; item_index < uint32_t(routed_draws.size()); item_index++) {
		const DrawItem &item = routed_draws[item_index];
		if (item.pipeline_key.shader_mode == SHADER_MODE_BATCHED ||
				item.pipeline_key.shader_mode == SHADER_MODE_MATERIAL_PAGE ||
				item.pipeline_key.shader_mode == SHADER_MODE_FORWARD_LIT) {
			const int32_t group_index = group_at_item[item_index];
			if (group_index >= 0) {
				draw_batch_group(routed_batches[group_index]);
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
