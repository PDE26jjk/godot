/**************************************************************************/
/*  custom_shadow_renderer.cpp                                            */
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
#include "shaders/gpu_shadow_indirect.glsl.gen.h"
#include "shaders/gpu_shadow_indirect_dual_paraboloid.glsl.gen.h"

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
namespace {

static_assert(sizeof(CustomShadowRenderer::Stats) > 0);
static_assert(std::is_standard_layout<CustomShadowRenderer::ShadowViewHandoff>::value);
static_assert(offsetof(CustomShadowRenderer::ShadowViewHandoff, view_id) == 0);
static_assert(offsetof(CustomShadowRenderer::ShadowViewHandoff, type) == sizeof(uint64_t));
static_assert(sizeof(CustomShadowRenderer::ShadowViewHandoff) > sizeof(CustomShadowRenderer::ShadowFrame));
static_assert(uint32_t(CustomShadowRenderer::ViewType::DIRECTIONAL_CASCADE) == 0);
static_assert(uint32_t(CustomShadowRenderer::ViewType::OMNI_CUBE) == 1);
static_assert(uint32_t(CustomShadowRenderer::ViewType::OMNI_DUAL_PARABOLOID) == 2);
static_assert(uint32_t(CustomShadowRenderer::ViewType::SPOT) == 3);

} // namespace

class ShadowDiagnosticReceiver : public RefCounted {
	GDCLASS(ShadowDiagnosticReceiver, RefCounted)

	CustomShadowRenderer *owner = nullptr;

protected:
	static void _bind_methods() {}

public:
	void set_owner(CustomShadowRenderer *p_owner) {
		owner = p_owner;
	}

	void receive_counts(const PackedByteArray &p_data) {
		if (owner) {
			owner->_on_gpu_count_readback(p_data);
		}
	}
};

CustomShadowRenderer::CustomShadowRenderer() {
	shadow_verbose_diagnostics_enabled =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_VERBOSE") == "1";
	dynamic_input_diagnostics_enabled =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DYNAMIC_DIAGNOSTICS") == "1";
	cached_shadow_culling_budget_bytes = read_shadow_culling_budget_bytes();
	cached_directional_target_budget_bytes = read_shadow_target_budget_bytes(
			"CUSTOM_RENDERER_SHADOW_DIRECTIONAL_TARGET_BUDGET_MIB",
			GPUShadow::Budgets::DIRECTIONAL_TARGET_BUDGET_BYTES);
	cached_positional_target_budget_bytes = read_shadow_target_budget_bytes(
			"CUSTOM_RENDERER_SHADOW_POSITIONAL_TARGET_BUDGET_MIB",
			GPUShadow::Budgets::POSITIONAL_TARGET_BUDGET_BYTES);
	cached_max_shadowed_positional_lights =
			read_max_shadowed_positional_lights();
}

CustomShadowRenderer::~CustomShadowRenderer() {
	_release();
}

void CustomShadowRenderer::_initialize() {
	if (initialized) {
		return;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	String self_test_error;
	String self_test_report;
	if (!run_runtime_self_test(self_test_error, self_test_report)) {
		ERR_FAIL_MSG(vformat(
				"Custom shadow runtime self-test failed: %s",
				self_test_error));
	}
	print_line("[CustomShadowSelfTest] " + self_test_report);

	Ref<RDShaderFile> standard_file;
	standard_file.instantiate();
	Error error = standard_file->parse_versions_from_text(shadow_depth_shader_glsl);
	ERR_FAIL_COND_MSG(error != OK, "Unable to parse the custom shadow-depth shader.");
	standard_shader = rd->shader_create_from_spirv(
			standard_file->get_spirv_stages(), "CustomShadowDepth");
	ERR_FAIL_COND(standard_shader.is_null());
	standard_shader_hash = String(shadow_depth_shader_glsl).hash64();

	Ref<RDShaderFile> dual_paraboloid_file;
	dual_paraboloid_file.instantiate();
	error = dual_paraboloid_file->parse_versions_from_text(shadow_depth_dual_paraboloid_shader_glsl);
	ERR_FAIL_COND_MSG(error != OK, "Unable to parse the custom dual-paraboloid shadow shader.");
	dual_paraboloid_shader = rd->shader_create_from_spirv(
			dual_paraboloid_file->get_spirv_stages(), "CustomShadowDepthDualParaboloid");
	ERR_FAIL_COND(dual_paraboloid_shader.is_null());
	dual_paraboloid_shader_hash = String(shadow_depth_dual_paraboloid_shader_glsl).hash64();

	Ref<RDShaderFile> indirect_file;
	indirect_file.instantiate();
	error = indirect_file->parse_versions_from_text(gpu_shadow_indirect_shader_glsl);
	if (error != OK) {
		indirect_file->print_errors("CustomShadowDepthIndirect");
		ERR_FAIL_MSG("Unable to parse the indirect shadow-depth shader.");
	}
	indirect_shader = rd->shader_create_from_spirv(
			indirect_file->get_spirv_stages(), "CustomShadowDepthIndirect");
	ERR_FAIL_COND(indirect_shader.is_null());
	indirect_shader_hash = String(gpu_shadow_indirect_shader_glsl).hash64();

	Ref<RDShaderFile> indirect_dual_paraboloid_file;
	indirect_dual_paraboloid_file.instantiate();
	error = indirect_dual_paraboloid_file->parse_versions_from_text(
			gpu_shadow_indirect_dual_paraboloid_shader_glsl);
	if (error != OK) {
		indirect_dual_paraboloid_file->print_errors(
				"CustomShadowDepthIndirectDualParaboloid");
		ERR_FAIL_MSG(
				"Unable to parse the dual-paraboloid indirect shadow-depth shader.");
	}
	indirect_dual_paraboloid_shader = rd->shader_create_from_spirv(
			indirect_dual_paraboloid_file->get_spirv_stages(),
			"CustomShadowDepthIndirectDualParaboloid");
	ERR_FAIL_COND(indirect_dual_paraboloid_shader.is_null());
	indirect_dual_paraboloid_shader_hash =
			String(gpu_shadow_indirect_dual_paraboloid_shader_glsl).hash64();

	const RSE::CanvasItemTextureFilter filters[6] = {
		RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC,
		RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC,
	};
	for (int i = 0; i < 6; i++) {
		samplers[i] = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(
				filters[i], RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
		ERR_FAIL_COND(samplers[i].is_null());
	}

	white_texture = RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	ERR_FAIL_COND(white_texture.is_null());

	caster_store = memnew(GPUShadowCasterStore);
	gpu_culling = memnew(GPUShadowCulling);
	diagnostic_receiver.instantiate();
	diagnostic_receiver->set_owner(this);
	initialized = true;
}

void CustomShadowRenderer::_release() {
	RenderingDevice *rd = RD::get_singleton();
	if (diagnostic_receiver.is_valid()) {
		diagnostic_receiver->set_owner(nullptr);
	}
	gpu_count_read_pending = false;

	if (rd) {
		for (const KeyValue<PipelineKey, RID> &entry : pipelines) {
			if (entry.value.is_valid() &&
					rd->render_pipeline_is_valid(entry.value)) {
				rd->free_rid(entry.value);
			}
		}
		for (const KeyValue<TextureUniformKey, RID> &entry : uniform_sets) {
			if (entry.value.is_valid() &&
					rd->uniform_set_is_valid(entry.value)) {
				rd->free_rid(entry.value);
			}
		}
		for (const KeyValue<RID, RID> &entry : indirect_uniform_sets) {
			if (entry.value.is_valid() &&
					rd->uniform_set_is_valid(entry.value)) {
				rd->free_rid(entry.value);
			}
		}
		for (const KeyValue<RID, RID> &entry :
				indirect_dual_paraboloid_uniform_sets) {
			if (entry.value.is_valid() &&
					rd->uniform_set_is_valid(entry.value)) {
				rd->free_rid(entry.value);
			}
		}

		if (standard_shader.is_valid()) {
			rd->free_rid(standard_shader);
		}
		if (dual_paraboloid_shader.is_valid()) {
			rd->free_rid(dual_paraboloid_shader);
		}
		if (indirect_shader.is_valid()) {
			rd->free_rid(indirect_shader);
		}
		if (indirect_dual_paraboloid_shader.is_valid()) {
			rd->free_rid(indirect_dual_paraboloid_shader);
		}
	}

	if (gpu_culling) {
		memdelete(gpu_culling);
		gpu_culling = nullptr;
	}
	if (caster_store) {
		memdelete(caster_store);
		caster_store = nullptr;
	}

	pipelines.clear();
	uniform_sets.clear();
	indirect_uniform_sets.clear();
	indirect_dual_paraboloid_uniform_sets.clear();
	frame_gpu_candidates.clear();
	frame_instance_candidates.clear();
	frame_cpu_fallback_instances.clear();
	frame_mesh_signature_cache.clear();
	// The shadow info of a material is cached per frame, so a parameter changed
	// in place reaches the entries of that frame instead of the next restart.
	cached_gpu_caster_indices.clear();
	cached_gpu_caster_keys.clear();
	cached_gpu_caster_page_indices.clear();
	cached_gpu_caster_base_cull_modes.clear();
	cached_gpu_geometry_pages.clear();
	cached_gpu_pipeline_classes.clear();
	cached_gpu_view_pipeline_remaps.clear();
	reported_gpu_path_reasons.clear();
	standard_shader = RID();
	dual_paraboloid_shader = RID();
	indirect_shader = RID();
	indirect_dual_paraboloid_shader = RID();
	standard_shader_hash = 0;
	dual_paraboloid_shader_hash = 0;
	indirect_shader_hash = 0;
	indirect_dual_paraboloid_shader_hash = 0;
	cached_gpu_input_signature = 0;
	cached_gpu_result_signature = 0;
	gpu_count_request_frame = 0;
	gpu_count_next_request_frame = 0;
	diagnostic_accepted_casters = 0;
	diagnostic_rejected_casters = 0;
	diagnostic_frame = 0;
	diagnostic_latency_frames = 0;
	diagnostic_gpu_cull_usec = 0;
	diagnostic_gpu_shadow_usec = 0;
	gpu_count_request_views = 0;
	gpu_count_request_casters = 0;
	gpu_count_request_groups = 0;
	diagnostics_printed = false;
	gpu_command_dump_done = false;
	gpu_count_read_pending = false;
	depth_dump_done = false;
	depth_view_dump_done = false;
	shadow_geometry_ready = false;
	allow_gpu_candidates = false;
	initialized = false;
	stats = Stats();
}

void CustomShadowRenderer::reset() {
	_release();
}

void CustomShadowRenderer::_on_gpu_count_readback(
		const PackedByteArray &p_data) {
	gpu_count_read_pending = false;
	stats.gpu_diagnostic_pending = 0;
	if (gpu_count_request_views == 0 || gpu_count_request_casters == 0 ||
			gpu_count_request_groups == 0) {
		return;
	}

	const uint32_t available_groups =
			uint32_t(p_data.size()) / sizeof(GPUShadow::DrawCount);
	const uint32_t count =
			MIN(gpu_count_request_groups, available_groups);
	const uint32_t *count_data =
			reinterpret_cast<const uint32_t *>(p_data.ptr());
	uint64_t accepted = 0;
	for (uint32_t index = 0; index < count; index++) {
		accepted += count_data[index];
	}
	const uint64_t capacity =
			uint64_t(gpu_count_request_views) *
			uint64_t(gpu_count_request_casters);
	diagnostic_accepted_casters = MIN(accepted, capacity);
	diagnostic_rejected_casters =
			capacity - diagnostic_accepted_casters;
	diagnostic_frame = gpu_count_request_frame;
	diagnostic_latency_frames =
			Engine::get_singleton()->get_frames_drawn() >
					gpu_count_request_frame
			? Engine::get_singleton()->get_frames_drawn() -
					gpu_count_request_frame
			: 0;
}

RID CustomShadowRenderer::_get_uniform_set(RID p_shader, RID p_texture) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());

	TextureUniformKey key;
	key.shader = p_shader;
	key.texture = p_texture.is_valid() ? p_texture : white_texture;

	HashMap<TextureUniformKey, RID, TextureUniformKey>::Iterator existing = uniform_sets.find(key);
	if (existing != uniform_sets.end() && rd->uniform_set_is_valid(existing->value)) {
		return existing->value;
	}

	Vector<RD::Uniform> uniforms;
	for (int i = 0; i < 6; i++) {
		RD::Uniform texture_uniform;
		texture_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		texture_uniform.binding = 1 + i;
		texture_uniform.append_id(samplers[i]);
		texture_uniform.append_id(key.texture);
		uniforms.push_back(texture_uniform);
	}

	const RID uniform_set = rd->uniform_set_create(uniforms, p_shader, 0);
	if (uniform_set.is_valid()) {
		uniform_sets.insert(key, uniform_set);
	}
	return uniform_set;
}

RID CustomShadowRenderer::_get_indirect_uniform_set(
		RID p_caster_buffer,
		bool p_dual_paraboloid) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	const RID shader = p_dual_paraboloid
			? indirect_dual_paraboloid_shader
			: indirect_shader;
	if (p_caster_buffer.is_null() || shader.is_null()) {
		return RID();
	}

	HashMap<RID, RID> &target_uniform_sets = p_dual_paraboloid
			? indirect_dual_paraboloid_uniform_sets
			: indirect_uniform_sets;
	HashMap<RID, RID>::Iterator existing =
			target_uniform_sets.find(p_caster_buffer);
	if (existing != target_uniform_sets.end() &&
			rd->uniform_set_is_valid(existing->value)) {
		return existing->value;
	}

	RD::Uniform caster_uniform;
	caster_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	caster_uniform.binding = 0;
	caster_uniform.append_id(p_caster_buffer);
	Vector<RD::Uniform> uniforms;
	uniforms.push_back(caster_uniform);
	const RID uniform_set = rd->uniform_set_create(uniforms, shader, 0);
	if (uniform_set.is_valid()) {
		target_uniform_sets.insert(p_caster_buffer, uniform_set);
	}
	return uniform_set;
}

RID CustomShadowRenderer::_get_pipeline(
		RID p_shader,
		RID p_framebuffer,
		RD::VertexFormatID p_vertex_format,
		RD::RenderPrimitive p_primitive,
		RD::PolygonCullMode p_cull_mode) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_COND_V(p_primitive == RD::RENDER_PRIMITIVE_MAX, RID());

	PipelineKey key;
	key.shader = p_shader;
	key.framebuffer_format = rd->framebuffer_get_format(p_framebuffer);
	key.vertex_format = p_vertex_format;
	key.primitive = p_primitive;
	key.cull_mode = p_cull_mode;

	HashMap<PipelineKey, RID, PipelineKey>::Iterator existing = pipelines.find(key);
	if (existing != pipelines.end() && rd->render_pipeline_is_valid(existing->value)) {
		return existing->value;
	}

	RD::PipelineRasterizationState rasterization;
	rasterization.cull_mode = p_cull_mode;
	RD::PipelineMultisampleState multisample;
	RD::PipelineDepthStencilState depth_stencil;
	depth_stencil.enable_depth_test = true;
	depth_stencil.enable_depth_write = true;
	depth_stencil.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;

	const RID pipeline = rd->render_pipeline_create(
			p_shader,
			key.framebuffer_format,
			p_vertex_format,
			p_primitive,
			rasterization,
			multisample,
			depth_stencil,
			RD::PipelineColorBlendState::create_disabled(0),
			0);
	if (pipeline.is_valid()) {
		pipelines.insert(key, pipeline);
	}
	return pipeline;
}

void CustomShadowRenderer::render(
		RenderDataRD *p_render_data,
		uint64_t p_scene_pass,
		RendererRD::CopyEffects *p_copy_effects,
		BatchingGeometryPool *p_geometry_pool) {
	stats = Stats();
	if (!p_render_data || !p_render_data->render_shadows ||
			p_render_data->render_shadow_count <= 0) {
		return;
	}

	_initialize();
	if (!initialized) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	const bool shadow_diagnostics_enabled =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DIAGNOSTICS") == "1";
	// Per frame counters that explain why the cached candidate list is not
	// reused: the global revision rise and what caused it.
	static uint64_t diagnostic_last_revision = 0;
	const uint64_t diagnostic_revision =
			CustomGeometryInstance::get_global_revision();
	const uint32_t diagnostic_revision_rise =
			uint32_t(diagnostic_revision - diagnostic_last_revision);
	diagnostic_last_revision = diagnostic_revision;
	CustomGeometryInstance::ShadowDiagnostics &diagnostic_counters =
			CustomGeometryInstance::get_shadow_diagnostics();
	const uint32_t diagnostic_dirty_marks = diagnostic_counters.dirty_marks;
	const uint32_t diagnostic_transform_calls = diagnostic_counters.transform_calls;
	const uint32_t diagnostic_transform_unchanged =
			diagnostic_counters.transform_unchanged;
	if (shadow_diagnostics_enabled) {
		diagnostic_counters = CustomGeometryInstance::ShadowDiagnostics();
	}
	if (shadow_diagnostics_enabled) {
		const uint32_t captured_timestamp_count =
				rd->get_captured_timestamps_count();
		int64_t gpu_cull_begin_nsec = -1;
		int64_t gpu_shadow_begin_nsec = -1;
		for (uint32_t index = 0;
				index < captured_timestamp_count; index++) {
			const String name =
					rd->get_captured_timestamp_name(index);
			if (name == "CR: Shadow GPU Cull Begin") {
				gpu_cull_begin_nsec =
						rd->get_captured_timestamp_gpu_time(index);
			} else if (name == "CR: Shadow GPU Cull End" &&
					gpu_cull_begin_nsec >= 0) {
				const int64_t end_nsec =
						rd->get_captured_timestamp_gpu_time(index);
				if (end_nsec >= gpu_cull_begin_nsec) {
					diagnostic_gpu_cull_usec =
							(end_nsec - gpu_cull_begin_nsec) / 1000;
				}
				gpu_cull_begin_nsec = -1;
			} else if (name == "CR: Shadow GPU Frame Begin") {
				gpu_shadow_begin_nsec =
						rd->get_captured_timestamp_gpu_time(index);
			} else if (name == "CR: Shadow GPU Frame End" &&
					gpu_shadow_begin_nsec >= 0) {
				const int64_t end_nsec =
						rd->get_captured_timestamp_gpu_time(index);
				if (end_nsec >= gpu_shadow_begin_nsec) {
					diagnostic_gpu_shadow_usec =
							(end_nsec - gpu_shadow_begin_nsec) / 1000;
				}
				gpu_shadow_begin_nsec = -1;
			}
		}
	}
	stats.gpu_diagnostic_pending = gpu_count_read_pending ? 1 : 0;
	stats.gpu_accepted_casters =
			uint32_t(MIN(diagnostic_accepted_casters, uint64_t(UINT32_MAX)));
	stats.gpu_rejected_casters =
			uint32_t(MIN(diagnostic_rejected_casters, uint64_t(UINT32_MAX)));
	stats.gpu_diagnostic_frame = diagnostic_frame;
	stats.gpu_diagnostic_latency_frames = diagnostic_latency_frames;
	stats.gpu_cull_usec = diagnostic_gpu_cull_usec;
	stats.gpu_shadow_usec = diagnostic_gpu_shadow_usec;
	const uint64_t start_usec = OS::get_singleton()->get_ticks_usec();
	const Vector<RenderGeometryInstance *> *scene_candidate_instances =
			RendererSceneRenderShadowHandoff::get_candidate_instances();
	const bool gpu_culling_disabled =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DISABLE_GPU_SHADOW_CULLING") == "1";
	const bool editor_gpu_culling_disabled =
			Engine::get_singleton()->is_editor_hint() &&
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DISABLE_GPU_SHADOW_CULLING_IN_EDITOR") == "1";
	const bool gpu_candidate_path_enabled =
			rd &&
			!gpu_culling_disabled &&
			!editor_gpu_culling_disabled &&
			gpu_culling &&
			caster_store &&
			indirect_shader.is_valid() &&
			indirect_dual_paraboloid_shader.is_valid() &&
			rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_COUNT) &&
			rd->has_feature(
					RenderingDevice::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) &&
			rd->has_feature(RenderingDevice::SUPPORTS_SHADER_DRAW_PARAMETERS) &&
			rd->has_feature(RenderingDevice::SUPPORTS_MULTI_DRAW_INDIRECT);
	const bool warm_geometry_pool =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DISABLE_SHADOW_GEOMETRY_WARMUP") != "1";
	if (gpu_candidate_path_enabled && !shadow_geometry_ready) {
		shadow_geometry_ready = warm_geometry_pool &&
				scene_candidate_instances &&
				_warm_shadow_geometry_pool(
						scene_candidate_instances, p_geometry_pool);
	}
	const Vector<RenderGeometryInstance *> *active_scene_candidates =
			scene_candidate_instances;
	allow_gpu_candidates = gpu_candidate_path_enabled &&
			shadow_geometry_ready &&
			active_scene_candidates != nullptr;
	stats.shadow_geometry_ready = shadow_geometry_ready ? 1 : 0;
	stats.geometry_pending = p_geometry_pool
			? p_geometry_pool->get_stats().pending_conversions
			: 0;
	// The pool completes a conversion within the frame that queued it, so the
	// pending count can go one to zero between two renders without either
	// render observing the drop. The completion counter is monotonic and is the
	// reliable trigger.
	const uint32_t pool_completed_conversions =
			p_geometry_pool ? p_geometry_pool->get_stats().completed_conversions : 0;
	const bool conversion_completed =
			pool_completed_conversions != last_completed_conversions ||
			stats.geometry_pending < last_geometry_pending;
	last_completed_conversions = pool_completed_conversions;
	if (conversion_completed) {
		// A conversion completed. The entries that were resolved while one of
		// their surfaces was still converting are resolved again; an entry whose
		// surfaces were all ready is untouched.
		// The engine passes no list when the scene has no caster, so the marks of
		// the entries cannot be walked in that frame.
		if (active_scene_candidates) {
			for (RenderGeometryInstance *geometry_instance :
					*active_scene_candidates) {
				CustomGeometryInstance *instance =
						static_cast<CustomGeometryInstance *>(geometry_instance);
				ShadowInstanceState &state = instance->get_shadow_state();
				if (state.pending) {
					state.pending = false;
					state.conversion_invalidated = true;
				}
			}
		}
		cached_gpu_caster_indices.clear();
		cached_gpu_caster_keys.clear();
		if (shadow_diagnostics_enabled &&
				!reported_gpu_path_reasons.has("geometry_cache_invalidated")) {
			reported_gpu_path_reasons.insert(
					"geometry_cache_invalidated");
			print_line(vformat(
					"[CustomShadowPath] geometry cache invalidated "
					"pending=%d->%d",
					int(last_geometry_pending),
					int(stats.geometry_pending)));
		}
	}
	last_geometry_pending = stats.geometry_pending;
	// A pooled range that the pool released invalidates the entries that were
	// resolved from it, read through a cursor of this renderer.
	if (p_geometry_pool) {
		const uint64_t release_serial = p_geometry_pool->get_release_serial();
		if (release_serial != shadow_release_serial_seen) {
			const uint64_t first_serial =
					p_geometry_pool->get_recent_release_first_serial();
			const Vector<BatchingGeometryPool::ReleasedRange> &releases =
					p_geometry_pool->get_recent_releases();
			if (shadow_release_serial_seen < first_serial) {
				// The window moved past the cursor, so the released meshes of the
				// gap are unknown and every entry is invalidated by the epoch.
				shadow_release_epoch++;
				shadow_mesh_release_serial.clear();
				shadow_mesh_release_filter = 0;
			}
			for (uint64_t entry_serial = shadow_release_serial_seen;
					entry_serial < release_serial; entry_serial++) {
				const int index = int(entry_serial - first_serial);
				if (index < 0 || index >= releases.size()) {
					continue;
				}
				shadow_mesh_release_serial.insert(
						releases[index].mesh_id, entry_serial + 1);
				shadow_mesh_release_filter |=
						1ULL << (releases[index].mesh_id & 63);
			}
			shadow_release_serial_seen = release_serial;
		}
	}

	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	ERR_FAIL_NULL(light_storage);

	if (p_render_data->shadow_atlas.is_valid()) {
		light_storage->shadow_atlas_update(p_render_data->shadow_atlas);
	}
	light_storage->update_directional_shadow_atlas();
	const bool caster_frame_started =
			caster_store && caster_store->begin_frame();

	ShadowFrame frame;
	frame.scene_pass = p_scene_pass;
	frame.revision = p_scene_pass;
	frame.views.reserve(p_render_data->render_shadow_count);
	// The material shadow info is per frame: a parameter changed in place has to
	// reach the entries of this frame, not of the next renderer restart.
	frame_material_info.clear();
	frame_changed_materials.clear();
	frame_changed_material_filter = 0;
	// Every per frame container is cleared here. The candidate map in particular
	// holds values that are only valid for one frame: `written` guards the store
	// write and `eligible` is the result of ensure_surface(), so a stale entry
	// would skip the write of a moved caster and never confirm its geometry.
	frame_gpu_candidates.clear();
	frame_instance_candidates.clear();
	frame_cpu_fallback_instances.clear();
	frame_mesh_signature_cache.clear();
	Vector<ShadowView> views;
	Vector<Vector<ShadowDraw>> view_draws;
	views.reserve(p_render_data->render_shadow_count);

	CUSTOM_RENDERER_PROFILE_STAGE("Build Shadow Views");
	for (int shadow_index = 0; shadow_index < p_render_data->render_shadow_count; shadow_index++) {
		const RendererSceneRender::RenderShadowData &shadow_data =
				p_render_data->render_shadows[shadow_index];
		ShadowView view;
		if (!_build_view(p_render_data, shadow_data, p_scene_pass, view)) {
			stats.skipped_unsupported++;
			continue;
		}
		if (active_scene_candidates) {
			view.handoff.scene_instances = active_scene_candidates;
			view.handoff.candidate_count = active_scene_candidates->size();
		}

		if (view.handoff.type == ViewType::DIRECTIONAL_CASCADE) {
			stats.directional_views++;
		} else if (view.handoff.type == ViewType::OMNI_CUBE) {
			stats.cube_views++;
		} else if (view.handoff.type == ViewType::OMNI_DUAL_PARABOLOID) {
			stats.dual_paraboloid_views++;
		} else if (view.handoff.type == ViewType::SPOT) {
			stats.spot_views++;
		}
		stats.views++;
		stats.candidate_instances += view.handoff.candidate_count;
		frame.views.push_back(view.handoff);
		views.push_back(view);
	}

	auto texture_bytes = [&](RID p_texture) {
		if (p_texture.is_null() ||
				!rd->texture_is_valid(p_texture)) {
			return uint64_t(0);
		}
		const RD::TextureFormat format =
				rd->texture_get_format(p_texture);
		const uint64_t bytes_per_pixel =
				format.format == RD::DATA_FORMAT_D16_UNORM
				? 2
				: 4;
		return
				uint64_t(format.width) *
				uint64_t(format.height) *
				uint64_t(MAX(1u, format.depth)) *
				uint64_t(MAX(1u, format.array_layers)) *
				uint64_t(MAX(1u, format.mipmaps)) *
				bytes_per_pixel;
	};

	const RID directional_texture =
			light_storage->directional_shadow_get_texture();
	stats.directional_target_bytes =
			texture_bytes(directional_texture);
	Vector<RID> positional_targets;
	auto add_positional_target = [&](RID p_texture) {
		if (p_texture.is_valid() && p_texture != directional_texture &&
				!positional_targets.has(p_texture)) {
			positional_targets.push_back(p_texture);
		}
	};
	if (p_render_data->shadow_atlas.is_valid()) {
		add_positional_target(
				light_storage->shadow_atlas_get_texture(
						p_render_data->shadow_atlas));
	}
	Vector<RID> positional_lights;
	for (const ShadowView &view : views) {
		if (view.handoff.type == ViewType::DIRECTIONAL_CASCADE) {
			continue;
		}
		stats.positional_faces++;
		if (!positional_lights.has(view.handoff.light)) {
			positional_lights.push_back(view.handoff.light);
		}
		add_positional_target(view.copy_source);
		add_positional_target(view.copy_destination);
		const int face_size = MAX(
				view.copy_size.x > 0
				? int(view.copy_size.x)
				: 0,
				view.handoff.target_rect.size.width);
		if (face_size > 0) {
			stats.positional_min_face_size =
					stats.positional_min_face_size == 0
					? face_size
					: MIN(stats.positional_min_face_size,
							uint32_t(face_size));
			stats.positional_max_face_size =
					MAX(stats.positional_max_face_size,
							uint32_t(face_size));
		}
	}
	for (RID texture : positional_targets) {
		stats.positional_target_bytes += texture_bytes(texture);
	}
	stats.positional_lights = positional_lights.size();
	stats.directional_target_budget_bytes =
			cached_directional_target_budget_bytes;
	stats.positional_target_budget_bytes =
			cached_positional_target_budget_bytes;
	stats.shadow_target_bytes =
			stats.directional_target_bytes +
			stats.positional_target_bytes;
	const uint32_t max_shadowed_positional_lights =
			cached_max_shadowed_positional_lights;
	Vector<uint8_t> view_budget_allowed;
	view_budget_allowed.resize(views.size());
	view_budget_allowed.fill(1);
	Vector<RID> accepted_positional_lights;
	const bool directional_over_budget =
			stats.directional_target_bytes >
			stats.directional_target_budget_bytes;
	const bool positional_over_budget =
			stats.positional_target_bytes >
			stats.positional_target_budget_bytes;
	bool positional_light_limit_hit = false;
	for (uint32_t view_index = 0;
			view_index < uint32_t(views.size()); view_index++) {
		const ShadowView &view = views[view_index];
		if (view.handoff.type == ViewType::DIRECTIONAL_CASCADE) {
			view_budget_allowed.write[view_index] =
					directional_over_budget ? 0 : 1;
			continue;
		}
		if (positional_over_budget) {
			view_budget_allowed.write[view_index] = 0;
			continue;
		}
		if (!accepted_positional_lights.has(view.handoff.light)) {
			if (accepted_positional_lights.size() >=
					max_shadowed_positional_lights) {
				positional_light_limit_hit = true;
				view_budget_allowed.write[view_index] = 0;
				continue;
			}
			accepted_positional_lights.push_back(view.handoff.light);
		}
		stats.positional_render_faces++;
	}
	stats.positional_unshadowed_faces =
			stats.positional_faces -
			stats.positional_render_faces;
	stats.target_budget_state = vformat(
			"dir=%s pos=%s lights=%s",
			directional_over_budget ? "over" : "ok",
			positional_over_budget ? "over" : "ok",
			positional_light_limit_hit ? "over" : "ok");

	auto float_bits = [](float p_value) {
		uint32_t bits = 0;
		memcpy(&bits, &p_value, sizeof(bits));
		return uint64_t(bits);
	};
	uint64_t view_signature = 0xC2B2AE3D27D4EB4FULL;
	view_signature = mix_cache_value(view_signature, views.size());
	for (const ShadowView &view : views) {
		view_signature = mix_cache_value(
				view_signature, uint64_t(view.handoff.type));
		view_signature = mix_cache_value(
				view_signature, view.handoff.light.get_id());
		view_signature = mix_cache_value(
				view_signature, view.handoff.pass);
		view_signature = mix_cache_value(
				view_signature, view.handoff.caster_mask);
		view_signature = mix_cache_value(
				view_signature, view.handoff.framebuffer.get_id());
		view_signature = mix_cache_value(
				view_signature, view.handoff.target_rect.position.x);
		view_signature = mix_cache_value(
				view_signature, view.handoff.target_rect.position.y);
		view_signature = mix_cache_value(
				view_signature, view.handoff.target_rect.size.width);
		view_signature = mix_cache_value(
				view_signature, view.handoff.target_rect.size.height);
		view_signature = mix_cache_value(
				view_signature, float_bits(view.handoff.range));
		view_signature = mix_cache_value(
				view_signature, view.reverse_cull ? 1 : 0);
		view_signature = mix_cache_value(
				view_signature, view.z_far);
		view_signature = mix_cache_value(
				view_signature, view.handoff.plane_count);
		view_signature = mix_cache_value(
				view_signature, view.dual_paraboloid_flip ? 1 : 0);
		view_signature = mix_cache_value(
				view_signature, view.flip_y ? 1 : 0);
		for (uint32_t plane_index = 0;
				plane_index < view.handoff.plane_count; plane_index++) {
			const Plane &plane = view.handoff.planes[plane_index];
			view_signature = mix_cache_value(
					view_signature, float_bits(plane.normal.x));
			view_signature = mix_cache_value(
					view_signature, float_bits(plane.normal.y));
			view_signature = mix_cache_value(
					view_signature, float_bits(plane.normal.z));
			view_signature = mix_cache_value(
					view_signature, float_bits(plane.d));
		}
		for (int column = 0; column < 4; column++) {
			for (int row = 0; row < 4; row++) {
				view_signature = mix_cache_value(
						view_signature,
						float_bits(view.handoff.world_to_light.columns[column][row]));
			}
		}
	}

	view_draws.resize(views.size());
	CUSTOM_RENDERER_PROFILE_STAGE("Shadow: Candidate Pass");
	// A material the storage no longer holds leaves the registry, or a scene that
	// streams materials would keep every one of them for the lifetime of the
	// renderer. The test is on the version the refresh loop already reads, so it
	// costs one pass over the registry and nothing per caster slot: a material a
	// static caster still depends on keeps its entry, whether or not that caster
	// is ever resolved again.
	{
		Vector<RID> pruned;
		for (const KeyValue<RID, MaterialRegistryEntry> &entry : material_registry) {
			if (entry.value.version == 0) {
				pruned.push_back(entry.key);
			}
		}
		for (const RID &rid : pruned) {
			HashMap<RID, MaterialRegistryEntry>::Iterator entry =
					material_registry.find(rid);
			if (entry != material_registry.end()) {
				material_registry.remove(entry);
			}
		}
	}
	// Read the version of every registered material once per frame. Only a
	// material whose version rose is read again, and only a material whose
	// values differ is named on the list of the frame.
	RendererRD::MaterialStorage *material_storage =
			RendererRD::MaterialStorage::get_singleton();
	if (material_storage) {
		for (KeyValue<RID, MaterialRegistryEntry> &entry : material_registry) {
			const uint64_t version = material_storage->material_get_version(entry.key);
			if (version == entry.value.version) {
				continue;
			}
			entry.value.version = version;
			const MaterialShadowInfo info = _get_material_shadow_info(entry.key);
			if (!(info == entry.value.info)) {
				entry.value.info = info;
				frame_changed_materials.insert(entry.key);
				frame_changed_material_filter |=
						1ULL << (entry.key.get_id() & 63);
			}
		}
	}
	// The meshes whose data changed in place since the previous shadow frame. A
	// window that moved past the cursor names nothing, so every entry is
	// resolved once in that frame.
	frame_changed_meshes.clear();
	frame_changed_mesh_filter = 0;
	frame_all_meshes_changed = false;
	static const bool watch_windows_flag =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_WATCH_WINDOWS") == "1";
	RendererRD::MeshStorage *mesh_storage_for_changes =
			RendererRD::MeshStorage::get_singleton();
	if (mesh_storage_for_changes) {
		const uint64_t change_serial = mesh_storage_for_changes->get_mesh_change_serial();
		if (change_serial != mesh_change_serial_seen) {
			const uint64_t first_serial =
					mesh_storage_for_changes->get_recent_mesh_change_first_serial();
			const Vector<uint64_t> &changed =
					mesh_storage_for_changes->get_recent_changed_meshes();
			if (mesh_change_serial_seen < first_serial) {
				frame_all_meshes_changed = true;
			} else {
				for (uint64_t entry_serial = mesh_change_serial_seen;
						entry_serial < change_serial; entry_serial++) {
					const int index = int(entry_serial - first_serial);
					if (index < 0 || index >= changed.size()) {
						frame_all_meshes_changed = true;
						continue;
					}
					frame_changed_meshes.insert(changed[index]);
					frame_changed_mesh_filter |= 1ULL << (changed[index] & 63);
				}
			}
			mesh_change_serial_seen = change_serial;
			if (watch_windows_flag) {
				print_line(vformat(
						"[ShadowWatch] window frame=%d serial=%d seen=%d count=%d all=%d",
						int(p_scene_pass), int(change_serial),
						int(mesh_change_serial_seen),
						int(frame_changed_meshes.size()),
						int(frame_all_meshes_changed)));
			}
		}
	}
	// Why an entry was resolved again, recorded per resolution so the
	// diagnostics can name it instead of guessing.
	enum ResolveReason {
		RESOLVE_NONE = 0,
		RESOLVE_NEW,
		RESOLVE_TRANSFORM,
		RESOLVE_MESH,
		RESOLVE_MESH_INSTANCE,
		RESOLVE_MATERIAL,
		RESOLVE_FLAGS,
		RESOLVE_MESH_DATA,
		RESOLVE_SLOT_MISMATCH,
		RESOLVE_RECYCLED_CASTER,
		RESOLVE_POOL_CONVERSION,
		RESOLVE_POOL_RELEASE,
		RESOLVE_FORCED,
		RESOLVE_REASON_COUNT
	};
	if (gpu_candidate_path_enabled && shadow_geometry_ready &&
			allow_gpu_candidates && active_scene_candidates &&
			!views.is_empty()) {
		frame_cpu_fallback_instances.clear();
		ShadowView &primary_view = views.write[0];
		RendererRD::MeshStorage *mesh_storage =
				RendererRD::MeshStorage::get_singleton();
		// Read once per frame, not once per candidate: get_stats() copies the
		// whole statistics block.
		const bool pool_idle = !p_geometry_pool ||
				p_geometry_pool->get_stats().pending_conversions == 0;
		static const bool watch_windows =
				OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_SHADOW_WATCH_WINDOWS") == "1";
		uint32_t cache_hits = 0;
		uint32_t cache_misses = 0;
		uint32_t resolve_reason_counts[RESOLVE_REASON_COUNT] = {};
		// Emitted straight into the vectors that are handed to the GPU setup, so
		// their capacity survives the frame and no copy is made per frame.
		cached_gpu_caster_indices.clear();
		cached_gpu_caster_keys.clear();
		// CUSTOM_RENDERER_SHADOW_INCREMENTAL=0 resolves every entry again, which
		// is the same code path and the "before" of the change.
		static const bool shadow_incremental_selftest =
				OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_SHADOW_INCREMENTAL_SELFTEST") == "1";
		static const bool shadow_incremental_enabled =
				OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_SHADOW_INCREMENTAL") != "0";
		// Keep the slots ordered by surface index so the filter can look an
		// eligibility up without a map.
		auto sort_instance_candidates = [](ShadowInstanceState &r_state) {
			for (uint32_t left = 0; left < uint32_t(r_state.caster_keys.size());
					left++) {
				for (uint32_t right = left + 1;
						right < uint32_t(r_state.caster_keys.size()); right++) {
					if (r_state.caster_keys[right].surface_index >=
							r_state.caster_keys[left].surface_index) {
						continue;
					}
					SWAP(r_state.caster_indices.write[left],
							r_state.caster_indices.write[right]);
					SWAP(r_state.caster_keys.write[left],
							r_state.caster_keys.write[right]);
					SWAP(r_state.candidate_values.write[left],
							r_state.candidate_values.write[right]);
				}
			}
		};

		for (RenderGeometryInstance *geometry_instance :
				*active_scene_candidates) {
			CustomGeometryInstance *instance =
					static_cast<CustomGeometryInstance *>(geometry_instance);
			ShadowInstanceState &state = instance->get_shadow_state();
			// The candidate pass compares values, not the dirty serial: the
			// setters raise the serial for a repeated write of a value the
			// instance already had. With the incremental pass switched off the
			// entry is resolved again, which is the "before" of the change.
			// Negative control for the self-test: the transform stamp of one
			// instance is not compared, so a moved instance is reused wrongly.
			static const String test_skip_transform =
					OS::get_singleton()->get_environment(
							"CUSTOM_RENDERER_TEST_SKIP_TRANSFORM_STAMP");
			// "Skip" means the stamp is treated as equal, so the entry is reused
			// even though the instance moved.
			const bool transform_stamp_compared =
					test_skip_transform.is_empty() ||
					(test_skip_transform != "all" &&
							test_skip_transform.to_int() !=
									int(instance->get_instance_id()));
			const bool transform_stamp_matches =
					!transform_stamp_compared ||
					(state.transform == instance->transform &&
							state.transformed_aabb ==
									instance->transformed_aabb);
			uint32_t resolve_reason = RESOLVE_NONE;
			if (!shadow_incremental_enabled) {
				resolve_reason = RESOLVE_FORCED;
			} else if (state.conversion_invalidated) {
				// A conversion this entry waited for completed, so the entry is
				// resolved again even though it is still marked resolved.
				resolve_reason = RESOLVE_POOL_CONVERSION;
			} else if (state.pending && pool_idle) {
				// The entry waited for a conversion and the pool has nothing in
				// flight, so this is the frame to try it again. It stays pending
				// until a resolution produces its slots.
				resolve_reason = RESOLVE_POOL_CONVERSION;
			} else if (state.resolved &&
					(state.release_epoch != shadow_release_epoch ||
							(shadow_mesh_release_filter != 0 &&
									(shadow_mesh_release_filter &
											(1ULL << (state.mesh.get_id() & 63))) != 0))) {
				// A release invalidates only the entries of the released meshes.
				// The table keeps the serial of the last release of every mesh that
				// was released since the beginning, so it is not empty on the frames
				// that follow one; the bit filter keeps an entry from looking up a
				// mesh that cannot be in it. An entry that missed a release while it
				// was hidden finds no serial of its mesh and compares its epoch
				// instead, so it is resolved once.
				HashMap<uint64_t, uint64_t>::Iterator released =
						shadow_mesh_release_serial.find(state.mesh.get_id());
				if (watch_windows &&
						(frame_all_meshes_changed ||
								(frame_changed_mesh_filter != 0 &&
										frame_changed_meshes.has(state.mesh.get_id())) ||
								released != shadow_mesh_release_serial.end())) {
					print_line(vformat(
							"[ShadowWatch] frame=%d mesh=%d in_window=%d in_table=%d "
							"entry_serial=%d published=%d epoch=%d state_epoch=%d reason=%d",
							int(p_scene_pass),
							int(state.mesh.get_id()),
							int(frame_all_meshes_changed || (frame_changed_mesh_filter != 0 &&
									frame_changed_meshes.has(state.mesh.get_id()))),
							int(released != shadow_mesh_release_serial.end()),
							int(state.mesh_release_serial),
							int(released != shadow_mesh_release_serial.end() ? released->value : 0),
							int(shadow_release_epoch),
							int(state.release_epoch),
							int(resolve_reason)));
				}
				if (state.release_epoch != shadow_release_epoch &&
						released == shadow_mesh_release_serial.end()) {
					// The window moved past the cursor: the released meshes of the
					// gap are unknown, so this entry cannot tell whether it was
					// hit and is resolved once.
					resolve_reason = RESOLVE_POOL_RELEASE;
				} else if (released != shadow_mesh_release_serial.end() &&
						released->value > state.mesh_release_serial) {
					resolve_reason = RESOLVE_POOL_RELEASE;
				}
			}
			if (resolve_reason == RESOLVE_NONE && !state.resolved) {
				resolve_reason = state.conversion_invalidated
						? RESOLVE_POOL_CONVERSION
						: RESOLVE_NEW;
			} else if (!transform_stamp_matches) {
				resolve_reason = RESOLVE_TRANSFORM;
			} else if (state.mesh != instance->data->base) {
				resolve_reason = RESOLVE_MESH;
			} else if (state.mesh_instance != instance->mesh_instance) {
				resolve_reason = RESOLVE_MESH_INSTANCE;
			} else if (state.material_override != instance->data->material_override ||
					state.material_overlay != instance->data->material_overlay ||
					state.surface_material_fingerprint !=
							instance->get_surface_material_fingerprint() ||
					state.surface_material_count !=
							instance->get_surface_material_count() ||
					state.skeleton != instance->data->skeleton) {
				resolve_reason = RESOLVE_MATERIAL;
			} else if (state.layer_mask != instance->layer_mask ||
					state.double_sided !=
							instance->data->cast_double_sided_shadows) {
				resolve_reason = RESOLVE_FLAGS;
			} else if (state.caster_indices.size() != state.caster_keys.size()) {
				resolve_reason = RESOLVE_SLOT_MISMATCH;
			}
			if (resolve_reason == RESOLVE_NONE && state.resolved &&
					(frame_all_meshes_changed ||
							(frame_changed_mesh_filter != 0 &&
									frame_changed_meshes.has(state.mesh.get_id())))) {
				resolve_reason = RESOLVE_MESH_DATA;
			}
			bool records_valid = resolve_reason == RESOLVE_NONE;
			for (uint32_t caster_slot = 0;
					records_valid &&
					caster_slot < uint32_t(state.caster_indices.size());
					caster_slot++) {
				if (frame_changed_material_filter != 0 &&
						frame_changed_materials.has(
								state.candidate_values[caster_slot].material)) {
					records_valid = false;
					resolve_reason = RESOLVE_MATERIAL;
					break;
				}
				if (!caster_store->is_record_current(
							state.caster_indices[caster_slot],
							state.caster_keys[caster_slot])) {
					records_valid = false;
					resolve_reason = RESOLVE_RECYCLED_CASTER;
				}
			}
			if (records_valid) {
				cache_hits++;
				state.last_used_frame = p_scene_pass;
				for (uint32_t caster_slot = 0;
						caster_slot < uint32_t(state.caster_indices.size());
						caster_slot++) {
					caster_store->touch_caster(state.caster_indices[caster_slot]);
				}
				if (state.requires_cpu) {
					frame_cpu_fallback_instances.push_back(instance);
				}
				continue;
			}

			cache_misses++;
			resolve_reason_counts[resolve_reason]++;
			Vector<ShadowDraw> scratch_draws;
			Vector<GPUShadowCasterStore::CasterKey> new_caster_keys;
			resolve_had_pending = false;
			_append_surface_draws(instance, primary_view, p_geometry_pool,
					scratch_draws, false, &new_caster_keys);

			state.transform = instance->transform;
			state.transformed_aabb = instance->transformed_aabb;
			state.mesh = instance->data->base;
			state.mesh_instance = instance->mesh_instance;
			state.skeleton = instance->data->skeleton;
			state.material_override = instance->data->material_override;
			state.material_overlay = instance->data->material_overlay;
			state.surface_material_fingerprint =
					instance->get_surface_material_fingerprint();
			state.surface_material_count = instance->get_surface_material_count();
			state.layer_mask = instance->layer_mask;
			state.double_sided = instance->data->cast_double_sided_shadows;
			state.pending = resolve_had_pending;
			state.conversion_invalidated = false;
			state.release_epoch = shadow_release_epoch;
			state.mesh_release_serial =
					shadow_mesh_release_serial.has(state.mesh.get_id())
					? shadow_mesh_release_serial[state.mesh.get_id()]
					: 0;
			state.last_used_frame = p_scene_pass;
			state.resolved = true;
			state.caster_indices.clear();
			state.caster_keys.clear();
			state.candidate_values.clear();
			HashMap<uint64_t, InstanceCandidateSummary>::Iterator summary =
					frame_instance_candidates.find(instance->get_instance_id());
			state.requires_cpu =
					summary == frame_instance_candidates.end() ||
					summary->value.requires_cpu;
			for (const GPUShadowCasterStore::CasterKey &caster_key :
					new_caster_keys) {
				HashMap<GPUShadowCasterStore::CasterKey, GPUCandidateCache,
						GPUShadowCasterStore::CasterKey>::Iterator candidate =
						frame_gpu_candidates.find(caster_key);
				if (candidate == frame_gpu_candidates.end() ||
						!candidate->value.eligible ||
						candidate->value.caster_index ==
								GPUShadowCasterStore::INVALID_RECORD_INDEX) {
					continue;
				}
				state.caster_indices.push_back(candidate->value.caster_index);
				state.caster_keys.push_back(caster_key);
				ShadowCasterSlot slot;
				slot.material = _surface_material(*instance, caster_key.surface_index);
				if (slot.material.is_valid() && material_storage) {
					MaterialRegistryEntry &registered =
							material_registry[slot.material];
					registered.version =
							material_storage->material_get_version(slot.material);
					registered.info = _get_material_shadow_info(slot.material);
				}
				slot.resolved = candidate->value.resolved;
				slot.eligible = candidate->value.eligible;
				slot.written = candidate->value.written;
				slot.caster_index = candidate->value.caster_index;
				slot.geometry_page = candidate->value.geometry_page;
				slot.first_index = candidate->value.first_index;
				slot.index_count = candidate->value.index_count;
				state.candidate_values.push_back(slot);
			}
			sort_instance_candidates(state);
			if (state.requires_cpu) {
				frame_cpu_fallback_instances.push_back(instance);
			}
			instance->clear_dirty();
		}

		// Self-test: resolve every candidate again and compare what the entry
		// claims with what the fresh resolution produces, including the semantic
		// fields of the caster records the slots point at.
		if (shadow_incremental_selftest) {
			const Stats frame_stats_before_selftest = stats;
			uint32_t mismatches = 0;
			auto compare_records = [](const GPUShadow::CasterRecord &p_before,
										   const GPUShadow::CasterRecord &p_after) -> const char * {
				for (int index = 0; index < 12; index++) {
					if (p_before.transform[index] != p_after.transform[index]) {
						return "transform";
					}
				}
				for (int index = 0; index < 4; index++) {
					if (p_before.bounds_center[index] != p_after.bounds_center[index]) {
						return "bounds_center";
					}
					if (p_before.bounds_extent[index] != p_after.bounds_extent[index]) {
						return "bounds_extent";
					}
				}
				if (p_before.layer_mask != p_after.layer_mask) {
					return "layer_mask";
				}
				if (p_before.geometry_page != p_after.geometry_page) {
					return "geometry_page";
				}
				if (p_before.first_index != p_after.first_index) {
					return "first_index";
				}
				if (p_before.index_count != p_after.index_count) {
					return "index_count";
				}
				if (p_before.pipeline_class != p_after.pipeline_class) {
					return "pipeline_class";
				}
				if (p_before.cull_mode != p_after.cull_mode) {
					return "cull_mode";
				}
				if (p_before.flags != p_after.flags) {
					return "flags";
				}
				return nullptr;
			};
			for (RenderGeometryInstance *geometry_instance :
					*active_scene_candidates) {
				CustomGeometryInstance *instance =
						static_cast<CustomGeometryInstance *>(geometry_instance);
				ShadowInstanceState &state = instance->get_shadow_state();
				Vector<GPUShadow::CasterRecord> records_before;
				Vector<uint32_t> surfaces_before;
				bool missing_record = false;
				for (uint32_t slot_index = 0;
						slot_index < uint32_t(state.caster_indices.size());
						slot_index++) {
					const GPUShadow::CasterRecord *record =
							caster_store->get_record(state.caster_indices[slot_index]);
					if (!record) {
						// A slot whose record the store no longer returns is a
						// mismatch of its own: skipping it would hide the case the
						// self-test exists for.
						missing_record = true;
						continue;
					}
					records_before.push_back(*record);
					surfaces_before.push_back(
							state.caster_keys[slot_index].surface_index);
				}
				const bool requires_cpu_before = state.requires_cpu;
				Vector<ShadowDraw> scratch_draws;
				Vector<GPUShadowCasterStore::CasterKey> fresh_keys;
				HashMap<uint64_t, InstanceCandidateSummary>::Iterator stale_summary =
						frame_instance_candidates.find(instance->get_instance_id());
				if (stale_summary != frame_instance_candidates.end()) {
					frame_instance_candidates.remove(stale_summary);
				}
				_append_surface_draws(instance, primary_view, p_geometry_pool,
						scratch_draws, false, &fresh_keys);

				if (missing_record) {
					mismatches++;
					if (mismatches <= 8) {
						ERR_PRINT(vformat(
								"[CustomShadowSelftest] instance=%d field=record_missing",
								int(instance->get_instance_id())));
					}
				}
				// The fresh resolution writes its own summary, not the entry, so the
				// comparison has to read that summary: `state.requires_cpu` is still
				// the value the entry held.
				HashMap<uint64_t, InstanceCandidateSummary>::Iterator fresh_summary =
						frame_instance_candidates.find(instance->get_instance_id());
				const bool requires_cpu_fresh = fresh_summary !=
						frame_instance_candidates.end();
				if (requires_cpu_fresh &&
						requires_cpu_before != fresh_summary->value.requires_cpu) {
					mismatches++;
					if (mismatches <= 8) {
						ERR_PRINT(vformat(
								"[CustomShadowSelftest] instance=%d field=requires_cpu "
								"entry=%d fresh=%d",
								int(instance->get_instance_id()),
								int(requires_cpu_before ? 1 : 0),
								int(fresh_summary->value.requires_cpu ? 1 : 0)));
					}
				}
				uint32_t expected = 0;
				for (const GPUShadowCasterStore::CasterKey &caster_key : fresh_keys) {
					HashMap<GPUShadowCasterStore::CasterKey, GPUCandidateCache,
							GPUShadowCasterStore::CasterKey>::Iterator candidate =
							frame_gpu_candidates.find(caster_key);
					if (candidate == frame_gpu_candidates.end() ||
							!candidate->value.eligible ||
							candidate->value.caster_index ==
									GPUShadowCasterStore::INVALID_RECORD_INDEX) {
						continue;
					}
					expected++;
				}
				if (expected != uint32_t(state.caster_indices.size())) {
					mismatches++;
					if (mismatches <= 8) {
						ERR_PRINT(vformat(
								"[CustomShadowSelftest] instance=%d slots=%d expected=%d",
								int(instance->get_instance_id()),
								int(state.caster_indices.size()), int(expected)));
					}
					continue;
				}
				for (uint32_t slot_index = 0;
						slot_index < uint32_t(state.caster_indices.size());
						slot_index++) {
					// The record this slot points at must still be the record the
					// fresh resolution would write for the same surface.
					const uint32_t surface =
							state.caster_keys[slot_index].surface_index;
					int before_index = -1;
					for (uint32_t index = 0; index < surfaces_before.size(); index++) {
						if (surfaces_before[index] == surface) {
							before_index = int(index);
							break;
						}
					}
					if (before_index < 0) {
						continue;
					}
					// Compare against the record the fresh resolution wrote, which may
					// sit at a different store index than the one the entry keeps.
					HashMap<GPUShadowCasterStore::CasterKey, GPUCandidateCache,
							GPUShadowCasterStore::CasterKey>::Iterator fresh_candidate =
							frame_gpu_candidates.find(state.caster_keys[slot_index]);
					if (fresh_candidate == frame_gpu_candidates.end()) {
						mismatches++;
						if (mismatches <= 8) {
							ERR_PRINT(vformat(
									"[CustomShadowSelftest] instance=%d surface=%d field=fresh_slot_missing",
									int(instance->get_instance_id()), int(surface)));
						}
						continue;
					}
					const GPUShadow::CasterRecord *record_after =
							caster_store->get_record(fresh_candidate->value.caster_index);
					if (!record_after) {
						mismatches++;
						if (mismatches <= 8) {
							ERR_PRINT(vformat(
									"[CustomShadowSelftest] instance=%d surface=%d field=record_missing",
									int(instance->get_instance_id()), int(surface)));
						}
						continue;
					}
					const char *field = compare_records(
							records_before[before_index], *record_after);
					if (field) {
						mismatches++;
						if (mismatches <= 8) {
							ERR_PRINT(vformat(
									"[CustomShadowSelftest] instance=%d surface=%d field=%s",
									int(instance->get_instance_id()), int(surface),
									field));
						}
					}
				}
			}
			// The fresh resolution writes into the frame statistics, so the frame
			// keeps the numbers it produced before the self-test ran.
			stats = frame_stats_before_selftest;
			if (mismatches == 0 && !shadow_selftest_reported_clean) {
				shadow_selftest_reported_clean = true;
				print_line("[CustomShadowSelftest] no difference");
			}
		}
		// Emit the casters in store index order. The order of the old list followed
		// the candidate sequence, which the paged array changes on every frame, so
		// the list was never equal between two frames even when nothing moved.
		if (caster_store) {
			cached_gpu_caster_indices.clear();
			cached_gpu_caster_keys.clear();
			const uint32_t used_records = caster_store->get_used_record_count();
			for (uint32_t record_index = 0; record_index < used_records;
					record_index++) {
				if (!caster_store->is_record_used_this_frame(record_index)) {
					continue;
				}
				cached_gpu_caster_indices.push_back(record_index);
				cached_gpu_caster_keys.push_back(
						caster_store->get_record_key(record_index));
			}
		}
		if (shadow_diagnostics_enabled) {
			// A value a test can compare between frames: two frames of a scene in
			// which nothing moved have to emit the same list.
			uint64_t list_hash = 0xCBF29CE484222325ULL;
			for (uint32_t caster_index : cached_gpu_caster_indices) {
				list_hash = mix_cache_value(list_hash, caster_index);
			}
			stats.caster_list_hash = list_hash;
		}
				if (shadow_diagnostics_enabled) {
			stats.cache_state = vformat(
					"list=%s rebuilds=%d hits=%d misses=%d new=%d transform=%d mesh=%d "
					"mesh_instance=%d material=%d flags=%d "
					"mesh_data=%d slots=%d recycled=%d conversion=%d "
					"release=%d forced=%d",
					String::num_uint64(stats.caster_list_hash, 16),
					int(gpu_metadata_rebuilds),
					int(cache_hits), int(cache_misses),
					int(resolve_reason_counts[RESOLVE_NEW]),
					int(resolve_reason_counts[RESOLVE_TRANSFORM]),
					int(resolve_reason_counts[RESOLVE_MESH]),
					int(resolve_reason_counts[RESOLVE_MESH_INSTANCE]),
					int(resolve_reason_counts[RESOLVE_MATERIAL]),
					int(resolve_reason_counts[RESOLVE_FLAGS]),
					int(resolve_reason_counts[RESOLVE_MESH_DATA]),
					int(resolve_reason_counts[RESOLVE_SLOT_MISMATCH]),
					int(resolve_reason_counts[RESOLVE_RECYCLED_CASTER]),
					int(resolve_reason_counts[RESOLVE_POOL_CONVERSION]),
					int(resolve_reason_counts[RESOLVE_POOL_RELEASE]),
					int(resolve_reason_counts[RESOLVE_FORCED]));
		} else {
			stats.cache_state = vformat("hits=%d misses=%d",
					int(cache_hits), int(cache_misses));
		}
	} else {
		frame_instance_candidates.clear();
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Filter Shadow Draws");
	for (uint32_t view_index = 0;
			view_index < uint32_t(views.size()); view_index++) {
		const uint64_t filter_start_usec =
				OS::get_singleton()->get_ticks_usec();
		ShadowView &view = views.write[view_index];
		Vector<ShadowDraw> draws;
		if (view.handoff.scene_instances) {
			const bool previous_allow_gpu_candidates = allow_gpu_candidates;
			allow_gpu_candidates = false;
			for (CustomGeometryInstance *instance :
					frame_cpu_fallback_instances) {
				_append_surface_draws(
						instance,
						view,
						p_geometry_pool,
						draws,
						true,
						nullptr,
						&instance->get_shadow_state());
			}
			allow_gpu_candidates = previous_allow_gpu_candidates;
		} else {
			const Vector<RenderGeometryInstance *> *handoff_instances =
					view.handoff.handoff_instances;
			const PagedArray<RenderGeometryInstance *> *cpu_instances =
					view.handoff.cpu_instances;
			if (handoff_instances != nullptr) {
				for (uint32_t instance_index = 0;
						instance_index < uint32_t(handoff_instances->size());
						instance_index++) {
					CustomGeometryInstance *instance =
							static_cast<CustomGeometryInstance *>(
									(*handoff_instances)[instance_index]);
					_append_surface_draws(
							instance, view, p_geometry_pool, draws);
				}
			}
			for (uint32_t instance_index = 0;
					cpu_instances &&
					instance_index < uint32_t(cpu_instances->size());
					instance_index++) {
				CustomGeometryInstance *instance =
						static_cast<CustomGeometryInstance *>(
								(*cpu_instances)[instance_index]);
				_append_surface_draws(
						instance, view, p_geometry_pool, draws);
			}
		}
		stats.draw_surfaces += draws.size();
		view_draws.write[view_index] = draws;
		const uint64_t filter_end_usec =
				OS::get_singleton()->get_ticks_usec();
		if (view_index == 0) {
			stats.primary_view_usec +=
					filter_end_usec - filter_start_usec;
		} else {
			stats.reuse_view_usec +=
					filter_end_usec - filter_start_usec;
		}
	}
	const uint64_t view_build_end_usec =
			OS::get_singleton()->get_ticks_usec();
	stats.view_build_usec = view_build_end_usec - start_usec;

	CUSTOM_RENDERER_PROFILE_STAGE("Shadow: GPU Setup");
	GPUShadowCasterStore::Snapshot caster_snapshot;
	if (caster_frame_started) {
		caster_store->commit();
		caster_snapshot = caster_store->get_snapshot();
		stats.caster_store_active = caster_snapshot.active_records;
		stats.caster_store_free = caster_snapshot.free_records;
		stats.caster_store_stale = caster_snapshot.stale_records;
	}

	Vector<GPUShadow::ViewRecord> gpu_views;
	Vector<uint32_t> gpu_geometry_pages;
	Vector<uint32_t> gpu_caster_indices;
	Vector<uint32_t> gpu_caster_page_indices;
	Vector<uint32_t> gpu_caster_base_cull_modes;
	Vector<uint32_t> gpu_pipeline_classes;
	Vector<uint32_t> gpu_view_pipeline_remaps;
	uint32_t gpu_max_view_casters = 0;
	RID indirect_uniform_set;
	RID indirect_dual_paraboloid_uniform_set;
	RID gpu_caster_buffer;
	bool gpu_selected = false;
	String gpu_path_reason = "not_attempted";
	if (gpu_candidate_path_enabled && p_geometry_pool &&
			!views.is_empty() &&
			p_geometry_pool->get_canonical_vertex_format() != UINT64_MAX) {
		bool supported = true;
		if (supported) {
			gpu_caster_indices = cached_gpu_caster_indices;
			if (gpu_caster_indices.is_empty() ||
					gpu_caster_indices.size() > int(GPUShadowCulling::MAX_CASTERS) ||
					views.size() > int(GPUShadowCulling::MAX_VIEWS)) {
				supported = false;
				gpu_path_reason = gpu_caster_indices.is_empty()
						? "no_gpu_casters"
						: "capacity_limit";
			}
		}

		// Only the emitted list is summarised here. The content of the records is
		// covered by the write revision of the store, so nothing reads a record
		// per caster on this path.
		uint64_t caster_list_signature = 0x2F6B4E1D8A3C5E71ULL;
		caster_list_signature = mix_cache_value(
				caster_list_signature, gpu_caster_indices.size());
		for (uint32_t caster_index : gpu_caster_indices) {
			caster_list_signature = mix_cache_value(
					caster_list_signature, caster_index);
		}
		// The input of the GPU metadata is the view, the emitted caster list and
		// the content of the store. Both are summarised by a revision that the
		// producer raises on a real change, so nothing is scanned per caster here.
		const uint64_t gpu_input_signature = mix_cache_value(
				mix_cache_value(view_signature, caster_list_signature),
				caster_store ? caster_store->get_write_revision() : 0);
		// Control: the reuse of the metadata and of the cull result is switched off
		// so a comparison against the CPU reference is not affected by it.
		static const bool disable_reuse =
				OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_SHADOW_NO_REUSE") == "1";
		const bool reuse_gpu_metadata = supported && !disable_reuse &&
				cached_gpu_input_signature == gpu_input_signature &&
				cached_gpu_view_pipeline_remaps.size() ==
						int(views.size() * 3);

		if (supported && !reuse_gpu_metadata) {
			gpu_metadata_rebuilds++;
			for (uint32_t caster_index : gpu_caster_indices) {
				const GPUShadow::CasterRecord *caster =
						caster_store->get_record(caster_index);
				if (!caster || caster->geometry_page == UINT32_MAX) {
					supported = false;
					gpu_path_reason = !caster
							? "missing_caster_record"
							: "geometry_not_ready";
					break;
				}
				if (!gpu_geometry_pages.has(caster->geometry_page)) {
					gpu_geometry_pages.push_back(caster->geometry_page);
				}
			}
		}
		if (supported && !reuse_gpu_metadata) {
			gpu_geometry_pages.sort();
			gpu_max_view_casters = gpu_caster_indices.size();
			if (gpu_max_view_casters == 0 ||
					gpu_max_view_casters > GPUShadowCulling::MAX_CASTERS) {
				supported = false;
				gpu_path_reason = "view_candidate_capacity";
			}
		}
		if (supported && !reuse_gpu_metadata) {
			for (uint32_t caster_index : gpu_caster_indices) {
				const GPUShadow::CasterRecord *caster =
						caster_store->get_record(caster_index);
				gpu_caster_page_indices.push_back(
						gpu_geometry_pages.find(caster->geometry_page));
				gpu_caster_base_cull_modes.push_back(caster->pipeline_class);
				if (!gpu_pipeline_classes.has(caster->pipeline_class)) {
					gpu_pipeline_classes.push_back(caster->pipeline_class);
				}
			}
			gpu_pipeline_classes.sort();
			gpu_view_pipeline_remaps.resize(views.size() * 3);
			gpu_view_pipeline_remaps.fill(UINT32_MAX);
			for (uint32_t view_index = 0;
					view_index < uint32_t(views.size()); view_index++) {
				const ShadowView &view = views[view_index];
				const bool view_flip =
						view.dual_paraboloid_flip ^ !view.flip_y ^
						view.reverse_cull;
				for (uint32_t base_cull = 0; base_cull < 3; base_cull++) {
					const RD::PolygonCullMode view_cull_mode =
							flip_cull_mode(
									RD::PolygonCullMode(base_cull),
									view_flip);
					const int pipeline_index =
							gpu_pipeline_classes.find(
									uint32_t(view_cull_mode));
					if (pipeline_index >= 0) {
						gpu_view_pipeline_remaps.write[
								view_index * 3 + base_cull] =
								uint32_t(pipeline_index);
					}
				}
			}
			cached_gpu_input_signature = gpu_input_signature;
			cached_gpu_caster_page_indices = gpu_caster_page_indices;
			cached_gpu_caster_base_cull_modes =
					gpu_caster_base_cull_modes;
			cached_gpu_geometry_pages = gpu_geometry_pages;
			cached_gpu_pipeline_classes = gpu_pipeline_classes;
			cached_gpu_view_pipeline_remaps =
					gpu_view_pipeline_remaps;
		} else if (supported) {
			gpu_max_view_casters = gpu_caster_indices.size();
			gpu_caster_page_indices = cached_gpu_caster_page_indices;
			gpu_caster_base_cull_modes =
					cached_gpu_caster_base_cull_modes;
			gpu_geometry_pages = cached_gpu_geometry_pages;
			gpu_pipeline_classes = cached_gpu_pipeline_classes;
			gpu_view_pipeline_remaps =
					cached_gpu_view_pipeline_remaps;
		}

		if (supported) {
			const GPUShadow::MemoryUsage usage =
					GPUShadow::get_full_capacity_memory_usage(
							gpu_caster_indices.size(), views.size());
			const uint64_t command_groups =
					uint64_t(views.size()) * gpu_geometry_pages.size() *
					gpu_pipeline_classes.size();
			const uint64_t grouped_culling_bytes =
					command_groups * gpu_max_view_casters *
							(sizeof(GPUShadow::IndirectIndexedCommand) +
									sizeof(GPUShadow::CompactIndex)) +
					command_groups * sizeof(GPUShadow::DrawCount);
			stats.gpu_working_set_bytes =
					caster_snapshot.buffer_bytes +
					uint64_t(gpu_caster_indices.size()) *
							sizeof(uint32_t) * 3 +
					uint64_t(gpu_view_pipeline_remaps.size()) *
							sizeof(uint32_t) +
					usage.view_records +
					grouped_culling_bytes;
			if (stats.gpu_working_set_bytes >
					cached_shadow_culling_budget_bytes) {
				supported = false;
				gpu_path_reason = "culling_budget";
			}
		}

		if (supported) {
			gpu_views.resize(views.size());
			for (uint32_t view_index = 0; view_index < uint32_t(views.size());
					view_index++) {
				const ShadowViewHandoff &handoff = views[view_index].handoff;
				GPUShadow::ViewRecord &view_record = gpu_views.write[view_index];
				store_projection(
						handoff.world_to_light, view_record.world_to_light);
				Plane planes[6];
				uint32_t plane_count = 0;
				if (handoff.plane_count > 0) {
					plane_count = MIN(6u, handoff.plane_count);
					for (uint32_t plane_index = 0;
							plane_index < plane_count; plane_index++) {
						planes[plane_index] =
								handoff.planes[plane_index];
					}
				} else {
					const Vector<Plane> projected_planes =
							handoff.world_to_light.get_projection_planes(
							Transform3D());
					plane_count = MIN(6u, uint32_t(projected_planes.size()));
					for (uint32_t plane_index = 0;
							plane_index < plane_count; plane_index++) {
						planes[plane_index] =
								projected_planes[plane_index];
					}
				}
				for (uint32_t plane_index = 0;
						plane_index < plane_count;
						plane_index++) {
					view_record.planes[plane_index][0] = planes[plane_index].normal.x;
					view_record.planes[plane_index][1] = planes[plane_index].normal.y;
					view_record.planes[plane_index][2] = planes[plane_index].normal.z;
					view_record.planes[plane_index][3] = planes[plane_index].d;
				}
				view_record.range = handoff.range;
				view_record.type = uint32_t(handoff.type);
				view_record.cascade_or_face = handoff.pass;
				view_record.caster_mask = handoff.caster_mask;
				view_record.receiver_mask = UINT32_MAX;
				view_record.max_draw_count = gpu_max_view_casters;
				view_record.scene_revision = handoff.scene_pass;
				view_record.view_revision = handoff.view_revision;
			}

			gpu_caster_buffer = caster_store->get_record_buffer();
			if (shadow_diagnostics_enabled) {
				rd->capture_timestamp("CR: Shadow GPU Frame Begin");
			}
			if (shadow_diagnostics_enabled) {
				rd->capture_timestamp("CR: Shadow GPU Cull Begin");
			}
			const bool reuse_static_result = !disable_reuse &&
					cached_gpu_result_signature == gpu_input_signature &&
					gpu_culling->has_cached_result(
							gpu_max_view_casters,
							views.size(),
							gpu_geometry_pages.size(),
							gpu_pipeline_classes.size());
			if (reuse_static_result) {
				gpu_selected = gpu_culling->reuse_cached_result(
						gpu_max_view_casters,
						views.size(),
						gpu_geometry_pages.size(),
						gpu_pipeline_classes.size());
				stats.gpu_cull_cache_hit = gpu_selected ? 1 : 0;
			} else {
				gpu_selected = gpu_culling->cull(
						gpu_caster_buffer,
						gpu_caster_indices,
						gpu_caster_page_indices,
						gpu_caster_base_cull_modes,
						gpu_view_pipeline_remaps,
						gpu_geometry_pages.size(),
						gpu_pipeline_classes.size(),
						gpu_max_view_casters,
						gpu_views,
						true);
				if (gpu_selected) {
					cached_gpu_result_signature = gpu_input_signature;
				}
			}
			if (shadow_diagnostics_enabled) {
				rd->capture_timestamp("CR: Shadow GPU Cull End");
			}
			gpu_path_reason = gpu_selected
					? "selected"
					: "culling_dispatch_failed";
			stats.gpu_command_capacity = gpu_max_view_casters;
			if (gpu_selected) {
				indirect_uniform_set =
						_get_indirect_uniform_set(gpu_caster_buffer, false);
				indirect_dual_paraboloid_uniform_set =
						_get_indirect_uniform_set(gpu_caster_buffer, true);
				gpu_selected = indirect_uniform_set.is_valid() &&
						indirect_dual_paraboloid_uniform_set.is_valid();
				if (!gpu_selected) {
					gpu_path_reason = "descriptor_unavailable";
					cached_gpu_result_signature = 0;
				}
			}
			if (shadow_diagnostics_enabled && gpu_selected &&
					diagnostic_receiver.is_valid() &&
					!gpu_count_read_pending) {
				const String interval_value =
						OS::get_singleton()->get_environment(
								"CUSTOM_RENDERER_SHADOW_DIAGNOSTICS_INTERVAL");
				const uint32_t interval =
						interval_value.is_valid_int()
						? CLAMP(interval_value.to_int(), 1, 600)
						: 60;
				const uint64_t current_frame =
						Engine::get_singleton()->get_frames_drawn();
				if (current_frame >= gpu_count_next_request_frame) {
					RenderingDevice *rd = RD::get_singleton();
					const uint64_t group_count =
							uint64_t(views.size()) *
							gpu_geometry_pages.size() *
							gpu_pipeline_classes.size();
					gpu_count_request_groups = uint32_t(
							MIN(group_count, uint64_t(4096)));
					gpu_count_request_views = views.size();
					gpu_count_request_casters = gpu_max_view_casters;
					gpu_count_request_frame = current_frame;
					gpu_count_next_request_frame =
							current_frame + interval;
					gpu_count_read_pending = true;
					stats.gpu_diagnostic_pending = 1;
					const uint32_t request_size =
							gpu_count_request_groups *
							sizeof(GPUShadow::DrawCount);
					const Error error = rd->buffer_get_data_async(
							gpu_culling->get_count_buffer(),
							callable_mp(
									diagnostic_receiver.ptr(),
									&ShadowDiagnosticReceiver::receive_counts),
							0,
							request_size);
					if (error != OK) {
						gpu_count_read_pending = false;
						stats.gpu_diagnostic_pending = 0;
					}
				}
			}
			const String dump_after_value =
					OS::get_singleton()->get_environment(
							"CUSTOM_RENDERER_SHADOW_GPU_COMMAND_DUMP_AFTER");
			const uint32_t dump_after =
					dump_after_value.is_valid_int()
					? MAX(0, dump_after_value.to_int())
					: 0;
			if (gpu_selected && !gpu_command_dump_done &&
					Engine::get_singleton()->get_frames_drawn() >= dump_after &&
					OS::get_singleton()->get_environment(
										  "CUSTOM_RENDERER_SHADOW_GPU_COMMAND_DUMP") == "1") {
				gpu_command_dump_done = true;
				RenderingDevice *rd = RD::get_singleton();
				const uint32_t debug_caster_limit =
						MIN(16u, uint32_t(gpu_caster_indices.size()));
				for (uint32_t caster_slot = 0;
						caster_slot < debug_caster_limit; caster_slot++) {
					const uint32_t caster_index = gpu_caster_indices[caster_slot];
					const GPUShadow::CasterRecord *caster =
							caster_store->get_record(caster_index);
					if (!caster) {
						continue;
					}
					print_line(vformat(
							"[CustomShadowCaster] index=%d flags=%d page=%d first_index=%d index_count=%d "
							"layer=%d center=(%f,%f,%f) extent=(%f,%f,%f)",
							int(caster_index),
							int(caster->flags),
							int(caster->geometry_page),
							int(caster->first_index),
							int(caster->index_count),
							int(caster->layer_mask),
							caster->bounds_center[0],
							caster->bounds_center[1],
							caster->bounds_center[2],
							caster->bounds_extent[0],
							caster->bounds_extent[1],
							caster->bounds_extent[2]));
				}
				const uint32_t command_count =
						gpu_max_view_casters * views.size() *
						gpu_geometry_pages.size() *
						gpu_pipeline_classes.size();
				const Vector<uint8_t> commands = rd->buffer_get_data(
						gpu_culling->get_command_buffer(),
						0,
						command_count * sizeof(GPUShadow::IndirectIndexedCommand));
				const Vector<uint8_t> counts = rd->buffer_get_data(
						gpu_culling->get_count_buffer(),
						0,
						views.size() * gpu_geometry_pages.size() *
								gpu_pipeline_classes.size() *
								sizeof(GPUShadow::DrawCount));
				const Vector<uint8_t> compact_debug = rd->buffer_get_data(
						gpu_culling->get_compact_index_buffer(),
						0,
						views.size() * gpu_geometry_pages.size() *
								gpu_pipeline_classes.size() *
								gpu_max_view_casters *
								sizeof(GPUShadow::CompactIndex));
				const Vector<uint8_t> caster_index_debug = rd->buffer_get_data(
						gpu_culling->get_caster_index_buffer(),
						0,
						views.size() * gpu_max_view_casters *
								sizeof(uint32_t));
				const Vector<uint8_t> caster_debug = rd->buffer_get_data(
						caster_store->get_record_buffer(),
						0,
						caster_store->get_capacity() *
								sizeof(GPUShadow::CasterRecord));
				const uint32_t *command_data =
						reinterpret_cast<const uint32_t *>(commands.ptr());
				const uint32_t *count_data =
						reinterpret_cast<const uint32_t *>(counts.ptr());
				const uint32_t *compact_data =
						reinterpret_cast<const uint32_t *>(compact_debug.ptr());
				const uint32_t *caster_index_data =
						reinterpret_cast<const uint32_t *>(caster_index_debug.ptr());
				const uint32_t *caster_data =
						reinterpret_cast<const uint32_t *>(caster_debug.ptr());
				for (uint32_t caster_slot = 0;
						caster_slot < debug_caster_limit; caster_slot++) {
					print_line(vformat(
							"[CustomShadowCullInput] slot=%d caster=%d flags=%d page=%d index_count=%d",
							int(caster_slot),
							int(caster_index_data[caster_slot]),
							int(caster_data[caster_index_data[caster_slot] * 44 + 30]),
							int(caster_data[caster_index_data[caster_slot] * 44 + 23]),
							int(caster_data[caster_index_data[caster_slot] * 44 + 25])));
				}
				for (uint32_t view_index = 0;
						view_index < uint32_t(views.size()); view_index++) {
					for (uint32_t page_index = 0;
							page_index < uint32_t(gpu_geometry_pages.size());
							page_index++) {
					for (uint32_t pipeline_index = 0;
							pipeline_index < uint32_t(gpu_pipeline_classes.size());
							pipeline_index++) {
					const uint32_t geometry_page =
							gpu_geometry_pages[page_index];
					const uint32_t group_index =
							(view_index * gpu_geometry_pages.size() + page_index) *
									gpu_pipeline_classes.size() +
							pipeline_index;
					uint32_t expected_count = 0;
					for (uint32_t caster_slot = 0;
							caster_slot < gpu_max_view_casters; caster_slot++) {
						const uint32_t caster_index =
								gpu_caster_indices[caster_slot];
						if (caster_index == UINT32_MAX) {
							continue;
						}
						const GPUShadow::CasterRecord *caster =
								caster_store->get_record(caster_index);
						if (!caster || caster->geometry_page != geometry_page) {
							continue;
						}
						const uint32_t base_pipeline =
								gpu_caster_base_cull_modes[caster_slot];
						if (gpu_view_pipeline_remaps[
									view_index * 3 + base_pipeline] !=
								pipeline_index) {
							continue;
						}
						const ShadowViewHandoff &handoff =
								views[view_index].handoff;
						bool outside = false;
						if (handoff.plane_count > 0) {
							const Vector3 center(
									caster->bounds_center[0],
									caster->bounds_center[1],
									caster->bounds_center[2]);
							const float radius = Vector3(
									caster->bounds_extent[0],
									caster->bounds_extent[1],
									caster->bounds_extent[2])
														 .length();
							for (uint32_t plane_index = 0;
									plane_index < handoff.plane_count;
									plane_index++) {
								if (handoff.planes[plane_index].distance_to(center) <
										-radius) {
									outside = true;
									break;
								}
							}
						} else {
							const Projection &matrix = handoff.world_to_light;
							bool outside_left = true;
							bool outside_right = true;
							bool outside_bottom = true;
							bool outside_top = true;
							bool outside_near = true;
							bool outside_far = true;
							for (int corner = 0; corner < 8; corner++) {
								const float x = caster->bounds_center[0] +
										((corner & 1) ? 1.0f : -1.0f) *
												caster->bounds_extent[0];
								const float y = caster->bounds_center[1] +
										((corner & 2) ? 1.0f : -1.0f) *
												caster->bounds_extent[1];
								const float z = caster->bounds_center[2] +
										((corner & 4) ? 1.0f : -1.0f) *
												caster->bounds_extent[2];
								float clip_x = 0.0f;
								float clip_y = 0.0f;
								float clip_z = 0.0f;
								float clip_w = 0.0f;
								const float values[4] = { x, y, z, 1.0f };
								for (int column = 0; column < 4; column++) {
									clip_x += matrix.columns[column][0] * values[column];
									clip_y += matrix.columns[column][1] * values[column];
									clip_z += matrix.columns[column][2] * values[column];
									clip_w += matrix.columns[column][3] * values[column];
								}
								outside_left = outside_left && clip_x < -clip_w;
								outside_right = outside_right && clip_x > clip_w;
								outside_bottom = outside_bottom && clip_y < -clip_w;
								outside_top = outside_top && clip_y > clip_w;
								outside_near = outside_near && clip_z < -clip_w;
								outside_far = outside_far && clip_z > clip_w;
							}
							outside = outside_left || outside_right ||
									outside_bottom || outside_top ||
									outside_near || outside_far;
						}
						expected_count += outside ? 0 : 1;
					}
					print_line(vformat(
							"[CustomShadowOracle] view=%d page=%d pipeline=%d expected=%d actual=%d result=%s",
							int(view_index),
							int(geometry_page),
							int(pipeline_index),
							int(expected_count),
							int(count_data[group_index]),
							expected_count == count_data[group_index] ? "pass" : "FAIL"));
					const uint32_t *command =
							command_data + group_index *
									gpu_max_view_casters * 5;
					print_line(vformat(
							"[CustomShadowGPU] view=%d page=%d pipeline=%d count=%d command0=(%d,%d,%d,%d,%d)",
							int(view_index),
							int(geometry_page),
							int(pipeline_index),
							int(count_data[group_index]),
							int(command[0]),
							int(command[1]),
							int(command[2]),
							int(command[3]),
							int(command[4])));
					for (uint32_t caster_slot = 0;
							caster_slot < MIN(8u, gpu_max_view_casters);
							caster_slot++) {
						print_line(vformat(
								"[CustomShadowCullSlot] view=%d page=%d pipeline=%d slot=%d value=%d",
								int(view_index),
								int(geometry_page),
								int(pipeline_index),
								int(caster_slot),
								int(compact_data[group_index *
													   gpu_max_view_casters +
											   caster_slot])));
					}
					}
					}
				}
			}
			stats.gpu_path_selected = gpu_selected ? 1 : 0;
			stats.gpu_caster_count = gpu_selected ? gpu_caster_indices.size() : 0;
		}
	}
	if (gpu_path_reason == "not_attempted") {
		gpu_path_reason = gpu_culling_disabled
				? "disabled_by_environment"
				: editor_gpu_culling_disabled
				? "editor_safety"
				: "gpu_culling_unavailable";
	}
	stats.gpu_path_reason = gpu_path_reason;
	stats.storage_path = gpu_selected ? "gpu_indirect" : "cpu_fallback";
	const uint64_t gpu_setup_end_usec =
			OS::get_singleton()->get_ticks_usec();
	stats.gpu_setup_usec = gpu_setup_end_usec - view_build_end_usec;
	const String path_reason_key = "path:" + gpu_path_reason;
	if (shadow_diagnostics_enabled &&
			!reported_gpu_path_reasons.has(path_reason_key)) {
		reported_gpu_path_reasons.insert(path_reason_key);
		print_line(vformat(
				"[CustomShadowPath] selected=%s reason=%s editor_hint=%d editor_override=%d working_set_bytes=%d target_budget=%s unshadowed_faces=%d",
				stats.storage_path,
				gpu_path_reason,
				Engine::get_singleton()->is_editor_hint() ? 1 : 0,
				editor_gpu_culling_disabled ? 1 : 0,
				int(stats.gpu_working_set_bytes),
				stats.target_budget_state,
				int(stats.positional_unshadowed_faces)));
	}
	if (shadow_diagnostics_enabled && stats.gpu_caster_fallbacks > 0 &&
			!reported_gpu_path_reasons.has("unsupported_casters")) {
		reported_gpu_path_reasons.insert("unsupported_casters");
		print_line(vformat(
				"[CustomShadowPath] unsupported_caster_surfaces=%d path=cpu_fallback",
				int(stats.gpu_caster_fallbacks)));
	}
	if (shadow_diagnostics_enabled &&
			stats.target_budget_state.contains("over") &&
			!reported_gpu_path_reasons.has("target_budget")) {
		reported_gpu_path_reasons.insert("target_budget");
		print_line(vformat(
				"[CustomShadowPath] target_budget=%s directional_bytes=%d/%d positional_bytes=%d/%d lights=%d/%d faces=%d rendered=%d unshadowed=%d",
				stats.target_budget_state,
				int(stats.directional_target_bytes),
				int(stats.directional_target_budget_bytes),
				int(stats.positional_target_bytes),
				int(stats.positional_target_budget_bytes),
				int(stats.positional_lights),
				int(cached_max_shadowed_positional_lights),
				int(stats.positional_faces),
				int(stats.positional_render_faces),
				int(stats.positional_unshadowed_faces)));
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Record Shadow Views");
	for (uint32_t view_index = 0; view_index < uint32_t(views.size());
			view_index++) {
		const ShadowView &view = views[view_index];
		const bool budget_allowed =
				view_budget_allowed[view_index] != 0;
		Vector<ShadowDraw> cpu_draws;
		Vector<IndirectShadowDraw> indirect_draws;
		if (budget_allowed && gpu_selected) {
			cpu_draws.reserve(view_draws[view_index].size());
			for (const ShadowDraw &draw : view_draws[view_index]) {
				if (!draw.gpu_eligible) {
					cpu_draws.push_back(draw);
				}
			}
			stats.cpu_fallback_draws += cpu_draws.size();

			const RD::VertexFormatID canonical_vertex_format =
					RD::VertexFormatID(
							p_geometry_pool->get_canonical_vertex_format());
			for (uint32_t page_index = 0;
					page_index < uint32_t(gpu_geometry_pages.size());
					page_index++) {
				for (uint32_t pipeline_index = 0;
						pipeline_index < uint32_t(
								gpu_pipeline_classes.size());
						pipeline_index++) {
					IndirectShadowDraw indirect;
					indirect.enabled = true;
					indirect.commands = gpu_culling->get_command_buffer();
					indirect.count = gpu_culling->get_count_buffer();
					indirect.vertex_array =
							p_geometry_pool->get_page_vertex_array(
									gpu_geometry_pages[page_index]);
					indirect.index_array =
							p_geometry_pool->get_page_index_array(
									gpu_geometry_pages[page_index]);
					indirect.pipeline = _get_pipeline(
							view.dual_paraboloid
									? indirect_dual_paraboloid_shader
									: indirect_shader,
							view.handoff.framebuffer,
							canonical_vertex_format,
							RD::RENDER_PRIMITIVE_TRIANGLES,
							RD::PolygonCullMode(
									gpu_pipeline_classes[pipeline_index]));
					indirect.uniform_set = view.dual_paraboloid
							? indirect_dual_paraboloid_uniform_set
							: indirect_uniform_set;
					store_projection(
							view.handoff.world_to_light,
							indirect.push_constant.shadow_matrix);
					indirect.push_constant.depth_scale =
							view.dual_paraboloid
							? (view.dual_paraboloid_flip
											? -view.z_far
											: view.z_far)
							: 0.0f;
					indirect.push_constant.flags =
							view.dual_paraboloid ? 1U : 0U;
					if (shadow_verbose_diagnostics_enabled) {
						print_line(vformat(
								"[CustomShadowIndirect] view=%d pass=%d dual=%d flip=%d depth_scale=%f flags=%d",
								int(view_index),
								int(view.handoff.pass),
								view.dual_paraboloid ? 1 : 0,
								view.dual_paraboloid_flip ? 1 : 0,
								indirect.push_constant.depth_scale,
								int(indirect.push_constant.flags)));
					}
					indirect.command_offset =
							gpu_culling->get_command_offset(
									view_index, page_index, pipeline_index);
					indirect.count_offset =
							gpu_culling->get_count_offset(
									view_index, page_index, pipeline_index);
					indirect.max_draw_count =
							gpu_culling->get_caster_count();
					indirect.enabled = indirect.pipeline.is_valid() &&
							indirect.vertex_array.is_valid() &&
							indirect.index_array.is_valid();
					indirect_draws.push_back(indirect);
				}
			}
		} else if (budget_allowed) {
			if (view.handoff.scene_instances) {
				const bool previous_allow_gpu_candidates = allow_gpu_candidates;
				allow_gpu_candidates = false;
				for (const RenderGeometryInstance *instance :
						*view.handoff.scene_instances) {
					_append_surface_draws(
							static_cast<const CustomGeometryInstance *>(instance),
							view,
							p_geometry_pool,
							cpu_draws);
				}
				allow_gpu_candidates = previous_allow_gpu_candidates;
			} else {
				cpu_draws = view_draws[view_index];
			}
			stats.cpu_fallback_draws += cpu_draws.size();
		}

		_render_view(view, cpu_draws, p_copy_effects, indirect_draws);
		_dump_shadow_view_depth(view, view_index, light_storage);

		if (view.copy_cube_to_dp && view.copy_source.is_valid()) {
			light_storage->light_instance_set_shadow_transform(
					view.handoff.light,
					Projection(),
					light_storage->light_instance_get_base_transform(view.handoff.light),
					view.z_far,
					0,
					0,
					0);
		}
	}
	if (gpu_selected && shadow_diagnostics_enabled) {
		rd->capture_timestamp("CR: Shadow GPU Frame End");
	}

	const uint64_t submit_end_usec =
			OS::get_singleton()->get_ticks_usec();
	stats.submit_usec = submit_end_usec - gpu_setup_end_usec;
	stats.cpu_usec = submit_end_usec - start_usec;
	stats.scene_pass = p_scene_pass;
	_dump_shadow_depth(p_render_data, light_storage, views);
	const bool continuous_diagnostics =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DIAGNOSTICS_CONTINUOUS") == "1";
	if ((!diagnostics_printed || continuous_diagnostics) &&
			OS::get_singleton()->get_environment("CUSTOM_RENDERER_SHADOW_DIAGNOSTICS") == "1") {
		diagnostics_printed = true;
		print_line(vformat(
				"[CustomShadow] frame=%d views=%d directional=%d cube=%d dual_paraboloid=%d spot=%d "
				"instances=%d draws=%d skipped=%d opaque=%d alpha_scissor=%d "
				"alpha_hash=%d depth_prepass=%d double_sided=%d reverse_cull=%d "
				"mesh_instance=%d gpu_writes=%d "
				"gpu_fallbacks=%d gpu_path=%d gpu_casters=%d gpu_bytes=%d gpu_reason=%s "
				"storage=%s cpu_fallback_draws=%d gpu_command_capacity=%d "
				"gpu_cull_cache_hit=%d "
				"gpu_accepted=%d gpu_rejected=%d gpu_diag_pending=%d "
				"gpu_diag_frame=%d gpu_diag_age=%d gpu_cull_usec=%d "
				"gpu_shadow_usec=%d "
				"shadow_target_bytes=%d directional_target=%d/%d "
				"positional_target=%d/%d positional_lights=%d faces=%d "
				"rendered_faces=%d unshadowed_faces=%d face_size=%d..%d "
				"target_budget=%s cache=%s shadow_ready=%d pending=%d "
				"caster_active=%d caster_free=%d caster_stale=%d "
				"view_usec=%d primary_view_usec=%d reuse_view_usec=%d "
				"gpu_setup_usec=%d submit_usec=%d cpu_usec=%d",
				int(stats.scene_pass),
				int(stats.views),
				int(stats.directional_views),
				int(stats.cube_views),
				int(stats.dual_paraboloid_views),
				int(stats.spot_views),
				int(stats.candidate_instances),
				int(stats.draw_surfaces),
				int(stats.skipped_unsupported),
				int(stats.opaque_surfaces),
				int(stats.alpha_scissor_surfaces),
				int(stats.alpha_hash_surfaces),
				int(stats.depth_prepass_surfaces),
				int(stats.double_sided_surfaces),
				int(stats.reverse_cull_surfaces),
				int(stats.mesh_instance_surfaces),
				int(stats.gpu_caster_writes),
				int(stats.gpu_caster_fallbacks),
				int(stats.gpu_path_selected),
				int(stats.gpu_caster_count),
				int(stats.gpu_working_set_bytes),
				stats.gpu_path_reason,
				stats.storage_path,
				int(stats.cpu_fallback_draws),
				int(stats.gpu_command_capacity),
				int(stats.gpu_cull_cache_hit),
				int(stats.gpu_accepted_casters),
				int(stats.gpu_rejected_casters),
				int(stats.gpu_diagnostic_pending),
				int(stats.gpu_diagnostic_frame),
				int(stats.gpu_diagnostic_latency_frames),
				int(stats.gpu_cull_usec),
				int(stats.gpu_shadow_usec),
				int(stats.shadow_target_bytes),
				int(stats.directional_target_bytes),
				int(stats.directional_target_budget_bytes),
				int(stats.positional_target_bytes),
				int(stats.positional_target_budget_bytes),
				int(stats.positional_lights),
				int(stats.positional_faces),
				int(stats.positional_render_faces),
				int(stats.positional_unshadowed_faces),
				int(stats.positional_min_face_size),
				int(stats.positional_max_face_size),
				stats.target_budget_state,
				stats.cache_state,
				int(stats.shadow_geometry_ready),
				int(stats.geometry_pending),
				int(stats.caster_store_active),
				int(stats.caster_store_free),
				int(stats.caster_store_stale),
				int(stats.view_build_usec),
				int(stats.primary_view_usec),
				int(stats.reuse_view_usec),
				int(stats.gpu_setup_usec),
				int(stats.submit_usec),
				int(stats.cpu_usec)));

		print_line(vformat(
				"[CustomShadowCache] revision_rise=%d dirty_marks=%d "
				"transform_calls=%d transform_unchanged=%d reuse=%s",
				int(diagnostic_revision_rise),
				int(diagnostic_dirty_marks),
				int(diagnostic_transform_calls),
				int(diagnostic_transform_unchanged),
				stats.cache_state));
	}
}
