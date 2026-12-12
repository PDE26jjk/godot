/**************************************************************************/
/*  fallback_surface_feature.cpp                                              */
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


#include "frame/features/fallback_surface_feature.h"

#include "core/os/os.h"
#include "frame/clustered_shading_strategy.h"
#include "frame/clustered_shading_strategy_internal.h"
#include "frame/custom_renderer_profiling.h"
#include "tools/direct_path_statistics.h"


void FallbackSurfaceFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	if (resources.deferred_active) {
		p_graph.skip_pass("Fallback And Editor Overlay", ANCHOR_OPAQUE, "Deferred lighting and forward surfaces cover this frame");
		return;
	}
	auto &state = passes;
	const auto &frame = *state.frame;
	state.scene_color = p_graph.external_texture(SNAME("Fallback Scene Color"), frame.get_color_texture());
	state.depth = p_graph.external_texture(SNAME("Fallback Depth"), frame.get_depth_texture());
	state.batch_commands = p_graph.external_buffer(SNAME("Batch Indirect Commands"), resources.gpu_storage->get_command_buffer());
	auto pass = p_graph.add_pass(SNAME("Fallback And Editor Overlay"), PASS_RASTER, ANCHOR_OPAQUE);
	if (p_graph.should_dump()) {
		pass.describe(get_name(), "Draw the ordered fallback surfaces when the deferred path is inactive");
	}
	const auto &lists = passes.routed;
	// Before the first scene conversion, a forward pipeline may already be
	// ready even though this frame has no G-buffer or lighting producer.
	state.forward_inputs[0] = p_scene.get_shading_bindings().read_set(pass, SNAME("forward_surface"), true);
	if (p_graph.audits_bindings()) {
		resources.declare_draw_bindings(pass);
	}
	pass.read(lists.draws);
	pass.read(lists.batches);
	pass.read(state.batch_commands);
	pass.write(state.scene_color);
	pass.write(state.depth);
	pass.render_target(frame.framebuffer, RD::DRAW_CLEAR_ALL, { frame.clear_color },
			p_scene.get_conventions().depth_clear);
	pass.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		static_cast<FallbackSurfaceFeature *>(p_data)->_record(p_pass);
	}, this);
}

void FallbackSurfaceFeature::_record(FrameGraph::PassContext &p_pass) {
	using DrawItem = ClusteredSurfaceResources::DrawItem;
	using BatchGroup = ClusteredSurfaceResources::BatchGroup;
	const auto &lists = passes.routed;
	const auto routed_draws = p_pass.read_list<DrawItem>(lists.draws);
	const auto routed_batches = p_pass.read_list<BatchGroup>(lists.batches);
	RenderingDevice *rd = RD::get_singleton();
	const RD::DrawListID draw_list = p_pass.draw_list;
	rd->draw_command_begin_label("CR: Fallback And Editor Overlay");
	RendererStatistics::get_singleton().set_draw_list_active(true);
	const bool native_multi_draw = rd->has_feature(RD::SUPPORTS_MULTI_DRAW_INDIRECT) &&
			rd->has_feature(RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) &&
			!resources.force_single_indirect;
	const RID command_buffer = p_pass.buffer(passes.batch_commands);
	Vector<int32_t> group_at_item;
	group_at_item.resize(routed_draws.size());
	group_at_item.fill(-1);
	for (uint32_t group_index = 0; group_index < uint32_t(routed_batches.size()); group_index++) {
		const BatchGroup &group = routed_batches[group_index];
		if (group.first_item_index < uint32_t(routed_draws.size()) && group.command_count > 0) {
			group_at_item.write[group.first_item_index] = group_index;
		}
	}

	ClusteredDrawState::LightingSets lighting{ resources, p_pass, passes.forward_inputs[0] };
	auto draw_batch_group = [&](const BatchGroup &group) {
		if (group.command_count == 0 || group.pipeline.is_null() || group.uniform_set.is_null() ||
				group.vertex_array.is_null() || group.index_array.is_null()) {
			return;
		}
		if (!resources.gpu_storage->validate_command_range(
					group.command_offset * sizeof(GPUBatching::IndirectIndexedCommand),
					group.command_count,
					0)) {
			return;
		}
		if (p_pass.graph->audits_bindings() && (!p_pass.check_binding(group.pipeline, "pipeline") ||
					!p_pass.check_binding(group.uniform_set, "batch set") || !p_pass.check_binding(group.vertex_array, "vertex array") ||
					!p_pass.check_binding(group.index_array, "index array"))) {
			return;
		}
		RendererStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(draw_list, group.pipeline);
		RendererStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(draw_list, group.uniform_set, 0);
		if (group.pipeline_key.shader_mode == ClusteredDrawState::SHADER_MODE_FORWARD_LIT && !lighting.bind(false)) {
			return;
		}
		RendererStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(draw_list, group.vertex_array);
		rd->draw_list_bind_index_array(draw_list, group.index_array);
		if (native_multi_draw) {
			rd->draw_list_draw_indirect(
					draw_list,
					true,
					command_buffer,
					group.command_offset * sizeof(GPUBatching::IndirectIndexedCommand),
					group.command_count,
					sizeof(GPUBatching::IndirectIndexedCommand));
		} else {
			for (uint32_t command = 0; command < group.command_count; command++) {
				rd->draw_list_draw_indirect(
						draw_list,
						true,
						command_buffer,
						(group.command_offset + command) * sizeof(GPUBatching::IndirectIndexedCommand),
						1,
						sizeof(GPUBatching::IndirectIndexedCommand));
			}
		}
		if (group.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
			RendererStatistics::get_singleton().record_transparent_draw();
		} else {
			RendererStatistics::get_singleton().record_opaque_draw(
					group.command_count);
		}
	};

	auto draw_direct_item = [&](const DrawItem &item, RD::DrawListID p_draw_list) {
		if (item.pipeline.is_null() || item.material_uniform_set.is_null()) {
			return;
		}
		if (p_pass.graph->audits_bindings() && (!p_pass.check_binding(item.pipeline, "pipeline") ||
					!p_pass.check_binding(item.material_uniform_set, "material set") || !p_pass.check_binding(item.vertex_array, "vertex array") ||
					(item.index_array.is_valid() && !p_pass.check_binding(item.index_array, "index array")))) {
			return;
		}
		RendererStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(p_draw_list, item.pipeline);
		RendererStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(p_draw_list, item.material_uniform_set, 0);
		if (item.pipeline_key.shader_mode == ClusteredDrawState::SHADER_MODE_FORWARD_LIT && !lighting.bind(item.packed_vertex)) {
			return;
		}
		RendererStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(p_draw_list, item.vertex_array);
		if (item.index_array.is_valid()) {
			rd->draw_list_bind_index_array(p_draw_list, item.index_array);
		}
		if (item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE) {
			if (OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_PUSH_DIAGNOSTICS") == "1") {
				static bool direct_page_printed = false;
				if (!direct_page_printed) {
					direct_page_printed = true;
					print_line(vformat(
							"[CustomPush] direct_page pipeline=0x%x shader=0x%x shader_mode=%d",
							item.pipeline.get_id(),
							item.shader.get_id(),
							int(item.pipeline_key.shader_mode)));
				}
			}
			const BatchDrawIndex draw_index = { item.instance_index };
			rd->draw_list_set_push_constant(p_draw_list, &draw_index, sizeof(BatchDrawIndex));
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
			rd->draw_list_set_push_constant(p_draw_list, &draw_data, sizeof(DirectDrawData));
		}
		if (item.point_size_emulated) {
			rd->draw_list_draw(p_draw_list, false, item.vertex_count, 6);
		} else if (item.index_array.is_valid()) {
			rd->draw_list_draw(p_draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(p_draw_list, false, 1, item.vertex_count);
		}
		if (item.transparent) {
			RendererStatistics::get_singleton().record_transparent_draw();
		} else {
			RendererStatistics::get_singleton().record_opaque_draw();
		}
		RendererStatistics::get_singleton().record_direct_fallback_draw();
	};

	for (uint32_t item_index = 0; item_index < uint32_t(routed_draws.size()); item_index++) {
		const DrawItem &item = routed_draws[item_index];
		if (item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_BATCHED ||
				item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_MATERIAL_PAGE ||
				item.pipeline_key.shader_mode == ClusteredSurfaceResources::SHADER_MODE_FORWARD_LIT) {
			const int32_t group_index = group_at_item[item_index];
			if (group_index >= 0) {
				draw_batch_group(routed_batches[group_index]);
			}
			continue;
		}
		draw_direct_item(item, draw_list);
	}

	RendererStatistics::get_singleton().set_draw_list_active(false);
	rd->draw_command_end_label();
}
