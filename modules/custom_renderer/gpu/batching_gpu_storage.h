/**************************************************************************/
/*  batching_gpu_storage.h                                                */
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

#ifndef BATCHING_GPU_STORAGE_H
#define BATCHING_GPU_STORAGE_H

#include "core/templates/hash_map.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "core/string/ustring.h"
#include "gpu/gpu_batching_abi.h"

class BatchingGPUStorage {
public:
	static constexpr uint32_t INVALID_RECORD_INDEX = UINT32_MAX;
	static constexpr uint32_t MAX_INSTANCE_RECORDS = 4096;
	static constexpr uint32_t MAX_MATERIAL_RECORDS = 512;
	static constexpr uint32_t MAX_INDIRECT_COMMANDS = 4096;

	struct InstanceKey {
		uint64_t object_identity = 0;
		uint32_t surface_index = 0;

		bool operator==(const InstanceKey &p_other) const {
			return object_identity == p_other.object_identity && surface_index == p_other.surface_index;
		}

		static uint32_t hash(const InstanceKey &p_key) {
			uint64_t hash = p_key.object_identity;
			hash ^= uint64_t(p_key.surface_index) * 0x9E3779B97F4A7C15ULL;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct MaterialKey {
		RID material;
		uint32_t alpha_bits = 0;
		uint32_t record_version = GPUBatching::ABI_VERSION;

		bool operator==(const MaterialKey &p_other) const {
			return material == p_other.material &&
					alpha_bits == p_other.alpha_bits &&
					record_version == p_other.record_version;
		}

		static uint32_t hash(const MaterialKey &p_key) {
			uint64_t hash = p_key.material.get_id();
			hash ^= uint64_t(p_key.alpha_bits) << 32;
			hash ^= uint64_t(p_key.record_version) * 0xD6E8FEB86659FD93ULL;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct Snapshot {
		uint32_t frame_slot = 0;
		uint32_t instance_record_count = 0;
		uint32_t material_record_count = 0;
		uint32_t instance_records_updated = 0;
		uint32_t material_records_updated = 0;
		uint32_t instance_update_ranges = 0;
		uint32_t material_update_ranges = 0;
		uint32_t invalid_instance_indices = 0;
		uint32_t invalid_material_indices = 0;
		uint32_t stable_instance_keys = 0;
		uint32_t stable_material_keys = 0;
		uint32_t instance_records_recycled = 0;
		uint32_t material_records_recycled = 0;
	};

private:
	struct FrameSlot {
		RID instance_buffer;
		RID material_buffer;
		RID command_buffer;
		Vector<GPUBatching::InstanceRecord> cached_instances;
		Vector<GPUBatching::MaterialRecord> cached_materials;
		Vector<GPUBatching::IndirectIndexedCommand> cached_commands;
		Vector<uint8_t> cached_instance_valid;
		Vector<uint8_t> cached_material_valid;
		Vector<uint8_t> cached_command_valid;
	};

	struct StableRecord {
		uint32_t index = INVALID_RECORD_INDEX;
		uint64_t last_used_frame = 0;
	};

	Vector<FrameSlot> slots;
	Vector<GPUBatching::InstanceRecord> frame_instances;
	Vector<GPUBatching::MaterialRecord> frame_materials;
	Vector<GPUBatching::IndirectIndexedCommand> frame_commands;
	Vector<uint8_t> frame_instance_present;
	Vector<uint8_t> frame_material_present;
	Vector<uint32_t> frame_instance_dirty_serial;
	Vector<uint32_t> frame_material_dirty_serial;
	Vector<uint32_t> frame_command_dirty_serial;
	HashMap<InstanceKey, StableRecord, InstanceKey> instance_indices;
	HashMap<MaterialKey, StableRecord, MaterialKey> material_indices;
	HashMap<MaterialKey, uint32_t, MaterialKey> frame_material_indices;
	Vector<uint32_t> free_instance_indices;
	Vector<uint32_t> free_material_indices;
	uint32_t frame_serial = 0;
	uint32_t current_slot = 0;
	uint32_t next_instance_index = 0;
	uint32_t next_material_index = 0;
	uint32_t max_instance_index = 0;
	uint32_t max_material_index = 0;
	uint32_t instance_record_count = 0;
	uint32_t material_record_count = 0;
	uint32_t instance_records_updated = 0;
	uint32_t material_records_updated = 0;
	uint32_t instance_update_ranges = 0;
	uint32_t material_update_ranges = 0;
	uint32_t invalid_instance_indices = 0;
	uint32_t invalid_material_indices = 0;
	uint32_t instance_records_recycled = 0;
	uint32_t material_records_recycled = 0;
	uint32_t command_count = 0;
	uint32_t invalid_command_ranges = 0;
	uint32_t instance_record_limit = MAX_INSTANCE_RECORDS;
	uint32_t material_record_limit = MAX_MATERIAL_RECORDS;
	uint32_t indirect_command_limit = MAX_INDIRECT_COMMANDS;

	void _ensure_resources();
	void _upload_instance_range(uint32_t p_start, uint32_t p_count);
	void _upload_material_range(uint32_t p_start, uint32_t p_count);
	void _upload_command_range(uint32_t p_start, uint32_t p_count);

public:
	BatchingGPUStorage();
	~BatchingGPUStorage();

	void frame_begin();
	uint32_t write_instance(const InstanceKey &p_key, const GPUBatching::InstanceRecord &p_record);
	uint32_t write_material(const MaterialKey &p_key, const GPUBatching::MaterialRecord &p_record);
	// Writes a record whose key is already present in the frame slot. It is used
	// when the material changed after its first write in the frame.
	uint32_t write_material_forced(const MaterialKey &p_key, const GPUBatching::MaterialRecord &p_record);
	uint32_t get_frame_material_index(const MaterialKey &p_key) const;
	uint32_t write_indirect_command(const GPUBatching::IndirectIndexedCommand &p_command);
	bool validate_indices(uint32_t p_instance_index, uint32_t p_material_index) const;
	bool validate_command_range(uint32_t p_offset, uint32_t p_count, uint32_t p_stride);
	void frame_end();
	void record_invalid_indices(uint32_t p_instance_index, uint32_t p_material_index);
	void release();

	uint32_t get_current_slot() const;
	RID get_instance_buffer() const;
	RID get_material_buffer() const;
	RID get_command_buffer() const;
	uint32_t get_command_count() const;
	uint32_t get_command_capacity() const;
	uint32_t get_invalid_command_ranges() const;
	Snapshot get_snapshot() const;

	static bool run_self_test(String &r_error);
};

#endif // BATCHING_GPU_STORAGE_H
