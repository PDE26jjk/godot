/**************************************************************************/
/*  batching_gpu_storage.cpp                                              */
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

#include "batching_gpu_storage.h"

#include "core/os/os.h"
#include "servers/rendering/rendering_device.h"

#include <cstring>

namespace {

uint32_t _read_limit(const char *p_name, uint32_t p_default) {
	const String value = OS::get_singleton()->get_environment(p_name);
	if (value.is_empty() || !value.is_valid_int()) {
		return p_default;
	}
	return CLAMP(value.to_int(), 1, int(p_default));
}

} // namespace

BatchingGPUStorage::BatchingGPUStorage() {
	instance_record_limit = _read_limit("CUSTOM_RENDERER_BATCHING_INSTANCE_LIMIT", MAX_INSTANCE_RECORDS);
	material_record_limit = _read_limit("CUSTOM_RENDERER_BATCHING_MATERIAL_LIMIT", MAX_MATERIAL_RECORDS);
	indirect_command_limit = _read_limit("CUSTOM_RENDERER_BATCHING_COMMAND_LIMIT", MAX_INDIRECT_COMMANDS);
	slots.resize(GPUBatching::Budgets::FRAMES_IN_FLIGHT);
	frame_instances.resize(MAX_INSTANCE_RECORDS);
	frame_materials.resize(MAX_MATERIAL_RECORDS);
	frame_commands.resize(MAX_INDIRECT_COMMANDS);
	frame_instance_present.resize(MAX_INSTANCE_RECORDS);
	frame_material_present.resize(MAX_MATERIAL_RECORDS);
	frame_instance_dirty_serial.resize(MAX_INSTANCE_RECORDS);
	frame_material_dirty_serial.resize(MAX_MATERIAL_RECORDS);
	frame_command_dirty_serial.resize(MAX_INDIRECT_COMMANDS);
	frame_instance_dirty_serial.fill(0);
	frame_material_dirty_serial.fill(0);
	frame_command_dirty_serial.fill(0);
}

BatchingGPUStorage::~BatchingGPUStorage() {
	release();
}

void BatchingGPUStorage::_ensure_resources() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	for (FrameSlot &slot : slots) {
		if (slot.instance_buffer.is_null()) {
			slot.instance_buffer = rd->storage_buffer_create(sizeof(GPUBatching::InstanceRecord) * MAX_INSTANCE_RECORDS);
		}
		if (slot.material_buffer.is_null()) {
			slot.material_buffer = rd->storage_buffer_create(sizeof(GPUBatching::MaterialRecord) * MAX_MATERIAL_RECORDS);
		}
		if (slot.command_buffer.is_null()) {
			slot.command_buffer = rd->storage_buffer_create(
					sizeof(GPUBatching::IndirectIndexedCommand) * MAX_INDIRECT_COMMANDS,
					{},
					RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		}
		if (slot.cached_instances.is_empty()) {
			slot.cached_instances.resize(MAX_INSTANCE_RECORDS);
			slot.cached_instance_valid.resize(MAX_INSTANCE_RECORDS);
			slot.cached_instance_valid.fill(0);
		}
		if (slot.cached_materials.is_empty()) {
			slot.cached_materials.resize(MAX_MATERIAL_RECORDS);
			slot.cached_material_valid.resize(MAX_MATERIAL_RECORDS);
			slot.cached_material_valid.fill(0);
		}
		if (slot.cached_commands.is_empty()) {
			slot.cached_commands.resize(MAX_INDIRECT_COMMANDS);
			slot.cached_command_valid.resize(MAX_INDIRECT_COMMANDS);
			slot.cached_command_valid.fill(0);
		}
	}
}

void BatchingGPUStorage::begin_frame() {
	_ensure_resources();
	current_slot = frame_serial % slots.size();
	frame_serial++;
	instance_records_recycled = 0;
	material_records_recycled = 0;

	const uint64_t recycle_before = frame_serial > GPUBatching::Budgets::FRAMES_IN_FLIGHT
			? uint64_t(frame_serial) - GPUBatching::Budgets::FRAMES_IN_FLIGHT
			: 0;
	Vector<InstanceKey> expired_instances;
	for (const KeyValue<InstanceKey, StableRecord> &entry : instance_indices) {
		if (entry.value.last_used_frame < recycle_before) {
			expired_instances.push_back(entry.key);
		}
	}
	for (const InstanceKey &key : expired_instances) {
		HashMap<InstanceKey, StableRecord, InstanceKey>::Iterator entry = instance_indices.find(key);
		if (entry != instance_indices.end()) {
			free_instance_indices.push_back(entry->value.index);
			instance_indices.remove(entry);
			instance_records_recycled++;
		}
	}
	Vector<MaterialKey> expired_materials;
	for (const KeyValue<MaterialKey, StableRecord> &entry : material_indices) {
		if (entry.value.last_used_frame < recycle_before) {
			expired_materials.push_back(entry.key);
		}
	}
	for (const MaterialKey &key : expired_materials) {
		HashMap<MaterialKey, StableRecord, MaterialKey>::Iterator entry = material_indices.find(key);
		if (entry != material_indices.end()) {
			free_material_indices.push_back(entry->value.index);
			material_indices.remove(entry);
			material_records_recycled++;
		}
	}

	for (int index = 0; index < frame_instance_present.size(); index++) {
		frame_instance_present.write[index] = 0;
	}
	for (int index = 0; index < frame_material_present.size(); index++) {
		frame_material_present.write[index] = 0;
	}
	max_instance_index = 0;
	max_material_index = 0;
	instance_record_count = 0;
	material_record_count = 0;
	instance_records_updated = 0;
	material_records_updated = 0;
	instance_update_ranges = 0;
	material_update_ranges = 0;
	command_count = 0;
	invalid_command_ranges = 0;
	invalid_instance_indices = 0;
	invalid_material_indices = 0;
	frame_material_indices.clear();
}

uint32_t BatchingGPUStorage::write_instance(const InstanceKey &p_key, const GPUBatching::InstanceRecord &p_record) {
	uint32_t index = INVALID_RECORD_INDEX;
	HashMap<InstanceKey, StableRecord, InstanceKey>::Iterator existing = instance_indices.find(p_key);
	if (existing != instance_indices.end()) {
		index = existing->value.index;
		existing->value.last_used_frame = frame_serial;
	} else {
		if (!free_instance_indices.is_empty()) {
			index = free_instance_indices[free_instance_indices.size() - 1];
			free_instance_indices.remove_at(free_instance_indices.size() - 1);
		} else if (next_instance_index < instance_record_limit) {
			index = next_instance_index++;
		} else {
			return INVALID_RECORD_INDEX;
		}
		StableRecord stable;
		stable.index = index;
		stable.last_used_frame = frame_serial;
		instance_indices.insert(p_key, stable);
	}

	if (!frame_instance_present[index]) {
		frame_instance_present.write[index] = 1;
		instance_record_count++;
		max_instance_index = MAX(max_instance_index, index + 1);
	}
	frame_instances.write[index] = p_record;
	const FrameSlot &slot = slots[current_slot];
	if (!slot.cached_instance_valid[index] ||
			memcmp(&slot.cached_instances[index], &p_record,
					sizeof(GPUBatching::InstanceRecord)) != 0) {
		frame_instance_dirty_serial.write[index] = frame_serial;
	}
	return index;
}

uint32_t BatchingGPUStorage::write_material(const MaterialKey &p_key, const GPUBatching::MaterialRecord &p_record) {
	HashMap<MaterialKey, uint32_t, MaterialKey>::ConstIterator frame_material =
			frame_material_indices.find(p_key);
	if (frame_material != frame_material_indices.end()) {
		return frame_material->value;
	}
	uint32_t index = INVALID_RECORD_INDEX;
	HashMap<MaterialKey, StableRecord, MaterialKey>::Iterator existing = material_indices.find(p_key);
	if (existing != material_indices.end()) {
		index = existing->value.index;
		existing->value.last_used_frame = frame_serial;
	} else {
		if (!free_material_indices.is_empty()) {
			index = free_material_indices[free_material_indices.size() - 1];
			free_material_indices.remove_at(free_material_indices.size() - 1);
		} else if (next_material_index < material_record_limit) {
			index = next_material_index++;
		} else {
			return INVALID_RECORD_INDEX;
		}
		StableRecord stable;
		stable.index = index;
		stable.last_used_frame = frame_serial;
		material_indices.insert(p_key, stable);
	}

	if (!frame_material_present[index]) {
		frame_material_present.write[index] = 1;
		material_record_count++;
		max_material_index = MAX(max_material_index, index + 1);
	}
	frame_materials.write[index] = p_record;
	const FrameSlot &slot = slots[current_slot];
	if (!slot.cached_material_valid[index] ||
			memcmp(&slot.cached_materials[index], &p_record,
					sizeof(GPUBatching::MaterialRecord)) != 0) {
		frame_material_dirty_serial.write[index] = frame_serial;
	}
	frame_material_indices.insert(p_key, index);
	return index;
}

uint32_t BatchingGPUStorage::get_frame_material_index(const MaterialKey &p_key) const {
	HashMap<MaterialKey, uint32_t, MaterialKey>::ConstIterator material =
			frame_material_indices.find(p_key);
	return material != frame_material_indices.end()
			? material->value
			: INVALID_RECORD_INDEX;
}

uint32_t BatchingGPUStorage::write_indirect_command(const GPUBatching::IndirectIndexedCommand &p_command) {
	if (command_count >= indirect_command_limit) {
		invalid_command_ranges++;
		return INVALID_RECORD_INDEX;
	}
	const uint32_t index = command_count++;
	frame_commands.write[index] = p_command;
	const FrameSlot &slot = slots[current_slot];
	if (!slot.cached_command_valid[index] ||
			memcmp(&slot.cached_commands[index], &p_command,
					sizeof(GPUBatching::IndirectIndexedCommand)) != 0) {
		frame_command_dirty_serial.write[index] = frame_serial;
	}
	return index;
}

bool BatchingGPUStorage::validate_indices(uint32_t p_instance_index, uint32_t p_material_index) const {
	return p_instance_index != INVALID_RECORD_INDEX &&
			p_material_index != INVALID_RECORD_INDEX &&
			p_instance_index < max_instance_index &&
			p_material_index < max_material_index &&
			frame_instance_present[p_instance_index] != 0 &&
			frame_material_present[p_material_index] != 0;
}

bool BatchingGPUStorage::validate_command_range(uint32_t p_offset, uint32_t p_count, uint32_t p_stride) {
	const uint32_t stride = p_stride == 0 ? sizeof(GPUBatching::IndirectIndexedCommand) : p_stride;
	if (p_count == 0 || stride < sizeof(GPUBatching::IndirectIndexedCommand)) {
		invalid_command_ranges++;
		return false;
	}
	const uint64_t end = uint64_t(p_offset) + uint64_t(p_count) * stride;
	if (end > uint64_t(sizeof(GPUBatching::IndirectIndexedCommand) * MAX_INDIRECT_COMMANDS)) {
		invalid_command_ranges++;
		return false;
	}
	return true;
}

void BatchingGPUStorage::_upload_instance_range(uint32_t p_start, uint32_t p_count) {
	if (p_count == 0) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	FrameSlot &slot = slots.write[current_slot];
	rd->buffer_update(
			slot.instance_buffer,
			p_start * sizeof(GPUBatching::InstanceRecord),
			p_count * sizeof(GPUBatching::InstanceRecord),
			frame_instances.ptr() + p_start);
	instance_records_updated += p_count;
	instance_update_ranges++;
}

void BatchingGPUStorage::_upload_material_range(uint32_t p_start, uint32_t p_count) {
	if (p_count == 0) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	FrameSlot &slot = slots.write[current_slot];
	rd->buffer_update(
			slot.material_buffer,
			p_start * sizeof(GPUBatching::MaterialRecord),
			p_count * sizeof(GPUBatching::MaterialRecord),
			frame_materials.ptr() + p_start);
	material_records_updated += p_count;
	material_update_ranges++;
}

void BatchingGPUStorage::_upload_command_range(uint32_t p_start, uint32_t p_count) {
	if (p_count == 0) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	FrameSlot &slot = slots.write[current_slot];
	rd->buffer_update(
			slot.command_buffer,
			p_start * sizeof(GPUBatching::IndirectIndexedCommand),
			p_count * sizeof(GPUBatching::IndirectIndexedCommand),
			frame_commands.ptr() + p_start);
}

void BatchingGPUStorage::commit() {
	_ensure_resources();
	FrameSlot &slot = slots.write[current_slot];

	uint32_t range_start = 0;
	uint32_t range_count = 0;
	for (uint32_t index = 0; index < max_instance_index; index++) {
		const bool changed =
				frame_instance_dirty_serial[index] == frame_serial;
		if (changed) {
			if (range_count == 0) {
				range_start = index;
			}
			range_count++;
		} else if (range_count > 0) {
			_upload_instance_range(range_start, range_count);
			range_count = 0;
		}
	}
	if (range_count > 0) {
		_upload_instance_range(range_start, range_count);
	}

	range_start = 0;
	range_count = 0;
	for (uint32_t index = 0; index < max_material_index; index++) {
		const bool changed =
				frame_material_dirty_serial[index] == frame_serial;
		if (changed) {
			if (range_count == 0) {
				range_start = index;
			}
			range_count++;
		} else if (range_count > 0) {
			_upload_material_range(range_start, range_count);
			range_count = 0;
		}
	}
	if (range_count > 0) {
		_upload_material_range(range_start, range_count);
	}

	range_start = 0;
	range_count = 0;
	for (uint32_t index = 0; index < command_count; index++) {
		const bool changed =
				frame_command_dirty_serial[index] == frame_serial;
		if (changed) {
			if (range_count == 0) {
				range_start = index;
			}
			range_count++;
		} else if (range_count > 0) {
			_upload_command_range(range_start, range_count);
			range_count = 0;
		}
	}
	if (range_count > 0) {
		_upload_command_range(range_start, range_count);
	}

	for (uint32_t index = 0; index < max_instance_index; index++) {
		if (frame_instance_dirty_serial[index] == frame_serial) {
			slot.cached_instances.write[index] = frame_instances[index];
			slot.cached_instance_valid.write[index] = 1;
		}
	}
	for (uint32_t index = 0; index < max_material_index; index++) {
		if (frame_material_dirty_serial[index] == frame_serial) {
			slot.cached_materials.write[index] = frame_materials[index];
			slot.cached_material_valid.write[index] = 1;
		}
	}
	for (uint32_t index = 0; index < command_count; index++) {
		if (frame_command_dirty_serial[index] == frame_serial) {
			slot.cached_commands.write[index] = frame_commands[index];
			slot.cached_command_valid.write[index] = 1;
		}
	}
}

void BatchingGPUStorage::record_invalid_indices(uint32_t p_instance_index, uint32_t p_material_index) {
	invalid_instance_indices += p_instance_index == INVALID_RECORD_INDEX ? 1 : 0;
	invalid_material_indices += p_material_index == INVALID_RECORD_INDEX ? 1 : 0;
}

void BatchingGPUStorage::release() {
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		for (FrameSlot &slot : slots) {
			if (slot.instance_buffer.is_valid()) {
				rd->free_rid(slot.instance_buffer);
			}
			if (slot.material_buffer.is_valid()) {
				rd->free_rid(slot.material_buffer);
			}
			if (slot.command_buffer.is_valid()) {
				rd->free_rid(slot.command_buffer);
			}
		}
	}
	slots.clear();
	instance_indices.clear();
	material_indices.clear();
	frame_material_indices.clear();
	frame_instance_dirty_serial.clear();
	frame_material_dirty_serial.clear();
	frame_command_dirty_serial.clear();
	free_instance_indices.clear();
	free_material_indices.clear();
	next_instance_index = 0;
	next_material_index = 0;
}

uint32_t BatchingGPUStorage::get_current_slot() const {
	return current_slot;
}

RID BatchingGPUStorage::get_instance_buffer() const {
	return slots[current_slot].instance_buffer;
}

RID BatchingGPUStorage::get_material_buffer() const {
	return slots[current_slot].material_buffer;
}

RID BatchingGPUStorage::get_command_buffer() const {
	return slots[current_slot].command_buffer;
}

uint32_t BatchingGPUStorage::get_command_count() const {
	return command_count;
}

uint32_t BatchingGPUStorage::get_command_capacity() const {
	return indirect_command_limit;
}

uint32_t BatchingGPUStorage::get_invalid_command_ranges() const {
	return invalid_command_ranges;
}

BatchingGPUStorage::Snapshot BatchingGPUStorage::get_snapshot() const {
	Snapshot snapshot;
	snapshot.frame_slot = current_slot;
	snapshot.instance_record_count = instance_record_count;
	snapshot.material_record_count = material_record_count;
	snapshot.instance_records_updated = instance_records_updated;
	snapshot.material_records_updated = material_records_updated;
	snapshot.instance_update_ranges = instance_update_ranges;
	snapshot.material_update_ranges = material_update_ranges;
	snapshot.invalid_instance_indices = invalid_instance_indices;
	snapshot.invalid_material_indices = invalid_material_indices;
	snapshot.stable_instance_keys = instance_indices.size();
	snapshot.stable_material_keys = material_indices.size();
	snapshot.instance_records_recycled = instance_records_recycled;
	snapshot.material_records_recycled = material_records_recycled;
	return snapshot;
}

bool BatchingGPUStorage::run_self_test(String &r_error) {
	BatchingGPUStorage storage;
	GPUBatching::InstanceRecord instance_record = {};
	GPUBatching::MaterialRecord material_record = {};
	InstanceKey instance_key = { 1, 0 };
	MaterialKey material_key;

	auto step = [&](uint32_t p_expected_instance_updates, uint32_t p_expected_material_updates) {
		storage.begin_frame();
		const uint32_t instance_index = storage.write_instance(instance_key, instance_record);
		const uint32_t material_index = storage.write_material(material_key, material_record);
		if (!storage.validate_indices(instance_index, material_index)) {
			r_error = "Self-test generated invalid record indices.";
			return false;
		}
		storage.commit();
		const Snapshot snapshot = storage.get_snapshot();
		if (snapshot.instance_records_updated != p_expected_instance_updates ||
				snapshot.material_records_updated != p_expected_material_updates) {
			r_error = vformat(
					"Unexpected dirty updates: instance=%d material=%d",
					int(snapshot.instance_records_updated),
					int(snapshot.material_records_updated));
			return false;
		}
		return true;
	};

	if (!step(1, 1) ||
			!step(1, 1) ||
			!step(0, 0) ||
			!step(0, 0)) {
		storage.release();
		return false;
	}

	instance_record.transform[0] = 1.0f;
	if (!step(1, 0)) {
		storage.release();
		return false;
	}

	storage.begin_frame();
	const uint32_t instance_index = storage.write_instance(instance_key, instance_record);
	const uint32_t material_index = storage.write_material(material_key, material_record);
	if (storage.validate_indices(INVALID_RECORD_INDEX, material_index) ||
			storage.validate_indices(instance_index, INVALID_RECORD_INDEX) ||
			storage.validate_indices(MAX_INSTANCE_RECORDS, MAX_MATERIAL_RECORDS)) {
		r_error = "Invalid record indices were accepted.";
		storage.release();
		return false;
	}
	if (storage.validate_command_range(0, 1, 0) == false ||
			storage.validate_command_range(0, MAX_INDIRECT_COMMANDS + 1, 0) == true) {
		r_error = "Invalid indirect command range was accepted.";
		storage.release();
		return false;
	}

	storage.release();

	BatchingGPUStorage overflow_storage;
	overflow_storage.material_record_limit = 1;
	overflow_storage.begin_frame();
	MaterialKey first_material;
	first_material.material = RID::from_uint64(1);
	MaterialKey second_material;
	second_material.material = RID::from_uint64(2);
	const uint32_t first_material_index = overflow_storage.write_material(first_material, material_record);
	const uint32_t second_material_index = overflow_storage.write_material(second_material, material_record);
	overflow_storage.record_invalid_indices(0, second_material_index);
	const Snapshot overflow_snapshot = overflow_storage.get_snapshot();
	if (first_material_index == INVALID_RECORD_INDEX ||
			second_material_index != INVALID_RECORD_INDEX ||
			overflow_snapshot.invalid_material_indices != 1) {
		r_error = "Material-record exhaustion was not reported.";
		overflow_storage.release();
		return false;
	}
	overflow_storage.begin_frame();
	overflow_storage.begin_frame();
	overflow_storage.begin_frame();
	const uint32_t recycled_material_index = overflow_storage.write_material(second_material, material_record);
	const Snapshot recycled_snapshot = overflow_storage.get_snapshot();
	if (recycled_material_index != first_material_index ||
			recycled_snapshot.material_records_recycled == 0 ||
			recycled_snapshot.stable_material_keys != 1) {
		r_error = "Inactive material records were not recycled.";
		overflow_storage.release();
		return false;
	}
	overflow_storage.release();
	return true;
}
