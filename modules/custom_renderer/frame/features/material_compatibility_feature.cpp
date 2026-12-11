/**************************************************************************/
/*  material_compatibility_feature.cpp                                        */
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


#include "frame/features/material_compatibility_feature.h"

#include "frame/clustered_shading_strategy.h"
#include "frame/clustered_shading_strategy_internal.h"
#include "frame/custom_renderer_profiling.h"
#include "tools/direct_path_statistics.h"


void MaterialCompatibilityFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	if (!strategy.forward_material_compatibility_pass ||
			strategy.forward_material_compatibility_pass->get_last_prepared_draw_count() == 0) {
		p_graph.skip_pass("Forward Material Compatibility", ANCHOR_POST_TRANSPARENT, "No prepared compatibility draws");
		return;
	}

	auto &state = strategy.frame_passes;
	auto &frame = *state.frame;
	auto pass = p_graph.add_pass(SNAME("Forward Material Compatibility"), PASS_UNSAFE, ANCHOR_POST_TRANSPARENT);
	if (p_graph.should_dump()) {
		pass.describe(get_name(), "Run the engine material pass after the renderer's own surfaces",
				{ "Records the engine material draw list and uses its prepared shader bindings" });
	}
	pass.read(state.scene_color);
	pass.read(state.depth);
	state.scene_color = p_graph.external_texture(SNAME("Compatibility Scene Color"), frame.get_color_texture());
	state.depth = p_graph.external_texture(SNAME("Compatibility Depth"), frame.get_depth_texture());
	pass.write(state.scene_color);
	pass.write(state.depth);
	pass.record([](FrameGraph::PassContext &, void *p_data) {
		auto &self = *static_cast<MaterialCompatibilityFeature *>(p_data);
		auto &frame = *self.strategy.frame_passes.frame;
		self.strategy.forward_material_compatibility_pass->render(frame.render_data, frame.framebuffer);
	}, this);
}
