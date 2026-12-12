/**************************************************************************/
/*  clustered_light_builder.cpp                                           */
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

#include "lights/clustered_light_builder.h"

#include "shaders/clustered_light_builder.glsl.gen.h"
#include "frame/custom_renderer_profiling.h"

#include "core/os/os.h"
#include "servers/rendering/rendering_device_binds.h"

namespace {

enum BuilderPass : uint32_t {
	BUILDER_PASS_COUNT = 1,
	BUILDER_PASS_SCAN = 2,
	BUILDER_PASS_ADJUST = 3,
	BUILDER_PASS_PREPARE = 4,
	BUILDER_PASS_SCATTER = 5,
	BUILDER_PASS_COUNT_CELLS = 6,
	BUILDER_PASS_COUNT_FINALIZE = 7,
};

constexpr uint32_t WORKGROUP_SIZE = 256;
constexpr uint32_t LIGHT_PARALLEL_LANES = 16;

uint32_t dispatch_groups(uint32_t p_count) {
	return Math::division_round_up(p_count, WORKGROUP_SIZE);
}

struct alignas(16) SelfTestCameraData {
	float view_projection[16];
	float clear_color[4];
	float camera_position[4];
	uint32_t light_count = 0;
	uint32_t debug_mode = 0;
	uint32_t cluster_tile_size = 0;
	uint32_t padding_2 = 0;
	float view_matrix[16];
	float cluster_params[4];
	float cluster_depth[4];
};

static_assert(sizeof(SelfTestCameraData) == 208);

void store_projection(const Projection &p_projection, float *r_matrix) {
	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			r_matrix[column * 4 + row] =
					p_projection.columns[column][row];
		}
	}
}

ClusteredDeferred::LightRecord make_omni_light(const Vector3 &p_position) {
	ClusteredDeferred::LightRecord light;
	light.position[0] = p_position.x;
	light.position[1] = p_position.y;
	light.position[2] = p_position.z;
	light.position[3] = 1.0f;
	light.color[0] = 1.0f;
	light.color[1] = 1.0f;
	light.color[2] = 1.0f;
	light.color[3] = 1.0f;
	light.type = ClusteredDeferred::LIGHT_TYPE_OMNI;
	light.range = 0.2f;
	light.attenuation = 1.0f;
	return light;
}

bool read_u32(RID p_buffer, uint32_t p_offset, uint32_t &r_value) {
	const Vector<uint8_t> data = RD::get_singleton()->buffer_get_data(
			p_buffer, p_offset, sizeof(uint32_t));
	if (data.size() < int(sizeof(uint32_t))) {
		return false;
	}
	memcpy(&r_value, data.ptr(), sizeof(uint32_t));
	return true;
}

} // namespace

ClusteredLightBuilder::ClusteredLightBuilder() {
}

ClusteredLightBuilder::~ClusteredLightBuilder() {
	release();
}

bool ClusteredLightBuilder::_initialize() {
	if (shader.is_valid() && pipeline.is_valid()) {
		return true;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	const Error error = shader_file->parse_versions_from_text(
			clustered_light_builder_shader_glsl);
	if (error != OK) {
		shader_file->print_errors("ClusteredLightBuilder");
		return false;
	}
	shader = rd->shader_create_from_spirv(
			shader_file->get_spirv_stages(), "ClusteredLightBuilder");
	ERR_FAIL_COND_V(shader.is_null(), false);
	pipeline = rd->compute_pipeline_create(shader);
	ERR_FAIL_COND_V(pipeline.is_null(), false);
	return true;
}

void ClusteredLightBuilder::_release_buffers() {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		return;
	}
	const RID resources[] = {
		uniform_set,
		counts_buffer,
		offsets_buffer,
		sums_buffer,
		local_index_buffer,
		global_index_buffer,
		light_state_buffer,
		runtime_state_buffer,
	};
	for (const RID &resource : resources) {
		if (resource.is_valid()) {
			rd->free_rid(resource);
		}
	}
	uniform_set = RID();
	counts_buffer = RID();
	offsets_buffer = RID();
	sums_buffer = RID();
	local_index_buffer = RID();
	global_index_buffer = RID();
	light_state_buffer = RID();
	runtime_state_buffer = RID();
	allocated_cell_count = 0;
	cell_count = 0;
	resource_bytes = 0;
}

bool ClusteredLightBuilder::_ensure_resources() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (!_initialize() || camera_buffer.is_null() ||
			light_buffer.is_null() || visible_light_buffer.is_null()) {
		return false;
	}
	const uint32_t tile_count_x =
			Math::division_round_up(uint32_t(screen_size.x),
					ClusteredDeferred::TILE_SIZE);
	const uint32_t tile_count_y =
			Math::division_round_up(uint32_t(screen_size.y),
					ClusteredDeferred::TILE_SIZE);
	const uint32_t required_cells = tile_count_x * tile_count_y *
			ClusteredDeferred::DEPTH_SLICES;
	if (required_cells == allocated_cell_count && uniform_set.is_valid()) {
		cell_count = required_cells;
		return true;
	}

	_release_buffers();
	resource_generation++;
	level_input_counts.clear();
	level_input_counts.push_back(required_cells);
	while (level_input_counts[level_input_counts.size() - 1] >
			WORKGROUP_SIZE) {
		level_input_counts.push_back(
				Math::division_round_up(
						level_input_counts[level_input_counts.size() - 1],
						WORKGROUP_SIZE));
	}
	if (level_input_counts.size() > ClusteredDeferred::MAX_SCAN_LEVELS) {
		return false;
	}
	total_offset_entries = 0;
	total_sum_entries = 0;
	for (uint32_t level = 0; level < uint32_t(level_input_counts.size()); level++) {
		level_offsets[level] = total_offset_entries;
		level_sums_offsets[level] = total_sum_entries;
		total_offset_entries += level_input_counts[level];
		total_sum_entries += dispatch_groups(level_input_counts[level]);
	}

	counts_buffer = rd->storage_buffer_create(
			MAX(1u, required_cells) * sizeof(uint32_t));
	offsets_buffer = rd->storage_buffer_create(
			MAX(1u, total_offset_entries) * sizeof(uint32_t));
	sums_buffer = rd->storage_buffer_create(
			MAX(1u, total_sum_entries) * sizeof(uint32_t));
	local_index_buffer = rd->storage_buffer_create(
			ClusteredDeferred::MAX_LOCAL_LIGHT_INDICES * sizeof(uint32_t));
	global_index_buffer = rd->storage_buffer_create(
			ClusteredDeferred::MAX_GLOBAL_LIGHT_INDICES * sizeof(uint32_t));
	light_state_buffer = rd->storage_buffer_create(
			ClusteredDeferred::MAX_LIGHT_RECORDS * sizeof(uint32_t));
	runtime_state_buffer = rd->storage_buffer_create(4 * sizeof(uint32_t));
	resource_bytes =
			uint64_t(MAX(1u, required_cells)) * sizeof(uint32_t) +
			uint64_t(MAX(1u, total_offset_entries)) * sizeof(uint32_t) +
			uint64_t(MAX(1u, total_sum_entries)) * sizeof(uint32_t) +
			uint64_t(ClusteredDeferred::MAX_LOCAL_LIGHT_INDICES) *
					sizeof(uint32_t) +
			uint64_t(ClusteredDeferred::MAX_GLOBAL_LIGHT_INDICES) *
					sizeof(uint32_t) +
			uint64_t(ClusteredDeferred::MAX_LIGHT_RECORDS) *
					sizeof(uint32_t) +
			4 * sizeof(uint32_t);
	if (counts_buffer.is_null() || offsets_buffer.is_null() ||
			sums_buffer.is_null() || local_index_buffer.is_null() ||
			global_index_buffer.is_null() || light_state_buffer.is_null() ||
			runtime_state_buffer.is_null()) {
		_release_buffers();
		return false;
	}

	Vector<RD::Uniform> uniforms;
	const RID storage_buffers[7] = {
		light_buffer,
		counts_buffer,
		offsets_buffer,
		sums_buffer,
		local_index_buffer,
		global_index_buffer,
		light_state_buffer,
	};
	for (uint32_t binding = 0; binding < 7; binding++) {
		RD::Uniform storage;
		storage.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		storage.binding = binding;
		storage.append_id(storage_buffers[binding]);
		uniforms.push_back(storage);
	}
	RD::Uniform runtime;
	runtime.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	runtime.binding = 7;
	runtime.append_id(runtime_state_buffer);
	uniforms.push_back(runtime);
	RD::Uniform camera;
	camera.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera.binding = 8;
	camera.append_id(camera_buffer);
	uniforms.push_back(camera);
	RD::Uniform visible;
	visible.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	visible.binding = 9;
	visible.append_id(visible_light_buffer);
	uniforms.push_back(visible);
	uniform_set = rd->uniform_set_create(uniforms, shader, 0);
	if (uniform_set.is_null()) {
		_release_buffers();
		return false;
	}
	allocated_cell_count = required_cells;
	cell_count = required_cells;
	return true;
}

void ClusteredLightBuilder::_dispatch(
		RD::ComputeListID p_compute_list,
		const PushConstant &p_push_constant,
		uint32_t p_dispatch_count) {
	if (p_dispatch_count == 0) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	rd->compute_list_set_push_constant(
			p_compute_list, &p_push_constant, sizeof(PushConstant));
	rd->compute_list_dispatch(p_compute_list, p_dispatch_count, 1, 1);
	rd->compute_list_add_barrier(p_compute_list);
}

bool ClusteredLightBuilder::initialize(
		RID p_camera_buffer,
		RID p_light_buffer,
		RID p_visible_light_buffer) {
	camera_buffer = p_camera_buffer;
	light_buffer = p_light_buffer;
	visible_light_buffer = p_visible_light_buffer;
	return _initialize();
}

bool ClusteredLightBuilder::build(
		const Vector2i &p_screen_size,
		uint32_t p_light_count,
		const Projection &p_view_projection,
		bool p_orthogonal,
		float p_z_near,
		float p_z_far) {
	if (!prepare(p_screen_size, p_light_count)) {
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	clear(p_light_count);
	rd->draw_command_begin_label("CR: Cluster Build");
	const RD::ComputeListID list = rd->compute_list_begin();
	if (list == RD::INVALID_ID) {
		rd->draw_command_end_label();
		return false;
	}
	record(list, p_light_count);
	rd->compute_list_end();
	rd->draw_command_end_label();
	return true;
}

bool ClusteredLightBuilder::prepare(const Vector2i &p_screen_size, uint32_t p_light_count) {
	if (p_screen_size.x <= 0 || p_screen_size.y <= 0 ||
			p_light_count > ClusteredDeferred::MAX_LIGHT_RECORDS) {
		return false;
	}
	screen_size = p_screen_size;
	if (!_ensure_resources()) {
		return false;
	}
	return true;
}

void ClusteredLightBuilder::clear(uint32_t p_light_count) {
	RenderingDevice *rd = RD::get_singleton();
	rd->buffer_clear(counts_buffer, 0, cell_count * sizeof(uint32_t));
	rd->buffer_clear(
			runtime_state_buffer, 0, 4 * sizeof(uint32_t));
	if (p_light_count > 0) {
		rd->buffer_clear(
				light_state_buffer,
				0,
				p_light_count * sizeof(uint32_t));
	}
}

void ClusteredLightBuilder::record(RD::ComputeListID p_list, uint32_t p_light_count) {
	RenderingDevice *rd = RD::get_singleton();
	const uint32_t tile_count_x = get_tile_count_x();
	const uint32_t tile_count_y = get_tile_count_y();
	rd->compute_list_bind_compute_pipeline(p_list, pipeline);
	rd->compute_list_bind_uniform_set(p_list, uniform_set, 0);

	PushConstant push;
	push.active_light_count = p_light_count;
	push.cell_count = cell_count;
	push.level_count = level_input_counts.size();
	push.tile_count_x = tile_count_x;
	push.tile_count_y = tile_count_y;
	push.depth_slices = ClusteredDeferred::DEPTH_SLICES;
	push.screen_width = screen_size.x;
	push.screen_height = screen_size.y;
	push.total_cells = cell_count;
	push.global_capacity = ClusteredDeferred::MAX_GLOBAL_LIGHT_INDICES;
	push.local_capacity = ClusteredDeferred::MAX_LOCAL_LIGHT_INDICES;
	push.max_cell_references =
			ClusteredDeferred::MAX_LIGHT_INDICES_PER_CELL;
	for (uint32_t level = 0; level < ClusteredDeferred::MAX_SCAN_LEVELS; level++) {
		push.level_offsets[level] = level_offsets[level];
	}

	push.pass_mode = BUILDER_PASS_COUNT;
	CUSTOM_RENDERER_PROFILE_STAGE("Cluster Count");
	_dispatch(p_list, push, dispatch_groups(p_light_count));
	push.pass_mode = BUILDER_PASS_COUNT_CELLS;
	_dispatch(
			p_list,
			push,
			dispatch_groups(p_light_count * LIGHT_PARALLEL_LANES));
	push.pass_mode = BUILDER_PASS_COUNT_FINALIZE;
	_dispatch(p_list, push, dispatch_groups(p_light_count));

	for (uint32_t level = 0; level < uint32_t(level_input_counts.size());
			level++) {
		push.pass_mode = BUILDER_PASS_SCAN;
		push.level = level;
		push.input_is_counts = level == 0 ? 1 : 0;
		push.input_offset = level == 0
				? 0
				: level_sums_offsets[level - 1];
		push.input_count = level_input_counts[level];
		push.output_offset = level_offsets[level];
		push.sums_offset = level_sums_offsets[level];
		push.group_count = dispatch_groups(level_input_counts[level]);
		CUSTOM_RENDERER_PROFILE_STAGE("Cluster Prefix Sum");
		_dispatch(p_list, push, push.group_count);
	}

	push.pass_mode = BUILDER_PASS_ADJUST;
	push.output_offset = level_offsets[0];
	CUSTOM_RENDERER_PROFILE_STAGE("Cluster Prefix Adjust");
	_dispatch(p_list, push, dispatch_groups(cell_count));

	push.pass_mode = BUILDER_PASS_PREPARE;
	CUSTOM_RENDERER_PROFILE_STAGE("Cluster Overflow Prepare");
	_dispatch(p_list, push, dispatch_groups(cell_count));

	push.pass_mode = BUILDER_PASS_SCATTER;
	push.output_offset = level_offsets[0];
	CUSTOM_RENDERER_PROFILE_STAGE("Cluster Scatter");
	_dispatch(
			p_list,
			push,
			dispatch_groups(p_light_count * LIGHT_PARALLEL_LANES));
}

void ClusteredLightBuilder::frame_begin() {
	// A frame without a build reports zero cells. The allocation and its
	// descriptor set remain reusable until the grid size changes.
	cell_count = 0;
}

void ClusteredLightBuilder::frame_end() {
}

void ClusteredLightBuilder::release() {
	_release_buffers();
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		if (pipeline.is_valid()) {
			rd->free_rid(pipeline);
		}
		if (shader.is_valid()) {
			rd->free_rid(shader);
		}
	}
	pipeline = RID();
	shader = RID();
	camera_buffer = RID();
	light_buffer = RID();
	visible_light_buffer = RID();
	cell_count = 0;
	resource_bytes = 0;
	level_input_counts.clear();
}

uint32_t ClusteredLightBuilder::get_tile_count_x() const {
	return Math::division_round_up(
			uint32_t(MAX(screen_size.x, 0)),
			ClusteredDeferred::TILE_SIZE);
}

uint32_t ClusteredLightBuilder::get_tile_count_y() const {
	return Math::division_round_up(
			uint32_t(MAX(screen_size.y, 0)),
			ClusteredDeferred::TILE_SIZE);
}

bool ClusteredLightBuilder::is_ready() const {
	return shader.is_valid() && pipeline.is_valid() &&
			uniform_set.is_valid() && cell_count > 0;
}

bool ClusteredLightBuilder::run_self_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		r_error = "RenderingDevice unavailable.";
		return false;
	}

	const RID camera_buffer = rd->uniform_buffer_create(
			sizeof(SelfTestCameraData));
	const RID light_buffer = rd->storage_buffer_create(
			sizeof(ClusteredDeferred::LightRecord));
	const RID visible_buffer = rd->storage_buffer_create(sizeof(uint32_t));
	if (camera_buffer.is_null() || light_buffer.is_null() ||
			visible_buffer.is_null()) {
		r_error = "Unable to allocate cluster self-test buffers.";
		if (camera_buffer.is_valid()) {
			rd->free_rid(camera_buffer);
		}
		if (light_buffer.is_valid()) {
			rd->free_rid(light_buffer);
		}
		if (visible_buffer.is_valid()) {
			rd->free_rid(visible_buffer);
		}
		return false;
	}

	const ClusteredDeferred::LightRecord light =
			make_omni_light(Vector3(0.0f, 0.0f, -10.0f));
	const uint32_t visible_light = 0;
	rd->buffer_update(
			light_buffer, 0, sizeof(light), &light);
	rd->buffer_update(
			visible_buffer, 0, sizeof(visible_light), &visible_light);

	ClusteredLightBuilder builder;
	bool passed = builder.initialize(
			camera_buffer, light_buffer, visible_buffer);
	if (!passed) {
		r_error = "Unable to initialize the cluster self-test builder.";
	}

	const Projection view_projection =
			Projection::create_orthogonal(-2.0f, 2.0f, -2.0f, 2.0f, 0.1f, 32.0f);
	const uint32_t large_tile_extent = Math::division_round_up(
			64U, ClusteredDeferred::TILE_SIZE);
	const uint32_t small_tile_extent = Math::division_round_up(
			32U, ClusteredDeferred::TILE_SIZE);
	SelfTestCameraData camera;
	store_projection(view_projection, camera.view_projection);
	store_projection(Projection(), camera.view_matrix);
	camera.cluster_params[0] = float(large_tile_extent);
	camera.cluster_params[1] = float(large_tile_extent);
	camera.cluster_params[2] = ClusteredDeferred::DEPTH_SLICES;
	camera.cluster_params[3] = 1.0f;
	camera.cluster_tile_size = ClusteredDeferred::TILE_SIZE;
	camera.cluster_depth[0] = 0.1f;
	camera.cluster_depth[1] = 32.0f;
	camera.camera_position[2] = 0.0f;
	camera.camera_position[3] = 1.0f;
	camera.light_count = 1;
	rd->buffer_update(
			camera_buffer, 0, sizeof(camera), &camera);

	if (passed) {
		passed = builder.build(
				Vector2i(64, 64), 1, view_projection,
				true, 0.1f, 32.0f);
		if (!passed) {
			r_error = "Orthographic cluster build failed.";
		}
	}
	if (passed) {
		const uint32_t depth_slice = uint32_t(floor(
				(10.0f - 0.1f) / (32.0f - 0.1f) *
				ClusteredDeferred::DEPTH_SLICES));
		const uint32_t center_tile = large_tile_extent / 2U;
		const uint32_t cell = (depth_slice * large_tile_extent +
				center_tile) * large_tile_extent + center_tile;
		uint32_t count = 0;
		if (!read_u32(
					builder.get_counts_buffer(),
					cell * sizeof(uint32_t), count) ||
				count == 0) {
			r_error = "Orthographic center point did not map to the expected cluster.";
			passed = false;
		}
	}
	if (passed) {
		const RID counts = builder.get_counts_buffer();
		const RID runtime = builder.get_runtime_state_buffer();
		const uint32_t generation = builder.get_resource_generation();
		builder.frame_begin();
		if (builder.get_cell_count() != 0 || !builder.prepare(Vector2i(64, 64), 1) ||
				builder.get_cell_count() != large_tile_extent * large_tile_extent * ClusteredDeferred::DEPTH_SLICES ||
				builder.get_resource_generation() != generation ||
				builder.get_counts_buffer() != counts || builder.get_runtime_state_buffer() != runtime) {
			r_error = "A new frame rebuilt the cluster buffers for the same grid.";
			passed = false;
		}
	}
	if (passed) {
		const uint32_t generation = builder.get_resource_generation();
		passed = builder.build(
				Vector2i(32, 32), 1, view_projection,
				true, 0.1f, 32.0f);
		if (!passed || builder.get_resource_generation() == generation ||
				builder.get_cell_count() !=
						small_tile_extent * small_tile_extent *
								ClusteredDeferred::DEPTH_SLICES) {
			r_error = "Cluster storage did not resize for a smaller viewport.";
			passed = false;
		}
	}

	Projection perspective = Projection::create_perspective(
			60.0f, 1.0f, 0.1f, 32.0f);
	store_projection(perspective, camera.view_projection);
	camera.cluster_params[0] = float(small_tile_extent);
	camera.cluster_params[1] = float(small_tile_extent);
	camera.cluster_params[3] = 0.0f;
	rd->buffer_update(
			camera_buffer, 0, sizeof(camera), &camera);
	if (passed) {
		passed = builder.build(
				Vector2i(32, 32), 1, perspective,
				false, 0.1f, 32.0f);
		if (!passed) {
			r_error = "Perspective cluster build failed.";
		}
	}
	if (passed) {
		const float normalized = Math::log(10.0f / 0.1f) /
				Math::log(32.0f / 0.1f);
		const uint32_t depth_slice = uint32_t(floor(
				normalized * ClusteredDeferred::DEPTH_SLICES));
		const uint32_t center_tile = small_tile_extent / 2U;
		const uint32_t cell = (depth_slice * small_tile_extent +
				center_tile) * small_tile_extent + center_tile;
		uint32_t count = 0;
		if (!read_u32(
					builder.get_counts_buffer(),
					cell * sizeof(uint32_t), count) ||
				count == 0) {
			r_error = "Perspective center point did not map to the expected logarithmic cluster.";
			passed = false;
		}
	}

	builder.release();
	if (passed) {
		constexpr uint32_t overflow_light_count =
				ClusteredDeferred::MAX_LIGHT_INDICES_PER_CELL + 1;
		const RID overflow_light_buffer = rd->storage_buffer_create(
				overflow_light_count *
				sizeof(ClusteredDeferred::LightRecord));
		const RID overflow_visible_buffer = rd->storage_buffer_create(
				overflow_light_count * sizeof(uint32_t));
		Vector<ClusteredDeferred::LightRecord> overflow_lights;
		Vector<uint32_t> overflow_indices;
		overflow_lights.resize(overflow_light_count);
		overflow_indices.resize(overflow_light_count);
		for (uint32_t index = 0; index < overflow_light_count; index++) {
			overflow_lights.write[index] =
					make_omni_light(Vector3(0.0f, 0.0f, -10.0f));
			overflow_indices.write[index] = index;
		}
		rd->buffer_update(
				overflow_light_buffer, 0,
				overflow_light_count *
						sizeof(ClusteredDeferred::LightRecord),
				overflow_lights.ptr());
		rd->buffer_update(
				overflow_visible_buffer, 0,
				overflow_light_count * sizeof(uint32_t),
				overflow_indices.ptr());
		ClusteredLightBuilder overflow_builder;
		bool overflow_passed = overflow_builder.initialize(
				camera_buffer, overflow_light_buffer,
				overflow_visible_buffer);
		overflow_passed = overflow_passed &&
				overflow_builder.build(
						Vector2i(32, 32),
						overflow_light_count,
						perspective,
						false,
						0.1f,
						32.0f);
		uint32_t global_count = 0;
		if (overflow_passed) {
			overflow_passed = read_u32(
									  overflow_builder.get_runtime_state_buffer(),
									  0, global_count) &&
					global_count > 0;
		}
		if (!overflow_passed) {
			r_error = "Cell overflow did not route affected lights to the global list.";
			passed = false;
		}
		overflow_builder.release();
		rd->free_rid(overflow_visible_buffer);
		rd->free_rid(overflow_light_buffer);
	}
	rd->free_rid(visible_buffer);
	rd->free_rid(light_buffer);
	rd->free_rid(camera_buffer);
	return passed;
}
