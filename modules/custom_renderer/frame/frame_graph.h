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
#include "core/templates/hash_set.h"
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
		StringName name;
		ResourceKind kind = RESOURCE_KIND_COUNT;
		ResourceLifetime lifetime = LIFETIME_TRANSIENT;

		TextureDesc texture;
		BufferDesc buffer;
		WorkListDesc work_list;
		ListDesc list;

		// An external resource carries the RID it was registered with. A transient
		// gets its RID when it is resolved, and a history gets the buffer of the
		// frame the reader named.
		RID external_rid;
		const void *external_list_data = nullptr;
		uint32_t list_storage_index = UINT32_MAX;
		RID resolved_rid;
		uint32_t generation = 0;

		// History only: how many frames it holds and who holds them.
		int history_slot = -1;
		uint32_t history_buffer_count = 0;
		FrameGraphHistory *history_owner = nullptr;

		bool exported = false;
		// A pass asked for the value this resource holds at its point of the frame, so
		// the compilation inserted a copy and the overwrite of this resource is
		// intentional rather than a mistake to report.
		bool snapshotted = false;

		// Filled by compile(): where this resource is first and last touched in the
		// schedule, and which pooled resource serves it.
		uint32_t first_use = UINT32_MAX;
		uint32_t last_use = 0; // MAX reduction. Only first_use uses the unset sentinel.
		uint32_t pool_index = UINT32_MAX;
		bool placed = false;
	};

	// What one call holds, for the statistics and the self-test.
	struct Statistics {
		uint32_t textures = 0;
		uint32_t buffers = 0;
		uint32_t acceleration_structures = 0;
		uint32_t lists = 0;
		uint32_t work_lists = 0;
		uint32_t transients = 0;
		uint32_t externals = 0;
		uint32_t histories = 0;

		// Filled by compile() and execute().
		uint32_t passes = 0;
		uint32_t removed_passes = 0;
		uint32_t executed_passes = 0;
		// The cost of building the schedule, against the 0.1 ms budget.
		uint64_t compile_usec = 0;
		// The cost of the declarations of the call, from begin_frame() to compile().
		uint64_t declare_usec = 0;
		uint64_t prepare_usec = 0;

		uint64_t transient_texture_bytes = 0;
	};

	// What a pass declared about one resource. A history access also names the frame:
	// zero is the frame the call writes, one the frame before it.
	struct PassAccess {
		ResourceHandle resource;
		ResourceHandle snapshot_source;
		bool optional = false;
		bool history = false;
		uint32_t frames_back = 0;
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
		String error;

		// The list the pass records into. A raster pass gets a draw list, a compute
		// pass a compute list, a raytrace pass a raytracing list, and an unsafe pass
		// or a copy pass none: the engine post process opens its own, and a copy is
		// forbidden inside a list of any kind.
		RD::DrawListID draw_list = 0;
		uint32_t subpass = 0;
		RD::ComputeListID compute_list = 0;
		RD::RaytracingListID raytracing_list = 0;

		// These hand out only what this pass declared. A pass that reaches for a
		// resource it did not name gets nothing, and the validation mode reports it:
		// that is the record-time half of the undeclared-access check.
		ResourceHandle snapshot_handle(ResourceHandle p_source) const;
		RID texture(ResourceHandle p_handle);
		RID history(ResourceHandle p_handle, uint32_t p_frames_back);
		RID buffer(ResourceHandle p_handle);
		RID work_list(ResourceHandle p_handle);
		RID acceleration_structure(ResourceHandle p_handle);
		void *list(ResourceHandle p_handle);
		template <typename T>
		Span<T> read_list(ResourceHandle p_handle) {
			ERR_FAIL_NULL_V(graph, {});
			const ResourceRecord *record = graph->get_resource(p_handle);
			ERR_FAIL_COND_V(!record || record->kind != RESOURCE_LIST ||
							record->list.element_size != sizeof(T), {});
			if (!graph->_check_declared_access(pass, p_handle, "list")) {
				return {};
			}
			const void *data = record->lifetime == LIFETIME_EXTERNAL ?
					record->external_list_data : graph->get_list_data(p_handle);
			return Span<T>(static_cast<const T *>(data), record->list.capacity);
		}
		bool publish_external_texture(ResourceHandle p_handle, RID p_texture);
		void set_counters(const Dictionary &p_counters);
		// External draw state has no transient lifetime, but still needs provenance.
		bool check_binding(RID p_rid, const char *p_role);
		void publish_binding(PassHandle p_consumer, RID p_set);
		// The returned set is borrowed from the viewport graph.
		RID uniform_set(RID p_shader, uint32_t p_index, const Vector<RD::Uniform> &p_uniforms,
				const Vector<ResourceHandle> &p_resources, const Vector<uint32_t> &p_history_frames = {});
		uint32_t generation(ResourceHandle p_handle) const;
	};

	// What a pass calls to record itself. Same reasoning as TextureSizeFunction:
	// a function pointer and a user pointer keep the record trivially relocatable.
	typedef void (*PassRecordFunction)(PassContext &p_context, void *p_userdata);

	// One pass of the frame: where it sits, what it declared, and what it records.
	struct PassRecord {
		StringName name;
		String feature;
		String reason;
		Vector<String> side_effects;
		Variant counters;
		Variant diagnostics;
		HashSet<RID> external_bindings;
		PassKind kind = PASS_RASTER;
		StageAnchor anchor = ANCHOR_UPDATE;
		uint32_t insertion_index = 0;
		LocalVector<PassAccess> reads;
		LocalVector<PassAccess> writes;
		Vector<StringName> missing_optional_bindings;
		Vector<PassHandle> dependencies;
		PassRecordFunction record = nullptr;
		void *record_userdata = nullptr;
		// Set by keep(): the pass has to run even though no pass reads its output.
		bool kept = false;
		// Set by an indirect declaration that names no counter, so the validation can
		// report it after the compilation cleared the reports.
		bool indirect_without_counter = false;

		// Where a raster pass draws. A pass states its own target, because a frame
		// draws into more than one: the G-buffer and the scene colour are separate
		// framebuffers. A pass that states none uses the target of the call.
		RID framebuffer;
		Vector<ResourceHandle> attachments;
		bool has_render_target = false;
		bool merge_colors = false;
		uint32_t subpass = 0;
		uint32_t subpass_count = 1;
		RD::DrawFlags draw_flags = RD::DRAW_DEFAULT_ALL;
		Vector<Color> clear_colors;
		float clear_depth = 1.0f;
		uint32_t clear_stencil = 0;

		// The snapshot requests of this pass, consumed by the compilation that turns
		// them into a copy pass and an ordinary read of the copy.
		Vector<ResourceHandle> snapshots;
		// A copy pass the compilation inserted: what it reads and what it copies into.
		ResourceHandle copy_source;
		ResourceHandle copy_target;

		// The conventions a pass says it assumes. Empty means it assumes whatever the
		// frame uses, which is what every pass that reads them from the context does.
		bool assumes_conventions = false;
		FrameConventions assumed_conventions;

		// A traced pass names the structure it traces, which instances it may hit and
		// how it traverses them. The structure is a read like any other, so the pass
		// that built it is kept by it when that producer is inside the graph.
		ResourceHandle trace_structure;
		uint32_t trace_instance_mask = 0;
		uint32_t trace_flags = RAY_FLAG_NONE;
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
		void read_many(Span<ResourceHandle> p_resources);
		void read_binding(RID p_rid);
		void read_optional(ResourceHandle p_resource);
		void read_optional(const StringName &p_binding, ResourceHandle p_resource);
		// Reads the value this resource has at this point of the frame, even if a
		// later pass overwrites it. The compilation inserts the copy; when no later
		// pass writes the resource, the read is an ordinary one.
		void read_snapshot(ResourceHandle p_resource);
		// States the conventions this pass assumes. A pass that reads them from the
		// context needs no call; one written against another convention says so and is
		// reported instead of rendering something nobody can interpret.
		void assume_conventions(const FrameConventions &p_conventions);
		// A traced pass declares the structure it traces, the instance mask it may hit
		// and how it traverses. The structure is recorded as a read as well.
		void trace(ResourceHandle p_structure, uint32_t p_instance_mask = UINT32_MAX,
				uint32_t p_ray_flags = RAY_FLAG_NONE);
		void write(ResourceHandle p_resource);
		// A history read names how many frames back it looks; a history write names the
		// frame this call produces. Both are ordinary accesses for the order and the
		// removal, and the owner resolves the buffer.
		void read_history(ResourceHandle p_resource, uint32_t p_frames_back);
		void write_history(ResourceHandle p_resource);
		// Where this raster pass draws, when the call draws into more than one target.
		// A pass that states none uses the target the call set.
		void render_target(RID p_framebuffer,
				RD::DrawFlags p_flags = RD::DRAW_DEFAULT_ALL,
				const Vector<Color> &p_clear_colors = Vector<Color>(),
				float p_clear_depth = 1.0f, uint32_t p_clear_stencil = 0);
		void render_target(const Vector<ResourceHandle> &p_attachments, RD::DrawFlags p_flags,
				const Vector<Color> &p_clear_colors, float p_clear_depth = 1.0f, uint32_t p_clear_stencil = 0);
		// An indirect draw or dispatch reads its work list and the counter that says how
		// many items it holds. Naming the counter is what keeps its producer: the read is
		// an ordinary read of that buffer, so the removal rule needs no special case.
		void indirect_draw(ResourceHandle p_list, ResourceHandle p_counter);
		void indirect_dispatch(ResourceHandle p_list, ResourceHandle p_counter);
		void depends_on(PassHandle p_pass);
		void describe(const String &p_feature, const String &p_reason,
				const Vector<String> &p_side_effects = {});
		void record(PassRecordFunction p_callback, void *p_userdata = nullptr);
		// A statement about this pass, not about a resource: it runs even when
		// nothing reads what it writes. The dump marks it.
		void keep();
		// Opt in only when the callback selects its pipeline for the compiled subpass.
		void allow_color_subpasses();
	};

	FrameGraph();
	~FrameGraph();

	// Starts a call. The records of the previous call are dropped and the sizes a
	// feature may derive from are fixed for the call.
	void begin_frame(const FrameSize &p_size);
	// The number the dump knows this call by. The adapter sets it to the frame the
	// engine is drawing, because CUSTOM_RENDERER_GRAPH_DUMP_FRAMES selects frames by
	// number; until it does, the count of calls of the process stands in.
	// Uploading the scene is measured separately from declaring the graph.
	void account_preparation(uint64_t p_usec) {
		statistics.prepare_usec += p_usec;
		declare_started_usec += p_usec;
	}
	void set_frame_number(uint64_t p_frame_number) {
		frame_number = p_frame_number;
		if (frame_open) {
			dump_current = _dump_requested();
		}
	}
	// The sizes of the call. The frame-wide inputs of a feature are applied before the
	// first pass is declared, so nothing has resolved a size against the old ones yet.
	bool set_frame_size(const FrameSize &p_size);
	// A graph that shares a frame number with another one — a sub-view — keeps its
	// passes out of the dump files, because the call it belongs to writes the dump.
	void set_dump_suppressed(bool p_suppressed) { dump_suppressed = p_suppressed; }
	_FORCE_INLINE_ bool should_dump() const { return dump_current && !dump_suppressed; }
	void set_dump_feature(const StringName &p_name) { dump_feature = p_name; }
	void set_dump_input(const String &p_key, const Variant &p_value) { dump_inputs[p_key] = p_value; }
	void set_pass_detail(PassHandle p_pass, const String &p_key, const Variant &p_value);
	void set_nested_dump(bool p_nested) { nested_dump = p_nested; }
	// The number this call is dumped under.
	uint64_t get_frame_number() const { return frame_number != UINT64_MAX ? frame_number : stand_in_number; }
	// Writes the dump and releases the transients of the call.
	void end_frame();
	// Drops every record without rotating a history, for a call that failed. The
	// pooled resources survive it: only release() frees them.
	void reset();
	// Frees everything the graph owns, pooled resources included.
	void release();

	const FrameSize &get_frame_size() const { return frame_size; }
	bool is_frame_open() const { return frame_open; }

	// The target the raster passes open their list on. The graph does not own it and
	// does not decide how it is cleared beyond what the caller states. A pass that
	// draws elsewhere states its own with PassBuilder::render_target().
	void set_render_target(RID p_framebuffer,
			RD::DrawFlags p_flags = RD::DRAW_DEFAULT_ALL,
			const Vector<Color> &p_clear_colors = Vector<Color>());

	// Called once before the first pass of each anchor, so a host step that has to
	// happen between two anchors — the end of the frame before the present step —
	// has a place to run. The executor does the same relocation rule as the
	// callbacks: a function pointer and a user pointer.
	typedef void (*AnchorHookFunction)(StageAnchor p_anchor, void *p_userdata);
	void set_anchor_hook(AnchorHookFunction p_hook, void *p_userdata = nullptr);

	// Runs the schedule. Each pass gets a marker, its own list, its callback and a
	// closed list; an unsafe pass gets no list at all. Returns false when the graph
	// was not compiled, or when a raster pass has no target.
	bool execute(String &r_error);

	// One entry of the compiled schedule, in the order the passes run.
	struct ScheduleEntry {
		PassHandle pass;
		uint32_t order = 0;
		bool executed = false;
		bool overlap_next = false;
		bool alias_barrier = false;
		uint64_t record_usec = 0;
	};

	// A pass that the compilation dropped because nothing reads what it writes.
	struct RemovedPass {
		PassHandle pass;
		String reason;
		String skipped_name;
		String feature;
		StageAnchor skipped_anchor = ANCHOR_COUNT;
	};

	// Something the validation saw. A report never changes the order.
	struct ValidationReport {
		enum Kind {
			READ_OF_LATER_WRITER,
			READ_WITHOUT_WRITER,
			MULTIPLE_WRITERS,
			UNDECLARED_ACCESS,
			EDGE_TO_LATER_ANCHOR,
			// An indirect consumer that names no counter, so nothing says how many
			// items it has to draw or dispatch.
			INDIRECT_WITHOUT_COUNTER,
			// A history read that named no frame. `read()` of a history resource says
			// nothing about which buffer it wants, and frame zero is a real frame, so
			// the access has to name it with `read_history()`.
			HISTORY_READ_WITHOUT_FRAME,
			// A pass that survived the removal and has nothing to record, so it would
			// run and do nothing.
			PASS_WITHOUT_RECORD,
			// A pass that assumes conventions the frame does not use, so what it writes
			// cannot be read by the passes that assume the frame's.
			CONVENTION_MISMATCH,
			// A traced pass that names no structure, so it has nothing to trace.
			TRACE_WITHOUT_STRUCTURE,
			TRACE_INVALID_MASK,
			// A history read at record time that names another frame than the one the
			// pass declared, so the order the graph built does not hold for it.
			HISTORY_FRAME_MISMATCH,
			// A snapshot of a resource that cannot be copied from, so the copy the
			// compilation inserted would fail on the device.
			SNAPSHOT_SOURCE_NOT_COPYABLE,
			OPTIONAL_WITHOUT_DEFAULT,
			DEPENDENCY_CYCLE,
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

	bool is_compiled() const { return compiled; }

	Span<ScheduleEntry> get_schedule() const { return schedule.span(); }
	Span<PassHandle> get_pass_order() const { return pass_order.span(); }
	const Vector<RemovedPass> &get_removed_passes() const { return removed_passes; }
	const Vector<ValidationReport> &get_reports() const { return reports; }
	bool is_pass_live(PassHandle p_handle) const;

	void set_storage_aliasing(bool p_enabled) { alias_storage = p_enabled; }
	void set_validation_enabled(bool p_enabled) { validation_enabled = p_enabled; }
	bool is_validation_enabled() const { return validation_enabled; }
	bool audits_bindings() const { return validation_enabled || should_dump(); }

	// The report of one call: the schedule in order, the passes that were removed
	// with their reason, the lifetime of every resource, the pooled slot of each
	// transient with its generation, the reports of the scan and the statistics. The
	// text form is for a log, the JSON form is for a tool; both carry the reasons a
	// frame draws nothing, because that is the question a dump answers.
	String get_dump_text() const;
	String get_dump_json() const;

	// Transient resources. The description is kept as written; the size is
	// resolved against the frame when the resource is resolved.
	ResourceHandle create_texture(const StringName &p_name, const TextureDesc &p_desc);
	ResourceHandle create_buffer(const StringName &p_name, const BufferDesc &p_desc);
	ResourceHandle create_list(const StringName &p_name, const ListDesc &p_desc);
	ResourceHandle external_list(const StringName &p_name, const ListDesc &p_desc, const void *p_data);
	// A work list: the storage of the items and the layout of the indirect records
	// that read it. The counter is an ordinary buffer that the producer writes.
	ResourceHandle create_work_list(const StringName &p_name, const WorkListDesc &p_desc);

	// Resources somebody else owns. They enter the graph so that a pass can
	// declare them, and they are never released here.
	ResourceHandle external_texture(const StringName &p_name, RID p_texture);
	ResourceHandle external_buffer(const StringName &p_name, RID p_buffer, uint32_t p_bytes = 0);
	ResourceHandle external_acceleration_structure(const StringName &p_name, RID p_structure);

	// A resource that keeps its content across frames. `p_buffer_count` is the number
	// of frames it holds, so two is previous and current. The buffers belong to
	// `p_owner`; the graph records who reads which frame and owns nothing.
	ResourceHandle create_history_texture(const StringName &p_name, const TextureDesc &p_desc,
			uint32_t p_buffer_count, FrameGraphHistory *p_owner);

	// Resolution. The RID of a transient is created on the first call and stays
	// the same for the rest of the call.
	RID get_texture_rid(ResourceHandle p_handle);
	RID get_buffer_rid(ResourceHandle p_handle);
	RID get_work_list_rid(ResourceHandle p_handle);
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

	_FORCE_INLINE_ const ResourceRecord *get_resource(ResourceHandle p_handle) const {
		if (p_handle.call != stand_in_number || p_handle.index >= resources.size() ||
				uint32_t(resources[p_handle.index].kind) != p_handle.kind) {
			return nullptr;
		}
		return &resources[p_handle.index];
	}
	uint32_t get_resource_count() const { return uint32_t(resources.size()); }
	const Statistics &get_statistics() const { return statistics; }

	// Adds a pass at an anchor and returns the view a feature declares it with.
	// The order of the call is the order of the anchors; inside one anchor the
	// insertion order decides unless a pass names a dependency.
	PassBuilder add_pass(const StringName &p_name, PassKind p_kind, StageAnchor p_anchor);

	const PassRecord *get_pass(PassHandle p_handle) const;
	RID get_pass_framebuffer(PassHandle p_handle);
	uint32_t get_pass_count() const { return uint32_t(passes.size()); }

	// A resource the host reads after the call, so the passes that produce it
	// survive the removal. This is the "not exported" of the removal rule.
	void export_resource(ResourceHandle p_handle);

	// Records a pass the frame does not add. Nothing of it enters the graph, and
	// the compilation lists it with the reason so a scene-only frame says why its
	// deferred passes were not there.
	void skip_pass(const String &p_name, StageAnchor p_anchor, const String &p_reason);

private:
	FrameSize frame_size;
	bool frame_open = false;

	RID render_target;
	RD::DrawFlags render_flags = RD::DRAW_DEFAULT_ALL;
	Vector<Color> render_clear_colors;
	AnchorHookFunction anchor_hook = nullptr;
	void *anchor_hook_userdata = nullptr;
	// When the call was opened, so the statistics can report the cost of declaring it.
	uint64_t declare_started_usec = 0;
	// The number of the call when the adapter names no frame: one counter for the
	// process, because two graphs of one frame would otherwise both be call one.
	uint64_t stand_in_number = 0;
	uint64_t frame_number = UINT64_MAX;
	bool dump_suppressed = false;
	bool dump_current = false;
	bool _dump_requested() const;
	bool nested_dump = false;
	StringName dump_feature;
	Dictionary dump_inputs;
	Dictionary _dump_conventions() const;

	// Gives a resource the name a capture shows, so a dump and a RenderDoc capture
	// of the same frame can be read side by side. Only when the dump is asked for.
	void _name_resource(const String &p_name, RID p_rid) const;


	// A pooled resource: one description, one RID that is created on demand, and
	// the generation it currently serves. A record that points here must not keep
	// a cache across the point the entry is handed out again.
	struct CachedBinding {
		RID rid;
		Vector<uint64_t> key;
		bool framebuffer = false;
		uint64_t call = 0;
	};
	Vector<CachedBinding> bindings;
	void _prune_bindings(bool p_all);
	RID _find_binding(const Vector<uint64_t> &p_key, bool p_framebuffer);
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
		RID placed_buffer;
		uint32_t placed_size = 0;
		BitField<RD::StorageBufferUsage> buffer_usage = {};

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
		bool assigned_this_compile = false;

		bool matches_static(const ResourceRecord &p_record) const;
	};

	LocalVector<ResourceRecord> resources;
	LocalVector<PassRecord> passes;
	struct PassAccessStorage {
		LocalVector<PassAccess> reads;
		LocalVector<PassAccess> writes;
	};
	LocalVector<PassAccessStorage> pass_access_storage;
	LocalVector<Vector<uint8_t>> list_storage;
	Vector<PoolEntry> pool;
	LocalVector<ScheduleEntry> schedule;
	LocalVector<PassHandle> pass_order;
	LocalVector<uint32_t> passes_by_anchor[ANCHOR_COUNT];
	LocalVector<uint8_t> pass_flags;
	Vector<RemovedPass> removed_passes;
	Vector<RemovedPass> skipped_passes;
	Vector<ValidationReport> reports;
	bool compiled = false;
	// Off by default; the constructor reads CUSTOM_RENDERER_GRAPH_VALIDATE once.
	bool validation_enabled = false;
	// The snapshot copies of this call are inserted once, so a second compilation of
	// the same call does not insert them again.
	bool snapshots_expanded = false;
	bool has_snapshots = false;
	bool merge_requested = false;
	bool alias_storage = false;
	String declaration_error;
	Statistics statistics;

	ResourceHandle _add_resource(const StringName &p_name, ResourceKind p_kind);
	bool _resolve_texture(ResourceRecord &r_record);
	bool _resolve_buffer(ResourceRecord &r_record);
	void _release_resolved(ResourceRecord &r_record);

	ResourceRecord *_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where);
	PassRecord *_get_pass(PassHandle p_handle, const char *p_where);

	// compile()
	bool _validate_edges(String &r_error) const;
	// Turns the snapshot reads of the authored passes into copy passes, before the
	// order is built. Runs once per call.
	bool _insert_snapshot_copies(String &r_error);
	bool _order_passes(String &r_error);
	void _cull_passes();
	void _assign_lifetimes();
	void _assign_queues();
	void _merge_color_passes();
	void _assign_pool();
	// Fills a slot with the identity of one resource. The RID is created later, on
	// the first use, so a slot no pass touches allocates nothing.
	void _fill_pool_entry(PoolEntry &r_entry, const ResourceRecord &p_record, const Vector3i &p_size);
	bool _validate_static();
	bool _pass_reads(uint32_t p_pass, ResourceHandle p_resource) const;
	bool _pass_writes(uint32_t p_pass, ResourceHandle p_resource) const;
	// Whether the pass declared this resource at all, as a read or as a write.
	bool _pass_declared(PassHandle p_pass, ResourceHandle p_resource) const;
	// Reports a pass that reached for a resource it did not declare, when the
	// validation mode is on. Returns whether the access may go through.
	bool _check_declared_access(PassHandle p_pass, ResourceHandle p_resource, const char *p_what);
	void _report(ValidationReport::Kind p_kind, PassHandle p_pass,
			ResourceHandle p_resource, PassHandle p_other, const String &p_message);
	RID _acquire_pool_rid(PoolEntry &r_entry);
	const ResourceRecord *_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where) const;

	void _count_resource(const ResourceRecord &p_record);
	// The reasons the scheduled passes cannot put anything on the screen.
	Vector<String> _collect_black_frame_reasons() const;
	// Writes the two dump files of this call when CUSTOM_RENDERER_GRAPH_DUMP asks
	// for it and the request still covers frames.
	void _write_dump_files();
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

// Builds a small call, compiles it, dumps it in both forms and checks the dump
// against what the call is. Also started by CUSTOM_RENDERER_GRAPH_SELFTEST=1.
bool run_frame_graph_dump_self_test(String &r_error);

// Exercises the work lists and the indirect declarations: a counter keeps its
// producer, a producer nobody consumes is removed, and a consumer without a counter
// is reported. Also started by CUSTOM_RENDERER_GRAPH_SELFTEST=1.
bool run_frame_graph_work_list_self_test(String &r_error);

// Whether CUSTOM_RENDERER_GRAPH_DUMP asked for a dump. The graph names its resources
// for a capture only when it did.
bool frame_graph_dump_enabled();

// Runs the executor on a real device: the callbacks in schedule order, the list each
// kind of pass gets, the anchor hook, and no callback for a removed pass. It needs a
// device, so it is started from a frame through CUSTOM_RENDERER_GRAPH_DEVICE_TEST=1.
bool run_frame_graph_device_self_test(String &r_error);
// Isolated device primitives can be tested before enabling full scene rendering.
bool run_frame_graph_backend_probe(String &r_error);

#endif // FRAME_GRAPH_H
