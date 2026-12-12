/**************************************************************************/
/*  clustered_shading_adapter.cpp                                             */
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

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "tools/direct_path_statistics.h"

RID CustomShadingStrategy::Frame::get_color_texture() const {
	const Ref<RenderSceneBuffersRD> &buffers = render_data->render_buffers;
	return buffers->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED ?
			buffers->get_internal_texture() : buffers->get_color_msaa();
}

RID CustomShadingStrategy::Frame::get_depth_texture() const {
	const Ref<RenderSceneBuffersRD> &buffers = render_data->render_buffers;
	return buffers->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED ?
			buffers->get_depth_texture() : buffers->get_depth_msaa();
}

ClusteredShadingStrategy::ClusteredShadingStrategy() {
	String feature_error;
	ERR_FAIL_COND_MSG(!render_features.add(surface_routing, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(shadow_maps, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(light_clusters, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(gpu_commands, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(opaque_gbuffer, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(deferred_lighting, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(forward_surfaces, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(fallback_surfaces, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(compatibility, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add(present, feature_error), feature_error);
	ERR_FAIL_COND_MSG(!render_features.add_extensions(feature_error), feature_error);
}

ClusteredShadingStrategy::~ClusteredShadingStrategy() {
	release();
}

void ClusteredShadingStrategy::release() {
	resources.release();
}

bool ClusteredShadingStrategy::prepare(Frame &p_frame) {
	p_frame.host = scene_host;
	ERR_FAIL_NULL_V(p_frame.host, false);
	frame_passes = ClusteredFramePasses();
#ifdef DEV_ENABLED
	const String test_failure = OS::get_singleton()->get_environment("CUSTOM_RENDERER_GRAPH_TEST_FAILURE");
	if (test_failure == "prepare") {
		return false;
	}
#endif
	String error;
	ERR_FAIL_COND_V_MSG(!render_features.initialize(error), false, error);
	if (!resources._begin_scene(p_frame.render_data)) {
		return false;
	}
	p_frame.scene_owners_closed = false;
	const uint32_t frame_slot = resources.gpu_storage->get_current_slot();
	p_frame.begin(frame_slot);
	frame_passes.frame = &p_frame;
	render_features.build(p_frame.context);

	p_frame.graph.export_resource(frame_passes.scene_color);
#ifdef DEV_ENABLED
	if (test_failure == "cycle") {
		auto first = p_frame.graph.add_pass(SNAME("Test Cycle A"), PASS_COPY, ANCHOR_UPDATE);
		auto second = p_frame.graph.add_pass(SNAME("Test Cycle B"), PASS_COPY, ANCHOR_UPDATE);
		first.depends_on(second.get_handle());
		second.depends_on(first.get_handle());
	}
#endif
	if (!p_frame.graph.compile(error)) {
		frame_passes.frame = nullptr;
		_end_graph_frame(p_frame);
		ERR_FAIL_V_MSG(false, error);
	}
	const FrameGraph::Statistics &timings = p_frame.graph.get_statistics();
	RendererStatistics::get_singleton().set_frame_graph_timings(timings.declare_usec, timings.compile_usec);
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_SCENE_CONTEXT_LOG") == "1") {
		print_line(p_frame.context.describe());
	}
	return true;
}

void ClusteredShadingStrategy::_end_graph_frame(Frame &p_frame) {
	if (p_frame.scene_owners_closed) {
		return;
	}
	resources.clustered_light_builder->frame_end();
	resources.surface_variants.frame_end();
	resources.pipeline_cache->frame_end();
	p_frame.scene_owners_closed = true;
}

bool ClusteredShadingStrategy::render(Frame &p_frame) {
	p_frame.graph.set_anchor_hook([](StageAnchor p_anchor, void *p_data) {
		if (p_anchor == ANCHOR_PRESENT) {
			auto &self = *static_cast<ClusteredShadingStrategy *>(p_data);
			self._end_graph_frame(*self.frame_passes.frame);
		}
	}, this);
	String error;
	const bool recorded = p_frame.graph.execute(error);
	frame_passes.frame = nullptr;
	_end_graph_frame(p_frame);
	ERR_FAIL_COND_V_MSG(!recorded, false, error);
	p_frame.context.complete();
	return true;
}
