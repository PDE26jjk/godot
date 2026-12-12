/**************************************************************************/
/*  custom_scene_renderer.cpp                                                 */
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

#include "core/custom_scene_renderer.h"

#include "frame/features/present_feature.h"
#include "frame/features/shadow_map_feature.h"

#include "frame/clustered_shading_strategy.h"
#include "frame/frame_graph.h"
#include "frame/scene_context.h"
#include "core/custom_geometry_instance.h"
#include "frame/custom_renderer_profiling.h"
#include "shadow/custom_shadow_renderer.h"
#include "tools/direct_path_statistics.h"
#include "core/forward_material_compatibility.h"

#include "core/config/engine.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h"
#include "servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/rendering_device_binds.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererSceneRenderImplementation;

namespace {

#define RB_SCOPE_CUSTOM_SCENE SNAME("custom_scene")

class NoopShadingStrategy : public CustomShadingStrategy {
public:
	virtual String get_name() const override { return "noop"; }
	virtual bool prepare(Frame &p_frame) override {
		p_frame.host = scene_host;
		ERR_FAIL_NULL_V(p_frame.host, false);
		p_frame.begin(0);
		p_frame.context.apply_frame_wide_inputs();
		ShadowMapFeature::add_host_pass(p_frame);
		const Ref<RenderSceneBuffersRD> &buffers = p_frame.render_data->render_buffers;
		const bool use_msaa = buffers->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED;
		const auto color = p_frame.graph.external_texture("Scene Color",
				use_msaa ? buffers->get_color_msaa() : buffers->get_internal_texture());
		p_frame.graph.export_resource(color);
		auto clear = p_frame.graph.add_pass("Clear Scene", PASS_RASTER, ANCHOR_OPAQUE);
		clear.write(color);
		clear.render_target(p_frame.framebuffer, RD::DRAW_CLEAR_ALL, { p_frame.clear_color },
				FrameConventions::get().depth_clear);
		clear.record([](FrameGraph::PassContext &, void *) {}, nullptr);
		PresentFeature::add_host_pass(p_frame, color);
		String error;
		ERR_FAIL_COND_V_MSG(!p_frame.graph.compile(error), false, error);
		return true;
	}
	virtual bool render(Frame &p_frame) override {
		String error;
		ERR_FAIL_COND_V_MSG(!p_frame.graph.execute(error), false, error);
		p_frame.context.complete();
		return true;
	}
	virtual void release() override {}
};

} // namespace

void CustomSceneRenderer::_report_unsupported_once(const StringName &p_reason, const String &p_detail) {
	if (reported_unsupported.has(p_reason)) {
		return;
	}
	reported_unsupported.insert(p_reason);
	if (p_detail.is_empty()) {
		WARN_PRINT(vformat("[CustomRenderer] Unsupported: %s", p_reason));
	} else {
		WARN_PRINT(vformat("[CustomRenderer] Unsupported: %s (%s)", p_reason, p_detail));
	}
}

void CustomSceneRenderer::_apply_shadow_lifecycle_test_hooks() {
	const uint64_t current_frame =
			Engine::get_singleton()->get_frames_drawn();
	auto reached_test_frame = [&](const char *p_environment) {
		const String value =
				OS::get_singleton()->get_environment(p_environment);
		return value.is_valid_int() &&
				current_frame >= uint64_t(MAX(0, value.to_int()));
	};

	if (shadow_renderer && !shadow_reset_test_done &&
			reached_test_frame(
					"CUSTOM_RENDERER_SHADOW_RESET_AFTER")) {
		shadow_reset_test_done = true;
		shadow_renderer->reset();
		print_line(vformat(
				"[CustomShadowLifecycle] reset frame=%d",
				int(current_frame)));
	}
	if (shadow_renderer && !shadow_recreate_test_done &&
			reached_test_frame(
					"CUSTOM_RENDERER_SHADOW_RECREATE_AFTER")) {
		shadow_recreate_test_done = true;
		memdelete(shadow_renderer);
		shadow_renderer = nullptr;
		print_line(vformat(
				"[CustomShadowLifecycle] recreate frame=%d",
				int(current_frame)));
	}
}

void CustomSceneRenderer::_run_indirect_count_self_test(RID p_framebuffer) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	if (!rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_COUNT)) {
		print_line(vformat(
				"[RDIndirectCountSelfTest] api=%s result=unsupported",
				rd->get_device_api_name()));
		return;
	}

	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	const Error shader_error = shader_file->parse_versions_from_text(R"glsl(
#[vertex]

#version 450

#VERSION_DEFINES

void main() {
	vec2 position = vec2(-1.0);
	if (gl_VertexIndex == 1) {
		position = vec2(3.0, -1.0);
	} else if (gl_VertexIndex == 2) {
		position = vec2(-1.0, 3.0);
	}
	gl_Position = vec4(position, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) out vec4 color;

void main() {
	color = vec4(1.0, 0.0, 0.0, 1.0);
}
)glsl");
	ERR_FAIL_COND_MSG(
			shader_error != OK,
			"Unable to parse indirect-count self-test shader.");
	const RID shader = rd->shader_create_from_spirv(
			shader_file->get_spirv_stages(),
			"RDIndirectCountSelfTest");
	ERR_FAIL_COND(shader.is_null());
	const RID pipeline = rd->render_pipeline_create(
			shader,
			rd->framebuffer_get_format(p_framebuffer),
			RD::INVALID_FORMAT_ID,
			RD::RENDER_PRIMITIVE_TRIANGLES,
			RD::PipelineRasterizationState(),
			RD::PipelineMultisampleState(),
			RD::PipelineDepthStencilState(),
			RD::PipelineColorBlendState::create_disabled(1),
			0);
	if (pipeline.is_null()) {
		rd->free_rid(shader);
		ERR_FAIL_MSG("Unable to create indirect-count self-test pipeline.");
	}

	Vector<uint8_t> command_data;
	command_data.resize(16);
	memset(command_data.ptrw(), 0, command_data.size());
	Vector<uint8_t> count_data;
	count_data.resize(sizeof(uint32_t));
	memset(count_data.ptrw(), 0, count_data.size());
	const RID command_buffer = rd->storage_buffer_create(
			command_data.size(),
			command_data,
			RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	const RID count_buffer = rd->storage_buffer_create(
			count_data.size(),
			count_data,
			RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	const RID plain_buffer = rd->storage_buffer_create(
			command_data.size(),
			command_data);
	ERR_FAIL_COND(command_buffer.is_null() || count_buffer.is_null() ||
			plain_buffer.is_null());

	auto run_positive_test = [&](bool p_use_indices) {
		RenderingDevice::TextureFormat texture_format;
		texture_format.width = 1;
		texture_format.height = 1;
		texture_format.depth = 1;
		texture_format.array_layers = 1;
		texture_format.mipmaps = 1;
		texture_format.texture_type = RenderingDevice::TEXTURE_TYPE_2D;
		texture_format.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM;
		texture_format.usage_bits =
				RenderingDevice::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT |
				RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		const RID color_texture =
				rd->texture_create(texture_format, RenderingDevice::TextureView());
		if (color_texture.is_null()) {
			return false;
		}
		Vector<RID> attachments;
		attachments.push_back(color_texture);
		const RID framebuffer = rd->framebuffer_create(attachments);
		if (framebuffer.is_null()) {
			rd->free_rid(color_texture);
			return false;
		}
		const RID positive_pipeline = rd->render_pipeline_create(
				shader,
				rd->framebuffer_get_format(framebuffer),
				RD::INVALID_FORMAT_ID,
				RD::RENDER_PRIMITIVE_TRIANGLES,
				RD::PipelineRasterizationState(),
				RD::PipelineMultisampleState(),
				RD::PipelineDepthStencilState(),
				RD::PipelineColorBlendState::create_disabled(1),
				0);
		if (positive_pipeline.is_null()) {
			rd->free_rid(framebuffer);
			rd->free_rid(color_texture);
			return false;
		}

		uint32_t command[5] = { 3, 1, 0, 0, 0 };
		const uint32_t command_size =
				p_use_indices ? sizeof(command) : sizeof(command) - sizeof(uint32_t);
		Vector<uint8_t> positive_command_data;
		positive_command_data.resize(command_size);
		memcpy(positive_command_data.ptrw(), command, command_size);
		const uint32_t positive_count = 1;
		Vector<uint8_t> positive_count_data;
		positive_count_data.resize(sizeof(positive_count));
		memcpy(positive_count_data.ptrw(), &positive_count, sizeof(positive_count));
		const RID positive_command_buffer = rd->storage_buffer_create(
				positive_command_data.size(),
				positive_command_data,
				RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		const RID positive_count_buffer = rd->storage_buffer_create(
				positive_count_data.size(),
				positive_count_data,
				RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		if (positive_command_buffer.is_null() || positive_count_buffer.is_null()) {
			if (positive_command_buffer.is_valid()) {
				rd->free_rid(positive_command_buffer);
			}
			if (positive_count_buffer.is_valid()) {
				rd->free_rid(positive_count_buffer);
			}
			rd->free_rid(positive_pipeline);
			rd->free_rid(framebuffer);
			rd->free_rid(color_texture);
			return false;
		}

		RID index_buffer;
		RID index_array;
		if (p_use_indices) {
			const uint32_t indices[3] = { 0, 1, 2 };
			index_buffer = rd->index_buffer_create(
					3,
					RenderingDevice::INDEX_BUFFER_FORMAT_UINT32,
					Span<uint8_t>(
							reinterpret_cast<uint8_t *>(
									const_cast<uint32_t *>(indices)),
							sizeof(indices)));
			if (index_buffer.is_valid()) {
				index_array = rd->index_array_create(index_buffer, 0, 3);
			}
			if (index_array.is_null()) {
				if (index_buffer.is_valid()) {
					rd->free_rid(index_buffer);
				}
				rd->free_rid(positive_command_buffer);
				rd->free_rid(positive_count_buffer);
				rd->free_rid(positive_pipeline);
				rd->free_rid(framebuffer);
				rd->free_rid(color_texture);
				return false;
			}
		}

		Vector<Color> clear_colors;
		clear_colors.push_back(Color(0.0f, 0.0f, 0.0f, 1.0f));
		const RD::DrawListID positive_draw_list = rd->draw_list_begin(
				framebuffer,
				RenderingDevice::DRAW_CLEAR_ALL,
				clear_colors,
				0.0f,
				0);
		if (positive_draw_list == RD::INVALID_ID) {
			if (index_array.is_valid()) {
				rd->free_rid(index_array);
			}
			if (index_buffer.is_valid()) {
				rd->free_rid(index_buffer);
			}
			rd->free_rid(positive_command_buffer);
			rd->free_rid(positive_count_buffer);
			rd->free_rid(positive_pipeline);
			rd->free_rid(framebuffer);
			rd->free_rid(color_texture);
			return false;
		}
		rd->draw_list_bind_render_pipeline(positive_draw_list, positive_pipeline);
		if (index_array.is_valid()) {
			rd->draw_list_bind_index_array(positive_draw_list, index_array);
		}
		rd->draw_list_draw_indirect_count(
				positive_draw_list,
				p_use_indices,
				positive_command_buffer,
				0,
				positive_count_buffer,
				0,
				1,
				0);
		rd->draw_list_end();

		const Vector<uint8_t> pixel = rd->texture_get_data(color_texture, 0);
		const bool passed = pixel.size() >= 4 && pixel[0] > 0 && pixel[1] == 0;
		if (index_array.is_valid()) {
			rd->free_rid(index_array);
		}
		if (index_buffer.is_valid()) {
			rd->free_rid(index_buffer);
		}
		rd->free_rid(positive_command_buffer);
		rd->free_rid(positive_count_buffer);
		rd->free_rid(positive_pipeline);
		rd->free_rid(framebuffer);
		rd->free_rid(color_texture);
		return passed;
	};

	const bool non_indexed_positive = run_positive_test(false);
	const bool indexed_positive = run_positive_test(true);

	const RD::DrawListID draw_list =
			rd->draw_list_begin(p_framebuffer);
	ERR_FAIL_COND(draw_list == RD::INVALID_ID);
	rd->draw_list_bind_render_pipeline(draw_list, pipeline);
	const uint64_t max_count =
			rd->limit_get(RenderingDevice::LIMIT_MAX_DRAW_INDIRECT_COUNT);

	print_line("[RDIndirectCountSelfTest] expect-error=max_draw_count_zero");
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 0, count_buffer, 0, 0, 16);
	print_line("[RDIndirectCountSelfTest] expect-error=command_offset_alignment");
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 2, count_buffer, 0, 1, 16);
	print_line("[RDIndirectCountSelfTest] expect-error=count_offset_alignment");
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 0, count_buffer, 2, 1, 16);
	print_line("[RDIndirectCountSelfTest] expect-error=stride_alignment");
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 0, count_buffer, 0, 1, 17);
	print_line("[RDIndirectCountSelfTest] expect-error=stride_too_small");
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 0, count_buffer, 0, 1, 4);
	if (!rd->has_feature(
				RenderingDevice::SUPPORTS_ARBITRARY_INDIRECT_STRIDE)) {
		print_line("[RDIndirectCountSelfTest] expect-error=custom_stride_unsupported");
		rd->draw_list_draw_indirect_count(
				draw_list, false, command_buffer, 0, count_buffer, 0, 1, 32);
	}
	print_line("[RDIndirectCountSelfTest] expect-error=indirect_usage");
	rd->draw_list_draw_indirect_count(
			draw_list, false, plain_buffer, 0, count_buffer, 0, 1, 16);
	print_line("[RDIndirectCountSelfTest] expect-error=command_range");
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 4, count_buffer, 0, 1, 16);
	print_line("[RDIndirectCountSelfTest] expect-error=count_range");
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 0, count_buffer, 4, 1, 16);
	if (max_count < UINT32_MAX) {
		print_line("[RDIndirectCountSelfTest] expect-error=max_draw_count_limit");
		rd->draw_list_draw_indirect_count(
				draw_list,
				false,
				command_buffer,
				0,
				count_buffer,
				0,
				uint32_t(max_count + 1),
				16);
	}
	rd->draw_list_draw_indirect_count(
			draw_list, false, command_buffer, 0, count_buffer, 0, 1, 0);
	rd->draw_list_end();
	rd->free_rid(pipeline);
	rd->free_rid(shader);
	rd->free_rid(command_buffer);
	rd->free_rid(count_buffer);
	rd->free_rid(plain_buffer);
	print_line(vformat(
			"[RDIndirectCountSelfTest] api=%s result=pass valid_call=submitted indexed_positive=%s non_indexed_positive=%s",
			rd->get_device_api_name(),
			indexed_positive ? "pass" : "FAIL",
			non_indexed_positive ? "pass" : "FAIL"));
	ERR_FAIL_COND_MSG(
			!indexed_positive || !non_indexed_positive,
			"Indirect-count positive draw verification failed.");
}

bool CustomSceneRenderer::_check_backend() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);

	const String api = rd->get_device_api_name();
	if (!backend_reported) {
		print_line(vformat("[CustomRenderer] backend=%s device=%s", api, rd->get_device_name()));
		backend_reported = true;
	}

	if (!api.begins_with("Vulkan")) {
		_report_unsupported_once(SNAME("backend"), vformat("%s is not validated; Vulkan is the foundation target", api));
		return false;
	}
	return true;
}

RID CustomSceneRenderer::RenderBufferDataCustom::get_color_only_fb() {
	ERR_FAIL_NULL_V(render_buffers, RID());
	const bool use_msaa = render_buffers->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED;
	RID color = use_msaa ? render_buffers->get_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA) : render_buffers->get_internal_texture();
	RID depth = use_msaa ? render_buffers->get_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA) : render_buffers->get_depth_texture();

	if (render_buffers->has_texture(RB_SCOPE_VRS, RB_TEXTURE)) {
		RID vrs_texture = render_buffers->get_texture(RB_SCOPE_VRS, RB_TEXTURE);
		return FramebufferCacheRD::get_singleton()->get_cache_multiview(render_buffers->get_view_count(), color, depth, vrs_texture);
	}
	return FramebufferCacheRD::get_singleton()->get_cache_multiview(render_buffers->get_view_count(), color, depth);
}

void CustomSceneRenderer::RenderBufferDataCustom::configure(RenderSceneBuffersRD *p_render_buffers) {
	if (render_buffers && render_buffers != p_render_buffers) {
		free_data();
	}
	render_buffers = p_render_buffers;
	// configure() runs again on every reconfigure, so this is where a resize is
	// noticed. A ring of buffers of the old size cannot serve the new one.
	const Size2i internal = p_render_buffers->get_internal_size();
	if (internal != history_size) {
		viewport_history.recreate();
		history_size = internal;
	}
}

void CustomSceneRenderer::RenderBufferDataCustom::free_data() {
	viewport_history.release();
	frame_history = ViewportFrameHistory();
	history_size = Size2i();
	render_buffers = nullptr;
}

CustomSceneRenderer::CustomSceneRenderer() {
#ifdef DEV_ENABLED
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_GRAPH_TEST_FAILURE") == "strategy") {
		return;
	}
#endif
	const String warmup_throttle = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_SHADOW_WARMUP_THROTTLE");
	if (warmup_throttle.is_valid_int()) {
		// One or zero keeps the shadow update on every frame.
		shadow_warmup_throttle = uint32_t(CLAMP(warmup_throttle.to_int(), 0, 32));
	}
	const String warmup_window = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_SHADOW_WARMUP_FRAMES");
	if (warmup_window.is_valid_int()) {
		shadow_warmup_frames = uint32_t(MAX(warmup_window.to_int(), 0));
	}
	forward_material_scene_shader = memnew(SceneShaderForwardClustered);
	forward_material_scene_shader->init(
			SceneShaderForwardClustered::build_default_defines(
					get_roughness_layers(),
					is_using_radiance_octmap_array(),
					gi.sdfgi_get_lightprobe_octahedron_size()));
	forward_material_scene_shader->depth_prepass_enabled = false;
	forward_material_scene_shader->enable_advanced_shader_group();
	forward_material_compatibility_pass =
			memnew(ForwardSceneMaterialPass(forward_material_scene_shader));

	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_STRATEGY") == "noop") {
		shading_strategy = memnew(NoopShadingStrategy);
	} else {
		shading_strategy = memnew(ClusteredShadingStrategy);
		RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
		if (mesh_storage) {
			mesh_storage->push_surface_data_retention();
			retains_surface_data = true;
		}
	}
	if (shading_strategy) {
		shading_strategy->set_scene_host(this);
		shading_strategy->set_forward_material_compatibility_pass(
				forward_material_compatibility_pass);
	}
	RendererSceneRenderShadowHandoff::set_scene_candidates_required(
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DISABLE_SHADOWS") != "1");
}

CustomSceneRenderer::~CustomSceneRenderer() {
	RendererSceneRenderShadowHandoff::set_scene_candidates_required(false);
	if (forward_material_compatibility_pass) {
		memdelete(forward_material_compatibility_pass);
		forward_material_compatibility_pass = nullptr;
	}
	if (shadow_renderer) {
		memdelete(shadow_renderer);
		shadow_renderer = nullptr;
	}
	if (shading_strategy) {
		shading_strategy->release();
		if (retains_surface_data) {
			RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
			if (mesh_storage) {
				mesh_storage->pop_surface_data_retention();
			}
			retains_surface_data = false;
		}
		memdelete(shading_strategy);
		shading_strategy = nullptr;
	}
	if (forward_material_scene_shader) {
		memdelete(forward_material_scene_shader);
		forward_material_scene_shader = nullptr;
	}
	// Clear shared directional shadow state while the derived vtable is valid.
	if (RSG::light_storage) {
		RSG::light_storage->directional_shadow_atlas_set_size(0);
	}
}

void CustomSceneRenderer::setup_render_buffer_data(Ref<RenderSceneBuffersRD> p_render_buffers) {
	ERR_FAIL_COND(p_render_buffers.is_null());
	Ref<RenderBufferDataCustom> data;
	data.instantiate();
	p_render_buffers->set_custom_data(RB_SCOPE_CUSTOM_SCENE, data);
}

void CustomSceneRenderer::_render_scene(RenderDataRD *p_render_data, const Color &p_default_color) {
	CUSTOM_RENDERER_PROFILE_STAGE("Scene Setup");

	ERR_FAIL_NULL(p_render_data);
	ERR_FAIL_COND(p_render_data->render_buffers.is_null());
	ERR_FAIL_NULL(p_render_data->scene_data);

	bool reflection_probe = p_render_data->reflection_probe.is_valid();
	bool force_backend_failure = false;
#ifdef DEV_ENABLED
	static const String failure = OS::get_singleton()->get_environment("CUSTOM_RENDERER_GRAPH_TEST_FAILURE");
	reflection_probe |= failure == "reflection_probe";
	force_backend_failure = failure == "backend";
#endif
	if (reflection_probe) {
		_report_unsupported_once(SNAME("reflection_probe_rendering"));
		return;
	}
	const bool run_indirect_count_test =
			!indirect_count_test_done &&
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_TEST_INDIRECT_COUNT") == "1";
	if (run_indirect_count_test) {
		Ref<RenderBufferDataCustom> test_rb_data =
				p_render_data->render_buffers->get_custom_data(
						RB_SCOPE_CUSTOM_SCENE);
		ERR_FAIL_COND(test_rb_data.is_null());
		const RID test_framebuffer =
				test_rb_data->get_color_only_fb();
		ERR_FAIL_COND(test_framebuffer.is_null());
		indirect_count_test_done = true;
		_run_indirect_count_self_test(test_framebuffer);
		return;
	}
#ifdef DEV_ENABLED
	// A diagnostic frame uses isolated resources only. It cannot enable an
	// unsupported scene backend or submit a normal frame to the host.
	static const bool backend_probe = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BACKEND_PROBE") == "1";
	if (backend_probe) {
		if (!graph_device_test_done) {
			graph_device_test_done = true;
			String error;
			if (!run_frame_graph_backend_probe(error)) {
				ERR_PRINT("Backend probe failed: " + error);
			}
		}
		return;
	}
#endif
	if (force_backend_failure || !_check_backend()) {
		if (force_backend_failure) {
			_report_unsupported_once(SNAME("backend"));
		}
		return;
	}
	// The executor needs a device, so this test cannot run at module startup with the
	// rest of the graph self-tests. It records with no raster pass and no target, so
	// the frame it runs inside is unaffected.
	if (!graph_device_test_done &&
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_GRAPH_DEVICE_TEST") == "1") {
		graph_device_test_done = true;
		String error;
		if (run_frame_graph_device_self_test(error)) {
			print_line("[FrameGraph] device self-test passed");
		} else {
#ifdef DEV_ENABLED
			CRASH_NOW_MSG(vformat("[FrameGraph] device self-test failed: %s", error));
#else
			ERR_PRINT(vformat("[FrameGraph] device self-test failed: %s", error));
#endif
		}
	}
	if (!shading_strategy) {
		_report_unsupported_once(SNAME("shading_strategy"));
		return;
	}
	_apply_shadow_lifecycle_test_hooks();

	Ref<RenderBufferDataCustom> rb_data = p_render_data->render_buffers->get_custom_data(RB_SCOPE_CUSTOM_SCENE);
	ERR_FAIL_COND(rb_data.is_null());

	const RID framebuffer = rb_data->get_color_only_fb();
	ERR_FAIL_COND(framebuffer.is_null());
	Color clear_color = p_default_color;
	if (p_render_data->environment.is_valid()) {
		const RSE::EnvironmentBG background =
				environment_get_background(p_render_data->environment);
		if (background == RSE::ENV_BG_COLOR ||
				background == RSE::ENV_BG_CLEAR_COLOR) {
			clear_color = background == RSE::ENV_BG_CLEAR_COLOR
					? p_default_color
					: environment_get_bg_color(p_render_data->environment);
			float energy_multiplier =
					environment_get_bg_energy_multiplier(
							p_render_data->environment);
			energy_multiplier *= environment_get_bg_intensity(
					p_render_data->environment);
			if (p_render_data->camera_attributes.is_valid()) {
				energy_multiplier *=
						RSG::camera_attributes
								->camera_attributes_get_exposure_normalization_factor(
										p_render_data->camera_attributes);
			}
			clear_color = clear_color.srgb_to_linear();
			clear_color.r *= energy_multiplier;
			clear_color.g *= energy_multiplier;
			clear_color.b *= energy_multiplier;
		}
	} else {
		clear_color = p_default_color.srgb_to_linear();
	}
	RendererRD::LightStorage *compatibility_light_storage =
			RendererRD::LightStorage::get_singleton();
	ERR_FAIL_NULL(compatibility_light_storage);
	uint32_t compatibility_directional_light_count = 0;
	uint32_t compatibility_positional_light_count = 0;
	compatibility_light_storage->update_light_buffers(
			p_render_data,
			*p_render_data->lights,
			p_render_data->scene_data->cam_transform,
			p_render_data->shadow_atlas,
			true,
			compatibility_directional_light_count,
			compatibility_positional_light_count,
			p_render_data->directional_light_soft_shadows);
	compatibility_light_storage->update_reflection_probe_buffer(
			p_render_data,
			*p_render_data->reflection_probes,
			p_render_data->scene_data->cam_transform.affine_inverse(),
			p_render_data->environment);
	RendererRD::TextureStorage::get_singleton()->update_decal_buffer(
			*p_render_data->decals,
			p_render_data->scene_data->cam_transform);
	p_render_data->directional_light_count =
			compatibility_directional_light_count;

	CustomShadingStrategy::Frame frame{
		nullptr, p_render_data, framebuffer, clear_color,
		rb_data->get_viewport_history(), rb_data->get_frame_history(), rb_data->get_graph(),
		Engine::get_singleton()->get_frames_drawn(), double(OS::get_singleton()->get_ticks_usec()) * 1e-6, {}
	};
	if (!shading_strategy->prepare(frame)) {
		// The viewport otherwise consumes its outstanding clear after this return.
		_disable_clear_request(p_render_data);
		_report_unsupported_once(SNAME("strategy_prepare"));
		return;
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Record Scene Passes");
	if (!shading_strategy->render(frame)) {
		_disable_clear_request(p_render_data);
		return;
	}
}

void CustomSceneRenderer::render_shadow_maps(RenderDataRD *p_render_data) {
	CUSTOM_RENDERER_PROFILE_STAGE("Shadow Render");
	bool update_shadows = true;
	if (shadow_warmup_throttle > 1 && shadow_rendered_once &&
			shadow_warmup_frame < shadow_warmup_frames) {
		const BatchingGeometryPool *warmup_pool = shading_strategy->get_geometry_pool();
		const bool converting = warmup_pool &&
				warmup_pool->get_stats().pending_conversions > 0;
		if (converting) {
			update_shadows = (shadow_warmup_frame % shadow_warmup_throttle) == 0;
		}
	}
	shadow_warmup_frame++;
	if (update_shadows) {
		if (!shadow_renderer) {
			shadow_renderer = memnew(CustomShadowRenderer);
		}
		shadow_renderer->render(
				p_render_data,
				get_scene_pass(),
				copy_effects,
				shading_strategy->get_geometry_pool());
		shadow_rendered_once = true;
	}
	if (shadow_renderer) {
		const CustomShadowRenderer::Stats shadow_stats =
				shadow_renderer->get_stats();
		RendererStatistics::get_singleton().set_shadow_snapshot(
				shadow_stats.views,
				shadow_stats.directional_views,
				shadow_stats.cube_views,
				shadow_stats.dual_paraboloid_views,
				shadow_stats.spot_views,
				shadow_stats.candidate_instances,
				shadow_stats.draw_surfaces,
				shadow_stats.cpu_fallback_draws,
				shadow_stats.gpu_caster_fallbacks,
				shadow_stats.gpu_path_selected,
				shadow_stats.gpu_caster_count,
				shadow_stats.storage_path,
				shadow_stats.gpu_path_reason,
				shadow_stats.geometry_pending,
				shadow_stats.view_build_usec,
				shadow_stats.primary_view_usec,
				shadow_stats.reuse_view_usec,
				shadow_stats.gpu_setup_usec,
				shadow_stats.submit_usec,
				shadow_stats.cpu_usec);
	}
}

SceneHost::ShadowAtlases CustomSceneRenderer::get_shadow_atlases(const RenderDataRD &p_render_data) const {
	auto *storage = RendererRD::LightStorage::get_singleton();
	if (!storage) {
		return {};
	}
	return {
		storage->directional_shadow_get_texture(),
		p_render_data.shadow_atlas.is_valid() ? storage->shadow_atlas_get_texture(p_render_data.shadow_atlas) : RID()
	};
}

Dictionary CustomSceneRenderer::get_shadow_statistics() const {
	const Dictionary stats = RendererStatistics::get_singleton().get_frame_snapshot().to_dictionary();
	Dictionary shadow;
	for (const Variant &key : stats.keys()) {
		if (String(key).begins_with("shadow_")) {
			shadow[key] = stats[key];
		}
	}
	return shadow;
}

void CustomSceneRenderer::present(RenderDataRD *p_render_data) {
	const bool use_msaa = p_render_data->render_buffers->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED;
	if (use_msaa) {
		CUSTOM_RENDERER_PROFILE_STAGE("MSAA Resolve");
		for (uint32_t view = 0;
				view < p_render_data->render_buffers->get_view_count();
				view++) {
			RD::get_singleton()->texture_resolve_multisample(
					p_render_data->render_buffers->get_color_msaa(view),
					p_render_data->render_buffers->get_internal_texture(view));
		}
	} else if (p_render_data->render_buffers->get_screen_space_aa() ==
			RSE::VIEWPORT_SCREEN_SPACE_AA_FXAA) {
		CUSTOM_RENDERER_PROFILE_STAGE("FXAA");
	} else if (p_render_data->render_buffers->get_screen_space_aa() ==
			RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA) {
		CUSTOM_RENDERER_PROFILE_STAGE("SMAA");
	} else {
		CUSTOM_RENDERER_PROFILE_STAGE("AA Disabled");
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Post Process + Tonemap");
	_render_buffers_post_process_and_tonemap(p_render_data, use_msaa);
	CUSTOM_RENDERER_PROFILE_STAGE("Composite + Tonemap");
	CUSTOM_RENDERER_PROFILE_STAGE("Scene Complete");
}


void CustomSceneRenderer::_render_material(const Transform3D &p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region, float p_exposure_normalization) {
	_report_unsupported_once(SNAME("render_material"));
}

void CustomSceneRenderer::_render_uv2(const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region) {
	_report_unsupported_once(SNAME("render_uv2"));
}

void CustomSceneRenderer::_render_sdfgi(Ref<RenderSceneBuffersRD> p_render_buffers, const Vector3i &p_from, const Vector3i &p_size, const AABB &p_bounds, const PagedArray<RenderGeometryInstance *> &p_instances, const RID &p_albedo_texture, const RID &p_emission_texture, const RID &p_emission_aniso_texture, const RID &p_geom_facing_texture, float p_exposure_normalization) {
	_report_unsupported_once(SNAME("render_sdfgi"));
}

void CustomSceneRenderer::_render_particle_collider_heightfield(RID p_fb, const Transform3D &p_cam_transform, const Projection &p_cam_projection, const PagedArray<RenderGeometryInstance *> &p_instances) {
	_report_unsupported_once(SNAME("particle_collider_heightfield"));
}

RID CustomSceneRenderer::_render_buffers_get_normal_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	return RID();
}

RID CustomSceneRenderer::_render_buffers_get_velocity_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	return RID();
}

void CustomSceneRenderer::base_uniforms_changed() {
}

RenderGeometryInstance *CustomSceneRenderer::geometry_instance_create(RID p_base) {
	const RSE::InstanceType type = RSG::utilities->get_base_type(p_base);
	ERR_FAIL_COND_V_MSG(!((1 << type) & RSE::INSTANCE_GEOMETRY_MASK), nullptr, "Unsupported custom renderer geometry instance type.");

	CustomGeometryInstance *instance = memnew(CustomGeometryInstance);
	instance->data->base = p_base;
	instance->data->base_type = type;
	instance->_mark_dirty();
	return instance;
}

void CustomSceneRenderer::geometry_instance_free(RenderGeometryInstance *p_geometry_instance) {
	CustomGeometryInstance *instance = static_cast<CustomGeometryInstance *>(p_geometry_instance);
	if (instance) {
		memdelete(instance);
	}
}

uint32_t CustomSceneRenderer::geometry_instance_get_pair_mask() {
	return 0;
}

uint32_t CustomSceneRenderer::get_max_lights_total() {
	return 0;
}

uint32_t CustomSceneRenderer::get_max_lights_per_mesh() {
	return 0;
}

void CustomSceneRenderer::mesh_generate_pipelines(RID p_mesh, bool p_background_compilation) {
}

uint32_t CustomSceneRenderer::get_pipeline_compilations(RSE::PipelineSource p_source) {
	return 0;
}

void CustomSceneRenderer::sdfgi_update(const Ref<RenderSceneBuffers> &p_render_buffers, RID p_environment, const Vector3 &p_world_position) {
	_report_unsupported_once(SNAME("sdfgi_update"));
}

int CustomSceneRenderer::sdfgi_get_pending_region_count(const Ref<RenderSceneBuffers> &p_render_buffers) const {
	return 0;
}

AABB CustomSceneRenderer::sdfgi_get_pending_region_bounds(const Ref<RenderSceneBuffers> &p_render_buffers, int p_region) const {
	return AABB();
}

uint32_t CustomSceneRenderer::sdfgi_get_pending_region_cascade(const Ref<RenderSceneBuffers> &p_render_buffers, int p_region) const {
	return 0;
}

RID CustomSceneRenderer::voxel_gi_instance_create(RID p_base) {
	_report_unsupported_once(SNAME("voxel_gi"));
	return RID();
}

void CustomSceneRenderer::voxel_gi_instance_set_transform_to_data(RID p_probe, const Transform3D &p_xform) {
}

bool CustomSceneRenderer::voxel_gi_needs_update(RID p_probe) const {
	return false;
}

void CustomSceneRenderer::voxel_gi_update(RID p_probe, bool p_update_light_instances, const Vector<RID> &p_light_instances, const PagedArray<RenderGeometryInstance *> &p_dynamic_objects) {
}

void CustomSceneRenderer::voxel_gi_set_quality(RSE::VoxelGIQuality p_quality) {
}

void CustomSceneRenderer::sdfgi_set_debug_probe_select(const Vector3 &p_position, const Vector3 &p_dir) {
	_report_unsupported_once(SNAME("sdfgi_debug_probe"));
}

bool CustomSceneRenderer::is_dynamic_gi_supported() const {
	return false;
}

bool CustomSceneRenderer::is_volumetric_supported() const {
	return false;
}

void CustomSceneRenderer::environment_set_ssr_half_size(bool p_half_size) {
}

void CustomSceneRenderer::environment_set_ssr_roughness_quality(RSE::EnvironmentSSRRoughnessQuality p_quality) {
}

void CustomSceneRenderer::environment_set_ssao_quality(RSE::EnvironmentSSAOQuality p_quality, bool p_half_size, float p_adaptive_target, int p_blur_passes, float p_fadeout_from, float p_fadeout_to) {
}

void CustomSceneRenderer::environment_set_ssil_quality(RSE::EnvironmentSSILQuality p_quality, bool p_half_size, float p_adaptive_target, int p_blur_passes, float p_fadeout_from, float p_fadeout_to) {
}

void CustomSceneRenderer::sub_surface_scattering_set_quality(RSE::SubSurfaceScatteringQuality p_quality) {
}

void CustomSceneRenderer::sub_surface_scattering_set_scale(float p_scale, float p_depth_scale) {
}

void CustomSceneRenderer::enable_features(BitField<RenderingShaderLibrary::FeatureBits> p_feature_bits) {
}

String CustomSceneRenderer::get_name() const {
	return "custom_clustered";
}
