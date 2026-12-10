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

		// Filled by compile(): where this resource is first and last touched in the
		// schedule, and which pooled resource serves it.
		uint32_t first_use = UINT32_MAX;
		uint32_t last_use = UINT32_MAX;
		uint32_t pool_index = UINT32_MAX;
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

		// Filled by compile().
		uint32_t passes = 0;
		uint32_t removed_passes = 0;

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
		// Set by keep(): the pass has to run even though no pass reads its output.
		bool kept = false;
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
		// A statement about this pass, not about a resource: it runs even when
		// nothing reads what it writes. The dump marks it.
		void keep();
	};

	FrameGraph();
	~FrameGraph();

	// Starts a call. The records of the previous call are dropped and the sizes a
	// feature may derive from are fixed for the call.
	void begin_frame(const FrameSize &p_size);
	// Rotates the history buffers and releases the transients of the call.
	void end_frame();
	// Drops every record without rotating a history, for a call that failed. The
	// pooled resources survive it: only release() frees them.
	void reset();
	// Frees everything the graph owns, pooled resources included.
	void release();

	const FrameSize &get_frame_size() const { return frame_size; }
	bool is_frame_open() const { return frame_open; }

	// One entry of the compiled schedule, in the order the passes run.
	struct ScheduleEntry {
		PassHandle pass;
		uint32_t order = 0;
	};

	// A pass that the compilation dropped because nothing reads what it writes.
	struct RemovedPass {
		PassHandle pass;
		String reason;
	};

	// Something the validation saw. A report never changes the order.
	struct ValidationReport {
		enum Kind {
			READ_OF_LATER_WRITER,
			READ_WITHOUT_WRITER,
			MULTIPLE_WRITERS,
			UNDECLARED_ACCESS,
			EDGE_TO_LATER_ANCHOR,
		};

		Kind kind = READ_WITHOUT_WRITER;
		PassHandle pass;
		ResourceHandle resource;
		PassHandle other;
		String message;
	};

	// Compiles the authored passes into a schedule: orders them, removes the ones
	// whose results reach no sink, gives every transient its lifetime and assigns
	// the pooled resources. Returns false when the edges contradict the anchors or
	// form a cycle inside one, and then no schedule is built.
	bool compile(String &r_error);

	const Vector<ScheduleEntry> &get_schedule() const { return schedule; }
	const Vector<PassHandle> &get_pass_order() const { return pass_order; }
	const Vector<RemovedPass> &get_removed_passes() const { return removed_passes; }
	const Vector<ValidationReport> &get_reports() const { return reports; }
	bool is_pass_live(PassHandle p_handle) const;

	void set_validation_enabled(bool p_enabled) { validation_enabled = p_enabled; }
	bool is_validation_enabled() const { return validation_enabled; }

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

	// The pooled resource of a transient: the size its RID was created at, and how
	// many slots the graph holds. The dump reports both.
	Vector3i get_pool_resolved_size(ResourceHandle p_handle) const;
	uint32_t get_pool_entry_count() const { return uint32_t(pool.size()); }

	const ResourceRecord *get_resource(ResourceHandle p_handle) const;
	uint32_t get_resource_count() const { return uint32_t(resources.size()); }
	const Statistics &get_statistics() const { return statistics; }

	// Adds a pass at an anchor and returns the view a feature declares it with.
	// The order of the call is the order of the anchors; inside one anchor the
	// insertion order decides unless a pass names a dependency.
	PassBuilder add_pass(const String &p_name, PassKind p_kind, StageAnchor p_anchor);

	const PassRecord *get_pass(PassHandle p_handle) const;
	uint32_t get_pass_count() const { return uint32_t(passes.size()); }

	// A resource the host reads after the call, so the passes that produce it
	// survive the removal. This is the "not exported" of the removal rule.
	void export_resource(ResourceHandle p_handle);

	// Records a pass the frame does not add. Nothing of it enters the graph, and
	// the compilation lists it with the reason so a scene-only frame says why its
	// deferred passes were not there.
	void skip_pass(const String &p_name, StageAnchor p_anchor, const String &p_reason);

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

	// A pooled resource: one description, one RID that is created on demand, and
	// the generation it currently serves. A record that points here must not keep
	// a cache across the point the entry is handed out again.
	struct PoolEntry {
		ResourceKind kind = RESOURCE_KIND_COUNT;
		// Only the static identity is kept. A description carries the callback that
		// computes a size, and a callback captured in an earlier call may belong to
		// an object that is gone, so no description is stored past its call.
		RD::TextureType texture_type = RD::TEXTURE_TYPE_2D;
		RD::DataFormat format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
		uint32_t usage_bits = 0;
		uint32_t mipmaps = 1;
		uint32_t array_layers = 1;
		uint32_t depth = 1;
		uint32_t buffer_size = 0;
		BitField<RD::StorageBufferUsage> buffer_usage;

		// The size the RID was created at. A frame that resolves the same
		// description to another size cannot reuse it.
		Vector3i resolved_size;
		RID rid;
		// The logical resource this entry served last. The generation advances only
		// when the entry changes owner, so a cache keyed by (RID, generation) keeps
		// hitting across frames while the same resource keeps the same slot.
		String owner;
		uint32_t generation = 0;
		uint32_t last_use = 0;
		bool in_use = false;

		bool matches_static(const ResourceRecord &p_record) const;
	};

	Vector<ResourceRecord> resources;
	Vector<PassRecord> passes;
	Vector<Vector<uint8_t>> list_storage;
	Vector<PoolEntry> pool;
	Vector<ScheduleEntry> schedule;
	Vector<PassHandle> pass_order;
	Vector<RemovedPass> removed_passes;
	Vector<RemovedPass> skipped_passes;
	Vector<ValidationReport> reports;
	bool compiled = false;
	bool validation_enabled = true;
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

	// compile()
	bool _validate_edges(String &r_error) const;
	bool _order_passes(String &r_error);
	void _cull_passes();
	void _assign_lifetimes();
	void _assign_pool();
	bool _validate_static();
	bool _pass_reads(uint32_t p_pass, ResourceHandle p_resource) const;
	bool _pass_writes(uint32_t p_pass, ResourceHandle p_resource) const;
	void _report(ValidationReport::Kind p_kind, PassHandle p_pass,
			ResourceHandle p_resource, PassHandle p_other, const String &p_message);
	RID _acquire_pool_rid(PoolEntry &r_entry);
	const ResourceRecord *_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where) const;

	void _refresh_statistics();
};

// Exercises the resource model of the graph without a rendering device: the four
// ways a size is written down, the kind of a handle, a list, an external
// resource and the rotation of a history. Returns false and fills `r_error` on
// the first failure. Started by CUSTOM_RENDERER_GRAPH_SELFTEST=1.
bool run_frame_graph_resource_self_test(String &r_error);

// Exercises the compilation: the order inside and across the anchors, the removal
// of what reaches no sink, the reports of the validation scan and the assignment
// of the pooled resources. Also started by CUSTOM_RENDERER_GRAPH_SELFTEST=1.
bool run_frame_graph_compile_self_test(String &r_error);

#endif // FRAME_GRAPH_H
