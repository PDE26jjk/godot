/**************************************************************************/
/*  gpu_scene_culling.h                                                   */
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

#ifndef GPU_SCENE_CULLING_H
#define GPU_SCENE_CULLING_H

#include "core/string/ustring.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "gpu/gpu_batching_abi.h"
#include "gpu/batching_gpu_storage.h"
#include "servers/rendering/rendering_device.h"

#include <cstddef>

namespace GPUScene {

enum CullClass {
	CULL_CLASS_BACK = 0,
	CULL_CLASS_FRONT = 1,
	CULL_CLASS_DISABLED = 2,
	CULL_CLASS_COUNT = 3,
};

// The record is read by the scene compute shader through binding 0 and by the
// deferred surface vertex shader variant through binding 17. Both GLSL
// declarations mirror this layout, and the compute shader indexes the record as
// a struct, so the static assertions below freeze every field the shaders read.
struct alignas(16) SceneRecord {
	float transform_0[4];
	float transform_1[4];
	float transform_2[4];
	uint32_t first_index;
	uint32_t index_count;
	uint32_t vertex_offset;
	uint32_t vertex_count;
	uint32_t geometry_page;
	uint32_t cull_class;
	uint32_t material_index;
	uint32_t padding;
};

// One entry per visible registered instance. The records of an instance are
// contiguous, so the entry carries a range instead of an index list.
struct VisibleInstance {
	uint32_t first_record;
	uint32_t record_count;
};

static_assert(sizeof(SceneRecord) == 80);
static_assert(alignof(SceneRecord) == 16);
static_assert(offsetof(SceneRecord, transform_0) == 0);
static_assert(offsetof(SceneRecord, first_index) == 48);
static_assert(offsetof(SceneRecord, geometry_page) == 64);
static_assert(offsetof(SceneRecord, material_index) == 72);
static_assert(sizeof(VisibleInstance) == 8);
static_assert(sizeof(SceneRecord) / sizeof(uint32_t) == 20);


} // namespace GPUScene

// Persistent record table of the GPU scene path. The CPU keeps the master copy
// and one GPU buffer per frame slot. A write marks the record dirty in every
// slot, because a record can stay invisible for many frames and must be current
// in the slot that reads it next.
class GPUSceneStore {
public:
	static constexpr uint32_t INVALID_RECORD_INDEX = UINT32_MAX;
	static constexpr uint32_t DEFAULT_RECORD_CAPACITY = 16384;
	static constexpr uint32_t MAX_RECORD_CAPACITY = 65536;

	struct Registrations {
		// One entry per material key a registration uses. The entry keeps the frame
		// record so that it can be written again on later frames, including for
		// instances that are not visible.
		struct SceneMaterialEntry {
			uint32_t material_index = BatchingGPUStorage::INVALID_RECORD_INDEX;
			GPUBatching::MaterialRecord record;
			uint32_t reference_count = 0;
			uint32_t last_refreshed_frame = 0;
		};
		HashMap<BatchingGPUStorage::MaterialKey, SceneMaterialEntry, BatchingGPUStorage::MaterialKey> scene_materials;
		// Reverse of the material index of an entry, used to release a reference from
		// the records of an instance that is being dropped.
		HashMap<uint32_t, BatchingGPUStorage::MaterialKey> scene_material_keys_by_index;
		// Serial of the last geometry-pool release seen for a mesh. A registration
		// keeps the value it was created with and is dropped when the mesh moved on.
		HashMap<uint64_t, uint64_t> scene_mesh_release_serial;
		Vector<GPUScene::VisibleInstance> scene_entries;
		uint64_t scene_working_set_bytes = 0;
		uint64_t scene_release_serial_seen = 0;
		uint64_t scene_release_epoch = 0;
		uint32_t scene_released_range_count = 0;
		uint32_t scene_material_frame = 0;
		// Materials withdrawn on the current frame. The index ownership check only
		// runs when this is non zero, which keeps the scan at constant cost.
		uint32_t scene_material_withdrawals = 0;
		uint32_t scene_registered_instances = 0;
		uint32_t scene_registered_records = 0;
		uint32_t scene_live_instances = 0;
		uint32_t scene_overflow_count = 0;
	} registrations;

	struct Snapshot {
		uint32_t frame_slot = 0;
		uint32_t capacity = 0;
		uint32_t active_records = 0;
		uint32_t free_records = 0;
		uint32_t free_ranges = 0;
		uint32_t updated_records = 0;
		uint32_t update_ranges = 0;
		uint64_t buffer_bytes = 0;
	};

private:
	struct FreeRange {
		uint32_t first = 0;
		uint32_t count = 0;
	};

	struct FrameSlot {
		RID buffer;
		Vector<uint8_t> dirty;
		Vector<GPUScene::SceneRecord> cached_records;
		Vector<uint8_t> cached_valid;
	};

	Vector<FrameSlot> slots;
	Vector<GPUScene::SceneRecord> records;
	Vector<uint8_t> record_used;
	Vector<FreeRange> free_ranges;
	uint32_t capacity = 0;
	uint32_t next_record_index = 0;
	uint32_t current_slot = 0;
	uint32_t frame_serial = 0;
	uint32_t updated_records = 0;
	uint32_t update_ranges = 0;
	bool resources_ok = false;

	bool _ensure_resources();
	void _resize_cpu_storage();
	void _insert_free_range(uint32_t p_first, uint32_t p_count);
	void _upload_dirty_ranges();
	void _free_buffers();

public:
	GPUSceneStore();
	~GPUSceneStore();

	bool set_capacity(uint32_t p_capacity);
	bool frame_begin();
	bool allocate_records(uint32_t p_count, uint32_t &r_first_record);
	void write_record(uint32_t p_index, const GPUScene::SceneRecord &p_record);
	void free_records(uint32_t p_first_record, uint32_t p_count);
	bool frame_end();
	void release();

	RID get_record_buffer() const;
	const GPUScene::SceneRecord *get_record(uint32_t p_index) const;
	bool is_record_allocated(uint32_t p_index) const;
	uint32_t get_capacity() const { return capacity; }
	uint64_t get_buffer_bytes() const;
	Snapshot get_snapshot() const;

	static bool run_self_test(String &r_error);
};

// Command generation of the GPU scene path. The command buffer holds one
// command slot per record, and every record belongs to exactly one group, so a
// group range is the number of records registered in that group. The ranges are
// partitioned with a prefix sum over those counts once per frame.
class GPUSceneCulling {
public:
	static constexpr uint32_t WORKGROUP_SIZE = 64;

	struct alignas(16) PushConstant {
		uint32_t entry_count = 0;
		uint32_t cull_class_count = GPUScene::CULL_CLASS_COUNT;
		uint32_t padding0 = 0;
		uint32_t padding1 = 0;
	};

	struct Snapshot {
		uint32_t frame_slot = 0;
		uint32_t page_count = 0;
		uint32_t group_count = 0;
		uint32_t entry_count = 0;
		uint32_t registered_records = 0;
		uint32_t command_bytes = 0;
		uint32_t dispatched_workgroups = 0;
	};

private:
	struct FrameSlot {
		RID entry_buffer;
		RID command_buffer;
		RID mesh_records;
		RID count_buffer;
		RID group_buffer;
		RID uniform_set;
		RID uniform_record_buffer;
		Vector<uint32_t> zero_counts;
		Vector<uint32_t> group_table;
	};

	RID shader;
	RID pipeline;
	Vector<FrameSlot> slots;
	Vector<uint32_t> group_record_counts;
	Vector<uint32_t> group_offsets;
	uint32_t page_count = 0;
	uint32_t group_count = 0;
	uint32_t current_slot = 0;
	uint32_t frame_serial = 0;
	uint32_t record_capacity = 0;
	uint32_t registered_records = 0;
	uint32_t required_groups = 0;
	uint32_t dropped_group_counts = 0;
	uint32_t group_underflow_count = 0;
	uint32_t dispatched_workgroups = 0;
	bool initialized = false;
	bool table_built = false;

	bool _initialize();
	bool _ensure_buffers();
	void _ensure_group_storage();
	void _free_slot_buffers();
	RID _get_uniform_set(RID p_record_buffer);
	void _release();

public:
	GPUSceneCulling();
	~GPUSceneCulling();
	bool mesh_commands = false;
	RID get_mesh_records() const { return current_slot < uint32_t(slots.size()) ? slots[current_slot].mesh_records : RID(); }

	bool set_record_capacity(uint32_t p_capacity);
	bool set_page_count(uint32_t p_page_count);
	void add_group_records(uint32_t p_group, uint32_t p_count);
	void remove_group_records(uint32_t p_group, uint32_t p_count);
	void clear_group_records();
	bool frame_begin();
	bool build_group_table();
	bool cull(RID p_record_buffer, Span<GPUScene::VisibleInstance> p_entries);
	RID prepare_cull(RID p_record_buffer, Span<GPUScene::VisibleInstance> p_entries);
	void record_cull(RD::ComputeListID p_list, RID p_uniform_set, uint32_t p_entry_count);
	void release();

	RID get_pipeline() const { return pipeline; }
	RID get_entry_buffer() const;
	RID get_command_buffer() const;
	RID get_count_buffer() const;
	RID get_group_buffer() const;
	uint32_t get_record_capacity() const { return record_capacity; }
	uint32_t get_command_stride() const { return sizeof(GPUBatching::IndirectIndexedCommand); }
	uint32_t get_group_offset(uint32_t p_group) const;
	uint32_t get_group_capacity(uint32_t p_group) const;
	uint32_t get_group_count() const { return group_count; }
	uint32_t get_registered_records() const { return registered_records; }
	uint32_t get_group_count_sum() const;
	uint32_t get_dropped_group_counts() const { return dropped_group_counts; }
	uint32_t get_group_underflow_count() const { return group_underflow_count; }
	Snapshot get_snapshot() const;

	static bool run_self_test(String &r_error);
};

namespace GPUScene {

// A registered instance releases its records when it is destroyed, and the
// instance does not know the renderer. The renderer sets these pointers while it
// owns the objects and clears them before it releases them.
extern GPUSceneStore *active_store;
extern GPUSceneCulling *active_culling;

} // namespace GPUScene

#endif // GPU_SCENE_CULLING_H
