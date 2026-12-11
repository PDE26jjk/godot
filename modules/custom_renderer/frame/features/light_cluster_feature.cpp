/**************************************************************************/
/*  light_cluster_feature.cpp                                                 */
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


#include "frame/features/light_cluster_feature.h"

#include "frame/clustered_shading_strategy.h"

void LightClusterFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	if (!strategy.deferred_active) {
		p_graph.skip_pass("Build Light Clusters", ANCHOR_PRE_OPAQUE, "Deferred lighting is inactive");
		return;
	}

	ClusteredLightBuilder &builder = *strategy.clustered_light_builder;
	const auto counts_cleared = p_graph.external_buffer(SNAME("Cleared Cluster Counts"), builder.get_counts_buffer());
	const auto runtime_cleared = p_graph.external_buffer(SNAME("Cleared Cluster Runtime State"), builder.get_runtime_state_buffer());
	auto clear = p_graph.add_pass(SNAME("Clear Light Clusters"), PASS_COPY, ANCHOR_PRE_OPAQUE);
	if (p_graph.should_dump()) {
		clear.describe(get_name(), "Reset counters before cluster construction");
	}
	clear.write(counts_cleared);
	clear.write(runtime_cleared);
	clear.record([](FrameGraph::PassContext &, void *p_data) {
		auto &self = *static_cast<LightClusterFeature *>(p_data);
		self.strategy.clustered_light_builder->clear(self.strategy.deferred_light_count);
	}, this);

	auto pass = p_graph.add_pass(SNAME("Build Light Clusters"), PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
	if (p_graph.should_dump()) {
		pass.describe(get_name(), "Deferred shading and forward lighting use clustered lights");
	}
	pass.depends_on(clear.get_handle());
	pass.read(counts_cleared);
	pass.read(runtime_cleared);
	pass.read(p_graph.external_buffer(SNAME("Cluster Camera"), strategy.camera_uniform_buffer));
	pass.read(p_graph.external_buffer(SNAME("Cluster Light Records"), strategy.deferred_light_buffer));
	pass.read(p_graph.external_buffer(SNAME("Cluster Visible Lights"), strategy.deferred_visible_light_buffer));
	strategy.frame_passes.clusters = {
		p_graph.external_buffer(SNAME("Cluster Offsets"), builder.get_offsets_buffer()),
		p_graph.external_buffer(SNAME("Cluster Counts"), builder.get_counts_buffer()),
		p_graph.external_buffer(SNAME("Cluster Local Light Indices"), builder.get_local_index_buffer()),
		p_graph.external_buffer(SNAME("Cluster Global Light Indices"), builder.get_global_index_buffer()),
		p_graph.external_buffer(SNAME("Cluster Runtime State"), builder.get_runtime_state_buffer()),
	};
	for (ResourceHandle resource : strategy.frame_passes.clusters) {
		pass.write(resource);
	}
	pass.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		auto &self = *static_cast<LightClusterFeature *>(p_data);
		self.strategy.clustered_light_builder->record(p_pass.compute_list, self.strategy.deferred_light_count);
	}, this);
}
