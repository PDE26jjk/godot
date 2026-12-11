/**************************************************************************/
/*  shadow_map_feature.cpp                                                    */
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


#include "frame/features/shadow_map_feature.h"

#include "core/os/os.h"
#include "frame/clustered_shading_strategy.h"

void ShadowMapFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	add_host_pass(*strategy.frame_passes.frame);
}

void ShadowMapFeature::add_host_pass(CustomShadingStrategy::Frame &p_frame) {
	FrameGraph &graph = p_frame.graph;
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_DISABLE_SHADOWS") == "1") {
		graph.skip_pass("Shadow Maps", ANCHOR_SHADOWS, "Shadow-map feature disabled");
		return;
	}
	const SceneHost::ShadowAtlases atlases = p_frame.host->get_shadow_atlases(*p_frame.render_data);
	p_frame.shadow_atlases[0] = graph.external_texture(SNAME("Directional Shadow Atlas"), atlases.directional);
	p_frame.shadow_atlases[1] = graph.external_texture(SNAME("Positional Shadow Atlas"), atlases.positional);
	auto pass = graph.add_pass(SNAME("Shadow Maps"), PASS_UNSAFE, ANCHOR_SHADOWS);
	if (graph.should_dump()) {
		pass.describe("shadow_map", "Record the host's shadow-map work before lighting",
				{ "Updates the shadow atlas allocator and caster store", "Updates shadow warm-up and reuse state" });
	}
	pass.write(p_frame.shadow_atlases[0]);
	pass.write(p_frame.shadow_atlases[1]);
	pass.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		auto &frame = *static_cast<CustomShadingStrategy::Frame *>(p_data);
		frame.host->render_shadow_maps(frame.render_data);
		// Atlas storage can be allocated or replaced while the host renders.
		const SceneHost::ShadowAtlases updated = frame.host->get_shadow_atlases(*frame.render_data);
		p_pass.publish_external_texture(frame.shadow_atlases[0], updated.directional);
		p_pass.publish_external_texture(frame.shadow_atlases[1], updated.positional);
		if (p_pass.graph->should_dump()) {
			p_pass.set_counters(frame.host->get_shadow_statistics());
		}
	}, &p_frame);
}
