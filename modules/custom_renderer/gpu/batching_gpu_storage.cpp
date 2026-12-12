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

#include "gpu/batching_gpu_storage.h"

#include "gpu/gpu_scene_culling.h"
#include "shaders/gpu_scene_command.glsl.gen.h"

#include "core/os/os.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_device_binds.h"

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

void BatchingGPUStorage::frame_begin() {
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

uint32_t BatchingGPUStorage::write_material_forced(const MaterialKey &p_key, const GPUBatching::MaterialRecord &p_record) {
	HashMap<MaterialKey, StableRecord, MaterialKey>::Iterator existing = material_indices.find(p_key);
	if (existing == material_indices.end()) {
		return write_material(p_key, p_record);
	}
	const uint32_t index = existing->value.index;
	existing->value.last_used_frame = frame_serial;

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

void BatchingGPUStorage::frame_end() {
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
		storage.frame_begin();
		const uint32_t instance_index = storage.write_instance(instance_key, instance_record);
		const uint32_t material_index = storage.write_material(material_key, material_record);
		if (!storage.validate_indices(instance_index, material_index)) {
			r_error = "Self-test generated invalid record indices.";
			return false;
		}
		storage.frame_end();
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

	storage.frame_begin();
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
	overflow_storage.frame_begin();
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
	overflow_storage.frame_begin();
	overflow_storage.frame_begin();
	overflow_storage.frame_begin();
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

namespace GPUScene {

GPUSceneStore *active_store = nullptr;
GPUSceneCulling *active_culling = nullptr;

} // namespace GPUScene

GPUSceneStore::GPUSceneStore() {
	capacity = DEFAULT_RECORD_CAPACITY;
}
GPUSceneStore::~GPUSceneStore() {
	release();
}

bool GPUSceneStore::set_capacity(uint32_t p_capacity) {
	if (p_capacity == 0 || p_capacity > MAX_RECORD_CAPACITY) {
		return false;
	}
	if (p_capacity == capacity && resources_ok) {
		return true;
	}
	// Resizing invalidates every record range, so the caller releases the
	// registrations before it changes the capacity.
	release();
	capacity = p_capacity;
	return true;
}

void GPUSceneStore::_resize_cpu_storage() {
	if (uint32_t(records.size()) != capacity) {
		records.resize(capacity);
		record_used.resize(capacity);
		record_used.fill(0);
		free_ranges.clear();
		FreeRange whole;
		whole.first = 0;
		whole.count = capacity;
		free_ranges.push_back(whole);
		next_record_index = 0;
	}
	for (FrameSlot &slot : slots) {
		if (uint32_t(slot.dirty.size()) != capacity) {
			slot.dirty.resize(capacity);
			slot.dirty.fill(0);
			slot.cached_records.resize(capacity);
			slot.cached_valid.resize(capacity);
			slot.cached_valid.fill(0);
		}
	}
}

bool GPUSceneStore::_ensure_resources() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);

	if (slots.is_empty()) {
		slots.resize(MAX(2u, rd->get_frame_delay()));
	}
	_resize_cpu_storage();

	const uint32_t required_bytes = capacity * sizeof(GPUScene::SceneRecord);
	for (FrameSlot &slot : slots) {
		if (slot.buffer.is_null()) {
			slot.buffer = rd->storage_buffer_create(required_bytes);
			if (slot.buffer.is_null()) {
				resources_ok = false;
				return false;
			}
		}
	}

	resources_ok = true;
	return true;
}

bool GPUSceneStore::frame_begin() {
	if (!_ensure_resources()) {
		return false;
	}
	current_slot = frame_serial % slots.size();
	frame_serial++;
	updated_records = 0;
	update_ranges = 0;
	return true;
}

bool GPUSceneStore::allocate_records(uint32_t p_count, uint32_t &r_first_record) {
	r_first_record = INVALID_RECORD_INDEX;
	if (p_count == 0 || !resources_ok) {
		return false;
	}

	for (int index = 0; index < free_ranges.size(); index++) {
		FreeRange &range = free_ranges.write[index];
		if (range.count < p_count) {
			continue;
		}
		r_first_record = range.first;
		range.first += p_count;
		range.count -= p_count;
		if (range.count == 0) {
			free_ranges.remove_at(index);
		}
		for (uint32_t offset = 0; offset < p_count; offset++) {
			record_used.write[r_first_record + offset] = 1;
		}
		next_record_index = MAX(next_record_index, r_first_record + p_count);
		return true;
	}
	return false;
}

void GPUSceneStore::write_record(uint32_t p_index, const GPUScene::SceneRecord &p_record) {
	if (p_index >= capacity || !record_used[p_index]) {
		return;
	}
	records.write[p_index] = p_record;
	// A record can be invisible for many frames, so the write has to reach every
	// slot instead of only the slot that is current.
	for (FrameSlot &slot : slots) {
		slot.dirty.write[p_index] = 1;
	}
}

void GPUSceneStore::_insert_free_range(uint32_t p_first, uint32_t p_count) {
	int insert_at = 0;
	while (insert_at < free_ranges.size() && free_ranges[insert_at].first < p_first) {
		insert_at++;
	}
	if (insert_at > 0) {
		FreeRange &previous = free_ranges.write[insert_at - 1];
		if (previous.first + previous.count == p_first) {
			previous.count += p_count;
			if (insert_at < free_ranges.size() && free_ranges[insert_at].first == p_first + p_count) {
				previous.count += free_ranges[insert_at].count;
				free_ranges.remove_at(insert_at);
			}
			return;
		}
	}
	if (insert_at < free_ranges.size() && free_ranges[insert_at].first == p_first + p_count) {
		FreeRange &next = free_ranges.write[insert_at];
		next.first = p_first;
		next.count += p_count;
		return;
	}
	FreeRange range;
	range.first = p_first;
	range.count = p_count;
	free_ranges.insert(insert_at, range);
}

void GPUSceneStore::free_records(uint32_t p_first_record, uint32_t p_count) {
	if (p_count == 0 || p_first_record == INVALID_RECORD_INDEX || !resources_ok) {
		return;
	}
	if (p_first_record + p_count > capacity) {
		return;
	}
	// A registration that outlived a store release refers to a range that no
	// longer exists; releasing it must not corrupt the free list.
	if (!record_used[p_first_record] || !record_used[p_first_record + p_count - 1]) {
		return;
	}
	for (uint32_t offset = 0; offset < p_count; offset++) {
		record_used.write[p_first_record + offset] = 0;
	}
	// The slot buffers keep stale bytes until the next registration writes the
	// range again. That is safe because no command refers to a freed record.
	_insert_free_range(p_first_record, p_count);
}

void GPUSceneStore::_upload_dirty_ranges() {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd || !resources_ok || slots.is_empty()) {
		return;
	}

	FrameSlot &slot = slots.write[current_slot];
	uint32_t range_start = INVALID_RECORD_INDEX;
	uint32_t range_count = 0;
	auto flush_range = [&]() {
		if (range_count == 0) {
			return;
		}
		const uint32_t offset = range_start * sizeof(GPUScene::SceneRecord);
		const uint32_t size = range_count * sizeof(GPUScene::SceneRecord);
		rd->buffer_update(slot.buffer, offset, size, records.ptr() + range_start);
		for (uint32_t index = range_start; index < range_start + range_count; index++) {
			slot.cached_records.write[index] = records[index];
			slot.cached_valid.write[index] = 1;
			slot.dirty.write[index] = 0;
		}
		updated_records += range_count;
		update_ranges++;
		range_start = INVALID_RECORD_INDEX;
		range_count = 0;
	};

	for (uint32_t index = 0; index < capacity; index++) {
		bool changed = false;
		if (slot.dirty[index]) {
			changed = !slot.cached_valid[index] ||
					memcmp(&slot.cached_records[index], &records[index],
							sizeof(GPUScene::SceneRecord)) != 0;
			if (!changed) {
				// The record returned to the content this slot already holds.
				slot.dirty.write[index] = 0;
			}
		}
		if (changed) {
			if (range_count == 0) {
				range_start = index;
			}
			range_count++;
		} else {
			flush_range();
		}
	}
	flush_range();
}

bool GPUSceneStore::frame_end() {
	if (!resources_ok) {
		return false;
	}
	_upload_dirty_ranges();
	return true;
}

void GPUSceneStore::_free_buffers() {
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		for (FrameSlot &slot : slots) {
			if (slot.buffer.is_valid()) {
				rd->free_rid(slot.buffer);
			}
		}
	}
	slots.clear();
}

void GPUSceneStore::release() {
	registrations = Registrations();
	_free_buffers();
	records.clear();
	record_used.clear();
	free_ranges.clear();
	capacity = DEFAULT_RECORD_CAPACITY;
	next_record_index = 0;
	current_slot = 0;
	frame_serial = 0;
	updated_records = 0;
	update_ranges = 0;
	resources_ok = false;
}

RID GPUSceneStore::get_record_buffer() const {
	if (!resources_ok || current_slot >= uint32_t(slots.size())) {
		return RID();
	}
	return slots[current_slot].buffer;
}

const GPUScene::SceneRecord *GPUSceneStore::get_record(uint32_t p_index) const {
	if (p_index >= capacity || p_index >= uint32_t(records.size())) {
		return nullptr;
	}
	return &records[p_index];
}

bool GPUSceneStore::is_record_allocated(uint32_t p_index) const {
	return p_index < capacity && p_index < uint32_t(record_used.size()) &&
			record_used[p_index] != 0;
}

uint64_t GPUSceneStore::get_buffer_bytes() const {
	return uint64_t(slots.size()) * capacity * sizeof(GPUScene::SceneRecord);
}

GPUSceneStore::Snapshot GPUSceneStore::get_snapshot() const {
	Snapshot snapshot;
	uint32_t free_records = 0;
	for (const FreeRange &range : free_ranges) {
		free_records += range.count;
	}
	snapshot.frame_slot = current_slot;
	snapshot.capacity = capacity;
	snapshot.active_records = capacity - free_records;
	snapshot.free_records = free_records;
	snapshot.free_ranges = free_ranges.size();
	snapshot.updated_records = updated_records;
	snapshot.update_ranges = update_ranges;
	snapshot.buffer_bytes = get_buffer_bytes();
	return snapshot;
}

bool GPUSceneStore::run_self_test(String &r_error) {
	GPUSceneStore store;
	if (!store.set_capacity(8)) {
		r_error = "Scene store rejected its initial capacity.";
		return false;
	}
	if (!store.frame_begin()) {
		r_error = "Scene store did not create its frame slots.";
		return false;
	}

	uint32_t first_record = INVALID_RECORD_INDEX;
	uint32_t second_record = INVALID_RECORD_INDEX;
	if (!store.allocate_records(2, first_record) || first_record != 0 ||
			!store.allocate_records(2, second_record) || second_record != 2) {
		r_error = "Contiguous scene record ranges were not allocated in order.";
		store.release();
		return false;
	}

	GPUScene::SceneRecord record;
	memset(&record, 0, sizeof(record));
	record.index_count = 3;
	record.first_index = 30;
	record.geometry_page = 1;
	record.cull_class = GPUScene::CULL_CLASS_BACK;
	store.write_record(0, record);
	store.write_record(1, record);
	if (!store.frame_end()) {
		r_error = "Initial scene record upload failed.";
		store.release();
		return false;
	}
	GPUSceneStore::Snapshot snapshot = store.get_snapshot();
	if (snapshot.active_records != 4 || snapshot.updated_records != 2 ||
			snapshot.update_ranges != 1 || store.get_record_buffer().is_null()) {
		r_error = "Initial scene record upload accounting is inconsistent.";
		store.release();
		return false;
	}

	// Every slot must receive the records that were written in the first frame.
	const uint32_t slot_count = uint32_t(store.slots.size());
	if (slot_count < 2) {
		r_error = "Scene store did not create more than one frame slot.";
		store.release();
		return false;
	}
	for (uint32_t slot = 1; slot < slot_count; slot++) {
		if (!store.frame_begin()) {
			r_error = "Scene store could not begin a frame for the next slot.";
			store.release();
			return false;
		}
		store.frame_end();
		if (store.get_snapshot().updated_records != 2) {
			r_error = "A scene record written before a slot was current did not reach it.";
			store.release();
			return false;
		}
	}

	// A record written while another slot is current must reach every slot.
	record.index_count = 4;
	store.write_record(1, record);
	if (!store.frame_begin()) {
		r_error = "Scene store could not begin a frame after the record change.";
		store.release();
		return false;
	}
	store.frame_end();
	if (store.get_snapshot().updated_records != 1) {
		r_error = vformat("A changed scene record was not uploaded exactly once (%d, slot %d).",
				int(store.get_snapshot().updated_records),
				int(store.get_snapshot().frame_slot));
		store.release();
		return false;
	}
	for (uint32_t slot = 1; slot < slot_count; slot++) {
		if (!store.frame_begin()) {
			r_error = "Scene store could not begin a frame for the next slot.";
			store.release();
			return false;
		}
		store.frame_end();
		if (store.get_snapshot().updated_records != 1) {
			r_error = "A scene record write was not retained for every slot.";
			store.release();
			return false;
		}
	}

	// A freed range must be reused by the next registration.
	store.free_records(second_record, 2);
	if (store.get_snapshot().active_records != 2) {
		r_error = "Scene records were not released.";
		store.release();
		return false;
	}
	uint32_t reused_record = INVALID_RECORD_INDEX;
	if (!store.allocate_records(2, reused_record) || reused_record != second_record) {
		r_error = "A freed scene record range was not reused.";
		store.release();
		return false;
	}
	if (store.allocate_records(6, reused_record)) {
		r_error = "Scene store allocated more records than its capacity.";
		store.release();
		return false;
	}

	store.release();
	return true;
}

GPUSceneCulling::GPUSceneCulling() {
}

GPUSceneCulling::~GPUSceneCulling() {
	release();
}

bool GPUSceneCulling::_initialize() {
	if (initialized) {
		return true;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (!rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_COUNT)) {
		return false;
	}

	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	String source = gpu_scene_command_shader_glsl;
	if (mesh_commands) {
		source = source.replace("#VERSION_DEFINES", "#define CR_MESH_SCENE 1");
	}
	const Error error = shader_file->parse_versions_from_text(source);
	if (error != OK) {
		shader_file->print_errors("GPUSceneCulling");
		return false;
	}
	shader = rd->shader_create_from_spirv(
			shader_file->get_spirv_stages(), "GPUSceneCulling");
	ERR_FAIL_COND_V(shader.is_null(), false);
	pipeline = rd->compute_pipeline_create(shader);
	ERR_FAIL_COND_V(pipeline.is_null(), false);

	initialized = true;
	return true;
}

bool GPUSceneCulling::set_record_capacity(uint32_t p_capacity) {
	if (p_capacity == 0 || p_capacity > GPUSceneStore::MAX_RECORD_CAPACITY) {
		return false;
	}
	if (p_capacity == record_capacity && !slots.is_empty()) {
		return true;
	}
	record_capacity = p_capacity;
	// The buffers of every slot are rebuilt on the next frame.
	_free_slot_buffers();
	return true;
}

void GPUSceneCulling::_ensure_group_storage() {
	if (uint32_t(group_record_counts.size()) != group_count) {
		const uint32_t previous_groups = group_record_counts.size();
		group_record_counts.resize(group_count);
		// Vector::resize leaves new elements uninitialized.
		for (uint32_t group = previous_groups; group < group_count; group++) {
			group_record_counts.write[group] = 0;
		}
	}
	if (uint32_t(group_offsets.size()) != group_count) {
		group_offsets.resize(group_count);
	}
}

bool GPUSceneCulling::set_page_count(uint32_t p_page_count) {
	if (p_page_count == 0) {
		return false;
	}
	const uint32_t new_group_count = MAX(
			p_page_count * GPUScene::CULL_CLASS_COUNT, required_groups);
	if (new_group_count == group_count && !slots.is_empty()) {
		return true;
	}
	page_count = MAX(page_count, p_page_count);
	group_count = new_group_count;
	_ensure_group_storage();
	// The count and group buffers are sized by the page count.
	_free_slot_buffers();
	return true;
}

void GPUSceneCulling::add_group_records(uint32_t p_group, uint32_t p_count) {
	if (p_count == 0) {
		return;
	}
	if (p_group >= group_count) {
		// A geometry page can be created during the scan, after the frame sized
		// its group storage. Grow instead of dropping the count: a dropped count
		// leaves the group with no capacity and its surfaces are never drawn.
		required_groups = MAX(required_groups, p_group + 1);
		const uint32_t pages =
				MAX(page_count, p_group / GPUScene::CULL_CLASS_COUNT + 1);
		if (!set_page_count(pages) || p_group >= group_count) {
			dropped_group_counts++;
			return;
		}
	}
	group_record_counts.write[p_group] += p_count;
}

void GPUSceneCulling::remove_group_records(uint32_t p_group, uint32_t p_count) {
	if (p_group >= uint32_t(group_record_counts.size()) || p_count == 0) {
		dropped_group_counts++;
		return;
	}
	uint32_t &count = group_record_counts.write[p_group];
	if (count < p_count) {
		group_underflow_count++;
		count = 0;
		return;
	}
	count -= p_count;
}

void GPUSceneCulling::clear_group_records() {
	for (uint32_t group = 0; group < uint32_t(group_record_counts.size()); group++) {
		group_record_counts.write[group] = 0;
	}
	registered_records = 0;
	table_built = false;
}

void GPUSceneCulling::_free_slot_buffers() {
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		for (FrameSlot &slot : slots) {
			const RID resources[6] = {
				slot.uniform_set,
				slot.mesh_records,
				slot.group_buffer,
				slot.count_buffer,
				slot.command_buffer,
				slot.entry_buffer,
			};
			for (const RID &resource : resources) {
				if (resource.is_valid()) {
					rd->free_rid(resource);
				}
			}
		}
	}
	slots.clear();
}

bool GPUSceneCulling::_ensure_buffers() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (record_capacity == 0 || group_count == 0) {
		return false;
	}
	if (!slots.is_empty()) {
		return true;
	}

	slots.resize(MAX(2u, rd->get_frame_delay()));
	const uint64_t command_bytes = uint64_t(record_capacity) *
			sizeof(GPUBatching::IndirectIndexedCommand);
	if (command_bytes > UINT32_MAX) {
		slots.clear();
		return false;
	}
	for (FrameSlot &slot : slots) {
		slot.entry_buffer = rd->storage_buffer_create(
				record_capacity * sizeof(GPUScene::VisibleInstance));
		slot.command_buffer = rd->storage_buffer_create(
				uint32_t(command_bytes), {},
				RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		slot.count_buffer = rd->storage_buffer_create(
				group_count * sizeof(uint32_t), {},
				RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		slot.group_buffer = rd->storage_buffer_create(
				group_count * sizeof(uint32_t) * 2);
		if (mesh_commands) {
			slot.mesh_records = rd->storage_buffer_create(record_capacity * sizeof(uint32_t));
		}
		if ((mesh_commands && slot.mesh_records.is_null()) || slot.entry_buffer.is_null() || slot.command_buffer.is_null() ||
				slot.count_buffer.is_null() || slot.group_buffer.is_null()) {
			_free_slot_buffers();
			return false;
		}
		slot.zero_counts.resize(group_count);
		slot.zero_counts.fill(0);
	}
	return true;
}

RID GPUSceneCulling::_get_uniform_set(RID p_record_buffer) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	if (p_record_buffer.is_null() || current_slot >= uint32_t(slots.size())) {
		return RID();
	}

	FrameSlot &slot = slots.write[current_slot];
	if (slot.uniform_set.is_valid() && slot.uniform_record_buffer == p_record_buffer &&
			rd->uniform_set_is_valid(slot.uniform_set)) {
		return slot.uniform_set;
	}
	if (slot.uniform_set.is_valid() && rd->uniform_set_is_valid(slot.uniform_set)) {
		rd->free_rid(slot.uniform_set);
	}

	const RID buffer_ids[6] = {
		p_record_buffer,
		slot.entry_buffer,
		slot.command_buffer,
		slot.count_buffer,
		slot.group_buffer,
		slot.mesh_records,
	};
	Vector<RenderingDevice::Uniform> uniforms;
	for (uint32_t binding = 0; binding < (mesh_commands ? 6u : 5u); binding++) {
		RenderingDevice::Uniform uniform;
		uniform.uniform_type = RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER;
		uniform.binding = binding;
		uniform.append_id(buffer_ids[binding]);
		uniforms.push_back(uniform);
	}
	slot.uniform_set = rd->uniform_set_create(uniforms, shader, 0);
	slot.uniform_record_buffer = slot.uniform_set.is_valid() ? p_record_buffer : RID();
	return slot.uniform_set;
}

bool GPUSceneCulling::frame_begin() {
	if (!_initialize()) {
		return false;
	}
	if (!_ensure_buffers()) {
		return false;
	}
	current_slot = frame_serial % slots.size();
	frame_serial++;
	table_built = false;
	dispatched_workgroups = 0;
	return true;
}

bool GPUSceneCulling::build_group_table() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (!initialized || !_ensure_buffers() || group_count == 0 ||
			current_slot >= uint32_t(slots.size())) {
		return false;
	}

	FrameSlot &slot = slots.write[current_slot];
	slot.group_table.resize(group_count * 2);
	uint32_t offset = 0;
	uint32_t total = 0;
	for (uint32_t group = 0; group < group_count; group++) {
		const uint32_t count = group_record_counts[group];
		slot.group_table.write[group * 2] = offset;
		slot.group_table.write[group * 2 + 1] = count;
		offset += count;
		total += count;
	}
	if (offset > record_capacity) {
		return false;
	}
	registered_records = total;
	rd->buffer_update(slot.group_buffer, 0,
			group_count * sizeof(uint32_t) * 2, slot.group_table.ptr());
	rd->buffer_update(slot.count_buffer, 0,
			group_count * sizeof(uint32_t), slot.zero_counts.ptr());
	table_built = true;
	return true;
}

bool GPUSceneCulling::cull(RID p_record_buffer, Span<GPUScene::VisibleInstance> p_entries) {
	const RID set = prepare_cull(p_record_buffer, p_entries);
	if (!set.is_valid()) {
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	const RD::ComputeListID list = rd->compute_list_begin();
	if (list == RD::INVALID_ID) {
		return false;
	}
	record_cull(list, set, p_entries.size());
	rd->compute_list_end();
	return true;
}

RID GPUSceneCulling::prepare_cull(RID p_record_buffer, Span<GPUScene::VisibleInstance> p_entries) {
	if (!initialized || !table_built || p_record_buffer.is_null() ||
			p_entries.is_empty() || current_slot >= uint32_t(slots.size()) ||
			p_entries.size() > record_capacity) {
		return RID();
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	rd->buffer_update(slots[current_slot].entry_buffer, 0,
			p_entries.size() * sizeof(GPUScene::VisibleInstance), p_entries.ptr());
	return _get_uniform_set(p_record_buffer);
}

void GPUSceneCulling::record_cull(RD::ComputeListID p_list, RID p_set, uint32_t p_entry_count) {
	RenderingDevice *rd = RD::get_singleton();
	PushConstant push_constant;
	push_constant.entry_count = p_entry_count;
	push_constant.cull_class_count = GPUScene::CULL_CLASS_COUNT;
	const uint32_t workgroups = (p_entry_count + WORKGROUP_SIZE - 1) / WORKGROUP_SIZE;
	rd->compute_list_bind_compute_pipeline(p_list, pipeline);
	rd->compute_list_bind_uniform_set(p_list, p_set, 0);
	rd->compute_list_set_push_constant(p_list, &push_constant, sizeof(PushConstant));
	rd->compute_list_dispatch(p_list, workgroups, 1, 1);
	dispatched_workgroups = workgroups;
}

void GPUSceneCulling::_release() {
	_free_slot_buffers();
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
}

void GPUSceneCulling::release() {
	_release();
	group_record_counts.clear();
	group_offsets.clear();
	page_count = 0;
	group_count = 0;
	current_slot = 0;
	frame_serial = 0;
	record_capacity = 0;
	registered_records = 0;
	required_groups = 0;
	dropped_group_counts = 0;
	group_underflow_count = 0;
	dispatched_workgroups = 0;
	initialized = false;
	table_built = false;
}

RID GPUSceneCulling::get_entry_buffer() const {
	if (current_slot >= uint32_t(slots.size())) {
		return RID();
	}
	return slots[current_slot].entry_buffer;
}

RID GPUSceneCulling::get_command_buffer() const {
	if (current_slot >= uint32_t(slots.size())) {
		return RID();
	}
	return slots[current_slot].command_buffer;
}

RID GPUSceneCulling::get_count_buffer() const {
	if (current_slot >= uint32_t(slots.size())) {
		return RID();
	}
	return slots[current_slot].count_buffer;
}

RID GPUSceneCulling::get_group_buffer() const {
	if (current_slot >= uint32_t(slots.size())) {
		return RID();
	}
	return slots[current_slot].group_buffer;
}

uint32_t GPUSceneCulling::get_group_offset(uint32_t p_group) const {
	if (current_slot >= uint32_t(slots.size()) ||
			p_group >= group_count ||
			current_slot >= uint32_t(slots.size()) ||
			slots[current_slot].group_table.size() < int(group_count * 2)) {
		return 0;
	}
	return slots[current_slot].group_table[p_group * 2];
}

uint32_t GPUSceneCulling::get_group_capacity(uint32_t p_group) const {
	if (current_slot >= uint32_t(slots.size()) ||
			p_group >= group_count ||
			slots[current_slot].group_table.size() < int(group_count * 2)) {
		return 0;
	}
	return slots[current_slot].group_table[p_group * 2 + 1];
}

uint32_t GPUSceneCulling::get_group_count_sum() const {
	uint32_t sum = 0;
	for (const uint32_t count : group_record_counts) {
		sum += count;
	}
	return sum;
}

GPUSceneCulling::Snapshot GPUSceneCulling::get_snapshot() const {
	Snapshot snapshot;
	snapshot.frame_slot = current_slot;
	snapshot.page_count = page_count;
	snapshot.group_count = group_count;
	snapshot.entry_count = 0;
	snapshot.registered_records = registered_records;
	snapshot.command_bytes = record_capacity *
			sizeof(GPUBatching::IndirectIndexedCommand);
	snapshot.dispatched_workgroups = dispatched_workgroups;
	return snapshot;
}

bool GPUSceneCulling::run_self_test(String &r_error) {
	GPUSceneStore store;
	if (!store.set_capacity(8) || !store.frame_begin()) {
		r_error = "Scene store was not available for the culling self-test.";
		return false;
	}
	uint32_t first_record = GPUSceneStore::INVALID_RECORD_INDEX;
	uint32_t third_record = GPUSceneStore::INVALID_RECORD_INDEX;
	if (!store.allocate_records(2, first_record) || first_record != 0 ||
			!store.allocate_records(1, third_record) || third_record != 2) {
		r_error = "Scene record allocation failed for the culling self-test.";
		store.release();
		return false;
	}

	GPUScene::SceneRecord records[3];
	memset(records, 0, sizeof(records));
	records[0].index_count = 3;
	records[0].first_index = 30;
	records[0].geometry_page = 0;
	records[0].cull_class = GPUScene::CULL_CLASS_BACK;
	records[1].index_count = 5;
	records[1].first_index = 50;
	records[1].geometry_page = 0;
	records[1].cull_class = GPUScene::CULL_CLASS_FRONT;
	records[2].index_count = 7;
	records[2].first_index = 70;
	records[2].geometry_page = 1;
	records[2].cull_class = GPUScene::CULL_CLASS_BACK;
	for (uint32_t index = 0; index < 3; index++) {
		store.write_record(index, records[index]);
	}
	if (!store.frame_end()) {
		r_error = "Scene record upload failed for the culling self-test.";
		store.release();
		return false;
	}

	GPUSceneCulling culling;
	if (!culling.set_record_capacity(8) || !culling.set_page_count(2)) {
		r_error = "Scene culling rejected its capacities.";
		store.release();
		return false;
	}
	culling.add_group_records(0, 1);
	culling.add_group_records(1, 1);
	culling.add_group_records(1 * GPUScene::CULL_CLASS_COUNT, 1);

	// A dispatch without a group table must fail before it touches the device.
	if (culling.cull(store.get_record_buffer(), Vector<GPUScene::VisibleInstance>())) {
		r_error = "Scene culling dispatched without a group table.";
		culling.release();
		store.release();
		return false;
	}
	if (!culling.frame_begin()) {
		r_error = "Scene culling did not create its buffers.";
		culling.release();
		store.release();
		return false;
	}
	if (culling.cull(store.get_record_buffer(),
				Vector<GPUScene::VisibleInstance>())) {
		r_error = "Scene culling dispatched before the group table was built.";
		culling.release();
		store.release();
		return false;
	}
	if (!culling.build_group_table()) {
		r_error = "Scene culling did not build its group table.";
		culling.release();
		store.release();
		return false;
	}

	const uint32_t group_count = culling.get_group_count();
	if (group_count != 2 * GPUScene::CULL_CLASS_COUNT) {
		r_error = "Scene culling group count does not match the page count.";
		culling.release();
		store.release();
		return false;
	}
	// Ranges must not overlap and must stay inside the command buffer.
	uint32_t expected_offset = 0;
	for (uint32_t group = 0; group < group_count; group++) {
		const uint32_t offset = culling.get_group_offset(group);
		const uint32_t capacity = culling.get_group_capacity(group);
		if (offset != expected_offset || offset + capacity > 8) {
			r_error = "Scene culling group ranges overlap or exceed the command buffer.";
			culling.release();
			store.release();
			return false;
		}
		expected_offset += capacity;
	}
	if (expected_offset != 3 || culling.get_registered_records() != 3) {
		r_error = "Scene culling group capacities do not cover the registered records.";
		culling.release();
		store.release();
		return false;
	}

	Vector<GPUScene::VisibleInstance> entries;
	GPUScene::VisibleInstance first_entry;
	first_entry.first_record = 0;
	first_entry.record_count = 2;
	GPUScene::VisibleInstance second_entry;
	second_entry.first_record = 2;
	second_entry.record_count = 1;
	GPUScene::VisibleInstance empty_entry;
	empty_entry.first_record = 3;
	empty_entry.record_count = 0;
	entries.push_back(first_entry);
	entries.push_back(second_entry);
	entries.push_back(empty_entry);
	if (!culling.cull(store.get_record_buffer(), entries)) {
		r_error = "Scene culling did not dispatch.";
		culling.release();
		store.release();
		return false;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	const Vector<uint8_t> count_data = rd->buffer_get_data(
			culling.get_count_buffer(), 0, group_count * sizeof(uint32_t));
	if (uint32_t(count_data.size()) < group_count * sizeof(uint32_t)) {
		r_error = "Scene culling draw counts could not be read back.";
		culling.release();
		store.release();
		return false;
	}
	const uint32_t *counts = reinterpret_cast<const uint32_t *>(count_data.ptr());
	for (uint32_t group = 0; group < group_count; group++) {
		const uint32_t expected = culling.get_group_capacity(group);
		if (counts[group] != expected) {
			r_error = "Scene culling wrote a draw count that does not match its group capacity.";
			culling.release();
			store.release();
			return false;
		}
	}

	const Vector<uint8_t> command_data = rd->buffer_get_data(
			culling.get_command_buffer(), 0,
			3 * sizeof(GPUBatching::IndirectIndexedCommand));
	if (uint32_t(command_data.size()) <
			3 * sizeof(GPUBatching::IndirectIndexedCommand)) {
		r_error = "Scene culling commands could not be read back.";
		culling.release();
		store.release();
		return false;
	}
	const uint32_t *commands = reinterpret_cast<const uint32_t *>(command_data.ptr());
	// One command per expanded record, as a set.
	bool seen[3] = { false, false, false };
	for (uint32_t command = 0; command < 3; command++) {
		const uint32_t *values = commands + command * 5;
		const uint32_t record_index = values[4];
		if (values[1] != 1 || record_index >= 3 || seen[record_index]) {
			r_error = "Scene culling did not write exactly one command per record.";
			culling.release();
			store.release();
			return false;
		}
		seen[record_index] = true;
		if (values[0] != records[record_index].index_count ||
				values[2] != records[record_index].first_index) {
			r_error = "Scene culling wrote a command with the wrong geometry range.";
			culling.release();
			store.release();
			return false;
		}
	}

	// Adding a geometry page must resize the counters and the table, never the
	// command buffer.
	const uint32_t command_bytes = culling.get_snapshot().command_bytes;
	if (!culling.set_page_count(4) ||
			culling.get_group_count() != 4 * GPUScene::CULL_CLASS_COUNT ||
			culling.get_snapshot().command_bytes != command_bytes) {
		r_error = "Adding a geometry page resized the command buffer.";
		culling.release();
		store.release();
		return false;
	}

	// A group beyond the current page count must extend the storage instead of
	// dropping its count.
	const uint32_t groups_before = culling.get_group_count();
	const uint32_t beyond_group = groups_before + 4;
	culling.add_group_records(beyond_group, 2);
	if (culling.get_group_count() <= beyond_group ||
			culling.get_dropped_group_counts() != 0 ||
			culling.get_group_count_sum() != 5) {
		r_error = "A group count beyond the page count was dropped.";
		culling.release();
		store.release();
		return false;
	}
	culling.remove_group_records(beyond_group, 5);
	if (culling.get_group_underflow_count() == 0 ||
			culling.get_group_count_sum() != 3) {
		r_error = "A group count below zero was not reported.";
		culling.release();
		store.release();
		return false;
	}

	culling.release();
	store.release();
	return true;
}


