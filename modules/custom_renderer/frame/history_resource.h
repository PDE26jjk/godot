/**************************************************************************/
/*  history_resource.h                                                    */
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

#ifndef HISTORY_RESOURCE_H
#define HISTORY_RESOURCE_H

#include "frame/frame_graph_types.h"

#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/vector.h"

// The ring of one history: which buffer a frame number means, and which buffer the
// current frame writes. It is split out of the entry on purpose, because this is
// the arithmetic a wrong implementation gets wrong and it needs no device to
// check; creating the buffers is the only device part of a history.
struct HistoryRing {
	uint32_t count = 0;
	uint32_t slot = 0;

	// Zero is the frame the call writes, one the frame before it. A frame past the
	// oldest one is clamped to it, because the ring has nothing older to give.
	uint32_t index_for(uint32_t p_frames_back) const {
		if (count == 0) {
			return 0;
		}
		const uint32_t frames_back = MIN(p_frames_back, count - 1);
		return (slot + count - frames_back) % count;
	}

	// Moves to the next frame the call writes. The owner decides when: the viewport
	// once per call, a world history once per engine frame.
	void advance() {
		if (count > 0) {
			slot = (slot + 1) % count;
		}
	}

	void reset(uint32_t p_count) {
		count = p_count;
		slot = 0;
	}
};

// The buffers of the histories a scope keeps. One instance belongs to a viewport,
// which recreates it on resize and rotates it once per call, and one to a feature
// that owns a world history, which rotates it once per engine frame. The graph
// never owns one.
class HistoryResource : public FrameGraphHistory {
public:
	// A resize gives every history a new size, so the old buffers are released and
	// the next request creates the new ones.
	void recreate();

	void rotate();
	void commit_write(const StringName &p_name);
	bool has_previous(const StringName &p_name, const Vector2i &p_extent) const;
	// All views of one engine frame share the current world-history slot.
	void begin_world_frame(uint64_t p_frame);
	void release();

	// The number of buffers a history of this name holds, and whether it exists.
	uint32_t get_buffer_count(const String &p_name) const;
	bool has(const String &p_name) const;
	int get_slot(const String &p_name) const override {
		const Entry *entry = entries.getptr(p_name);
		return entry ? int(entry->ring.slot) : -1;
	}

	~HistoryResource() override;

	RID get_buffer(const String &p_name, const TextureDesc &p_desc, const Vector3i &p_size,
			uint32_t p_buffer_count, uint32_t p_frames_back) override;

private:
	struct Entry {
		TextureDesc desc;
		Vector3i size;
		HistoryRing ring;
		bool previous_valid = false;
		bool written = false;
		Vector<RID> buffers;
	};

	HashMap<String, Entry> entries;
	uint64_t world_frame = 0;
	bool has_world_frame = false;

	void _release_entry(Entry &r_entry);
	RID _create_buffer(const TextureDesc &p_desc, const Vector3i &p_size);
};

#endif // HISTORY_RESOURCE_H
