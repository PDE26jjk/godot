/**************************************************************************/
/*  gpu_scene_command_feature.cpp                                             */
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


#include "frame/features/gpu_scene_command_feature.h"

#include "frame/clustered_shading_strategy.h"

void GPUSceneCommandFeature::prepare_resources(SceneContext &p_scene) {
	const uint32_t p_frame_slot = p_scene.get_frame_slot();
	auto &frame = passes;
	if (!resources.deferred_active || !resources.scene_gpu_active || resources.scene_store->registrations.scene_entries.is_empty()) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	const uint64_t input_mask =
			(1ULL << RSE::ARRAY_VERTEX) | (1ULL << RSE::ARRAY_NORMAL) |
			(1ULL << RSE::ARRAY_TANGENT) | (1ULL << RSE::ARRAY_TEX_UV);
	frame.scene_surface_set = resources._get_scene_uniform_set(p_frame_slot);
	if (!frame.scene_surface_set.is_valid() ||
			!resources._ensure_scene_pipelines(rd->framebuffer_get_format(resources.deferred_framebuffer),
					RD::VertexFormatID(resources.geometry_pool->get_canonical_vertex_format()), input_mask)) {
		frame.scene_surface_set = RID();
	}
}

void GPUSceneCommandFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	auto &frame = passes;
	if (!frame.scene_surface_set.is_valid()) {
		p_graph.skip_pass("Record Scene Commands", ANCHOR_UPDATE,
				resources.scene_store->registrations.scene_entries.is_empty() ? "No active GPU scene instances" :
													"GPU scene pipelines or bindings are unavailable");
		return;
	}

	const auto instances = passes.routed.scene_instances;
	const auto entries = p_graph.external_buffer(SNAME("GPU Scene Visible Entries"), resources.scene_culling->get_entry_buffer());
	frame.scene_records = p_graph.external_buffer(SNAME("GPU Scene Records"), resources.scene_store->get_record_buffer());
	frame.scene_commands = p_graph.external_buffer(SNAME("GPU Scene Indirect Commands"), resources.scene_culling->get_command_buffer());
	frame.scene_counts = p_graph.external_buffer(SNAME("GPU Scene Indirect Counts"), resources.scene_culling->get_count_buffer());
	auto upload = p_graph.add_pass(SNAME("Upload Scene Instances"), PASS_COPY, ANCHOR_UPDATE);
	if (p_graph.should_dump()) {
		upload.describe(get_name(), "Upload the CPU visibility list before indirect command generation");
	}
	upload.read(instances);
	upload.read(frame.scene_records);
	upload.write(entries);
	upload.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		auto &self = *static_cast<GPUSceneCommandFeature *>(p_data);
		auto &state = self.passes;
		state.scene_cull_set = self.resources.scene_culling->prepare_cull(p_pass.buffer(state.scene_records),
				p_pass.read_list<GPUScene::VisibleInstance>(self.passes.routed.scene_instances));
		p_pass.publish_binding(state.command_pass, state.scene_cull_set);
		if (!state.scene_cull_set.is_valid()) {
			p_pass.error = "GPU scene visibility upload or bindings failed";
		}
	}, this);

	auto commands = p_graph.add_pass(SNAME("Record Scene Commands"), PASS_COMPUTE, ANCHOR_UPDATE);
	if (p_graph.should_dump()) {
		commands.describe(get_name(), vformat("%d visible GPU scene instances", resources.scene_store->registrations.scene_entries.size()));
	}
	frame.command_pass = commands.get_handle();
	commands.read_binding(resources.scene_culling->get_pipeline());
	commands.depends_on(upload.get_handle());
	commands.read(entries);
	commands.read(frame.scene_records);
	commands.read(p_graph.external_buffer(SNAME("GPU Scene Group Table"), resources.scene_culling->get_group_buffer()));
	commands.write(frame.scene_commands);
	commands.write(frame.scene_counts);
	if (resources.mesh_surfaces) {
		frame.mesh_records = p_graph.external_buffer(SNAME("Visible mesh record IDs"), resources.scene_culling->get_mesh_records());
		commands.write(frame.mesh_records);
	}
	commands.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		auto &self = *static_cast<GPUSceneCommandFeature *>(p_data);
		auto &state = self.passes;
		RenderingDevice *device = RD::get_singleton();
		if (self.resources.scene_statistics_enabled) {
			device->capture_timestamp("CR: Scene Commands GPU Begin");
		}
		if (!p_pass.check_binding(state.scene_cull_set, "scene culling set") ||
				!p_pass.check_binding(self.resources.scene_culling->get_pipeline(), "scene culling pipeline")) {
			return;
		}
		self.resources.scene_culling->record_cull(p_pass.compute_list, state.scene_cull_set, self.resources.scene_store->registrations.scene_entries.size());
		if (self.resources.scene_statistics_enabled) {
			device->capture_timestamp("CR: Scene Commands GPU End");
		}
		state.scene_draw_active = true;
	}, this);
	if ((resources.scene_statistics_enabled || resources.scene_selftest_enabled) &&
			!resources.scene_count_read_pending && !resources.scene_count_receiver.is_null()) {
		auto readback = p_graph.add_pass(SNAME("Read Scene Command Counts"), PASS_COPY, ANCHOR_UPDATE);
		if (p_graph.should_dump()) {
			readback.describe(get_name(), "Request the deferred command-count diagnostic");
		}
		readback.depends_on(commands.get_handle());
		readback.read(frame.scene_counts);
		readback.read(instances);
		readback.keep();
		readback.record([](FrameGraph::PassContext &p_pass, void *p_data) {
			auto &self = *static_cast<GPUSceneCommandFeature *>(p_data);
			self.resources._read_scene_command_counts(
					p_pass.read_list<GPUScene::VisibleInstance>(self.passes.routed.scene_instances));
		}, this);
	}
}
