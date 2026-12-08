/**************************************************************************/
/*  gpu_shadow_caster_store.h                                             */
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

#ifndef GPU_SHADOW_CASTER_STORE_H
#define GPU_SHADOW_CASTER_STORE_H

#include "shadow/gpu_shadow_abi.h"

#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"

class GPUShadowCasterStore {
public:
	static constexpr uint32_t INVALID_RECORD_INDEX = UINT32_MAX;
	static constexpr uint32_t DEFAULT_RECORD_CAPACITY = 16384;
	static constexpr uint32_t MAX_RECORD_CAPACITY = 65536;

	struct CasterKey {
		uint64_t object_identity = 0;
		uint32_t surface_index = 0;

		bool operator==(const CasterKey &p_other) const {
			return object_identity == p_other.object_identity &&
					surface_index == p_other.surface_index;
		}

		static uint32_t hash(const CasterKey &p_key) {
			uint64_t hash = p_key.object_identity;
			hash ^= uint64_t(p_key.surface_index) * 0x9E3779B97F4A7C15ULL;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct Snapshot {
		uint32_t frame_slot = 0;
		uint32_t frame_delay = 0;
		uint32_t active_records = 0;
		uint32_t free_records = 0;
		uint32_t pending_records = 0;
		uint32_t stale_records = 0;
		uint32_t recycled_records = 0;
		uint32_t updated_records = 0;
		uint32_t update_ranges = 0;
		uint32_t capacity = 0;
		uint64_t buffer_bytes = 0;
	};

private:
	struct StableRecord {
		uint32_t index = INVALID_RECORD_INDEX;
		uint32_t generation = 0;
	};

	struct FrameSlot {
		RID buffer;
		Vector<GPUShadow::CasterRecord> cached_records;
		Vector<uint8_t> cached_valid;
	};

	Vector<FrameSlot> slots;
	Vector<GPUShadow::CasterRecord> records;
	Vector<uint8_t> frame_dirty;
	Vector<uint8_t> frame_used;
	HashMap<CasterKey, StableRecord, CasterKey> stable_indices;
	Vector<CasterKey> record_key_slots;
	Vector<uint64_t> record_last_used_frames;
	Vector<uint32_t> free_indices;
	uint32_t capacity = 0;
	uint32_t next_record_index = 0;
	uint32_t current_slot = 0;
	uint64_t frame_serial = 0;
	uint32_t frame_delay = 0;
	uint32_t updated_records = 0;
	uint32_t update_ranges = 0;
	uint32_t recycled_records = 0;
	bool resources_ok = false;

	bool _ensure_resources();
	void _resize_cpu_storage();
	void _expire_unused_records();
	void _upload_dirty_ranges();
	void _free_buffers();

public:
	GPUShadowCasterStore();
	~GPUShadowCasterStore();

	bool begin_frame();
	uint32_t write_caster(const CasterKey &p_key, const GPUShadow::CasterRecord &p_record);
	void touch_caster(uint32_t p_index);
	bool commit();
	void release();

	RID get_record_buffer() const;
	const GPUShadow::CasterRecord *get_record(uint32_t p_index) const;
	bool is_record_current(uint32_t p_index, const CasterKey &p_key) const;
	// Rises only when the stored content of a record changes or a record is
	// recycled, so a consumer can tell a rewrite with equal content from a
	// change.
	uint64_t get_write_revision() const { return write_revision; }
	// The records used in this frame, walked in store index order so the emitted
	// caster list does not follow the order the candidate pass happened to take.
	uint32_t get_used_record_count() const { return next_record_index; }
	bool is_record_used_this_frame(uint32_t p_index) const {
		return p_index < frame_used.size() && frame_used[p_index] != 0;
	}
	const CasterKey &get_record_key(uint32_t p_index) const {
		return record_key_slots[p_index];
	}
	uint32_t get_capacity() const { return capacity; }
	Snapshot get_snapshot() const;

	static bool run_self_test(String &r_error);
	uint64_t write_revision = 0;
};

#endif // GPU_SHADOW_CASTER_STORE_H
