/**************************************************************************/
/*  clustered_light_builder.h                                             */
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

#ifndef CLUSTERED_LIGHT_BUILDER_H
#define CLUSTERED_LIGHT_BUILDER_H

#include "gpu/clustered_deferred_contracts.h"
#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/math/vector2i.h"
#include "core/templates/vector.h"
#include "servers/rendering/rendering_device.h"

class ClusteredLightBuilder {
	struct PushConstant {
		uint32_t pass_mode = 0;
		uint32_t active_light_count = 0;
		uint32_t cell_count = 0;
		uint32_t level_count = 0;
		uint32_t level = 0;
		uint32_t input_is_counts = 0;
		uint32_t input_offset = 0;
		uint32_t input_count = 0;
		uint32_t output_offset = 0;
		uint32_t sums_offset = 0;
		uint32_t group_count = 0;
		uint32_t tile_count_x = 0;
		uint32_t tile_count_y = 0;
		uint32_t depth_slices = 0;
		uint32_t screen_width = 0;
		uint32_t screen_height = 0;
		uint32_t total_cells = 0;
		uint32_t global_capacity = 0;
		uint32_t local_capacity = 0;
		uint32_t max_cell_references = 0;
		uint32_t level_offsets[ClusteredDeferred::MAX_SCAN_LEVELS];
	};

	RID shader;
	RID pipeline;
	RID uniform_set;
	RID counts_buffer;
	RID offsets_buffer;
	RID sums_buffer;
	RID local_index_buffer;
	RID global_index_buffer;
	RID light_state_buffer;
	RID runtime_state_buffer;
	RID camera_buffer;
	RID light_buffer;
	RID visible_light_buffer;
	Vector2i screen_size;
	Vector<uint32_t> level_input_counts;
	uint32_t level_offsets[ClusteredDeferred::MAX_SCAN_LEVELS] = {};
	uint32_t level_sums_offsets[ClusteredDeferred::MAX_SCAN_LEVELS] = {};
	uint32_t total_offset_entries = 0;
	uint32_t total_sum_entries = 0;
	uint32_t allocated_cell_count = 0;
	uint32_t cell_count = 0;
	uint32_t resource_generation = 0;
	uint64_t resource_bytes = 0;

	bool _initialize();
	bool _ensure_resources();
	void _release_buffers();
	void _dispatch(
			RD::ComputeListID p_compute_list,
			const PushConstant &p_push_constant,
			uint32_t p_dispatch_count);

public:
	ClusteredLightBuilder();
	~ClusteredLightBuilder();

	bool initialize(
			RID p_camera_buffer,
			RID p_light_buffer,
			RID p_visible_light_buffer);
	bool build(
			const Vector2i &p_screen_size,
			uint32_t p_light_count,
			const Projection &p_view_projection,
			bool p_orthogonal,
			float p_z_near,
			float p_z_far);
	bool prepare(const Vector2i &p_screen_size, uint32_t p_light_count);
	void clear(uint32_t p_light_count);
	void record(RD::ComputeListID p_list, uint32_t p_light_count);
	// The builder keeps its buffers across frames; the cell count belongs to the
	// frame that built them, so it is cleared when the frame opens.
	void frame_begin();
	void frame_end();
	void release();

	RID get_pipeline() const { return pipeline; }
	RID get_uniform_set() const { return uniform_set; }
	RID get_sums_buffer() const { return sums_buffer; }
	RID get_light_state_buffer() const { return light_state_buffer; }
	RID get_offsets_buffer() const { return offsets_buffer; }
	RID get_counts_buffer() const { return counts_buffer; }
	RID get_local_index_buffer() const { return local_index_buffer; }
	RID get_global_index_buffer() const { return global_index_buffer; }
	RID get_runtime_state_buffer() const { return runtime_state_buffer; }
	uint32_t get_tile_count_x() const;
	uint32_t get_tile_count_y() const;
	uint32_t get_cell_count() const { return cell_count; }
	uint32_t get_resource_generation() const { return resource_generation; }
	uint64_t get_resource_bytes() const { return resource_bytes; }
	bool is_ready() const;

	static bool run_self_test(String &r_error);
};

#endif // CLUSTERED_LIGHT_BUILDER_H
