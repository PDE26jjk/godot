/**************************************************************************/
/*  gpu_shadow_caster_store.cpp                                           */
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

#include "shadow/gpu_shadow_caster_store.h"

#include "shadow/gpu_shadow_culling.h"
#include "shaders/gpu_shadow_caster_cull.glsl.gen.h"

#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_device_binds.h"

#include <cstring>

GPUShadowCasterStore::GPUShadowCasterStore() {
	capacity = DEFAULT_RECORD_CAPACITY;
}

GPUShadowCasterStore::~GPUShadowCasterStore() {
	release();
}

void GPUShadowCasterStore::_resize_cpu_storage() {
	if (uint32_t(records.size()) != capacity) {
		records.resize(capacity);
		frame_dirty.resize(capacity);
		frame_used.resize(capacity);
		record_key_slots.resize(capacity);
		record_last_used_frames.resize(capacity);
		frame_dirty.fill(0);
		frame_used.fill(0);
		record_key_slots.fill(CasterKey());
		record_last_used_frames.fill(0);
	}
}

bool GPUShadowCasterStore::_ensure_resources() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);

	if (frame_delay == 0) {
		frame_delay = MAX(2U, rd->get_frame_delay());
	}
	if (slots.is_empty()) {
		slots.resize(frame_delay);
	}
	_resize_cpu_storage();

	const uint32_t required_bytes = capacity * sizeof(GPUShadow::CasterRecord);
	for (FrameSlot &slot : slots) {
		if (slot.buffer.is_null()) {
			slot.buffer = rd->storage_buffer_create(required_bytes);
			if (slot.buffer.is_null()) {
				resources_ok = false;
				return false;
			}
		}
		if (slot.cached_records.is_empty()) {
			slot.cached_records.resize(capacity);
			slot.cached_valid.resize(capacity);
			slot.cached_valid.fill(0);
		}
	}

	resources_ok = true;
	return true;
}

void GPUShadowCasterStore::_expire_unused_records() {
	Vector<uint32_t> expired_indices;
	for (uint32_t index = 0; index < next_record_index; index++) {
		if (record_last_used_frames[index] + frame_delay < frame_serial) {
			expired_indices.push_back(index);
		}
	}
	for (uint32_t index : expired_indices) {
		const CasterKey key = record_key_slots[index];
		HashMap<CasterKey, StableRecord, CasterKey>::Iterator entry =
				stable_indices.find(key);
		if (entry == stable_indices.end()) {
			continue;
		}
		free_indices.push_back(index);
		record_key_slots.write[index] = CasterKey();
		record_last_used_frames.write[index] = 0;
		stable_indices.remove(entry);
		recycled_records++;
		// A recycled slot may be handed to another caster, so the content a
		// consumer derived from it is gone.
		write_revision++;
	}
}

bool GPUShadowCasterStore::begin_frame() {
	if (!_ensure_resources()) {
		return false;
	}

	current_slot = frame_serial % slots.size();
	frame_serial++;
	updated_records = 0;
	update_ranges = 0;
	recycled_records = 0;
	frame_dirty.fill(0);
	frame_used.fill(0);
	_expire_unused_records();
	return true;
}

uint32_t GPUShadowCasterStore::write_caster(
		const CasterKey &p_key,
		const GPUShadow::CasterRecord &p_record) {
	ERR_FAIL_COND_V(!resources_ok, INVALID_RECORD_INDEX);

	uint32_t index = INVALID_RECORD_INDEX;
	HashMap<CasterKey, StableRecord, CasterKey>::Iterator existing =
			stable_indices.find(p_key);
	if (existing != stable_indices.end()) {
		index = existing->value.index;
	} else {
		if (!free_indices.is_empty()) {
			index = free_indices[free_indices.size() - 1];
			free_indices.remove_at(free_indices.size() - 1);
		} else if (next_record_index < capacity) {
			index = next_record_index++;
		} else {
			return INVALID_RECORD_INDEX;
		}

		StableRecord stable;
		stable.index = index;
		stable.generation = frame_serial == 0 ? 1 : uint32_t(frame_serial);
		stable_indices.insert(p_key, stable);
		record_key_slots.write[index] = p_key;
	}
	record_last_used_frames.write[index] = frame_serial;

	GPUShadow::CasterRecord record = p_record;
	record.record_index = index;
	// The revision rises only for content that actually changed. The revisions
	// the renderer fills in every write are masked out of the comparison so a
	// rewrite of the same caster does not count as a change.
	if (records[index].transform[0] != record.transform[0] ||
			memcmp(records[index].transform, record.transform,
					sizeof(record.transform)) != 0 ||
			memcmp(records[index].bounds_center, record.bounds_center,
					sizeof(record.bounds_center)) != 0 ||
			memcmp(records[index].bounds_extent, record.bounds_extent,
					sizeof(record.bounds_extent)) != 0 ||
			records[index].layer_mask != record.layer_mask ||
			records[index].geometry_page != record.geometry_page ||
			records[index].first_index != record.first_index ||
			records[index].index_count != record.index_count ||
			records[index].pipeline_class != record.pipeline_class ||
			records[index].cull_mode != record.cull_mode ||
			records[index].flags != record.flags) {
		write_revision++;
	}
	records.write[index] = record;
	frame_used.write[index] = 1;
	if (!frame_dirty[index]) {
		frame_dirty.write[index] = 1;
	}
	return index;
}

void GPUShadowCasterStore::touch_caster(uint32_t p_index) {
	if (p_index < next_record_index) {
		frame_used.write[p_index] = 1;
	}
	if (p_index >= uint32_t(record_key_slots.size())) {
		return;
	}
	record_last_used_frames.write[p_index] = frame_serial;
}

void GPUShadowCasterStore::_upload_dirty_ranges() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	if (slots.is_empty() || capacity == 0) {
		return;
	}

	FrameSlot &slot = slots.write[current_slot];
	uint32_t range_start = INVALID_RECORD_INDEX;
	uint32_t range_count = 0;
	auto flush_range = [&]() {
		if (range_count == 0) {
			return;
		}
		const uint32_t offset = range_start * sizeof(GPUShadow::CasterRecord);
		const uint32_t size = range_count * sizeof(GPUShadow::CasterRecord);
		rd->buffer_update(slot.buffer, offset, size, records.ptr() + range_start);
		for (uint32_t index = range_start; index < range_start + range_count; index++) {
			slot.cached_records.write[index] = records[index];
			slot.cached_valid.write[index] = 1;
		}
		updated_records += range_count;
		update_ranges++;
		range_start = INVALID_RECORD_INDEX;
		range_count = 0;
	};

	for (uint32_t index = 0; index < next_record_index; index++) {
		const bool changed = frame_used[index] != 0 &&
				(!slot.cached_valid[index] ||
						memcmp(&slot.cached_records[index],
								&records[index],
								sizeof(GPUShadow::CasterRecord)) != 0);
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

bool GPUShadowCasterStore::commit() {
	if (!resources_ok) {
		return false;
	}
	_upload_dirty_ranges();
	return true;
}

void GPUShadowCasterStore::_free_buffers() {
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

void GPUShadowCasterStore::release() {
	_free_buffers();
	records.clear();
	frame_dirty.clear();
	frame_used.clear();
	stable_indices.clear();
	record_key_slots.clear();
	record_last_used_frames.clear();
	free_indices.clear();
	capacity = DEFAULT_RECORD_CAPACITY;
	next_record_index = 0;
	current_slot = 0;
	frame_serial = 0;
	frame_delay = 0;
	updated_records = 0;
	update_ranges = 0;
	recycled_records = 0;
	resources_ok = false;
}

RID GPUShadowCasterStore::get_record_buffer() const {
	if (!resources_ok || current_slot >= uint32_t(slots.size())) {
		return RID();
	}
	return slots[current_slot].buffer;
}

const GPUShadow::CasterRecord *GPUShadowCasterStore::get_record(uint32_t p_index) const {
	if (p_index >= next_record_index) {
		return nullptr;
	}
	return &records[p_index];
}

bool GPUShadowCasterStore::is_record_current(
		uint32_t p_index,
		const CasterKey &p_key) const {
	return p_index < next_record_index &&
			p_index < uint32_t(record_key_slots.size()) &&
			record_key_slots[p_index] == p_key;
}

GPUShadowCasterStore::Snapshot GPUShadowCasterStore::get_snapshot() const {
	Snapshot snapshot;
	uint32_t used_records = 0;
	for (uint32_t index = 0; index < next_record_index; index++) {
		used_records += frame_used[index] != 0 ? 1 : 0;
	}
	snapshot.frame_slot = current_slot;
	snapshot.frame_delay = frame_delay;
	snapshot.active_records = stable_indices.size();
	snapshot.free_records = capacity - next_record_index + free_indices.size();
	snapshot.pending_records = next_record_index - stable_indices.size() - free_indices.size();
	snapshot.stale_records = snapshot.active_records - used_records;
	snapshot.recycled_records = recycled_records;
	snapshot.updated_records = updated_records;
	snapshot.update_ranges = update_ranges;
	snapshot.capacity = capacity;
	snapshot.buffer_bytes = uint64_t(slots.size()) * capacity *
			sizeof(GPUShadow::CasterRecord);
	return snapshot;
}

bool GPUShadowCasterStore::run_self_test(String &r_error) {
	GPUShadowCasterStore store;
	if (!store.begin_frame()) {
		r_error = "Unable to initialize shadow caster storage.";
		return false;
	}

	CasterKey first_key = { 100, 0 };
	CasterKey second_surface = { 100, 1 };
	GPUShadow::CasterRecord first_record;
	first_record.transform_revision = 1;
	const uint32_t first_index = store.write_caster(first_key, first_record);
	const uint64_t revision_after_first = store.get_write_revision();
	const uint32_t repeated_index = store.write_caster(first_key, first_record);
	if (store.get_write_revision() != revision_after_first) {
		r_error = "A rewrite with equal content raised the write revision.";
		store.release();
		return false;
	}
	const uint32_t second_index = store.write_caster(second_surface, first_record);
	if (first_index == INVALID_RECORD_INDEX || repeated_index != first_index ||
			second_index == INVALID_RECORD_INDEX || second_index == first_index) {
		r_error = "Stable caster identities were not preserved.";
		store.release();
		return false;
	}
	if (!store.commit()) {
		r_error = "Initial caster upload failed.";
		store.release();
		return false;
	}
	Snapshot snapshot = store.get_snapshot();
	if (snapshot.active_records != 2 || snapshot.updated_records != 2 ||
			store.get_record_buffer().is_null()) {
		r_error = "Initial caster upload accounting is inconsistent.";
		store.release();
		return false;
	}

	if (!store.begin_frame()) {
		r_error = "Unable to begin the second caster frame.";
		store.release();
		return false;
	}
	first_record.transform_revision = 2;
	first_record.transform[3] = 1.5f;
	const uint64_t revision_before_change = store.get_write_revision();
	if (store.write_caster(first_key, first_record) != first_index) {
		r_error = "Updated caster changed its stable index.";
		store.release();
		return false;
	}
	if (store.get_write_revision() <= revision_before_change) {
		r_error = "A changed transform did not raise the write revision.";
		store.release();
		return false;
	}
	store.commit();
	snapshot = store.get_snapshot();
	if (snapshot.updated_records != 1 || snapshot.update_ranges != 1) {
		r_error = "Changed caster record was not uploaded exactly once.";
		store.release();
		return false;
	}

	for (uint32_t frame = 0; frame < store.frame_delay + 1; frame++) {
		store.begin_frame();
		store.commit();
	}
	snapshot = store.get_snapshot();
	if (snapshot.active_records != 0 || snapshot.recycled_records == 0 ||
			snapshot.free_records == 0) {
		r_error = "Unused caster records were not reclaimed after the frame-delay window.";
		store.release();
		return false;
	}

	CasterKey reused_key = { 200, 0 };
	const uint32_t reused_index = store.write_caster(reused_key, first_record);
	if ((reused_index != first_index && reused_index != second_index) ||
			reused_index == INVALID_RECORD_INDEX) {
		r_error = "Reclaimed caster index was not reused.";
		store.release();
		return false;
	}

	const uint32_t reload_capacity = store.capacity;
	for (uint32_t cycle = 0; cycle < 64; cycle++) {
		if (!store.begin_frame()) {
			r_error = "Unable to begin a repeated reload cycle.";
			store.release();
			return false;
		}
		CasterKey cycle_key = { 1000 + cycle, cycle % 4 };
		first_record.transform_revision = cycle + 10;
		if (store.write_caster(cycle_key, first_record) == INVALID_RECORD_INDEX ||
				!store.commit()) {
			r_error = "Repeated reload failed to write a caster record.";
			store.release();
			return false;
		}
		for (uint32_t frame = 0; frame < store.frame_delay + 1; frame++) {
			store.begin_frame();
			store.commit();
		}
		const Snapshot reload_snapshot = store.get_snapshot();
		if (reload_snapshot.active_records != 0 ||
				reload_snapshot.capacity != reload_capacity) {
			r_error = "Repeated reload grew stable caster storage.";
			store.release();
			return false;
		}
	}

	store.release();
	return true;
}

GPUShadowCulling::GPUShadowCulling() {
}

GPUShadowCulling::~GPUShadowCulling() {
	release();
}

bool GPUShadowCulling::_initialize() {
	if (initialized) {
		return true;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (!rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_COUNT) ||
			!rd->has_feature(RenderingDevice::SUPPORTS_MULTI_DRAW_INDIRECT) ||
			!rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) ||
			!rd->has_feature(RenderingDevice::SUPPORTS_SHADER_DRAW_PARAMETERS)) {
		return false;
	}

	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	const Error error = shader_file->parse_versions_from_text(
			gpu_shadow_caster_cull_shader_glsl);
	if (error != OK) {
		shader_file->print_errors("GPUShadowCulling");
		return false;
	}
	shader = rd->shader_create_from_spirv(
			shader_file->get_spirv_stages(), "GPUShadowCulling");
	ERR_FAIL_COND_V(shader.is_null(), false);
	pipeline = rd->compute_pipeline_create(shader);
	ERR_FAIL_COND_V(pipeline.is_null(), false);

	initialized = true;
	return true;
}

bool GPUShadowCulling::_ensure_buffers(
		uint32_t p_caster_count,
		uint32_t p_view_count,
		uint32_t p_page_count,
		uint32_t p_pipeline_count) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (slots.is_empty()) {
		slots.resize(MAX(2u, rd->get_frame_delay()));
		for (FrameSlot &slot : slots) {
			slot = FrameSlot();
		}
	}
	if (p_caster_count <= capacity_casters && p_view_count <= capacity_views &&
			p_page_count <= capacity_pages &&
			p_pipeline_count <= capacity_pipelines) {
		return true;
	}

	const uint32_t new_casters = MAX(p_caster_count, capacity_casters);
	const uint32_t new_views = MAX(p_view_count, capacity_views);
	const uint32_t new_pages = MAX(p_page_count, capacity_pages);
	const uint32_t new_pipelines = MAX(p_pipeline_count, capacity_pipelines);
	const uint64_t command_count =
			uint64_t(new_casters) * new_views * new_pages * new_pipelines;
	const uint64_t count_count =
			uint64_t(new_views) * new_pages * new_pipelines;
	if (command_count > UINT32_MAX ||
			command_count * sizeof(GPUShadow::IndirectIndexedCommand) > UINT32_MAX ||
			command_count * sizeof(GPUShadow::CompactIndex) > UINT32_MAX ||
			uint64_t(new_views) * sizeof(GPUShadow::ViewRecord) > UINT32_MAX ||
			(uint64_t(new_casters) + uint64_t(new_views) * 3) *
							sizeof(uint32_t) >
					UINT32_MAX ||
			count_count > UINT32_MAX ||
			count_count * sizeof(GPUShadow::DrawCount) > UINT32_MAX) {
		return false;
	}
	cached_result_valid = false;
	for (const KeyValue<UniformKey, RID> &entry : uniform_sets) {
		if (entry.value.is_valid() && rd->uniform_set_is_valid(entry.value)) {
			rd->free_rid(entry.value);
		}
	}
	uniform_sets.clear();
	for (FrameSlot &slot : slots) {
		const RID old_resources[7] = {
			slot.count_buffer,
			slot.compact_index_buffer,
			slot.command_buffer,
			slot.caster_pipeline_buffer,
			slot.caster_page_buffer,
			slot.caster_index_buffer,
			slot.view_buffer,
		};
		for (const RID &resource : old_resources) {
			if (resource.is_valid()) {
				rd->free_rid(resource);
			}
		}

		slot.view_buffer = rd->storage_buffer_create(
				new_views * sizeof(GPUShadow::ViewRecord));
		slot.caster_index_buffer = rd->storage_buffer_create(
				new_casters * sizeof(uint32_t));
		slot.caster_page_buffer = rd->storage_buffer_create(
				new_casters * sizeof(uint32_t));
		slot.caster_pipeline_buffer = rd->storage_buffer_create(
				(new_casters + new_views * 3) * sizeof(uint32_t));
		slot.command_buffer = rd->storage_buffer_create(
				uint32_t(command_count) *
						sizeof(GPUShadow::IndirectIndexedCommand),
				{},
				RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		slot.compact_index_buffer = rd->storage_buffer_create(
				uint32_t(command_count) * sizeof(GPUShadow::CompactIndex));
		slot.count_buffer = rd->storage_buffer_create(
				uint32_t(count_count) *
						sizeof(GPUShadow::DrawCount),
				{},
				RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		if (slot.view_buffer.is_null() ||
				slot.caster_index_buffer.is_null() ||
				slot.caster_page_buffer.is_null() ||
				slot.caster_pipeline_buffer.is_null() ||
				slot.command_buffer.is_null() ||
				slot.compact_index_buffer.is_null() ||
				slot.count_buffer.is_null()) {
			return false;
		}
		slot.zero_counts.resize(uint32_t(count_count));
		slot.zero_counts.fill(0);
	}
	capacity_casters = new_casters;
	capacity_views = new_views;
	capacity_pages = new_pages;
	capacity_pipelines = new_pipelines;
	return true;
}

RID GPUShadowCulling::_get_uniform_set(
		RID p_caster_buffer,
		uint32_t p_slot) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	if (p_caster_buffer.is_null() ||
			p_slot >= uint32_t(slots.size())) {
		return RID();
	}

	UniformKey key;
	key.caster_buffer = p_caster_buffer;
	key.slot = p_slot;
	HashMap<UniformKey, RID, UniformKey>::Iterator existing =
			uniform_sets.find(key);
	if (existing != uniform_sets.end() && rd->uniform_set_is_valid(existing->value)) {
		return existing->value;
	}

	const FrameSlot &slot = slots[p_slot];
	Vector<RenderingDevice::Uniform> uniforms;
	const RID buffer_ids[8] = {
		p_caster_buffer,
		slot.view_buffer,
		slot.command_buffer,
		slot.compact_index_buffer,
		slot.count_buffer,
		slot.caster_index_buffer,
		slot.caster_page_buffer,
		slot.caster_pipeline_buffer,
	};
	for (uint32_t binding = 0; binding < 8; binding++) {
		RenderingDevice::Uniform uniform;
		uniform.uniform_type = RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER;
		uniform.binding = binding;
		uniform.append_id(buffer_ids[binding]);
		uniforms.push_back(uniform);
	}

	const RID uniform_set = rd->uniform_set_create(uniforms, shader, 0);
	if (uniform_set.is_valid()) {
		uniform_sets.insert(key, uniform_set);
	}
	return uniform_set;
}

bool GPUShadowCulling::cull(
		RID p_caster_buffer,
		const Vector<uint32_t> &p_caster_indices,
		const Vector<uint32_t> &p_caster_pages,
		const Vector<uint32_t> &p_caster_pipelines,
		const Vector<uint32_t> &p_view_pipeline_remaps,
		uint32_t p_page_count,
		uint32_t p_pipeline_count,
		uint32_t p_candidate_capacity,
		const Vector<GPUShadow::ViewRecord> &p_views,
		bool p_cache_result) {
	if (!_initialize()) {
		return false;
	}
	if (p_caster_indices.is_empty() || p_views.is_empty() ||
			p_caster_pages.size() != p_caster_indices.size() ||
			p_caster_pipelines.size() != p_caster_indices.size() ||
			p_view_pipeline_remaps.size() != int(p_views.size() * 3) ||
			p_page_count == 0 || p_candidate_capacity == 0 ||
			p_pipeline_count == 0 ||
			p_candidate_capacity > MAX_CASTERS ||
			p_caster_indices.size() != int(p_candidate_capacity) ||
			p_views.size() > int(MAX_VIEWS)) {
		return false;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (p_candidate_capacity >
			rd->limit_get(RenderingDevice::LIMIT_MAX_DRAW_INDIRECT_COUNT)) {
		return false;
	}

	last_caster_count = p_candidate_capacity;
	last_view_count = p_views.size();
	last_page_count = p_page_count;
	last_pipeline_count = p_pipeline_count;
	if (!_ensure_buffers(
				last_caster_count,
				last_view_count,
				last_page_count,
				last_pipeline_count)) {
		return false;
	}
	cached_result_valid = false;
	current_slot = frame_serial++ % slots.size();
	FrameSlot &slot = slots.write[current_slot];
	rd->buffer_update(
			slot.view_buffer,
			0,
			last_view_count * sizeof(GPUShadow::ViewRecord),
			p_views.ptr());
	rd->buffer_update(
			slot.caster_index_buffer,
			0,
			p_caster_indices.size() * sizeof(uint32_t),
			p_caster_indices.ptr());
	rd->buffer_update(
			slot.caster_page_buffer,
			0,
			p_caster_pages.size() * sizeof(uint32_t),
			p_caster_pages.ptr());
	rd->buffer_update(
			slot.caster_pipeline_buffer,
			0,
			p_caster_pipelines.size() * sizeof(uint32_t),
			p_caster_pipelines.ptr());
	rd->buffer_update(
			slot.caster_pipeline_buffer,
			p_caster_pipelines.size() * sizeof(uint32_t),
			p_view_pipeline_remaps.size() * sizeof(uint32_t),
			p_view_pipeline_remaps.ptr());
	rd->buffer_update(
			slot.count_buffer,
			0,
			last_view_count * last_page_count * last_pipeline_count *
					sizeof(GPUShadow::DrawCount),
			slot.zero_counts.ptr());
	const RID uniform_set = _get_uniform_set(p_caster_buffer, current_slot);
	if (uniform_set.is_null()) {
		return false;
	}

	PushConstant push_constant;
	push_constant.caster_count = last_caster_count;
	push_constant.view_count = last_view_count;
	push_constant.page_count = last_page_count;
	push_constant.command_capacity = last_caster_count;
	push_constant.pipeline_count = last_pipeline_count;

	const uint32_t total_work = last_caster_count * last_view_count;
	const uint32_t group_count = (total_work + WORKGROUP_SIZE - 1) / WORKGROUP_SIZE;
	RenderingDevice::ComputeListID compute_list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(compute_list, pipeline);
	rd->compute_list_bind_uniform_set(compute_list, uniform_set, 0);
	rd->compute_list_set_push_constant(
			compute_list, &push_constant, sizeof(PushConstant));
	rd->compute_list_dispatch(compute_list, group_count, 1, 1);
	rd->compute_list_end();
	if (p_cache_result) {
		cached_result_valid = true;
		cached_result_slot = current_slot;
		cached_caster_count = last_caster_count;
		cached_view_count = last_view_count;
		cached_page_count = last_page_count;
		cached_pipeline_count = last_pipeline_count;
	}
	return true;
}

bool GPUShadowCulling::reuse_cached_result(
		uint32_t p_caster_count,
		uint32_t p_view_count,
		uint32_t p_page_count,
		uint32_t p_pipeline_count) {
	if (!initialized ||
			!has_cached_result(
					p_caster_count,
					p_view_count,
					p_page_count,
					p_pipeline_count)) {
		return false;
	}
	current_slot = cached_result_slot;
	last_caster_count = cached_caster_count;
	last_view_count = cached_view_count;
	last_page_count = cached_page_count;
	last_pipeline_count = cached_pipeline_count;
	return true;
}

bool GPUShadowCulling::has_cached_result(
		uint32_t p_caster_count,
		uint32_t p_view_count,
		uint32_t p_page_count,
		uint32_t p_pipeline_count) const {
	return cached_result_valid &&
			cached_result_slot < uint32_t(slots.size()) &&
			p_caster_count == cached_caster_count &&
			p_view_count == cached_view_count &&
			p_page_count == cached_page_count &&
			p_pipeline_count == cached_pipeline_count;
}

void GPUShadowCulling::invalidate_cached_result() {
	cached_result_valid = false;
}

void GPUShadowCulling::_release() {
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		for (const KeyValue<UniformKey, RID> &entry : uniform_sets) {
			if (entry.value.is_valid() && rd->uniform_set_is_valid(entry.value)) {
				rd->free_rid(entry.value);
			}
		}
		for (FrameSlot &slot : slots) {
			const RID resources[7] = {
				slot.count_buffer,
				slot.compact_index_buffer,
				slot.command_buffer,
				slot.caster_pipeline_buffer,
				slot.caster_page_buffer,
				slot.caster_index_buffer,
				slot.view_buffer,
			};
			for (const RID &resource : resources) {
				if (resource.is_valid()) {
					rd->free_rid(resource);
				}
			}
		}
		if (pipeline.is_valid()) {
			rd->free_rid(pipeline);
		}
		if (shader.is_valid()) {
			rd->free_rid(shader);
		}
	}
	uniform_sets.clear();
	slots.clear();
	shader = RID();
	pipeline = RID();
	current_slot = 0;
	frame_serial = 0;
	capacity_casters = 0;
	capacity_views = 0;
	capacity_pages = 0;
	capacity_pipelines = 0;
	last_caster_count = 0;
	last_view_count = 0;
	last_page_count = 0;
	last_pipeline_count = 0;
	cached_result_valid = false;
	cached_result_slot = 0;
	cached_caster_count = 0;
	cached_view_count = 0;
	cached_page_count = 0;
	cached_pipeline_count = 0;
	initialized = false;
}

void GPUShadowCulling::release() {
	_release();
}
