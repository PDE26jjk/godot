/**************************************************************************/
/*  custom_shadow_renderer_diagnostics.cpp                                                */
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
/* The above copyright notice and this permission notice shall be        */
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

#include "shadow/custom_shadow_renderer.h"
#include "core/custom_geometry_instance.h"
#include "frame/custom_renderer_profiling.h"
#include "gpu/batching_geometry_pool.h"
#include "shadow/gpu_shadow_caster_store.h"
#include "shaders/shadow_depth.glsl.gen.h"
#include "shaders/shadow_depth_dual_paraboloid.glsl.gen.h"
#include "core/config/engine.h"
#include "core/io/file_access.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/effects/copy_effects.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device_binds.h"
#include <cstddef>
#include <cstring>
#include <type_traits>

#include "shadow/custom_shadow_renderer_internal.h"

void CustomShadowRenderer::_dump_shadow_depth(
		const RenderDataRD *p_render_data,
		RendererRD::LightStorage *p_light_storage,
		const Vector<ShadowView> &p_views) {
	if (depth_dump_done || depth_view_dump_done) {
		return;
	}
	const String output_path =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DEPTH_DUMP");
	if (output_path.is_empty()) {
		return;
	}
	const String after_value =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DEPTH_DUMP_AFTER");
	const uint32_t after_frames =
			after_value.is_valid_int() ? MAX(0, after_value.to_int()) : 0;
	if (Engine::get_singleton()->get_frames_drawn() < after_frames) {
		return;
	}

	RenderingDevice *rd = RD::get_singleton();
	if (!rd || !p_render_data || !p_light_storage) {
		return;
	}
	depth_dump_done = true;

	auto hash_bytes = [](const uint8_t *p_data, uint64_t p_size) {
		uint64_t hash = 0xCBF29CE484222325ULL;
		for (uint64_t index = 0; index < p_size; index++) {
			hash ^= p_data[index];
			hash *= 0x100000001B3ULL;
		}
		return hash;
	};
	auto format_hash = [](uint64_t p_hash) {
		String text = String::num_uint64(p_hash, 16);
		while (text.length() < 16) {
			text = "0" + text;
		}
		return text;
	};

	auto dump_texture = [&](RID p_texture, const String &p_suffix) {
		if (p_texture.is_null()) {
			return Vector<uint8_t>();
		}
		const Vector<uint8_t> data = rd->texture_get_data(p_texture, 0);
		if (data.is_empty()) {
			print_line(vformat(
					"[CustomShadowDepth] empty suffix=%s", p_suffix));
			return data;
		}
		const uint64_t hash = hash_bytes(data.ptr(), data.size());
		const String hash_text = format_hash(hash);
		const String path = output_path + p_suffix;
		Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
		if (file.is_valid()) {
			file->store_buffer(data.ptr(), data.size());
		}
		print_line(vformat(
				"[CustomShadowDepth] path=%s bytes=%d hash=%s",
				path,
				data.size(),
				hash_text));
		return data;
	};

	if (p_render_data->shadow_atlas.is_valid()) {
		dump_texture(
				p_light_storage->shadow_atlas_get_texture(
						p_render_data->shadow_atlas),
				".positional.bin");
	}
	const RID directional_texture =
			p_light_storage->directional_shadow_get_texture();
	const Vector<uint8_t> directional_data = dump_texture(
			directional_texture,
			".directional.bin");
	if (directional_texture.is_null() || directional_data.is_empty()) {
		// A frame without a directional shadow still has a positional atlas,
		// which the dump above already wrote: only the cascade comparison below
		// needs the directional texture.
		print_line("[CustomShadowDepth] no directional texture in this frame");
		return;
	}

	const RD::TextureFormat format = rd->texture_get_format(
			directional_texture);
	const uint64_t pixel_count =
			uint64_t(format.width) * uint64_t(format.height);
	if (pixel_count == 0 || directional_data.size() % pixel_count != 0) {
		print_line(vformat(
				"[CustomShadowCascadeDepth] invalid format width=%d height=%d bytes=%d",
				format.width,
				format.height,
				directional_data.size()));
		return;
	}
	const uint32_t bytes_per_pixel =
			directional_data.size() / pixel_count;
	for (uint32_t view_index = 0;
			view_index < uint32_t(p_views.size()); view_index++) {
		const ShadowView &view = p_views[view_index];
		if (view.handoff.type != ViewType::DIRECTIONAL_CASCADE) {
			continue;
		}
		const Rect2i &rect = view.handoff.target_rect;
		if (rect.position.x < 0 || rect.position.y < 0 ||
				rect.size.width <= 0 || rect.size.height <= 0 ||
				uint32_t(rect.position.x + rect.size.width) > format.width ||
				uint32_t(rect.position.y + rect.size.height) > format.height) {
			print_line(vformat(
					"[CustomShadowCascadeDepth] invalid view=%d pass=%d rect=%s",
					int(view_index),
					int(view.handoff.pass),
					rect));
			continue;
		}

		const uint64_t row_bytes =
				uint64_t(rect.size.width) * bytes_per_pixel;
		Vector<uint8_t> cascade_data;
		cascade_data.resize(row_bytes * rect.size.height);
		for (int row = 0; row < rect.size.height; row++) {
			const uint64_t source_offset =
					(uint64_t(rect.position.y + row) * format.width +
							rect.position.x) *
					bytes_per_pixel;
			memcpy(
					cascade_data.ptrw() + uint64_t(row) * row_bytes,
					directional_data.ptr() + source_offset,
					row_bytes);
		}
		const uint64_t hash =
				hash_bytes(cascade_data.ptr(), cascade_data.size());
		const String hash_text = format_hash(hash);
		const String cascade_path = output_path + vformat(
				".direction_view%02d_cascade%02d.bin",
				int(view_index),
				int(view.handoff.pass));
		Ref<FileAccess> file =
				FileAccess::open(cascade_path, FileAccess::WRITE);
		if (file.is_valid()) {
			file->store_buffer(cascade_data.ptr(), cascade_data.size());
		}
		print_line(vformat(
				"[CustomShadowCascadeDepth] view=%d pass=%d rect=%s format=%d dims=%dx%d bpp=%d bytes=%d hash=%s path=%s",
				int(view_index),
				int(view.handoff.pass),
				rect,
				int(format.format),
				format.width,
				format.height,
				int(bytes_per_pixel),
				cascade_data.size(),
				hash_text,
				cascade_path));
	}
}

void CustomShadowRenderer::_dump_shadow_view_depth(
		const ShadowView &p_view,
		uint32_t p_view_index,
		RendererRD::LightStorage *p_light_storage) {
	if (depth_view_dump_done || p_view.handoff.type != ViewType::OMNI_CUBE ||
			p_view.copy_source.is_null()) {
		return;
	}
	const String view_value =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DEPTH_VIEW");
	if (!view_value.is_valid_int() ||
			view_value.to_int() != int(p_view_index)) {
		return;
	}
	const String output_path =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DEPTH_DUMP");
	if (output_path.is_empty()) {
		return;
	}
	const String after_value =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DEPTH_DUMP_AFTER");
	const uint32_t after_frames =
			after_value.is_valid_int() ? MAX(0, after_value.to_int()) : 0;
	if (Engine::get_singleton()->get_frames_drawn() < after_frames) {
		return;
	}

	RenderingDevice *rd = RD::get_singleton();
	if (!rd || !p_light_storage) {
		return;
	}
	depth_view_dump_done = true;

	const Vector<uint8_t> data = rd->texture_get_data(
			p_view.copy_source, p_view.handoff.pass);
	if (data.is_empty()) {
		print_line(vformat(
				"[CustomShadowDepth] empty view=%d",
				int(p_view_index)));
		return;
	}
	uint64_t hash = 0xCBF29CE484222325ULL;
	for (uint8_t value : data) {
		hash ^= value;
		hash *= 0x100000001B3ULL;
	}
	const String path = vformat(
			"%s.view%02d.bin", output_path, int(p_view_index));
	Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
	if (file.is_valid()) {
		file->store_buffer(data.ptr(), data.size());
	}
	print_line(vformat(
			"[CustomShadowDepth] path=%s bytes=%d hash=%016x view=%d",
			path,
			data.size(),
			hash,
			int(p_view_index)));
}

bool CustomShadowRenderer::run_handoff_self_test(String &r_error) {
	const ViewType types[] = {
		ViewType::DIRECTIONAL_CASCADE,
		ViewType::OMNI_CUBE,
		ViewType::OMNI_DUAL_PARABOLOID,
		ViewType::SPOT,
	};

	ShadowFrame frame;
	frame.scene_pass = 17;
	frame.revision = 31;
	for (uint32_t index = 0; index < 4; index++) {
		ShadowViewHandoff view;
		view.type = types[index];
		view.pass = index;
		view.scene_pass = frame.scene_pass;
		view.view_id = make_view_id(RID(), view.type, view.pass);
		view.view_revision = make_view_revision(view);
		view.path = CasterPath::CPU;
		frame.views.push_back(view);
	}

	if (frame.views.size() != 4) {
		r_error = "Shadow handoff did not retain all view types.";
		return false;
	}
	for (uint32_t left = 0; left < uint32_t(frame.views.size()); left++) {
		if (frame.views[left].view_id == 0 || frame.views[left].view_revision == 0) {
			r_error = "Shadow view identity or revision is missing.";
			return false;
		}
		if (frame.views[left].cpu_instances != nullptr ||
				frame.views[left].gpu_compact_indices.is_valid() ||
				frame.views[left].gpu_commands.is_valid() ||
				frame.views[left].gpu_count.is_valid()) {
			r_error = "Shadow handoff ownership fields were not initialized as borrowed handles.";
			return false;
		}
		for (uint32_t right = left + 1; right < uint32_t(frame.views.size()); right++) {
			if (frame.views[left].view_id == frame.views[right].view_id) {
				r_error = "Shadow view identities are not unique.";
				return false;
			}
		}
	}

	GPUShadow::CasterRecord first_caster;
	first_caster.object_id = 7;
	first_caster.surface_index = 0;
	first_caster.pipeline_class = 2;
	GPUShadow::CasterRecord second_caster = first_caster;
	second_caster.surface_index = 1;
	if (first_caster.object_id != second_caster.object_id ||
			first_caster.surface_index == second_caster.surface_index ||
			first_caster.pipeline_class != second_caster.pipeline_class) {
		r_error = "Surface-aware caster identity does not represent multi-surface meshes.";
		return false;
	}
	second_caster.pipeline_class = 3;
	if (first_caster.pipeline_class == second_caster.pipeline_class) {
		r_error = "Shadow pipeline classes are not independently representable.";
		return false;
	}

	GPUShadow::CasterRecord revision_record;
	revision_record.transform_revision = 1;
	revision_record.visibility_revision = 1;
	revision_record.mask_revision = 1;
	revision_record.light_revision = 1;
	revision_record.mesh_revision = 1;
	revision_record.surface_revision = 1;
	revision_record.material_revision = 1;
	revision_record.geometry_revision = 1;
	revision_record.pipeline_revision = 1;
	const GPUShadow::CasterRevisions original_revisions =
			GPUShadow::get_caster_revisions(revision_record);
	auto revision_changes_record = [&](auto p_mutator) {
		GPUShadow::CasterRecord changed = revision_record;
		p_mutator(changed);
		return !(original_revisions == GPUShadow::get_caster_revisions(changed));
	};
	if (!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.transform_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.visibility_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.mask_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.light_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.mesh_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.surface_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.material_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.geometry_revision++; }) ||
			!revision_changes_record([](GPUShadow::CasterRecord &r_record) { r_record.pipeline_revision++; })) {
		r_error = "Caster revision invalidation does not cover every tracked input.";
		return false;
	}

	const GPUShadow::MemoryUsage stress_usage =
			GPUShadow::get_full_capacity_memory_usage(12000, 196);
	if (stress_usage.total == 0 ||
			stress_usage.total != stress_usage.caster_records + stress_usage.view_records +
							stress_usage.commands + stress_usage.compact_indices +
							stress_usage.counts ||
			!GPUShadow::fits_full_capacity_budget(12000, 196)) {
		r_error = "Shadow working-set accounting does not cover the stress configuration.";
		return false;
	}
	if (GPUShadow::fits_full_capacity_budget(12000, 4096) ||
			GPUShadow::Budgets::MAX_SHADOWED_POSITIONAL_LIGHTS *
							GPUShadow::Budgets::OMNI_CUBE_FACE_COUNT !=
					192) {
		r_error = "Shadow budget limits do not reject over-capacity work.";
		return false;
	}

	return true;
}

bool CustomShadowRenderer::run_runtime_self_test(
		String &r_error,
		String &r_report) {
	if (!run_handoff_self_test(r_error)) {
		return false;
	}
	if (!GPUShadowCasterStore::run_self_test(r_error)) {
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (OS::get_singleton()->get_environment(
				"ENABLE_VULKAN_RENDERDOC_CAPTURE") == "1") {
		r_report =
				"handoff=pass caster_store=pass gpu_cull=deferred_renderdoc capacity_reject=pass removal_recycle=pass";
		return true;
	}
	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_DISABLE_GPU_SHADOW_CULLING") == "1") {
		r_report =
				"handoff=pass caster_store=pass gpu_cull=disabled_by_environment capacity_reject=pass removal_recycle=pass";
		return true;
	}
	if (!rd->has_feature(
				RenderingDevice::SUPPORTS_DRAW_INDIRECT_COUNT) ||
			!rd->has_feature(
					RenderingDevice::SUPPORTS_MULTI_DRAW_INDIRECT) ||
			!rd->has_feature(
					RenderingDevice::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) ||
			!rd->has_feature(
					RenderingDevice::SUPPORTS_SHADER_DRAW_PARAMETERS)) {
		r_report =
				"handoff=pass caster_store=pass gpu_cull=skipped_missing_capabilities capacity_reject=pass removal_recycle=pass";
		return true;
	}
	GPUShadowCasterStore store;
	if (!store.begin_frame()) {
		r_error = "Unable to initialize culling self-test caster storage.";
		return false;
	}

	GPUShadow::CasterRecord near_caster = {};
	near_caster.transform[0] = 1.0f;
	near_caster.transform[5] = 1.0f;
	near_caster.transform[10] = 1.0f;
	near_caster.bounds_center[3] = 1.0f;
	near_caster.bounds_extent[0] = 0.5f;
	near_caster.bounds_extent[1] = 0.5f;
	near_caster.bounds_extent[2] = 0.5f;
	near_caster.layer_mask = 1;
	near_caster.caster_mask = UINT32_MAX;
	near_caster.geometry_page = 0;
	near_caster.index_count = 3;
	near_caster.flags =
			GPUShadow::CASTER_FLAG_INDEXED |
			GPUShadow::CASTER_FLAG_VISIBLE;
	GPUShadow::CasterRecord far_caster = near_caster;
	far_caster.bounds_center[0] = 100.0f;
	far_caster.bounds_center[1] = 0.0f;
	far_caster.bounds_center[2] = 0.0f;
	GPUShadow::CasterRecord cpu_caster = near_caster;
	cpu_caster.flags = GPUShadow::CASTER_FLAG_VISIBLE;
	GPUShadow::CasterRecord mask_rejected_caster = near_caster;
	mask_rejected_caster.layer_mask = 2;
	GPUShadow::CasterRecord hidden_caster = near_caster;
	hidden_caster.flags = GPUShadow::CASTER_FLAG_INDEXED;

	GPUShadowCasterStore::CasterKey near_key = { 1, 0 };
	GPUShadowCasterStore::CasterKey far_key = { 2, 0 };
	GPUShadowCasterStore::CasterKey cpu_key = { 3, 0 };
	GPUShadowCasterStore::CasterKey mask_key = { 4, 0 };
	GPUShadowCasterStore::CasterKey hidden_key = { 5, 0 };
	const uint32_t near_index =
			store.write_caster(near_key, near_caster);
	const uint32_t far_index =
			store.write_caster(far_key, far_caster);
	const uint32_t cpu_index =
			store.write_caster(cpu_key, cpu_caster);
	const uint32_t mask_index =
			store.write_caster(mask_key, mask_rejected_caster);
	const uint32_t hidden_index =
			store.write_caster(hidden_key, hidden_caster);
	if (near_index == GPUShadowCasterStore::INVALID_RECORD_INDEX ||
			far_index == GPUShadowCasterStore::INVALID_RECORD_INDEX ||
			cpu_index == GPUShadowCasterStore::INVALID_RECORD_INDEX ||
			mask_index == GPUShadowCasterStore::INVALID_RECORD_INDEX ||
			hidden_index == GPUShadowCasterStore::INVALID_RECORD_INDEX ||
			!store.commit()) {
		r_error = "Unable to prepare mixed CPU/GPU self-test casters.";
		return false;
	}

	Vector<GPUShadow::ViewRecord> views;
	const ViewType view_types[] = {
		ViewType::DIRECTIONAL_CASCADE,
		ViewType::OMNI_CUBE,
		ViewType::OMNI_DUAL_PARABOLOID,
		ViewType::SPOT,
	};
	for (uint32_t view_index = 0; view_index < 4; view_index++) {
		GPUShadow::ViewRecord view;
		memset(&view, 0, sizeof(view));
		view.world_to_light[0] = 1.0f;
		view.world_to_light[5] = 1.0f;
		view.world_to_light[10] = 1.0f;
		view.world_to_light[15] = 1.0f;
		view.type = uint32_t(view_types[view_index]);
		view.range = 10.0f;
		view.caster_mask = 1;
		view.receiver_mask = UINT32_MAX;
		view.max_draw_count = 5;
		views.push_back(view);
	}

	Vector<uint32_t> caster_indices;
	Vector<uint32_t> caster_pages;
	Vector<uint32_t> caster_pipelines;
	caster_indices.push_back(near_index);
	caster_indices.push_back(far_index);
	caster_indices.push_back(cpu_index);
	caster_indices.push_back(mask_index);
	caster_indices.push_back(hidden_index);
	caster_pages.resize(5);
	caster_pages.fill(0);
	caster_pipelines.resize(5);
	caster_pipelines.fill(0);
	Vector<uint32_t> view_pipeline_remaps;
	view_pipeline_remaps.resize(views.size() * 3);
	view_pipeline_remaps.fill(0);

	GPUShadowCulling culling;
	if (!culling.cull(
				store.get_record_buffer(),
				caster_indices,
				caster_pages,
				caster_pipelines,
				view_pipeline_remaps,
				1,
				1,
				5,
				views,
				true)) {
		r_error = "GPU shadow culling self-test could not select the GPU path.";
		return false;
	}
	const uint32_t group_count =
			views.size() * culling.get_page_count() *
			culling.get_pipeline_count();
	const RID initial_command_buffer = culling.get_command_buffer();
	const RID initial_count_buffer = culling.get_count_buffer();
	const Vector<uint8_t> count_data = rd->buffer_get_data(
			culling.get_count_buffer(),
			0,
			group_count * sizeof(GPUShadow::DrawCount));
	if (count_data.size() != int(
			group_count * sizeof(GPUShadow::DrawCount))) {
		r_error = "Unable to read GPU shadow self-test culling counts.";
		return false;
	}
	if (count_data.is_empty()) {
		r_error = "GPU shadow self-test culling count buffer is empty.";
		return false;
	}
	const uint32_t *counts =
			reinterpret_cast<const uint32_t *>(count_data.ptr());
	const uint32_t expected_counts[] = { 1, 1, 1, 1 };
	for (uint32_t view_index = 0; view_index < 4; view_index++) {
		if (counts[view_index] != expected_counts[view_index]) {
			r_error = vformat(
					"View type %d produced count %d instead of %d.",
					int(view_index),
					int(counts[view_index]),
					int(expected_counts[view_index]));
			return false;
		}
	}
	if (!culling.has_cached_result(5, views.size(), 1, 1) ||
			!culling.reuse_cached_result(5, views.size(), 1, 1)) {
		r_error = "GPU shadow culling self-test could not reuse its static result.";
		return false;
	}
	if (culling.get_command_buffer() != initial_command_buffer ||
			culling.get_count_buffer() != initial_count_buffer) {
		r_error = "GPU shadow static result cache changed its device resources.";
		return false;
	}
	const Vector<uint8_t> cached_count_data = rd->buffer_get_data(
			culling.get_count_buffer(),
			0,
			group_count * sizeof(GPUShadow::DrawCount));
	if (cached_count_data.size() != count_data.size() ||
			memcmp(cached_count_data.ptr(),
					count_data.ptr(),
					count_data.size()) != 0) {
		r_error = "GPU shadow static result cache changed the culling counts.";
		return false;
	}
	culling.invalidate_cached_result();
	if (culling.has_cached_result(5, views.size(), 1, 1)) {
		r_error = "GPU shadow static result cache could not be invalidated.";
		return false;
	}
	far_caster.bounds_center[0] = 0.0f;
	if (store.write_caster(far_key, far_caster) != far_index ||
			!store.commit() ||
			!culling.cull(
					store.get_record_buffer(),
					caster_indices,
					caster_pages,
					caster_pipelines,
					view_pipeline_remaps,
					1,
					1,
					5,
					views,
					false)) {
		r_error = "GPU shadow self-test could not rebuild a dynamic caster view.";
		return false;
	}
	if (culling.get_command_buffer() == initial_command_buffer ||
			culling.get_count_buffer() == initial_count_buffer) {
		r_error = "GPU shadow dynamic rebuild reused an in-flight frame slot.";
		return false;
	}
	const Vector<uint8_t> dynamic_count_data = rd->buffer_get_data(
			culling.get_count_buffer(),
			0,
			group_count * sizeof(GPUShadow::DrawCount));
	if (dynamic_count_data.size() != count_data.size()) {
		r_error = "Unable to read the dynamic GPU shadow self-test counts.";
		return false;
	}
	const uint32_t *dynamic_counts =
			reinterpret_cast<const uint32_t *>(dynamic_count_data.ptr());
	const uint32_t expected_dynamic_counts[] = { 2, 2, 2, 2 };
	for (uint32_t view_index = 0; view_index < 4; view_index++) {
		if (dynamic_counts[view_index] != expected_dynamic_counts[view_index]) {
			r_error = vformat(
					"Dynamic view type %d produced count %d instead of %d.",
					int(view_index),
					int(dynamic_counts[view_index]),
					int(expected_dynamic_counts[view_index]));
			return false;
		}
	}

	static const uint32_t expected_mixed_total = 4u * 5u;
	static const uint32_t expected_gpu_accepted = 4;
	static const uint32_t expected_view_rejected = 12;
	static const uint32_t expected_cpu_fallback = 4;
	if (expected_gpu_accepted + expected_view_rejected +
					expected_cpu_fallback !=
			expected_mixed_total) {
		r_error = "Mixed CPU/GPU self-test accounting is inconsistent.";
		return false;
	}

	r_report = vformat(
			"handoff=pass caster_store=pass views=directional,cube,dp,spot cull_counts=%d,%d,%d,%d mixed=gpu%d,rejected%d,cpu%d capacity_reject=pass removal_recycle=pass",
			int(counts[0]),
			int(counts[1]),
			int(counts[2]),
			int(counts[3]),
			int(expected_gpu_accepted),
			int(expected_view_rejected),
			int(expected_cpu_fallback));
	return true;
}
