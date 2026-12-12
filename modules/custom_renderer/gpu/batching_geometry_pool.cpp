/**************************************************************************/
/*  batching_geometry_pool.cpp                                            */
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

#include "gpu/batching_geometry_pool.h"

#include "core/os/os.h"
#include "core/templates/hash_set.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"

#include <cstring>

namespace {

uint32_t align_up(uint32_t p_value, uint32_t p_alignment) {
	return ((p_value + p_alignment - 1) / p_alignment) * p_alignment;
}

int8_t quantize_snorm(float p_value) {
	const float clamped = CLAMP(p_value, -1.0f, 1.0f);
	const int rounded = int(Math::round(clamped * 127.0f));
	return int8_t(CLAMP(rounded, -127, 127));
}

uint32_t pack_snorm4(float p_x, float p_y, float p_z, float p_w) {
	const uint32_t x = uint32_t(uint8_t(quantize_snorm(p_x)));
	const uint32_t y = uint32_t(uint8_t(quantize_snorm(p_y)));
	const uint32_t z = uint32_t(uint8_t(quantize_snorm(p_z)));
	const uint32_t w = uint32_t(uint8_t(quantize_snorm(p_w)));
	return x | (y << 8) | (z << 16) | (w << 24);
}

uint32_t next_power_of_two(uint32_t p_value) {
	uint32_t result = 1;
	while (result < p_value) {
		result <<= 1;
	}
	return result;
}

uint64_t read_budget_mib(const char *p_name, uint64_t p_default) {
	const String value = OS::get_singleton()->get_environment(p_name);
	if (value.is_empty() || !value.is_valid_int()) {
		return p_default;
	}
	const uint64_t default_mib = p_default / (1024ULL * 1024ULL);
	const int64_t parsed = value.to_int();
	const uint64_t limit_mib = parsed <= 0
			? 1
			: MIN(uint64_t(parsed), default_mib);
	return limit_mib * 1024ULL * 1024ULL;
}

} // namespace

BatchingGeometryPool::BatchingGeometryPool() {
	vertex_byte_budget = read_budget_mib(
			"CUSTOM_RENDERER_GEOMETRY_VERTEX_BUDGET_MIB",
			GPUBatching::Budgets::GEOMETRY_VERTEX_BYTE_BUDGET);
	index_byte_budget = read_budget_mib(
			"CUSTOM_RENDERER_GEOMETRY_INDEX_BUDGET_MIB",
			GPUBatching::Budgets::GEOMETRY_INDEX_BYTE_BUDGET);
	const String warmup = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_GEOMETRY_WARMUP");
	if (warmup.is_valid_int()) {
		// Zero disables the wider warm-up budget.
		const int value = MAX(warmup.to_int(), 0);
		warmup_frames = uint32_t(value);
	}
}

BatchingGeometryPool::~BatchingGeometryPool() {
	release();
}

void BatchingGeometryPool::frame_begin() {
	current_frame = frame_serial++;
	stats.range_reuses = 0;
	stats.shared_instance_reuses = 0;
	_poll_completed_conversions();
	_free_ready_retired_arrays();
}

BatchingGeometryPool::SurfaceInputs *BatchingGeometryPool::find_surface(uint64_t p_key) {
	return surface_inputs.getptr(p_key);
}

void BatchingGeometryPool::store_surface(uint64_t p_key, const SurfaceInputs &p_inputs) {
	surface_inputs.insert(p_key, p_inputs);
}

void BatchingGeometryPool::prune_surfaces(uint32_t p_current_frame, uint32_t p_retention) {
	Vector<uint64_t> expired;
	for (const KeyValue<uint64_t, SurfaceInputs> &entry : surface_inputs) {
		if (p_current_frame - entry.value.last_used_frame > p_retention) {
			expired.push_back(entry.key);
		}
	}
	for (uint64_t key : expired) {
		surface_inputs.erase(key);
	}
}

void BatchingGeometryPool::clear_surfaces() {
	surface_inputs.clear();
}

void BatchingGeometryPool::frame_end() {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	Vector<SurfaceKey> expired;
	HashMap<uint64_t, uint64_t> mesh_revisions;
	for (HashMap<SurfaceKey, Entry, SurfaceKey>::Iterator entry = entries.begin();
			entry != entries.end(); ++entry) {
		uint64_t mesh_revision = 0;
		HashMap<uint64_t, uint64_t>::Iterator cached_revision =
				mesh_revisions.find(entry->key.mesh_id);
		if (cached_revision != mesh_revisions.end()) {
			mesh_revision = cached_revision->value;
		} else {
			mesh_revision = mesh_storage
					? mesh_storage->mesh_get_structure_revision(
							  RID::from_uint64(entry->key.mesh_id))
					: 0;
			mesh_revisions.insert(entry->key.mesh_id, mesh_revision);
		}
		if (mesh_revision == 0 || mesh_revision != entry->key.mesh_revision) {
			expired.push_back(entry->key);
		} else if (retention_frames != UINT32_MAX &&
				entry->value.last_used_frame != current_frame) {
			entry->value.unused_frames++;
			if (entry->value.unused_frames > retention_frames) {
				expired.push_back(entry->key);
			}
		}
	}
	for (const SurfaceKey &key : expired) {
		HashMap<SurfaceKey, Entry, SurfaceKey>::Iterator entry = entries.find(key);
		if (entry != entries.end()) {
			_publish_release(key.mesh_id, key.surface_index);
			_release_range(entry->value.allocation, current_frame + GPUBatching::Budgets::FRAMES_IN_FLIGHT, entry->value.index_array, true,
					entry->value.source_bytes, entry->value.destination_bytes, entry->value.generated_lod);
			entries.remove(entry);
		}
	}
}

void BatchingGeometryPool::ConversionJob::run(void *p_userdata) {
	ConversionJob *job = static_cast<ConversionJob *>(p_userdata);
	const uint64_t start = OS::get_singleton()->get_ticks_usec();
	const Array arrays = RenderingServer::get_singleton()->mesh_create_arrays_from_surface_data(job->surface_data);
	if (arrays.size() <= RSE::ARRAY_TEX_UV ||
			arrays[RSE::ARRAY_VERTEX].get_type() == Variant::NIL ||
			arrays[RSE::ARRAY_TEX_UV].get_type() == Variant::NIL) {
		job->error = "missing_position_or_uv1";
		job->conversion_usec = OS::get_singleton()->get_ticks_usec() - start;
		return;
	}

	const Vector<Vector3> positions = arrays[RSE::ARRAY_VERTEX];
	const Vector<Vector2> uvs = arrays[RSE::ARRAY_TEX_UV];
	const Vector<Vector3> normals = arrays.size() > RSE::ARRAY_NORMAL &&
					arrays[RSE::ARRAY_NORMAL].get_type() != Variant::NIL
			? Vector<Vector3>(arrays[RSE::ARRAY_NORMAL])
			: Vector<Vector3>();
	const Vector<float> tangents = arrays.size() > RSE::ARRAY_TANGENT &&
					arrays[RSE::ARRAY_TANGENT].get_type() != Variant::NIL
			? Vector<float>(arrays[RSE::ARRAY_TANGENT])
			: Vector<float>();
	if (positions.size() < int(job->vertex_count) || uvs.size() < int(job->vertex_count) ||
			(!job->synthesize_indices &&
					job->surface_data.index_data.size() <
							int(job->index_count * job->index_stride))) {
		job->error = "invalid_surface_data";
		job->conversion_usec = OS::get_singleton()->get_ticks_usec() - start;
		return;
	}

	job->canonical_vertices.resize(job->vertex_count * VERTEX_STRIDE);
	uint8_t *vertex_destination = job->canonical_vertices.ptrw();
	for (uint32_t vertex = 0; vertex < job->vertex_count; vertex++) {
		uint8_t *vertex_base = vertex_destination + vertex * VERTEX_STRIDE;
		float *position_data = reinterpret_cast<float *>(vertex_base);
		position_data[0] = positions[vertex].x;
		position_data[1] = positions[vertex].y;
		position_data[2] = positions[vertex].z;

		const Vector3 normal = normals.size() > int(vertex)
				? normals[vertex].normalized()
				: Vector3(0.0f, 1.0f, 0.0f);
		const uint32_t normal_bits = pack_snorm4(normal.x, normal.y, normal.z, 0.0f);
		memcpy(vertex_base + 12, &normal_bits, sizeof(normal_bits));

		uint32_t tangent_bits = pack_snorm4(1.0f, 0.0f, 0.0f, 1.0f);
		if (tangents.size() >= int((vertex + 1) * 4)) {
			const uint32_t tangent_offset = vertex * 4;
			Vector3 tangent(tangents[tangent_offset], tangents[tangent_offset + 1],
					tangents[tangent_offset + 2]);
			if (!tangent.is_zero_approx()) {
				tangent.normalize();
			}
			tangent_bits = pack_snorm4(
					tangent.x, tangent.y, tangent.z, tangents[tangent_offset + 3]);
		}
		memcpy(vertex_base + 16, &tangent_bits, sizeof(tangent_bits));

		float *uv_data = reinterpret_cast<float *>(vertex_base + 20);
		uv_data[0] = uvs[vertex].x;
		uv_data[1] = uvs[vertex].y;
		memset(vertex_base + 28, 0, sizeof(uint32_t));
	}

	job->canonical_indices.resize(job->index_count * sizeof(uint32_t));
	uint32_t *index_destination = reinterpret_cast<uint32_t *>(job->canonical_indices.ptrw());
	for (uint32_t index = 0; index < job->index_count; index++) {
		if (job->synthesize_indices) {
			index_destination[index] = index;
		} else if (job->index_stride == sizeof(uint16_t)) {
			index_destination[index] = reinterpret_cast<const uint16_t *>(job->surface_data.index_data.ptr())[index];
		} else {
			index_destination[index] = reinterpret_cast<const uint32_t *>(job->surface_data.index_data.ptr())[index];
		}
	}
	job->success = true;
	job->conversion_usec = OS::get_singleton()->get_ticks_usec() - start;
}

uint32_t BatchingGeometryPool::_create_page(uint32_t p_vertex_bytes, uint32_t p_index_bytes, String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, INVALID_PAGE);

	const uint32_t vertex_request = MAX(initial_vertex_page_bytes, next_power_of_two(p_vertex_bytes));
	const uint32_t index_request = MAX(initial_index_page_bytes, next_power_of_two(p_index_bytes));
	if (stats.vertex_reserved_bytes + vertex_request > vertex_byte_budget) {
		r_error = "Vertex geometry budget exceeded.";
		return INVALID_PAGE;
	}
	if (stats.index_reserved_bytes + index_request > index_byte_budget) {
		r_error = "Index geometry budget exceeded.";
		return INVALID_PAGE;
	}

	Page page;
	page.vertex_capacity = align_up(vertex_request, VERTEX_STRIDE);
	page.index_capacity = align_up(index_request, sizeof(uint32_t));
	BitField<RD::BufferCreationBits> extra = {};
	if (storage_geometry) {
		extra.set_flag(RD::BUFFER_CREATION_AS_STORAGE_BIT);
	}
	page.vertex_buffer = rd->vertex_buffer_create(page.vertex_capacity, {}, extra);
	page.index_buffer = rd->index_buffer_create(page.index_capacity / sizeof(uint32_t), RenderingDevice::INDEX_BUFFER_FORMAT_UINT32, {}, false, extra);
	if (page.vertex_buffer.is_null() || page.index_buffer.is_null()) {
		r_error = "Unable to allocate geometry page buffers.";
		if (page.vertex_buffer.is_valid()) {
			rd->free_rid(page.vertex_buffer);
		}
		if (page.index_buffer.is_valid()) {
			rd->free_rid(page.index_buffer);
		}
		return INVALID_PAGE;
	}

	RenderingDevice::VertexAttribute position;
	position.binding = 0;
	position.location = 0;
	position.offset = 0;
	position.format = RenderingDevice::DATA_FORMAT_R32G32B32_SFLOAT;
	position.stride = VERTEX_STRIDE;
	position.frequency = RenderingDevice::VERTEX_FREQUENCY_VERTEX;

	RenderingDevice::VertexAttribute normal;
	normal.binding = 0;
	normal.location = 1;
	normal.offset = 12;
	normal.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_SNORM;
	normal.stride = VERTEX_STRIDE;
	normal.frequency = RenderingDevice::VERTEX_FREQUENCY_VERTEX;

	RenderingDevice::VertexAttribute tangent;
	tangent.binding = 0;
	tangent.location = 2;
	tangent.offset = 16;
	tangent.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_SNORM;
	tangent.stride = VERTEX_STRIDE;
	tangent.frequency = RenderingDevice::VERTEX_FREQUENCY_VERTEX;

	RenderingDevice::VertexAttribute uv;
	uv.binding = 0;
	uv.location = 4;
	uv.offset = 20;
	uv.format = RenderingDevice::DATA_FORMAT_R32G32_SFLOAT;
	uv.stride = VERTEX_STRIDE;
	uv.frequency = RenderingDevice::VERTEX_FREQUENCY_VERTEX;

	Vector<RenderingDevice::VertexAttribute> attributes;
	attributes.push_back(position);
	attributes.push_back(normal);
	attributes.push_back(tangent);
	attributes.push_back(uv);
	if (canonical_vertex_format == UINT64_MAX) {
		canonical_vertex_format = rd->vertex_format_create(attributes);
	}
	Vector<RID> vertex_buffers;
	vertex_buffers.push_back(page.vertex_buffer);
	page.vertex_array = rd->vertex_array_create(
			page.vertex_capacity / VERTEX_STRIDE,
			RenderingDevice::VertexFormatID(canonical_vertex_format),
			vertex_buffers);
	page.index_array = rd->index_array_create(page.index_buffer, 0, page.index_capacity / sizeof(uint32_t));
	if (page.vertex_array.is_null()) {
		r_error = "Unable to create canonical vertex array.";
		rd->free_rid(page.index_buffer);
		rd->free_rid(page.vertex_buffer);
		return INVALID_PAGE;
	}
	if (page.index_array.is_null()) {
		r_error = "Unable to create canonical page index array.";
		rd->free_rid(page.vertex_array);
		rd->free_rid(page.index_buffer);
		rd->free_rid(page.vertex_buffer);
		return INVALID_PAGE;
	}

	pages.push_back(page);
	stats.page_count++;
	stats.vertex_reserved_bytes += page.vertex_capacity;
	stats.index_reserved_bytes += page.index_capacity;
	return pages.size() - 1;
}

bool BatchingGeometryPool::_allocate_in_page(
		uint32_t p_page,
		uint32_t p_vertex_bytes,
		uint32_t p_index_bytes,
		uint32_t &r_vertex_offset,
		uint32_t &r_index_offset) {
	Page &page = pages.write[p_page];
	int vertex_span = -1;
	int index_span = -1;
	for (int i = 0; i < page.vertex_free.size(); i++) {
		const FreeSpan &span = page.vertex_free[i];
		if (span.reusable_frame <= current_frame && span.size >= p_vertex_bytes) {
			vertex_span = i;
			break;
		}
	}
	for (int i = 0; i < page.index_free.size(); i++) {
		const FreeSpan &span = page.index_free[i];
		if (span.reusable_frame <= current_frame && span.size >= p_index_bytes) {
			index_span = i;
			break;
		}
	}

	const bool vertex_tail = p_vertex_bytes <= page.vertex_capacity - page.vertex_used;
	const bool index_tail = p_index_bytes <= page.index_capacity - page.index_used;
	if (vertex_span < 0 && !vertex_tail) {
		return false;
	}
	if (index_span < 0 && !index_tail) {
		return false;
	}

	if (vertex_span >= 0) {
		r_vertex_offset = page.vertex_free[vertex_span].offset;
		if (page.vertex_free[vertex_span].size == p_vertex_bytes) {
			page.vertex_free.remove_at(vertex_span);
		} else {
			page.vertex_free.write[vertex_span].offset += p_vertex_bytes;
			page.vertex_free.write[vertex_span].size -= p_vertex_bytes;
		}
	} else {
		r_vertex_offset = page.vertex_used;
		page.vertex_used += p_vertex_bytes;
	}

	if (index_span >= 0) {
		r_index_offset = page.index_free[index_span].offset;
		if (page.index_free[index_span].size == p_index_bytes) {
			page.index_free.remove_at(index_span);
		} else {
			page.index_free.write[index_span].offset += p_index_bytes;
			page.index_free.write[index_span].size -= p_index_bytes;
		}
	} else {
		r_index_offset = page.index_used;
		page.index_used += p_index_bytes;
	}
	return true;
}

bool BatchingGeometryPool::_enqueue_conversion(
		const SurfaceKey &p_key,
		RID p_mesh,
		uint64_t p_mesh_revision,
		uint32_t p_surface,
		uint64_t p_generation,
		const RenderingServerTypes::SurfaceData &p_surface_data,
		uint32_t p_index_stride,
		bool p_synthesize_indices,
		String &r_reason) {
	if (conversion_jobs.size() >= (current_frame < warmup_frames
					? warmup_max_conversion_jobs
					: max_conversion_jobs)) {
		r_reason = "geometry_pending";
		return false;
	}

	const uint32_t vertex_bytes = align_up(p_surface_data.vertex_count * VERTEX_STRIDE, VERTEX_STRIDE);
	const uint32_t index_bytes = p_surface_data.index_count * sizeof(uint32_t);
	uint32_t page_index = INVALID_PAGE;
	uint32_t vertex_offset = 0;
	uint32_t index_offset = 0;
	for (uint32_t i = 0; i < pages.size(); i++) {
		if (_allocate_in_page(i, vertex_bytes, index_bytes, vertex_offset, index_offset)) {
			page_index = i;
			break;
		}
	}
	if (page_index == INVALID_PAGE) {
		page_index = _create_page(vertex_bytes, index_bytes, r_reason);
		if (page_index == INVALID_PAGE) {
			_mark_fallback("geometry_budget");
			return false;
		}
		if (!_allocate_in_page(page_index, vertex_bytes, index_bytes, vertex_offset, index_offset)) {
			r_reason = "geometry_allocation_failed";
			_mark_fallback("geometry_allocation_failed");
			return false;
		}
	}

	ConversionJob *job = memnew(ConversionJob);
	job->key = p_key;
	job->mesh = p_mesh;
	job->mesh_revision = p_mesh_revision;
	job->surface_index = p_surface;
	job->generation = p_generation;
	job->page = page_index;
	job->vertex_offset = vertex_offset;
	job->index_offset = index_offset;
	job->vertex_count = p_surface_data.vertex_count;
	job->index_count = p_surface_data.index_count;
	job->index_stride = p_index_stride;
	job->synthesize_indices = p_synthesize_indices;
	job->surface_data = p_surface_data;
	conversion_jobs.insert(p_key, job);
	job->task_id = WorkerThreadPool::get_singleton()->add_native_task(
			&ConversionJob::run, job, false, "Custom renderer geometry conversion");
	stats.pending_conversions = conversion_jobs.size();
	r_reason = "geometry_pending";
	return false;
}

bool BatchingGeometryPool::_finalize_conversion(ConversionJob *p_job) {
	Allocation allocation;
	allocation.page = p_job->page;
	allocation.range.vertex_offset = p_job->vertex_offset / VERTEX_STRIDE;
	allocation.range.vertex_count = p_job->vertex_count;
	allocation.range.first_index = p_job->index_offset / sizeof(uint32_t);
	allocation.range.index_count = p_job->index_count;
	allocation.source_lod_count = p_job->surface_data.lods.size();

	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	const bool unchanged = mesh_storage && mesh_storage->owns_mesh(p_job->mesh) &&
			mesh_storage->mesh_get_structure_revision(p_job->mesh) == p_job->mesh_revision &&
			p_job->surface_index < uint32_t(mesh_storage->mesh_get_surface_count(p_job->mesh));
	void *surface = unchanged ? mesh_storage->mesh_get_surface(p_job->mesh, p_job->surface_index) : nullptr;
	const bool generation_valid = surface &&
			mesh_storage->mesh_surface_get_generation(surface) == p_job->generation;
	if (!p_job->success || !generation_valid) {
		_release_range(allocation, current_frame + GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID(), false);
		_mark_fallback(p_job->success ? "geometry_generation_changed" : p_job->error);
		stats.failed_conversions++;
		return false;
	}

	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		_release_range(allocation, current_frame + GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID(), false);
		_mark_fallback("rendering_device_unavailable");
		stats.failed_conversions++;
		return false;
	}

	Page &page = pages.write[p_job->page];
	const uint32_t vertex_bytes = p_job->vertex_count * VERTEX_STRIDE;
	const uint32_t index_bytes = p_job->index_count * sizeof(uint32_t);
	const uint64_t upload_start = OS::get_singleton()->get_ticks_usec();
	rd->buffer_update(page.vertex_buffer, p_job->vertex_offset, vertex_bytes, p_job->canonical_vertices.ptr());

	uint32_t *indices = reinterpret_cast<uint32_t *>(p_job->canonical_indices.ptrw());
	for (uint32_t index = 0; index < p_job->index_count; index++) {
		indices[index] += allocation.range.vertex_offset;
	}
	rd->buffer_update(page.index_buffer, p_job->index_offset, index_bytes, p_job->canonical_indices.ptr());
	const RID index_array = rd->index_array_create(
			page.index_buffer, allocation.range.first_index, allocation.range.index_count);
	if (index_array.is_null()) {
		_release_range(allocation, current_frame + GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID(), false);
		_mark_fallback("index_array_creation_failed");
		stats.failed_conversions++;
		return false;
	}
	stats.upload_usec += OS::get_singleton()->get_ticks_usec() - upload_start;

	Entry entry;
	entry.generation = p_job->generation;
	entry.last_used_frame = current_frame;
	entry.allocation = allocation;
	entry.allocation.index_array = index_array;
	entry.index_array = index_array;
	entry.source_bytes = p_job->surface_data.vertex_data.size() +
			p_job->surface_data.attribute_data.size() +
			p_job->surface_data.skin_data.size() +
			p_job->surface_data.index_data.size();
	entry.destination_bytes = vertex_bytes + index_bytes;
	entry.generated_lod = !p_job->surface_data.lods.is_empty();
	entries.insert(p_job->key, entry);
	stats.active_ranges++;
	stats.lod0_ranges++;
	stats.generated_lod_ranges += entry.generated_lod ? 1 : 0;
	stats.source_bytes += entry.source_bytes;
	stats.destination_bytes += entry.destination_bytes;
	stats.conversion_usec += p_job->conversion_usec;
	stats.completed_conversions++;
	return true;
}

void BatchingGeometryPool::_poll_completed_conversions() {
	WorkerThreadPool *worker_thread_pool = WorkerThreadPool::get_singleton();
	if (!worker_thread_pool || conversion_jobs.is_empty()) {
		stats.pending_conversions = conversion_jobs.size();
		return;
	}

	Vector<SurfaceKey> completed_jobs;
	for (const KeyValue<SurfaceKey, ConversionJob *> &entry : conversion_jobs) {
		if (worker_thread_pool->is_task_completed(entry.value->task_id)) {
			completed_jobs.push_back(entry.key);
		}
	}

	const uint64_t completion_start = OS::get_singleton()->get_ticks_usec();
	const uint64_t completion_budget = current_frame < warmup_frames
			? warmup_completion_budget_usec
			: conversion_completion_budget_usec;
	for (const SurfaceKey &key : completed_jobs) {
		HashMap<SurfaceKey, ConversionJob *, SurfaceKey>::Iterator job_entry = conversion_jobs.find(key);
		if (job_entry == conversion_jobs.end()) {
			continue;
		}
		ConversionJob *job = job_entry->value;
		worker_thread_pool->wait_for_task_completion(job->task_id);
		_finalize_conversion(job);
		conversion_jobs.remove(job_entry);
		memdelete(job);
		if (OS::get_singleton()->get_ticks_usec() - completion_start >= completion_budget) {
			break;
		}
	}
	stats.pending_conversions = conversion_jobs.size();
}

bool BatchingGeometryPool::ensure_surface(
		RID p_mesh,
		uint32_t p_surface,
		Allocation &r_allocation,
		String &r_reason) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	if (!mesh_storage) {
		r_reason = "mesh_storage_unavailable";
		return false;
	}

	SurfaceKey key;
	key.mesh_id = p_mesh.get_id();
	key.mesh_revision = mesh_storage->mesh_get_structure_revision(p_mesh);
	key.surface_index = p_surface;
	void *surface = mesh_storage->mesh_get_surface(p_mesh, p_surface);
	if (!surface) {
		invalidate_surface(p_mesh, p_surface);
		r_reason = "surface_missing";
		return false;
	}
	const uint64_t generation = mesh_storage->mesh_surface_get_generation(surface);
	HashMap<SurfaceKey, Entry, SurfaceKey>::Iterator existing = entries.find(key);
	if (existing != entries.end() && existing->value.generation == generation) {
		if (existing->value.last_used_frame == current_frame) {
			stats.shared_instance_reuses++;
		}
		existing->value.last_used_frame = current_frame;
		existing->value.unused_frames = 0;
		r_allocation = existing->value.allocation;
		stats.range_reuses++;
		return true;
	}
	if (existing != entries.end()) {
		invalidate_surface(p_mesh, p_surface);
	}
	if (conversion_jobs.has(key)) {
		r_reason = "geometry_pending";
		return false;
	}

	const RSE::PrimitiveType primitive = mesh_storage->mesh_surface_get_primitive(surface);
	uint32_t index_count = mesh_storage->mesh_surface_get_index_count(surface);
	const uint32_t index_buffer_size = mesh_storage->mesh_surface_get_index_buffer_size(surface);
	const uint32_t vertex_count = mesh_storage->mesh_surface_get_vertex_count(surface);
	const uint64_t format = mesh_storage->mesh_surface_get_format(surface);
	if (primitive != RSE::PRIMITIVE_TRIANGLES || vertex_count == 0 ||
			(format & RSE::ARRAY_FORMAT_VERTEX) == 0 || (format & RSE::ARRAY_FORMAT_TEX_UV) == 0) {
		_mark_fallback("unsupported_geometry_layout");
		r_reason = "unsupported_geometry_layout";
		return false;
	}
	const bool synthesize_indices = index_count == 0;
	if (synthesize_indices) {
		index_count = vertex_count;
	}
	const uint32_t index_stride = synthesize_indices
			? sizeof(uint32_t)
			: index_buffer_size / index_count;
	if (!synthesize_indices && index_stride != 2 && index_stride != 4) {
		_mark_fallback("unsupported_index_format");
		r_reason = "unsupported_index_format";
		return false;
	}
	RenderingServerTypes::SurfaceData surface_data =
			static_cast<const RendererRD::MeshStorage *>(mesh_storage)->mesh_get_surface(p_mesh, p_surface);
	if (synthesize_indices) {
		surface_data.index_count = index_count;
	}
	return _enqueue_conversion(
			key, p_mesh, key.mesh_revision, p_surface, generation, surface_data,
			index_stride, synthesize_indices, r_reason);
}

void BatchingGeometryPool::record_fallback(const String &p_reason) {
	_mark_fallback(p_reason);
}

void BatchingGeometryPool::_mark_fallback(const String &p_reason) {
	fallback_reasons[p_reason] = fallback_reasons.has(p_reason) ? fallback_reasons[p_reason] + 1 : 1;
	stats.conversion_fallbacks++;
}

void BatchingGeometryPool::_release_range(
		const Allocation &p_allocation,
		uint64_t p_reusable_frame,
		RID p_index_array,
		bool p_was_active,
		uint64_t p_source_bytes,
		uint64_t p_destination_bytes,
		bool p_generated_lod) {
	if (p_allocation.page == INVALID_PAGE || p_allocation.page >= uint32_t(pages.size())) {
		return;
	}
	Page &page = pages.write[p_allocation.page];
	FreeSpan vertex_span;
	vertex_span.offset = p_allocation.range.vertex_offset * VERTEX_STRIDE;
	vertex_span.size = p_allocation.range.vertex_count * VERTEX_STRIDE;
	vertex_span.reusable_frame = p_reusable_frame;
	page.vertex_free.push_back(vertex_span);

	FreeSpan index_span;
	index_span.offset = p_allocation.range.first_index * sizeof(uint32_t);
	index_span.size = p_allocation.range.index_count * sizeof(uint32_t);
	index_span.reusable_frame = p_reusable_frame;
	page.index_free.push_back(index_span);

	if (p_index_array.is_valid()) {
		retired_index_arrays.push_back(p_index_array);
		retired_index_array_frames.push_back(p_reusable_frame);
	}
	if (p_was_active && stats.active_ranges > 0) {
		stats.active_ranges--;
		stats.source_bytes -= MIN(stats.source_bytes, p_source_bytes);
		stats.destination_bytes -= MIN(stats.destination_bytes, p_destination_bytes);
		if (stats.lod0_ranges > 0) {
			stats.lod0_ranges--;
		}
		if (p_generated_lod && stats.generated_lod_ranges > 0) {
			stats.generated_lod_ranges--;
		}
	}
	stats.reusable_ranges++;
	stats.invalidated_ranges++;
}

void BatchingGeometryPool::_publish_release(uint64_t p_mesh_id, uint32_t p_surface) {
	ReleasedRange released;
	released.mesh_id = p_mesh_id;
	released.surface = p_surface;
	recent_releases.push_back(released);
	release_serial++;
	if (recent_releases.size() > int(MAX_RECENT_RELEASES)) {
		// Drop the oldest half in one move so that a consumer which lags behind
		// notices the gap instead of reading a corrupt window.
		const int drop = int(MAX_RECENT_RELEASES) / 2;
		Vector<ReleasedRange> kept;
		kept.resize(recent_releases.size() - drop);
		for (int index = drop; index < recent_releases.size(); index++) {
			kept.write[index - drop] = recent_releases[index];
		}
		recent_releases = kept;
		recent_release_first_serial += uint64_t(drop);
	}
}

void BatchingGeometryPool::invalidate_surface(RID p_mesh, uint32_t p_surface) {
	Vector<SurfaceKey> keys;
	for (const KeyValue<SurfaceKey, Entry> &entry : entries) {
		if (entry.key.mesh_id == p_mesh.get_id() && entry.key.surface_index == p_surface) {
			keys.push_back(entry.key);
		}
	}
	for (const SurfaceKey &key : keys) {
		HashMap<SurfaceKey, Entry, SurfaceKey>::Iterator entry = entries.find(key);
		if (entry != entries.end()) {
			_publish_release(key.mesh_id, key.surface_index);
			_release_range(entry->value.allocation, current_frame + GPUBatching::Budgets::FRAMES_IN_FLIGHT, entry->value.index_array, true,
					entry->value.source_bytes, entry->value.destination_bytes, entry->value.generated_lod);
			entries.remove(entry);
		}
	}
}

void BatchingGeometryPool::invalidate_mesh(RID p_mesh) {
	Vector<uint32_t> surfaces;
	for (const KeyValue<SurfaceKey, Entry> &entry : entries) {
		if (entry.key.mesh_id == p_mesh.get_id()) {
			surfaces.push_back(entry.key.surface_index);
		}
	}
	for (uint32_t surface : surfaces) {
		invalidate_surface(p_mesh, surface);
	}
}

void BatchingGeometryPool::_free_ready_retired_arrays() {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		return;
	}
	for (int i = retired_index_arrays.size() - 1; i >= 0; i--) {
		if (retired_index_array_frames[i] <= current_frame) {
			if (retired_index_arrays[i].is_valid()) {
				rd->free_rid(retired_index_arrays[i]);
			}
			retired_index_arrays.remove_at(i);
			retired_index_array_frames.remove_at(i);
		}
	}
}

void BatchingGeometryPool::release() {
	surface_inputs.clear();
	WorkerThreadPool *worker_thread_pool = WorkerThreadPool::get_singleton();
	if (worker_thread_pool) {
		for (const KeyValue<SurfaceKey, ConversionJob *> &entry : conversion_jobs) {
			worker_thread_pool->wait_for_task_completion(entry.value->task_id);
		}
	}
	for (const KeyValue<SurfaceKey, ConversionJob *> &entry : conversion_jobs) {
		memdelete(entry.value);
	}
	conversion_jobs.clear();

	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		for (const RID &array : retired_index_arrays) {
			if (array.is_valid()) {
				rd->free_rid(array);
			}
		}
		for (const KeyValue<SurfaceKey, Entry> &entry : entries) {
			if (entry.value.index_array.is_valid()) {
				rd->free_rid(entry.value.index_array);
			}
		}
		for (Page &page : pages) {
			if (page.index_array.is_valid()) {
				rd->free_rid(page.index_array);
			}
			if (page.vertex_array.is_valid()) {
				rd->free_rid(page.vertex_array);
			}
			if (page.index_buffer.is_valid()) {
				rd->free_rid(page.index_buffer);
			}
			if (page.vertex_buffer.is_valid()) {
				rd->free_rid(page.vertex_buffer);
			}
		}
	}
	pages.clear();
	entries.clear();
	conversion_jobs.clear();
	fallback_reasons.clear();
	retired_index_arrays.clear();
	retired_index_array_frames.clear();
	recent_releases.clear();
	release_serial = 0;
	recent_release_first_serial = 0;
	stats = Stats();
	canonical_vertex_format = UINT64_MAX;
}

RID BatchingGeometryPool::get_page_vertex_array(uint32_t p_page) const {
	if (p_page >= uint32_t(pages.size())) {
		return RID();
	}
	return pages[p_page].vertex_array;
}

RID BatchingGeometryPool::get_page_index_array(uint32_t p_page) const {
	if (p_page >= uint32_t(pages.size())) {
		return RID();
	}
	return pages[p_page].index_array;
}

RID BatchingGeometryPool::get_allocation_index_array(const Allocation &p_allocation) const {
	return p_allocation.index_array;
}

uint64_t BatchingGeometryPool::get_canonical_vertex_format() const {
	return canonical_vertex_format;
}

BatchingGeometryPool::Stats BatchingGeometryPool::get_stats() const {
	return stats;
}

String BatchingGeometryPool::get_fallback_summary() const {
	String result;
	for (const KeyValue<String, uint32_t> &entry : fallback_reasons) {
		if (!result.is_empty()) {
			result += ",";
		}
		result += vformat("%s:%d", entry.key, entry.value);
	}
	return result;
}

Dictionary BatchingGeometryPool::get_diagnostics() const {
	Dictionary result;
	result["pages"] = stats.page_count;
	result["active_ranges"] = stats.active_ranges;
	result["reusable_ranges"] = stats.reusable_ranges;
	result["invalidated_ranges"] = stats.invalidated_ranges;
	result["range_reuses"] = stats.range_reuses;
	result["shared_instance_reuses"] = stats.shared_instance_reuses;
	result["conversion_fallbacks"] = stats.conversion_fallbacks;
	result["lod0_ranges"] = stats.lod0_ranges;
	result["generated_lod_ranges"] = stats.generated_lod_ranges;
	result["selected_lod"] = 0;
	result["vertex_reserved_bytes"] = stats.vertex_reserved_bytes;
	result["index_reserved_bytes"] = stats.index_reserved_bytes;
	result["source_bytes"] = stats.source_bytes;
	result["destination_bytes"] = stats.destination_bytes;
	result["conversion_usec"] = stats.conversion_usec;
	result["upload_usec"] = stats.upload_usec;
	result["pending_conversions"] = stats.pending_conversions;
	result["completed_conversions"] = stats.completed_conversions;
	result["failed_conversions"] = stats.failed_conversions;
	result["vertex_byte_budget"] = vertex_byte_budget;
	result["index_byte_budget"] = index_byte_budget;
	Dictionary fallbacks;
	for (const KeyValue<String, uint32_t> &entry : fallback_reasons) {
		fallbacks[entry.key] = entry.value;
	}
	result["fallback_reasons"] = fallbacks;
	return result;
}

bool BatchingGeometryPool::can_batch_static_surface(RID p_mesh, bool p_skinned, String &r_reason) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	if (!mesh_storage) {
		r_reason = "mesh_storage_unavailable";
		return false;
	}
	if (p_skinned) {
		r_reason = "skinned";
		return false;
	}
	if (mesh_storage->mesh_get_blend_shape_count(p_mesh) > 0) {
		r_reason = "blend_shape";
		return false;
	}
	return true;
}

bool BatchingGeometryPool::run_self_test(String &r_error) {
	BatchingGeometryPool pool;
	pool.initial_vertex_page_bytes = 256;
	pool.initial_index_page_bytes = 64;
	pool.retention_frames = 2;
	pool.frame_begin();

	String reason;
	uint32_t vertex_offset = 0;
	uint32_t index_offset = 0;
	const uint32_t page0 = pool._create_page(256, 64, reason);
	if (page0 == INVALID_PAGE) {
		r_error = reason;
		pool.release();
		return false;
	}
	if (!pool._allocate_in_page(page0, VERTEX_STRIDE * 4, 20, vertex_offset, index_offset) ||
			vertex_offset != 0 || index_offset != 0) {
		r_error = "Unable to allocate the first geometry range.";
		pool.release();
		return false;
	}
	Allocation first;
	first.page = page0;
	first.range.vertex_offset = vertex_offset / VERTEX_STRIDE;
	first.range.vertex_count = 4;
	first.range.first_index = index_offset / sizeof(uint32_t);
	first.range.index_count = 5;

	if (!pool._allocate_in_page(page0, VERTEX_STRIDE * 4, 44, vertex_offset, index_offset)) {
		r_error = "Unable to fill the first geometry page.";
		pool.release();
		return false;
	}
	pool._release_range(first, pool.current_frame + GPUBatching::Budgets::FRAMES_IN_FLIGHT, RID(), false);
	if (pool._allocate_in_page(page0, VERTEX_STRIDE * 4, 20, vertex_offset, index_offset)) {
		r_error = "Released geometry range was reused before GPU completion.";
		pool.release();
		return false;
	}
	pool.current_frame += GPUBatching::Budgets::FRAMES_IN_FLIGHT;
	if (!pool._allocate_in_page(page0, VERTEX_STRIDE * 4, 20, vertex_offset, index_offset) ||
			vertex_offset != 0 || index_offset != 0) {
		r_error = "Released geometry range was not reused after GPU completion.";
		pool.release();
		return false;
	}

	const uint32_t page1 = pool._create_page(320, 80, reason);
	if (page1 == INVALID_PAGE || page1 == page0 ||
			!pool._allocate_in_page(page1, 320, 80, vertex_offset, index_offset)) {
		r_error = "Geometry page growth failed.";
		pool.release();
		return false;
	}

	RenderingServer *rendering_server = RenderingServer::get_singleton();
	if (!rendering_server) {
		r_error = "RenderingServer unavailable for range reuse test.";
		pool.release();
		return false;
	}
	PackedVector3Array positions;
	positions.push_back(Vector3(0, 0, 0));
	positions.push_back(Vector3(1, 0, 0));
	positions.push_back(Vector3(0, 1, 0));
	positions.push_back(Vector3(1, 1, 0));
	PackedVector2Array uvs;
	uvs.push_back(Vector2(0, 0));
	uvs.push_back(Vector2(1, 0));
	uvs.push_back(Vector2(0, 1));
	uvs.push_back(Vector2(1, 1));
	PackedVector3Array normals;
	for (int vertex = 0; vertex < positions.size(); vertex++) {
		normals.push_back(Vector3(0, 0, 1));
	}
	PackedFloat32Array tangents;
	for (int vertex = 0; vertex < positions.size(); vertex++) {
		tangents.push_back(1.0f);
		tangents.push_back(0.0f);
		tangents.push_back(0.0f);
		tangents.push_back(1.0f);
	}
	Vector<int> indices;
	indices.push_back(0);
	indices.push_back(1);
	indices.push_back(2);
	indices.push_back(2);
	indices.push_back(1);
	indices.push_back(3);
	Array arrays;
	arrays.resize(RSE::ARRAY_MAX);
	arrays[RSE::ARRAY_VERTEX] = positions;
	arrays[RSE::ARRAY_NORMAL] = normals;
	arrays[RSE::ARRAY_TANGENT] = tangents;
	arrays[RSE::ARRAY_TEX_UV] = uvs;
	arrays[RSE::ARRAY_INDEX] = indices;
	const RID synthetic_mesh = rendering_server->mesh_create();
	rendering_server->mesh_add_surface_from_arrays(synthetic_mesh, RSE::PRIMITIVE_TRIANGLES, arrays);
	bool conversion_attributes_valid = true;
	auto wait_for_conversions = [&]() {
		WorkerThreadPool *worker_thread_pool = WorkerThreadPool::get_singleton();
		Vector<SurfaceKey> completed_jobs;
		for (const KeyValue<SurfaceKey, ConversionJob *> &entry : pool.conversion_jobs) {
			completed_jobs.push_back(entry.key);
		}
		for (const SurfaceKey &key : completed_jobs) {
			HashMap<SurfaceKey, ConversionJob *, SurfaceKey>::Iterator job_entry = pool.conversion_jobs.find(key);
			if (job_entry == pool.conversion_jobs.end()) {
				continue;
			}
			ConversionJob *job = job_entry->value;
			if (worker_thread_pool) {
				worker_thread_pool->wait_for_task_completion(job->task_id);
			}
			if (!job->success ||
					job->canonical_vertices.size() < int(VERTEX_STRIDE)) {
				conversion_attributes_valid = false;
			} else {
				const uint8_t *vertex = job->canonical_vertices.ptr();
				const float *position = reinterpret_cast<const float *>(vertex);
				const uint32_t normal_bits = pack_snorm4(0.0f, 0.0f, 1.0f, 0.0f);
				const uint32_t tangent_bits = pack_snorm4(1.0f, 0.0f, 0.0f, 1.0f);
				const float *uv = reinterpret_cast<const float *>(vertex + 20);
				conversion_attributes_valid = conversion_attributes_valid &&
						position[0] == 0.0f && position[1] == 0.0f &&
						position[2] == 0.0f &&
						memcmp(vertex + 12, &normal_bits, sizeof(normal_bits)) == 0 &&
						memcmp(vertex + 16, &tangent_bits, sizeof(tangent_bits)) == 0 &&
						uv[0] == 0.0f && uv[1] == 0.0f;
			}
			pool._finalize_conversion(job);
			pool.conversion_jobs.remove(job_entry);
			memdelete(job);
		}
		pool.stats.pending_conversions = pool.conversion_jobs.size();
	};
	Allocation first_use;
	Allocation second_use;
	if (pool.ensure_surface(synthetic_mesh, 0, first_use, reason) || reason != "geometry_pending" ||
			pool.ensure_surface(synthetic_mesh, 0, second_use, reason) || reason != "geometry_pending") {
		r_error = "Initial asynchronous geometry conversion was not queued.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	wait_for_conversions();
	if (!conversion_attributes_valid) {
		r_error = "Canonical conversion did not preserve position, normal, tangent, or UV1.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	if (!pool.ensure_surface(synthetic_mesh, 0, first_use, reason)) {
		r_error = vformat(
				"Asynchronous geometry conversion did not complete: %s pending=%d completed=%d failed=%d",
				reason,
				int(pool.stats.pending_conversions),
				int(pool.stats.completed_conversions),
				int(pool.stats.failed_conversions));
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	if (!pool.ensure_surface(synthetic_mesh, 0, second_use, reason)) {
		r_error = vformat("Completed geometry range was not reusable: %s", reason);
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	if (first_use.page != second_use.page ||
			first_use.range.first_index != second_use.range.first_index ||
			pool.stats.shared_instance_reuses < 1) {
		r_error = "Shared mesh instances did not reuse one geometry range.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}

	Vector<uint8_t> vertex_update;
	vertex_update.resize(positions.size() * sizeof(Vector3));
	memcpy(vertex_update.ptrw(), positions.ptr(), vertex_update.size());
	const uint64_t release_serial_before = pool.get_release_serial();
	rendering_server->mesh_surface_update_vertex_region(synthetic_mesh, 0, 0, vertex_update);
	Allocation updated_geometry;
	if (pool.ensure_surface(synthetic_mesh, 0, updated_geometry, reason) || reason != "geometry_pending") {
		r_error = "Updated surface did not queue an asynchronous geometry conversion.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	wait_for_conversions();
	if (!pool.ensure_surface(synthetic_mesh, 0, updated_geometry, reason) ||
			(updated_geometry.page == first_use.page &&
					updated_geometry.range.first_index == first_use.range.first_index)) {
		r_error = "Surface generation change did not invalidate the cached geometry range.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	// The release has to be published for a consumer that caches the range, and
	// the mesh revision has not changed in this case.
	const uint64_t release_serial_after = pool.get_release_serial();
	const Vector<ReleasedRange> &published_releases = pool.get_recent_releases();
	if (release_serial_after <= release_serial_before ||
			published_releases.is_empty()) {
		r_error = "A released geometry range was not published.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	const ReleasedRange &last_release = published_releases[published_releases.size() - 1];
	if (last_release.mesh_id != synthetic_mesh.get_id() || last_release.surface != 0) {
		r_error = "A released geometry range named the wrong mesh or surface.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}

	pool.invalidate_mesh(synthetic_mesh);
	Allocation after_invalidation;
	if (pool.ensure_surface(synthetic_mesh, 0, after_invalidation, reason) || reason != "geometry_pending") {
		r_error = "Invalidated surface did not queue an asynchronous geometry conversion.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	wait_for_conversions();
	if (!pool.ensure_surface(synthetic_mesh, 0, after_invalidation, reason) ||
			(after_invalidation.page == updated_geometry.page &&
					after_invalidation.range.first_index == updated_geometry.range.first_index)) {
		r_error = "Invalidated geometry range was reused before GPU completion.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}

	RID blend_shape_mesh = rendering_server->mesh_create();
	rendering_server->mesh_set_blend_shape_count(blend_shape_mesh, 1);
	const bool blend_shape_eligible = can_batch_static_surface(blend_shape_mesh, false, reason);
	rendering_server->free_rid(blend_shape_mesh);
	if (blend_shape_eligible || reason != "blend_shape") {
		r_error = "Blend-shape mesh was not rejected.";
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}

	Array nonindexed_arrays;
	nonindexed_arrays.resize(RSE::ARRAY_MAX);
	nonindexed_arrays[RSE::ARRAY_VERTEX] = positions;
	nonindexed_arrays[RSE::ARRAY_TEX_UV] = uvs;
	const RID nonindexed_mesh = rendering_server->mesh_create();
	rendering_server->mesh_add_surface_from_arrays(
			nonindexed_mesh, RSE::PRIMITIVE_TRIANGLES, nonindexed_arrays);
	Allocation nonindexed_allocation;
	if (pool.ensure_surface(
				nonindexed_mesh, 0, nonindexed_allocation, reason) ||
			reason != "geometry_pending") {
		r_error = "Non-indexed geometry conversion was not queued.";
		rendering_server->free_rid(nonindexed_mesh);
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	wait_for_conversions();
	if (!pool.ensure_surface(
				nonindexed_mesh, 0, nonindexed_allocation, reason) ||
			nonindexed_allocation.range.index_count != positions.size()) {
		r_error = "Non-indexed geometry did not synthesize canonical indices.";
		rendering_server->free_rid(nonindexed_mesh);
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	rendering_server->free_rid(nonindexed_mesh);

	RID compressed_mesh = rendering_server->mesh_create();
	rendering_server->mesh_add_surface_from_arrays(
			compressed_mesh,
			RSE::PRIMITIVE_TRIANGLES,
			arrays,
			Array(),
			Dictionary(),
			RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES);
	RendererRD::MeshStorage *compressed_mesh_storage =
			RendererRD::MeshStorage::get_singleton();
	void *compressed_surface = compressed_mesh_storage->mesh_get_surface(
			compressed_mesh, uint32_t(0));
	const uint64_t compressed_format = compressed_mesh_storage->mesh_surface_get_format(
			compressed_surface);
	if ((compressed_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) == 0) {
		r_error = "Synthetic surface was not compressed.";
		rendering_server->free_rid(compressed_mesh);
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	Allocation compressed_allocation;
	if (pool.ensure_surface(
				compressed_mesh, 0, compressed_allocation, reason) ||
			reason != "geometry_pending") {
		r_error = "Compressed geometry conversion was not queued.";
		rendering_server->free_rid(compressed_mesh);
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	wait_for_conversions();
	if (!pool.ensure_surface(
				compressed_mesh, 0, compressed_allocation, reason)) {
		r_error = "Compressed geometry did not convert into the canonical layout.";
		rendering_server->free_rid(compressed_mesh);
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	rendering_server->free_rid(compressed_mesh);

	Array unsupported_arrays;
	unsupported_arrays.resize(RSE::ARRAY_MAX);
	unsupported_arrays[RSE::ARRAY_VERTEX] = positions;
	unsupported_arrays[RSE::ARRAY_INDEX] = indices;
	const RID unsupported_mesh = rendering_server->mesh_create();
	rendering_server->mesh_add_surface_from_arrays(unsupported_mesh, RSE::PRIMITIVE_TRIANGLES, unsupported_arrays);
	Allocation unsupported_allocation;
	if (pool.ensure_surface(unsupported_mesh, 0, unsupported_allocation, reason) ||
			reason != "unsupported_geometry_layout") {
		r_error = "Unsupported surface layout was not rejected.";
		rendering_server->free_rid(unsupported_mesh);
		rendering_server->free_rid(synthetic_mesh);
		pool.release();
		return false;
	}
	rendering_server->free_rid(unsupported_mesh);
	rendering_server->free_rid(synthetic_mesh);
	pool.release();

	BatchingGeometryPool lifecycle_pool;
	RID lifecycle_mesh = rendering_server->mesh_create();
	rendering_server->mesh_add_surface_from_arrays(lifecycle_mesh, RSE::PRIMITIVE_TRIANGLES, arrays);
	Allocation before_clear;
	if (lifecycle_pool.ensure_surface(lifecycle_mesh, 0, before_clear, reason) ||
			reason != "geometry_pending") {
		r_error = "Lifecycle test did not queue initial conversion.";
		rendering_server->free_rid(lifecycle_mesh);
		lifecycle_pool.release();
		return false;
	}
	WorkerThreadPool *worker_thread_pool = WorkerThreadPool::get_singleton();
	for (const KeyValue<SurfaceKey, ConversionJob *> &entry : lifecycle_pool.conversion_jobs) {
		worker_thread_pool->wait_for_task_completion(entry.value->task_id);
		lifecycle_pool._finalize_conversion(entry.value);
		memdelete(entry.value);
	}
	lifecycle_pool.conversion_jobs.clear();
	if (!lifecycle_pool.ensure_surface(lifecycle_mesh, 0, before_clear, reason)) {
		r_error = "Lifecycle test initial conversion did not complete.";
		rendering_server->free_rid(lifecycle_mesh);
		lifecycle_pool.release();
		return false;
	}
	const uint64_t old_revision = lifecycle_pool.entries.begin()->key.mesh_revision;
	rendering_server->mesh_clear(lifecycle_mesh);
	lifecycle_pool.frame_end();
	if (!lifecycle_pool.entries.is_empty()) {
		r_error = "mesh_clear did not invalidate the old geometry range.";
		rendering_server->free_rid(lifecycle_mesh);
		lifecycle_pool.release();
		return false;
	}
	rendering_server->mesh_add_surface_from_arrays(lifecycle_mesh, RSE::PRIMITIVE_TRIANGLES, arrays);
	Allocation after_recreate;
	if (lifecycle_pool.ensure_surface(lifecycle_mesh, 0, after_recreate, reason) ||
			reason != "geometry_pending" ||
			RendererRD::MeshStorage::get_singleton()->mesh_get_structure_revision(lifecycle_mesh) == old_revision) {
		r_error = "Recreated surface reused the stale lifecycle key.";
		rendering_server->free_rid(lifecycle_mesh);
		lifecycle_pool.release();
		return false;
	}
	rendering_server->mesh_clear(lifecycle_mesh);
	for (const KeyValue<SurfaceKey, ConversionJob *> &entry : lifecycle_pool.conversion_jobs) {
		worker_thread_pool->wait_for_task_completion(entry.value->task_id);
		lifecycle_pool._finalize_conversion(entry.value);
		memdelete(entry.value);
	}
	lifecycle_pool.conversion_jobs.clear();
	if (lifecycle_pool.stats.active_ranges != 0 || lifecycle_pool.stats.failed_conversions == 0) {
		r_error = "Stale conversion failure corrupted active range accounting.";
		rendering_server->free_rid(lifecycle_mesh);
		lifecycle_pool.release();
		return false;
	}
	rendering_server->free_rid(lifecycle_mesh);
	lifecycle_pool.release();

	BatchingGeometryPool remove_pool;
	RID remove_mesh = rendering_server->mesh_create();
	rendering_server->mesh_add_surface_from_arrays(remove_mesh, RSE::PRIMITIVE_TRIANGLES, arrays);
	rendering_server->mesh_add_surface_from_arrays(remove_mesh, RSE::PRIMITIVE_TRIANGLES, arrays);
	Allocation remove_surface_zero;
	Allocation remove_surface_one;
	remove_pool.ensure_surface(remove_mesh, 0, remove_surface_zero, reason);
	remove_pool.ensure_surface(remove_mesh, 1, remove_surface_one, reason);
	for (const KeyValue<SurfaceKey, ConversionJob *> &entry : remove_pool.conversion_jobs) {
		worker_thread_pool->wait_for_task_completion(entry.value->task_id);
		remove_pool._finalize_conversion(entry.value);
		memdelete(entry.value);
	}
	remove_pool.conversion_jobs.clear();
	const uint64_t populated_revision =
			RendererRD::MeshStorage::get_singleton()->mesh_get_structure_revision(remove_mesh);
	rendering_server->mesh_surface_remove(remove_mesh, 0);
	remove_pool.frame_end();
	Allocation moved_surface;
	if (populated_revision == 0 ||
			RendererRD::MeshStorage::get_singleton()->mesh_get_structure_revision(remove_mesh) == populated_revision ||
			remove_pool.entries.size() != 0 ||
			remove_pool.ensure_surface(remove_mesh, 0, moved_surface, reason) ||
			reason != "geometry_pending") {
		r_error = "Surface removal did not invalidate shifted surface indices.";
		rendering_server->free_rid(remove_mesh);
		remove_pool.release();
		return false;
	}
	rendering_server->free_rid(remove_mesh);
	remove_pool.release();

	BatchingGeometryPool exhausted_pool;
	exhausted_pool.vertex_byte_budget = 1024;
	exhausted_pool.index_byte_budget = 1024;
	const uint32_t exhausted_page = exhausted_pool._create_page(4096, 4096, reason);
	if (exhausted_page != INVALID_PAGE || !reason.contains("budget")) {
		r_error = "Geometry-pool budget exhaustion was not reported.";
		exhausted_pool.release();
		return false;
	}
	exhausted_pool.release();
	return true;
}
