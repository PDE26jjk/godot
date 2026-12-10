/**************************************************************************/
/*  frame_graph.h                                                         */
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

#ifndef FRAME_GRAPH_H
#define FRAME_GRAPH_H

#include "frame/frame_graph_types.h"

#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "core/templates/vector.h"

// One frame graph per rendered call. A feature describes the resources it needs
// and the passes that use them; the graph owns the records, resolves the sizes
// and hands a pass the RIDs it declared.
//
// The graph does not decide the order. A pass names its anchor and, if it needs
// one, the pass it must follow; the graph keeps the anchors in order and sorts
// inside one anchor, which is where an edge may still reorder.
class FrameGraph {
public:
	// What one resource is, for the passes, the validation and the dump.
	struct ResourceRecord {
		String name;
		ResourceKind kind = RESOURCE_KIND_COUNT;
		ResourceLifetime lifetime = LIFETIME_TRANSIENT;

		TextureDesc texture;
		BufferDesc buffer;
		ListDesc list;

		// An external resource carries the RID it was registered with. A transient
		// gets its RID when it is resolved, and a history gets the buffer of the
		// frame the reader named.
		RID external_rid;
		RID resolved_rid;
		uint32_t generation = 0;

		// History only: how many frames it keeps and which one this frame writes.
		uint32_t history_buffer_count = 0;
		uint32_t history_slot = 0;
		Vector<RID> history_buffers;

		bool exported = false;
		bool kept = false;
	};

	// What one call holds, for the statistics and the self-test.
	struct Statistics {
		uint32_t textures = 0;
		uint32_t buffers = 0;
		uint32_t acceleration_structures = 0;
		uint32_t lists = 0;
		uint32_t transients = 0;
		uint32_t externals = 0;
		uint32_t histories = 0;
		uint64_t transient_texture_bytes = 0;
	};

	// What a pass declared about one resource.
	struct PassAccess {
		ResourceHandle resource;
		bool optional = false;
	};

	// What the callback of a pass receives. It hands out the resources the pass
	// declared and nothing else, so a pass cannot reach one it did not name; the
	// validation mode reports a use the graph did not hand out.
	struct PassContext {
		FrameGraph *graph = nullptr;
		PassHandle pass;
		String name;
		PassKind kind = PASS_RASTER;
		StageAnchor anchor = ANCHOR_UPDATE;
		FrameSize frame;

		RID texture(ResourceHandle p_handle) const;
		RID buffer(ResourceHandle p_handle) const;
		RID acceleration_structure(ResourceHandle p_handle) const;
		void *list(ResourceHandle p_handle) const;
		uint32_t generation(ResourceHandle p_handle) const;
	};

	// What a pass calls to record itself. Same reasoning as TextureSizeFunction:
	// a function pointer and a user pointer keep the record trivially relocatable.
	typedef void (*PassRecordFunction)(PassContext &p_context, void *p_userdata);

	// One pass of the frame: where it sits, what it declared, and what it records.
	struct PassRecord {
		String name;
		PassKind kind = PASS_RASTER;
		StageAnchor anchor = ANCHOR_UPDATE;
		uint32_t insertion_index = 0;
		Vector<PassAccess> reads;
		Vector<PassAccess> writes;
		Vector<PassHandle> dependencies;
		PassRecordFunction record = nullptr;
		void *record_userdata = nullptr;
	};

	// What a feature holds while it declares one pass. It is a thin view of one
	// record, so a feature can add accesses and attach the recording but cannot
	// reorder the frame or read the other passes.
	class PassBuilder {
		friend class FrameGraph;
		FrameGraph *graph = nullptr;
		uint32_t index = UINT32_MAX;
		PassBuilder(FrameGraph *p_graph, uint32_t p_index) :
				graph(p_graph), index(p_index) {}

	public:
		PassBuilder() = default;

		PassHandle get_handle() const;
		bool is_valid() const { return graph != nullptr; }

		void read(ResourceHandle p_resource);
		void read_optional(ResourceHandle p_resource);
		void write(ResourceHandle p_resource);
		void depends_on(PassHandle p_pass);
		void record(PassRecordFunction p_callback, void *p_userdata = nullptr);
	};

	FrameGraph();
	~FrameGraph();

	// Starts a call. The records of the previous call are dropped and the sizes a
	// feature may derive from are fixed for the call.
	void begin_frame(const FrameSize &p_size);
	// Rotates the history buffers and releases the transients of the call.
	void end_frame();
	// Drops every record without rotating a history, for a call that failed.
	void reset();

	const FrameSize &get_frame_size() const { return frame_size; }
	bool is_frame_open() const { return frame_open; }

	// Transient resources. The description is kept as written; the size is
	// resolved against the frame when the resource is resolved.
	ResourceHandle create_texture(const String &p_name, const TextureDesc &p_desc);
	ResourceHandle create_buffer(const String &p_name, const BufferDesc &p_desc);
	ResourceHandle create_list(const String &p_name, const ListDesc &p_desc);

	// Resources somebody else owns. They enter the graph so that a pass can
	// declare them, and they are never released here.
	ResourceHandle external_texture(const String &p_name, RID p_texture);
	ResourceHandle external_buffer(const String &p_name, RID p_buffer);
	ResourceHandle external_acceleration_structure(const String &p_name, RID p_structure);

	// A resource that keeps its content across frames. `p_buffer_count` is the
	// number of frames it holds, so two is previous and current.
	ResourceHandle create_history_texture(const String &p_name, const TextureDesc &p_desc, uint32_t p_buffer_count);

	// Resolution. The RID of a transient is created on the first call and stays
	// the same for the rest of the call.
	RID get_texture_rid(ResourceHandle p_handle);
	RID get_buffer_rid(ResourceHandle p_handle);
	RID get_acceleration_structure_rid(ResourceHandle p_handle);
	RID get_history_rid(ResourceHandle p_handle, uint32_t p_frames_back);

	Vector3i get_texture_size(ResourceHandle p_handle) const;
	uint32_t get_buffer_size(ResourceHandle p_handle) const;
	void *get_list_data(ResourceHandle p_handle) const;
	uint32_t get_list_capacity(ResourceHandle p_handle) const;

	// The identity a cache or a framebuffer must not outlive.
	uint32_t get_generation(ResourceHandle p_handle) const;

	const ResourceRecord *get_resource(ResourceHandle p_handle) const;
	uint32_t get_resource_count() const { return uint32_t(resources.size()); }
	const Statistics &get_statistics() const { return statistics; }

	// Adds a pass at an anchor and returns the view a feature declares it with.
	// The order of the call is the order of the anchors; inside one anchor the
	// insertion order decides unless a pass names a dependency.
	PassBuilder add_pass(const String &p_name, PassKind p_kind, StageAnchor p_anchor);

	const PassRecord *get_pass(PassHandle p_handle) const;
	uint32_t get_pass_count() const { return uint32_t(passes.size()); }

	// Marks a resource a sink even though no pass of the graph reads it, so the
	// passes that produce it survive the removal.
	void keep(ResourceHandle p_handle);

private:
	// The buffers of a history outlive the call, so they are kept beside the
	// per-call records and found again by name when a feature asks for the same
	// history in the next frame.
	struct HistoryStorage {
		String name;
		TextureDesc desc;
		uint32_t buffer_count = 0;
		Vector<RID> buffers;
		uint32_t slot = 0;
		bool touched = false;
	};

	FrameSize frame_size;
	bool frame_open = false;

	Vector<ResourceRecord> resources;
	Vector<PassRecord> passes;
	Vector<Vector<uint8_t>> list_storage;
	Vector<HistoryStorage> histories;
	HashMap<String, uint32_t> history_by_name;
	Statistics statistics;

	ResourceHandle _add_resource(const String &p_name, ResourceKind p_kind);
	bool _resolve_texture(ResourceRecord &r_record);
	bool _resolve_buffer(ResourceRecord &r_record);
	void _release_resolved(ResourceRecord &r_record);
	void _release_history(HistoryStorage &r_storage);

	ResourceRecord *_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where);
	PassRecord *_get_pass(PassHandle p_handle, const char *p_where);
	const ResourceRecord *_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where) const;

	void _refresh_statistics();
};

// Exercises the resource model of the graph without a rendering device: the four
// ways a size is written down, the kind of a handle, a list, an external
// resource and the rotation of a history. Returns false and fills `r_error` on
// the first failure. Started by CUSTOM_RENDERER_GRAPH_SELFTEST=1.
bool run_frame_graph_resource_self_test(String &r_error);

#endif // FRAME_GRAPH_H
