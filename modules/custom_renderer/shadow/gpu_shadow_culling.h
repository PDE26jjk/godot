/**************************************************************************/
/*  gpu_shadow_culling.h                                                  */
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
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,    */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#ifndef GPU_SHADOW_CULLING_H
#define GPU_SHADOW_CULLING_H

#include "core/templates/hash_map.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "shadow/gpu_shadow_abi.h"




class GPUShadowCulling {
public:
	static constexpr uint32_t MAX_CASTERS = 12000;
	static constexpr uint32_t MAX_VIEWS = 196;
	static constexpr uint32_t WORKGROUP_SIZE = 64;

	struct alignas(16) PushConstant {
		uint32_t caster_count = 0;
		uint32_t view_count = 0;
		uint32_t page_count = 0;
		uint32_t command_capacity = 0;
		uint32_t caster_stride = sizeof(GPUShadow::CasterRecord) / sizeof(uint32_t);
		uint32_t pipeline_count = 0;
		uint32_t padding[2] = {};
	};

private:
	// Indirect inputs are frame-ringed with the rendering-device delay.
	struct FrameSlot {
		RID view_buffer;
		RID caster_index_buffer;
		RID caster_page_buffer;
		RID caster_pipeline_buffer;
		RID command_buffer;
		RID compact_index_buffer;
		RID count_buffer;
		Vector<uint32_t> zero_counts;
	};

	struct UniformKey {
		RID caster_buffer;
		uint32_t slot = 0;

		bool operator==(const UniformKey &p_other) const {
			return caster_buffer == p_other.caster_buffer && slot == p_other.slot;
		}

		static uint32_t hash(const UniformKey &p_key) {
			uint64_t hash = p_key.caster_buffer.get_id();
			hash ^= uint64_t(p_key.slot) * 0x9E3779B97F4A7C15ULL;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	RID shader;
	RID pipeline;
	Vector<FrameSlot> slots;
	HashMap<UniformKey, RID, UniformKey> uniform_sets;
	uint32_t current_slot = 0;
	uint32_t frame_serial = 0;
	uint32_t capacity_casters = 0;
	uint32_t capacity_views = 0;
	uint32_t capacity_pages = 0;
	uint32_t capacity_pipelines = 0;
	uint32_t last_caster_count = 0;
	uint32_t last_view_count = 0;
	uint32_t last_page_count = 0;
	uint32_t last_pipeline_count = 0;
	bool cached_result_valid = false;
	uint32_t cached_result_slot = 0;
	uint32_t cached_caster_count = 0;
	uint32_t cached_view_count = 0;
	uint32_t cached_page_count = 0;
	uint32_t cached_pipeline_count = 0;
	bool initialized = false;

	bool _initialize();
	bool _ensure_buffers(
			uint32_t p_caster_count,
			uint32_t p_view_count,
			uint32_t p_page_count,
			uint32_t p_pipeline_count);
	RID _get_uniform_set(RID p_caster_buffer, uint32_t p_slot);
	void _release();

public:
	GPUShadowCulling();
	~GPUShadowCulling();

	bool cull(
			RID p_caster_buffer,
			const Vector<uint32_t> &p_caster_indices,
			const Vector<uint32_t> &p_caster_pages,
			const Vector<uint32_t> &p_caster_pipelines,
			const Vector<uint32_t> &p_view_pipeline_remaps,
			uint32_t p_page_count,
			uint32_t p_pipeline_count,
			uint32_t p_candidate_capacity,
			const Vector<GPUShadow::ViewRecord> &p_views,
			bool p_cache_result);
	bool reuse_cached_result(
			uint32_t p_caster_count,
			uint32_t p_view_count,
			uint32_t p_page_count,
			uint32_t p_pipeline_count);
	bool has_cached_result(
			uint32_t p_caster_count,
			uint32_t p_view_count,
			uint32_t p_page_count,
			uint32_t p_pipeline_count) const;
	void invalidate_cached_result();
	void release();

	RID get_command_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].command_buffer
				: RID();
	}
	RID get_caster_index_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].caster_index_buffer
				: RID();
	}
	RID get_compact_index_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].compact_index_buffer
				: RID();
	}
	RID get_count_buffer() const {
		return current_slot < uint32_t(slots.size())
				? slots[current_slot].count_buffer
				: RID();
	}
	uint32_t get_caster_count() const { return last_caster_count; }
	uint32_t get_view_count() const { return last_view_count; }
	uint32_t get_page_count() const { return last_page_count; }
	uint32_t get_pipeline_count() const { return last_pipeline_count; }
	uint32_t get_command_stride() const { return sizeof(GPUShadow::IndirectIndexedCommand); }
	uint32_t get_command_offset(uint32_t p_view, uint32_t p_page, uint32_t p_pipeline) const {
		const uint32_t group =
				(p_view * last_page_count + p_page) * last_pipeline_count +
				p_pipeline;
		return group * last_caster_count *
				sizeof(GPUShadow::IndirectIndexedCommand);
	}
	uint32_t get_count_offset(uint32_t p_view, uint32_t p_page, uint32_t p_pipeline) const {
		const uint32_t group =
				(p_view * last_page_count + p_page) * last_pipeline_count +
				p_pipeline;
		return group * sizeof(GPUShadow::DrawCount);
	}
};

#endif // GPU_SHADOW_CULLING_H
