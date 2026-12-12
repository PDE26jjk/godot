/**************************************************************************/
/*  deferred_lighting_feature.cpp                                             */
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


#include "frame/features/deferred_lighting_feature.h"

#include "core/os/os.h"
#include "frame/clustered_shading_strategy.h"
#include "frame/clustered_shading_strategy_internal.h"
#include "frame/custom_renderer_profiling.h"
#include "tools/direct_path_statistics.h"

void DeferredLightingFeature::prepare_resources(SceneContext &p_scene) {
	deferred_active = prepare(passes.frame->framebuffer);
}

bool DeferredLightingFeature::prepare(RID p_framebuffer) {
	if (!deferred_active || !resources.deferred_framebuffer.is_valid() ||
			!resources.deferred_lighting_uniform_set.is_valid()) {
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	const auto format = rd->framebuffer_get_format(p_framebuffer);
	if (resources.deferred_lighting_pipeline.is_valid() && resources.deferred_lighting_framebuffer_format == format) {
		return true;
	}
	if (resources.deferred_lighting_pipeline.is_valid()) {
		rd->free_rid(resources.deferred_lighting_pipeline);
	}
	resources.deferred_lighting_pipeline = rd->render_pipeline_create(
			resources.deferred_lighting_shader, format, RD::INVALID_FORMAT_ID,
			RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(),
			RD::PipelineDepthStencilState(), RD::PipelineColorBlendState::create_disabled(1), 0);
	resources.deferred_lighting_framebuffer_format = format;
	return resources.deferred_lighting_pipeline.is_valid();
}

void DeferredLightingFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	auto &state = passes;
	if (!deferred_active || !state.gbuffer.front().is_valid()) {
		p_graph.skip_pass("Record Deferred Lighting", ANCHOR_LIGHTING, "The G-buffer is inactive");
		return;
	}

	auto &frame = *state.frame;
	const RID color = frame.get_color_texture();
	const auto shadow_views = p_graph.external_buffer(SNAME("Deferred Shadow Views"), resources.deferred_shadow_view_buffer);
	const auto camera = p_graph.external_buffer(SNAME("Lighting Camera"), resources.camera_uniform_buffer);
	auto shadows = p_graph.add_pass(SNAME("Upload Deferred Shadows"), PASS_COPY, ANCHOR_PRE_OPAQUE);
	if (p_graph.should_dump()) {
		shadows.describe(get_name(), "Refresh shadow view data after shadow-map rendering");
	}
	if (passes.async_clusters.is_valid()) {
		// Finish camera writes before forking the cluster and surface lists.
		passes.async_clusters.depends_on(shadows.get_handle());
	}
	shadows.write(shadow_views);
	passes.lighting_camera = camera;
	shadows.write(camera);
	for (ResourceHandle atlas : frame.shadow_atlases) {
		if (atlas.is_valid()) {
			shadows.read(atlas);
		}
	}
	shadows.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		auto &self = *static_cast<DeferredLightingFeature *>(p_data);
		auto &frame = *self.passes.frame;
		self.resources._collect_deferred_shadow_views(frame.render_data);
		if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
			print_line(vformat("[ClusteredDeferred] shadow records=%d", self.resources.deferred_shadow_record_count));
		}
		const Color &color = frame.clear_color;
		const float data[4] = { color.r, color.g, color.b, color.a };
		RD::get_singleton()->buffer_update(p_pass.buffer(self.passes.lighting_camera), offsetof(CameraData, clear_color),
				sizeof(data), data);
	}, this);

	state.lit_color = p_graph.external_texture(SNAME("Deferred Scene Color"), color);
	auto lighting = p_graph.add_pass(SNAME("Record Deferred Lighting"), PASS_RASTER, ANCHOR_LIGHTING);
	if (p_graph.should_dump()) {
		lighting.describe(get_name(), "Composite the G-buffer using clustered lights and shadow views");
	}
	lighting.read_binding(resources.deferred_lighting_pipeline);
	lighting.read_binding(resources.deferred_lighting_uniform_set);
	lighting.read(shadow_views);
	lighting.read(camera);
	for (ResourceHandle atlas : frame.shadow_atlases) {
		if (atlas.is_valid()) {
			lighting.read(atlas);
		}
	}
	lighting.read_many(Span(state.gbuffer.data(), state.gbuffer.size()));
	lighting.read_many(Span(state.clusters.data(), state.clusters.size()));
	state.deferred_inputs = p_scene.get_shading_bindings().read_set(lighting, get_name());
	lighting.write(state.lit_color);
	lighting.render_target(frame.framebuffer, RD::DRAW_CLEAR_COLOR_0, { frame.clear_color });
	lighting.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		auto &self = *static_cast<DeferredLightingFeature *>(p_data);
		RenderingDevice *rd = RD::get_singleton();
		if (!p_pass.check_binding(self.resources.deferred_lighting_pipeline, "pipeline") ||
				!p_pass.check_binding(self.resources.deferred_lighting_uniform_set, "lighting set")) {
			return;
		}
		const auto &inputs = self.passes.deferred_inputs;
		const RID set = inputs.create(p_pass, self.resources.deferred_lighting_shader, self.resources.deferred_dfg_sampler);
		if (set.is_null()) {
			p_pass.error = "Deferred lighting descriptor set unavailable.";
			return;
		}
		RendererStatistics::get_singleton().set_draw_list_active(true);
		rd->draw_list_bind_render_pipeline(p_pass.draw_list, self.resources.deferred_lighting_pipeline);
		rd->draw_list_bind_uniform_set(p_pass.draw_list, self.resources.deferred_lighting_uniform_set, 0);
		rd->draw_list_bind_uniform_set(p_pass.draw_list, set, inputs.index);
		CUSTOM_RENDERER_PROFILE_STAGE("Deferred Shadow Sampling");
		rd->draw_command_begin_label("CR: Deferred Shadow Sampling");
		rd->draw_list_draw(p_pass.draw_list, false, 1, 3);
		rd->draw_command_end_label();
		RendererStatistics::get_singleton().set_draw_list_active(false);
	}, this);
}
