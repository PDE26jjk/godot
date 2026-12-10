/**************************************************************************/
/*  frame_graph.cpp                                                       */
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
/* The above copyright notice and this permission notice shall be         */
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

#include "frame/frame_graph.h"

const char *get_pass_kind_name(PassKind p_kind) {
	switch (p_kind) {
		case PASS_RASTER:
			return "raster";
		case PASS_COMPUTE:
			return "compute";
		case PASS_COPY:
			return "copy";
		case PASS_RAYTRACE:
			return "raytrace";
		case PASS_UNSAFE:
			return "unsafe";
		default:
			return "unknown";
	}
}

const char *get_stage_anchor_name(StageAnchor p_anchor) {
	switch (p_anchor) {
		case ANCHOR_UPDATE:
			return "UPDATE";
		case ANCHOR_SHADOWS:
			return "SHADOWS";
		case ANCHOR_PRE_OPAQUE:
			return "PRE_OPAQUE";
		case ANCHOR_DEPTH_PREPASS:
			return "DEPTH_PREPASS";
		case ANCHOR_OPAQUE:
			return "OPAQUE";
		case ANCHOR_LIGHTING_INPUTS:
			return "LIGHTING_INPUTS";
		case ANCHOR_LIGHTING:
			return "LIGHTING";
		case ANCHOR_POST_OPAQUE:
			return "POST_OPAQUE";
		case ANCHOR_SKY:
			return "SKY";
		case ANCHOR_POST_SKY:
			return "POST_SKY";
		case ANCHOR_PRE_TRANSPARENT:
			return "PRE_TRANSPARENT";
		case ANCHOR_FORWARD:
			return "FORWARD";
		case ANCHOR_TRANSPARENT_PREPASS:
			return "TRANSPARENT_PREPASS";
		case ANCHOR_TRANSPARENT_INPUTS:
			return "TRANSPARENT_INPUTS";
		case ANCHOR_TRANSPARENT:
			return "TRANSPARENT";
		case ANCHOR_POST_TRANSPARENT:
			return "POST_TRANSPARENT";
		case ANCHOR_UPSCALE:
			return "UPSCALE";
		case ANCHOR_PRESENT:
			return "PRESENT";
		default:
			return "unknown";
	}
}

Vector3i TextureDesc::resolve_size(const FrameSize &p_frame) const {
	Vector2i extent = size;
	switch (size_mode) {
		case TEXTURE_SIZE_EXPLICIT: {
			extent = size;
		} break;
		case TEXTURE_SIZE_INTERNAL: {
			extent = p_frame.internal_size;
		} break;
		case TEXTURE_SIZE_SCALED: {
			const int divisor = int(MAX(downsample, 1u));
			extent.x = (p_frame.internal_size.x + divisor - 1) / divisor;
			extent.y = (p_frame.internal_size.y + divisor - 1) / divisor;
		} break;
		case TEXTURE_SIZE_COMPUTED: {
			if (compute_size) {
				return compute_size(p_frame, compute_size_userdata);
			}
			extent = p_frame.internal_size;
		} break;
	}
	const int third = type == RD::TEXTURE_TYPE_3D ? int(depth) : int(array_layers);
	return Vector3i(MAX(extent.x, 1), MAX(extent.y, 1), MAX(third, 1));
}

FrameGraph::FrameGraph() {
}

FrameGraph::~FrameGraph() {
	release();
}

void FrameGraph::release() {
	reset();
	for (uint32_t index = 0; index < histories.size(); index++) {
		_release_history(histories.write[index]);
	}
	histories.clear();
	history_by_name.clear();
	RenderingDevice *rd = RD::get_singleton();
	for (uint32_t index = 0; index < pool.size(); index++) {
		PoolEntry &entry = pool.write[index];
		if (rd && entry.rid.is_valid()) {
			rd->free_rid(entry.rid);
		}
		entry.rid = RID();
	}
	pool.clear();
}

void FrameGraph::begin_frame(const FrameSize &p_size) {
	reset();
	frame_size = p_size;
	frame_open = true;
}

void FrameGraph::end_frame() {
	// The slot of a history moves once per call, after every pass of the call has
	// read the frame it named. A call that failed drops its records without
	// rotating, so the next call reads the frame it expected. A history no
	// feature asked for in this call is released here.
	Vector<HistoryStorage> kept;
	for (uint32_t index = 0; index < histories.size(); index++) {
		HistoryStorage storage = histories[index];
		if (!storage.touched) {
			_release_history(storage);
			continue;
		}
		if (storage.buffer_count > 0) {
			storage.slot = (storage.slot + 1) % storage.buffer_count;
		}
		storage.touched = false;
		kept.push_back(storage);
	}
	histories = kept;
	history_by_name.clear();
	for (uint32_t index = 0; index < histories.size(); index++) {
		history_by_name.insert(histories[index].name, index);
	}
	reset();
}

void FrameGraph::reset() {
	for (uint32_t index = 0; index < resources.size(); index++) {
		ResourceRecord &record = resources.write[index];
		if (record.lifetime == LIFETIME_TRANSIENT) {
			_release_resolved(record);
		}
	}
	for (uint32_t index = 0; index < pool.size(); index++) {
		pool.write[index].in_use = false;
	}
	schedule.clear();
	pass_order.clear();
	removed_passes.clear();
	skipped_passes.clear();
	reports.clear();
	resources.clear();
	passes.clear();
	list_storage.clear();
	frame_open = false;
	compiled = false;
	statistics = Statistics();
}

FrameGraph::PassBuilder FrameGraph::add_pass(const String &p_name, PassKind p_kind, StageAnchor p_anchor) {
	ERR_FAIL_COND_V_MSG(!frame_open, PassBuilder(),
			vformat("add_pass(%s): the call is not open.", p_name));

	PassRecord record;
	record.name = p_name;
	record.kind = p_kind;
	record.anchor = p_anchor;
	record.insertion_index = uint32_t(passes.size());
	passes.push_back(record);
	return PassBuilder(this, record.insertion_index);
}

FrameGraph::PassRecord *FrameGraph::_get_pass(PassHandle p_handle, const char *p_where) {
	ERR_FAIL_COND_V_MSG(!p_handle.is_valid(), nullptr,
			vformat("%s: an invalid pass handle was used.", p_where));
	ERR_FAIL_COND_V_MSG(size_t(p_handle.index) >= passes.size(), nullptr,
			vformat("%s: pass %d is past the %d passes of this call.", p_where,
					int(p_handle.index), int(passes.size())));
	return &passes.write[p_handle.index];
}

const FrameGraph::PassRecord *FrameGraph::get_pass(PassHandle p_handle) const {
	if (!p_handle.is_valid() || size_t(p_handle.index) >= passes.size()) {
		return nullptr;
	}
	return &passes[p_handle.index];
}

PassHandle FrameGraph::PassBuilder::get_handle() const {
	PassHandle handle;
	if (graph) {
		handle.index = index;
	}
	return handle;
}

void FrameGraph::PassBuilder::read(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "read: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "read");
	ERR_FAIL_NULL(record);
	ERR_FAIL_COND_MSG(!p_resource.is_valid(), "read: the resource handle is invalid.");
	PassAccess access;
	access.resource = p_resource;
	record->reads.push_back(access);
}

void FrameGraph::PassBuilder::read_optional(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "read_optional: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "read_optional");
	ERR_FAIL_NULL(record);
	ERR_FAIL_COND_MSG(!p_resource.is_valid(), "read_optional: the resource handle is invalid.");
	PassAccess access;
	access.resource = p_resource;
	access.optional = true;
	record->reads.push_back(access);
}

void FrameGraph::PassBuilder::write(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "write: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "write");
	ERR_FAIL_NULL(record);
	ERR_FAIL_COND_MSG(!p_resource.is_valid(), "write: the resource handle is invalid.");
	PassAccess access;
	access.resource = p_resource;
	record->writes.push_back(access);
}

void FrameGraph::PassBuilder::depends_on(PassHandle p_pass) {
	ERR_FAIL_COND_MSG(!graph, "depends_on: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "depends_on");
	ERR_FAIL_NULL(record);
	ERR_FAIL_COND_MSG(!p_pass.is_valid(), "depends_on: the pass handle is invalid.");
	record->dependencies.push_back(p_pass);
}

void FrameGraph::PassBuilder::record(PassRecordFunction p_callback, void *p_userdata) {
	ERR_FAIL_COND_MSG(!graph, "record: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "record");
	ERR_FAIL_NULL(record);
	record->record = p_callback;
	record->record_userdata = p_userdata;
}

void FrameGraph::PassBuilder::keep() {
	ERR_FAIL_COND_MSG(!graph, "keep: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "keep");
	ERR_FAIL_NULL(record);
	record->kept = true;
}

RID FrameGraph::PassContext::texture(ResourceHandle p_handle) const {
	ERR_FAIL_NULL_V(graph, RID());
	return graph->get_texture_rid(p_handle);
}

RID FrameGraph::PassContext::buffer(ResourceHandle p_handle) const {
	ERR_FAIL_NULL_V(graph, RID());
	return graph->get_buffer_rid(p_handle);
}

RID FrameGraph::PassContext::acceleration_structure(ResourceHandle p_handle) const {
	ERR_FAIL_NULL_V(graph, RID());
	return graph->get_acceleration_structure_rid(p_handle);
}

void *FrameGraph::PassContext::list(ResourceHandle p_handle) const {
	ERR_FAIL_NULL_V(graph, nullptr);
	return graph->get_list_data(p_handle);
}

uint32_t FrameGraph::PassContext::generation(ResourceHandle p_handle) const {
	ERR_FAIL_NULL_V(graph, 0);
	return graph->get_generation(p_handle);
}

ResourceHandle FrameGraph::_add_resource(const String &p_name, ResourceKind p_kind) {
	ResourceHandle handle;
	handle.index = uint32_t(resources.size());
	handle.kind = uint32_t(p_kind);

	ResourceRecord record;
	record.name = p_name;
	record.kind = p_kind;
	resources.push_back(record);
	list_storage.resize(resources.size());
	return handle;
}

ResourceHandle FrameGraph::create_texture(const String &p_name, const TextureDesc &p_desc) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_TEXTURE);
	ResourceRecord &record = resources.write[handle.index];
	record.texture = p_desc;
	record.lifetime = LIFETIME_TRANSIENT;
	_refresh_statistics();
	return handle;
}

ResourceHandle FrameGraph::create_buffer(const String &p_name, const BufferDesc &p_desc) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_BUFFER);
	ResourceRecord &record = resources.write[handle.index];
	record.buffer = p_desc;
	record.lifetime = LIFETIME_TRANSIENT;
	_refresh_statistics();
	return handle;
}

ResourceHandle FrameGraph::create_list(const String &p_name, const ListDesc &p_desc) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_LIST);
	ResourceRecord &record = resources.write[handle.index];
	record.list = p_desc;
	record.lifetime = LIFETIME_TRANSIENT;
	list_storage.write[handle.index].resize(size_t(p_desc.element_size) * size_t(p_desc.capacity));
	_refresh_statistics();
	return handle;
}

ResourceHandle FrameGraph::external_texture(const String &p_name, RID p_texture) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_TEXTURE);
	ResourceRecord &record = resources.write[handle.index];
	record.lifetime = LIFETIME_EXTERNAL;
	record.external_rid = p_texture;
	record.resolved_rid = p_texture;
	_refresh_statistics();
	return handle;
}

ResourceHandle FrameGraph::external_buffer(const String &p_name, RID p_buffer) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_BUFFER);
	ResourceRecord &record = resources.write[handle.index];
	record.lifetime = LIFETIME_EXTERNAL;
	record.external_rid = p_buffer;
	record.resolved_rid = p_buffer;
	_refresh_statistics();
	return handle;
}

ResourceHandle FrameGraph::external_acceleration_structure(const String &p_name, RID p_structure) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_ACCELERATION_STRUCTURE);
	ResourceRecord &record = resources.write[handle.index];
	record.lifetime = LIFETIME_EXTERNAL;
	record.external_rid = p_structure;
	record.resolved_rid = p_structure;
	_refresh_statistics();
	return handle;
}

ResourceHandle FrameGraph::create_history_texture(const String &p_name, const TextureDesc &p_desc, uint32_t p_buffer_count) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_TEXTURE);
	ResourceRecord &record = resources.write[handle.index];
	record.lifetime = LIFETIME_HISTORY;
	record.texture = p_desc;
	record.history_buffer_count = MAX(p_buffer_count, 1u);

	// The buffers outlive the call, so they sit beside the records and are found
	// again by name. A history that a feature stops asking for is released with
	// the graph rather than with the call.
	uint32_t storage_index = UINT32_MAX;
	const uint32_t *existing = history_by_name.getptr(p_name);
	if (existing) {
		storage_index = *existing;
	} else {
		storage_index = uint32_t(histories.size());
		histories.push_back(HistoryStorage());
		history_by_name.insert(p_name, storage_index);
	}
	HistoryStorage &storage = histories.write[storage_index];
	storage.name = p_name;
	storage.desc = p_desc;
	storage.buffer_count = record.history_buffer_count;
	storage.touched = true;

	record.history_buffers = storage.buffers;
	record.history_slot = storage.slot;
	_refresh_statistics();
	return handle;
}

bool FrameGraph::_resolve_texture(ResourceRecord &r_record) {
	if (r_record.resolved_rid.is_valid()) {
		return true;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);

	const Vector3i extent = r_record.texture.resolve_size(frame_size);
	RD::TextureFormat format;
	format.format = r_record.texture.format;
	format.width = uint32_t(extent.x);
	format.height = uint32_t(extent.y);
	format.texture_type = r_record.texture.type;
	format.usage_bits = r_record.texture.usage_bits;
	format.mipmaps = r_record.texture.mipmaps;
	format.array_layers = r_record.texture.array_layers;
	format.depth = r_record.texture.type == RD::TEXTURE_TYPE_3D ? uint32_t(extent.z) : MAX(r_record.texture.depth, 1u);

	r_record.resolved_rid = rd->texture_create(format, RD::TextureView());
	return r_record.resolved_rid.is_valid();
}

bool FrameGraph::_resolve_buffer(ResourceRecord &r_record) {
	if (r_record.resolved_rid.is_valid()) {
		return true;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	ERR_FAIL_COND_V(r_record.buffer.size == 0, false);

	r_record.resolved_rid = rd->storage_buffer_create(
			r_record.buffer.size, Span<uint8_t>(), r_record.buffer.usage);
	return r_record.resolved_rid.is_valid();
}

void FrameGraph::_release_resolved(ResourceRecord &r_record) {
	if (r_record.lifetime != LIFETIME_TRANSIENT) {
		return;
	}
	if (r_record.resolved_rid.is_valid()) {
		RenderingDevice *rd = RD::get_singleton();
		if (rd) {
			rd->free_rid(r_record.resolved_rid);
		}
		r_record.resolved_rid = RID();
	}
}

void FrameGraph::_release_history(HistoryStorage &r_storage) {
	RenderingDevice *rd = RD::get_singleton();
	for (uint32_t index = 0; index < r_storage.buffers.size(); index++) {
		if (rd && r_storage.buffers[index].is_valid()) {
			rd->free_rid(r_storage.buffers[index]);
		}
	}
	r_storage.buffers.clear();
}

FrameGraph::ResourceRecord *FrameGraph::_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where) {
	ERR_FAIL_COND_V_MSG(!p_handle.is_valid(), nullptr,
			vformat("%s: an invalid resource handle was used.", p_where));
	ERR_FAIL_COND_V_MSG(p_handle.kind != uint32_t(p_kind), nullptr,
			vformat("%s: handle %d names kind %d, not %d.", p_where,
					int(p_handle.index), int(p_handle.kind), int(p_kind)));
	ERR_FAIL_COND_V_MSG(size_t(p_handle.index) >= resources.size(), nullptr,
			vformat("%s: handle %d is past the %d resources of this call.", p_where,
					int(p_handle.index), int(resources.size())));
	return &resources.write[p_handle.index];
}

const FrameGraph::ResourceRecord *FrameGraph::_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where) const {
	if (!p_handle.is_valid() || p_handle.kind != uint32_t(p_kind) ||
			size_t(p_handle.index) >= resources.size()) {
		return nullptr;
	}
	return &resources[p_handle.index];
}

RID FrameGraph::get_texture_rid(ResourceHandle p_handle) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_TEXTURE, "get_texture_rid");
	ERR_FAIL_NULL_V(record, RID());
	if (record->lifetime == LIFETIME_HISTORY) {
		return get_history_rid(p_handle, 0);
	}
	if (record->pool_index != UINT32_MAX) {
		// The compilation assigned this transient to a pooled resource, which is
		// the RID every pass of this call has to see.
		return _acquire_pool_rid(pool.write[record->pool_index]);
	}
	ERR_FAIL_COND_V_MSG(!compiled, RID(),
			"get_texture_rid: a transient has no RID before the graph is compiled.");
	if (!_resolve_texture(*record)) {
		return RID();
	}
	return record->resolved_rid;
}

RID FrameGraph::get_buffer_rid(ResourceHandle p_handle) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_BUFFER, "get_buffer_rid");
	ERR_FAIL_NULL_V(record, RID());
	if (record->pool_index != UINT32_MAX) {
		return _acquire_pool_rid(pool.write[record->pool_index]);
	}
	ERR_FAIL_COND_V_MSG(!compiled, RID(),
			"get_buffer_rid: a transient has no RID before the graph is compiled.");
	if (!_resolve_buffer(*record)) {
		return RID();
	}
	return record->resolved_rid;
}

RID FrameGraph::get_acceleration_structure_rid(ResourceHandle p_handle) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_ACCELERATION_STRUCTURE, "get_acceleration_structure_rid");
	ERR_FAIL_NULL_V(record, RID());
	return record->resolved_rid;
}

RID FrameGraph::get_history_rid(ResourceHandle p_handle, uint32_t p_frames_back) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_TEXTURE, "get_history_rid");
	ERR_FAIL_NULL_V(record, RID());
	ERR_FAIL_COND_V_MSG(record->lifetime != LIFETIME_HISTORY, RID(),
			"get_history_rid: the handle does not name a history resource.");

	const uint32_t *storage_index = history_by_name.getptr(record->name);
	ERR_FAIL_NULL_V(storage_index, RID());
	HistoryStorage &storage = histories.write[*storage_index];
	ERR_FAIL_COND_V(storage.buffer_count == 0, RID());

	if (storage.buffers.size() < int(storage.buffer_count)) {
		RenderingDevice *rd = RD::get_singleton();
		ERR_FAIL_NULL_V(rd, RID());
		const Vector3i extent = storage.desc.resolve_size(frame_size);
		RD::TextureFormat format;
		format.format = storage.desc.format;
		format.width = uint32_t(extent.x);
		format.height = uint32_t(extent.y);
		format.texture_type = storage.desc.type;
		format.usage_bits = storage.desc.usage_bits;
		format.mipmaps = storage.desc.mipmaps;
		format.array_layers = storage.desc.array_layers;
		format.depth = storage.desc.type == RD::TEXTURE_TYPE_3D ? uint32_t(extent.z) : MAX(storage.desc.depth, 1u);
		while (storage.buffers.size() < int(storage.buffer_count)) {
			storage.buffers.push_back(rd->texture_create(format, RD::TextureView()));
		}
	}

	record->history_buffers = storage.buffers;
	record->history_slot = storage.slot;

	const uint32_t frames_back = MIN(p_frames_back, storage.buffer_count - 1);
	const uint32_t slot = (storage.slot + storage.buffer_count - frames_back) % storage.buffer_count;
	return storage.buffers[slot];
}

Vector3i FrameGraph::get_texture_size(ResourceHandle p_handle) const {
	const ResourceRecord *record = _get_record(p_handle, RESOURCE_TEXTURE, "get_texture_size");
	ERR_FAIL_NULL_V(record, Vector3i());
	return record->texture.resolve_size(frame_size);
}

uint32_t FrameGraph::get_buffer_size(ResourceHandle p_handle) const {
	const ResourceRecord *record = _get_record(p_handle, RESOURCE_BUFFER, "get_buffer_size");
	ERR_FAIL_NULL_V(record, 0);
	return record->buffer.size;
}

void *FrameGraph::get_list_data(ResourceHandle p_handle) const {
	if (!p_handle.is_valid() || p_handle.kind != uint32_t(RESOURCE_LIST) ||
			size_t(p_handle.index) >= list_storage.size()) {
		return nullptr;
	}
	return const_cast<uint8_t *>(list_storage[p_handle.index].ptr());
}

uint32_t FrameGraph::get_list_capacity(ResourceHandle p_handle) const {
	const ResourceRecord *record = _get_record(p_handle, RESOURCE_LIST, "get_list_capacity");
	ERR_FAIL_NULL_V(record, 0);
	return record->list.capacity;
}

Vector3i FrameGraph::get_pool_resolved_size(ResourceHandle p_handle) const {
	if (!p_handle.is_valid() || size_t(p_handle.index) >= resources.size()) {
		return Vector3i();
	}
	const uint32_t pool_index = resources[p_handle.index].pool_index;
	if (pool_index == UINT32_MAX || pool_index >= pool.size()) {
		return Vector3i();
	}
	return pool[pool_index].resolved_size;
}

uint32_t FrameGraph::get_generation(ResourceHandle p_handle) const {
	if (!p_handle.is_valid() || size_t(p_handle.index) >= resources.size()) {
		return 0;
	}
	return resources[p_handle.index].generation;
}

const FrameGraph::ResourceRecord *FrameGraph::get_resource(ResourceHandle p_handle) const {
	if (!p_handle.is_valid() || size_t(p_handle.index) >= resources.size()) {
		return nullptr;
	}
	return &resources[p_handle.index];
}

void FrameGraph::export_resource(ResourceHandle p_handle) {
	if (!p_handle.is_valid() || size_t(p_handle.index) >= resources.size()) {
		ERR_FAIL_MSG("export_resource: an invalid resource handle was used.");
	}
	resources.write[p_handle.index].exported = true;
}

void FrameGraph::skip_pass(const String &p_name, StageAnchor p_anchor, const String &p_reason) {
	RemovedPass skipped;
	skipped.reason = vformat("%s (%s): %s", p_name, get_stage_anchor_name(p_anchor), p_reason);
	skipped_passes.push_back(skipped);
}

void FrameGraph::_refresh_statistics() {
	statistics = Statistics();
	for (uint32_t index = 0; index < resources.size(); index++) {
		const ResourceRecord &record = resources[index];
		switch (record.kind) {
			case RESOURCE_TEXTURE: {
				statistics.textures++;
				if (record.lifetime == LIFETIME_TRANSIENT) {
					const Vector3i extent = record.texture.resolve_size(frame_size);
					// The dump reports the exact format; this is an order of magnitude
					// for the budget, so it assumes eight bytes per texel.
					statistics.transient_texture_bytes +=
							uint64_t(extent.x) * uint64_t(extent.y) * uint64_t(extent.z) * 8;
				}
			} break;
			case RESOURCE_BUFFER: {
				statistics.buffers++;
			} break;
			case RESOURCE_ACCELERATION_STRUCTURE: {
				statistics.acceleration_structures++;
			} break;
			case RESOURCE_LIST: {
				statistics.lists++;
			} break;
			default:
				break;
		}
		if (record.lifetime == LIFETIME_TRANSIENT) {
			statistics.transients++;
		} else if (record.lifetime == LIFETIME_EXTERNAL) {
			statistics.externals++;
		} else {
			statistics.histories++;
		}
	}
}
