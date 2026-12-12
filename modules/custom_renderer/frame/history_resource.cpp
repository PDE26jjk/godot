/**************************************************************************/
/*  history_resource.cpp                                                  */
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

#include "frame/history_resource.h"

HistoryResource::~HistoryResource() {
	release();
}

void HistoryResource::_release_entry(Entry &r_entry) {
	RenderingDevice *rd = RD::get_singleton();
	for (uint32_t index = 0; index < r_entry.buffers.size(); index++) {
		if (rd && r_entry.buffers[index].is_valid()) {
			rd->free_rid(r_entry.buffers[index]);
		}
	}
	r_entry.buffers.clear();
}

RID HistoryResource::_create_buffer(const TextureDesc &p_desc, const Vector3i &p_size) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());

	RD::TextureFormat format;
	format.format = p_desc.format;
	format.width = uint32_t(p_size.x);
	format.height = uint32_t(p_size.y);
	format.texture_type = p_desc.type;
	format.usage_bits = p_desc.usage_bits;
	format.mipmaps = p_desc.mipmaps;
	format.array_layers = p_desc.array_layers;
	format.depth = p_desc.type == RD::TEXTURE_TYPE_3D ? uint32_t(p_size.z) : MAX(p_desc.depth, 1u);
	return rd->texture_create(format, RD::TextureView());
}

RID HistoryResource::get_buffer(const String &p_name, const TextureDesc &p_desc, const Vector3i &p_size,
		uint32_t p_buffer_count, uint32_t p_frames_back) {
	const uint32_t count = MAX(p_buffer_count, 1u);
	Entry *entry = entries.getptr(p_name);
	if (!entry) {
		entries.insert(p_name, Entry());
		entry = entries.getptr(p_name);
	}

	// A history that changed its size or its buffer count is rebuilt as a whole, so a
	// resize never leaves a buffer of the old size in the ring.
	if (entry->ring.count != count || entry->size != p_size ||
			entry->desc.format != p_desc.format || entry->desc.type != p_desc.type ||
			entry->desc.usage_bits != p_desc.usage_bits || entry->desc.mipmaps != p_desc.mipmaps ||
			entry->desc.array_layers != p_desc.array_layers) {
		_release_entry(*entry);
		entry->desc = p_desc;
		entry->size = p_size;
		entry->ring.reset(count);
		entry->previous_valid = false;
		entry->written = false;
	}

	while (entry->buffers.size() < int(count)) {
		const RID buffer = _create_buffer(p_desc, p_size);
		if (!buffer.is_valid()) {
			return RID();
		}
		entry->buffers.push_back(buffer);
	}

	return entry->buffers[entry->ring.index_for(p_frames_back)];
}

void HistoryResource::recreate() {
	for (const KeyValue<String, Entry> &pair : entries) {
		Entry &entry = entries[pair.key];
		_release_entry(entry);
		entry.ring = HistoryRing();
		entry.previous_valid = false;
		entry.written = false;
		entry.size = Vector3i();
	}
}

bool HistoryResource::has_previous(const StringName &p_name, const Vector2i &p_extent) const {
	const Entry *entry = entries.getptr(p_name);
	return entry && entry->previous_valid && entry->size == Vector3i(p_extent.x, p_extent.y, 1);
}

void HistoryResource::commit_write(const StringName &p_name) {
	Entry *entry = entries.getptr(p_name);
	if (entry) {
		entry->written = true;
	}
}

void HistoryResource::rotate() {
	for (KeyValue<String, Entry> &pair : entries) {
		Entry &entry = pair.value;
		entry.previous_valid = entry.written;
		entry.written = false;
		entry.ring.advance();
	}
}

void HistoryResource::begin_world_frame(uint64_t p_frame) {
	if (has_world_frame && world_frame != p_frame) {
		rotate();
	}
	world_frame = p_frame;
	has_world_frame = true;
}

void HistoryResource::release() {
	has_world_frame = false;
	for (const KeyValue<String, Entry> &pair : entries) {
		_release_entry(entries[pair.key]);
	}
	entries.clear();
}

uint32_t HistoryResource::get_buffer_count(const String &p_name) const {
	const Entry *entry = entries.getptr(p_name);
	return entry ? entry->ring.count : 0;
}

bool HistoryResource::has(const String &p_name) const {
	return entries.has(p_name);
}
