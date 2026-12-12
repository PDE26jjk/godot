/**************************************************************************/
/*  forward_surface_feature.cpp                                               */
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


#include "frame/features/forward_surface_feature.h"

#include "frame/clustered_shading_strategy.h"
#include "frame/clustered_shading_strategy_internal.h"
#include "tools/direct_path_statistics.h"


void ClusteredDrawState::declare_draw_bindings(FrameGraph::PassBuilder &p_pass) const {
	for (const DrawItem &draw : draw_items) {
		p_pass.read_binding(draw.pipeline);
		p_pass.read_binding(draw.material_uniform_set);
		p_pass.read_binding(draw.vertex_array);
		p_pass.read_binding(draw.index_array);
	}
	for (const BatchGroup &group : batch_groups) {
		p_pass.read_binding(group.pipeline);
		p_pass.read_binding(group.uniform_set);
		p_pass.read_binding(group.vertex_array);
		p_pass.read_binding(group.index_array);
	}
}

bool ClusteredDrawState::LightingSets::bind(bool p_packed) {
	RID &set = sets[p_packed];
	if (set.is_null()) {
		set = inputs.create(pass, p_packed ? resources.forward_pbr_packed_shader : resources.forward_pbr_shader,
				resources.indirect_sampler);
	}
	if (set.is_null()) {
		pass.error = "Forward lighting descriptor set unavailable.";
		return false;
	}
	RD::get_singleton()->draw_list_bind_uniform_set(pass.draw_list, set, inputs.index);
	return true;
}

void ForwardSurfaceFeature::prepare_resources(SceneContext &p_scene) {
	draw_commands[0].clear();
	draw_commands[1].clear();
	if (!resources.deferred_active) {
		return;
	}

	constexpr int32_t DIRECT_DRAW = -1;
	constexpr int32_t BATCH_CONTINUATION = -2;
	const auto &draws = resources.draw_items;
	const auto &batches = resources.batch_groups;
	const uint32_t draw_count = draws.size();
	group_by_draw.resize(draw_count);
	for (int32_t &group : group_by_draw) {
		group = DIRECT_DRAW;
	}
	for (uint32_t group_index = 0; group_index < uint32_t(batches.size()); group_index++) {
		const auto &group = batches[group_index];
		const auto mode = group.pipeline_key.shader_mode;
		if ((mode != ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT &&
					mode != ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE) ||
				group.command_count == 0 || group.first_item_index >= draw_count) {
			continue;
		}
		for (uint32_t item_index : group.item_indices) {
			group_by_draw[item_index] = item_index == group.first_item_index ? int32_t(group_index) : BATCH_CONTINUATION;
		}
	}
	for (uint32_t i = 0; i < draw_count; i++) {
		const auto &item = draws[i];
		const int32_t group = group_by_draw[i];
		if (group >= 0) {
			draw_commands[item.transparent].push_back({ uint32_t(group), true });
		} else if (group == DIRECT_DRAW && !item.deferred_eligible &&
				item.pipeline.is_valid() && item.material_uniform_set.is_valid()) {
			draw_commands[item.transparent].push_back({ i, false });
		}
	}
}

void ForwardSurfaceFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	auto &state = passes;
	if (!resources.deferred_active || !state.lit_color.is_valid()) {
		p_graph.skip_pass("Record Forward Opaque Surfaces", ANCHOR_FORWARD, "The deferred path is inactive");
		p_graph.skip_pass("Record Transparent Lighting", ANCHOR_TRANSPARENT, "The fallback path handles these surfaces");
		return;
	}
	const auto &frame = *state.frame;
	const RID color_texture = frame.get_color_texture();
	const RID depth_texture = frame.get_depth_texture();
	state.scene_color = state.lit_color;
	state.batch_commands = p_graph.external_buffer(SNAME("Batch Indirect Commands"), resources.gpu_storage->get_command_buffer());
	for (const bool transparent : { false, true }) {
		const auto &commands = draw_commands[transparent];
		if (!transparent && commands.is_empty()) {
			p_graph.skip_pass("Record Forward Opaque Surfaces", ANCHOR_FORWARD, "No forward opaque draw items");
			continue;
		}
		auto pass = p_graph.add_pass(transparent ? SNAME("Record Transparent Lighting") : SNAME("Record Forward Opaque Surfaces"),
				PASS_RASTER, transparent ? ANCHOR_TRANSPARENT : ANCHOR_FORWARD);
		if (p_graph.should_dump()) {
			pass.describe(get_name(), transparent ? "Composite the sorted transparent draws" : "Draw opaque surfaces outside the G-buffer");
		}
		const auto &lists = passes.routed;
		commands_by_pass[transparent] = p_graph.external_list(
				transparent ? SNAME("Transparent Draw Order") : SNAME("Forward Opaque Draw Order"),
				{ "ForwardDrawCommand", sizeof(DrawCommand), commands.size() }, commands.ptr());
		pass.read(commands_by_pass[transparent]);
		if (p_graph.audits_bindings()) {
			resources.declare_draw_bindings(pass);
		}
		pass.read(lists.draws);
		pass.read(lists.batches);
		pass.read(state.batch_commands);
		state.forward_inputs[transparent] = p_scene.get_shading_bindings().read_set(pass, get_name());
		pass.read(state.scene_color);
		pass.read(state.depth);
		for (ResourceHandle atlas : frame.shadow_atlases) {
			if (atlas.is_valid()) {
				pass.read(atlas);
			}
		}
		for (ResourceHandle resource : state.clusters) {
			pass.read(resource);
		}
		state.scene_color = p_graph.external_texture(transparent ? SNAME("Transparent Scene Color") : SNAME("Forward Opaque Color"),
				color_texture);
		state.depth = p_graph.external_texture(transparent ? SNAME("Transparent Depth") : SNAME("Forward Opaque Depth"),
				depth_texture);
		pass.write(state.scene_color);
		pass.write(state.depth);
		pass.render_target(frame.framebuffer);
		if (transparent) {
			pass.record([](FrameGraph::PassContext &p_pass, void *p_data) {
				static_cast<ForwardSurfaceFeature *>(p_data)->_record(p_pass, true);
			}, this);
		} else {
			pass.record([](FrameGraph::PassContext &p_pass, void *p_data) {
				static_cast<ForwardSurfaceFeature *>(p_data)->_record(p_pass, false);
			}, this);
		}
	}
}

void ForwardSurfaceFeature::_record(FrameGraph::PassContext &p_pass, bool p_transparent) {
	using DrawItem = ClusteredSurfaceResources::DrawItem;
	using BatchGroup = ClusteredSurfaceResources::BatchGroup;
	const auto &lists = passes.routed;
	const auto routed_draws = p_pass.read_list<DrawItem>(lists.draws);
	const auto routed_batches = p_pass.read_list<BatchGroup>(lists.batches);
	const auto commands = p_pass.read_list<DrawCommand>(commands_by_pass[p_transparent]);
	const RID command_buffer = p_pass.buffer(passes.batch_commands);
	RenderingDevice *rd = RD::get_singleton();
	const RD::DrawListID draw_list = p_pass.draw_list;
	rd->draw_command_begin_label("CR: Forward Clustered PBR");
	RendererStatistics::get_singleton().set_draw_list_active(true);
	const bool native_multi_draw =
			rd->has_feature(RD::SUPPORTS_MULTI_DRAW_INDIRECT) &&
			rd->has_feature(
					RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) &&
			!resources.force_single_indirect;
	ClusteredDrawState::LightingSets lighting{ resources, p_pass, passes.forward_inputs[p_transparent] };
	auto draw_forward_group = [&](const BatchGroup &group) {
		if (group.pipeline.is_null() ||
				group.uniform_set.is_null() ||
				group.vertex_array.is_null() ||
				group.index_array.is_null() ||
				group.command_count == 0) {
			return;
		}
		if (p_pass.graph->audits_bindings() && (!p_pass.check_binding(group.pipeline, "pipeline") ||
					!p_pass.check_binding(group.uniform_set, "batch set") || !p_pass.check_binding(group.vertex_array, "vertex array") ||
					!p_pass.check_binding(group.index_array, "index array"))) {
			return;
		}
		RendererStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(
				draw_list, group.pipeline);
		RendererStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(
				draw_list, group.uniform_set, 0);
		if (group.pipeline_key.shader_mode == ClusteredDrawState::SHADER_MODE_FORWARD_LIT && !lighting.bind(false)) {
			return;
		}
		RendererStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(
				draw_list, group.vertex_array);
		rd->draw_list_bind_index_array(
				draw_list, group.index_array);
		const uint32_t command_size =
				sizeof(GPUBatching::IndirectIndexedCommand);
		if (native_multi_draw) {
			rd->draw_list_draw_indirect(
					draw_list,
					true,
					command_buffer,
					group.command_offset * command_size,
					group.command_count,
					command_size);
		} else {
			for (uint32_t command = 0;
					command < group.command_count;
					command++) {
				rd->draw_list_draw_indirect(
						draw_list,
						true,
						command_buffer,
						(group.command_offset + command) *
								command_size,
						1,
						command_size);
			}
		}
		if (group.pipeline_key.shader_mode ==
				ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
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
	for (const DrawCommand &command : commands) {
		if (command.batch) {
			draw_forward_group(routed_batches[command.index]);
			previous_pipeline = RID();
			previous_uniform_set = RID();
			previous_vertex_array = RID();
			previous_index_array = RID();
			if (!p_pass.error.is_empty()) {
				break;
			}
			continue;
		}
		const DrawItem &item = routed_draws[command.index];
		if (p_pass.graph->audits_bindings() && (!p_pass.check_binding(item.pipeline, "pipeline") ||
					!p_pass.check_binding(item.material_uniform_set, "material set") || !p_pass.check_binding(item.vertex_array, "vertex array") ||
					(item.index_array.is_valid() && !p_pass.check_binding(item.index_array, "index array")))) {
			break;
		}
		if (previous_pipeline != item.pipeline) {
			RendererStatistics::get_singleton().record_pipeline_bind();
			rd->draw_list_bind_render_pipeline(
					draw_list, item.pipeline);
			if (item.pipeline_key.shader_mode == ClusteredDrawState::SHADER_MODE_FORWARD_LIT && !lighting.bind(item.packed_vertex)) {
				break;
			}
			previous_pipeline = item.pipeline;
		}
		if (previous_uniform_set != item.material_uniform_set) {
			RendererStatistics::get_singleton().record_material_bind();
			rd->draw_list_bind_uniform_set(
					draw_list,
					item.material_uniform_set,
					0);
			previous_uniform_set = item.material_uniform_set;
		}
		if (previous_vertex_array != item.vertex_array) {
			RendererStatistics::get_singleton().record_vertex_array_bind();
			rd->draw_list_bind_vertex_array(
					draw_list, item.vertex_array);
			previous_vertex_array = item.vertex_array;
		}
		if (item.index_array.is_valid() &&
				previous_index_array != item.index_array) {
			rd->draw_list_bind_index_array(
					draw_list, item.index_array);
			previous_index_array = item.index_array;
		}
		if (item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE) {
			const BatchDrawIndex draw_index = { item.instance_index };
			rd->draw_list_set_push_constant(
					draw_list,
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
					draw_list,
					&draw_data,
					sizeof(draw_data));
		}
		if (item.point_size_emulated) {
			rd->draw_list_draw(
					draw_list,
					false,
					item.vertex_count,
					6);
		} else if (item.index_array.is_valid()) {
			rd->draw_list_draw(
					draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(
					draw_list,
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
	RendererStatistics::get_singleton().set_draw_list_active(false);
	rd->draw_command_end_label();
}
