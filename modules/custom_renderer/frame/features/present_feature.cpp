/**************************************************************************/
/*  present_feature.cpp                                                       */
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


#include "frame/features/present_feature.h"

#include "frame/clustered_shading_strategy.h"

void PresentFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	add_host_pass(*strategy.frame_passes.frame, strategy.frame_passes.scene_color, true);
}

void PresentFeature::add_host_pass(CustomShadingStrategy::Frame &p_frame, ResourceHandle p_scene_color,
		bool p_finalize_pipeline_cache) {
	auto pass = p_frame.graph.add_pass(SNAME("Present"), PASS_UNSAFE, ANCHOR_PRESENT);
	Vector<String> effects{ "Runs the MSAA resolve, post-processing, tonemapping and render-target handoff" };
	if (p_finalize_pipeline_cache) {
		effects.push_back("The adapter closes the pipeline cache before recording this pass");
	}
	if (p_frame.graph.should_dump()) {
		pass.describe("present", "Resolve and hand off the completed scene color", effects);
	}
	pass.read(p_scene_color);
	pass.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		auto &frame = *static_cast<CustomShadingStrategy::Frame *>(p_data);
		if (!frame.scene_owners_closed) {
			p_pass.error = "The scene owners must finish before presentation";
			return;
		}
		frame.host->present(frame.render_data);
		if (p_pass.graph->should_dump()) {
			Dictionary counters;
			counters["scene_owners_closed"] = frame.scene_owners_closed;
			p_pass.set_counters(counters);
		}
	}, &p_frame);
}
