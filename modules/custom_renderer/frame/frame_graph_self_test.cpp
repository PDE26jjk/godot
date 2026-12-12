/**************************************************************************/
/*  frame_graph_self_test.cpp                                             */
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
#include "frame/features/opaque_gbuffer_feature.h"
#include "frame/scene_context.h"
#include "frame/history_resource.h"
#include "frame/simulation.h"
#include "servers/rendering/rendering_device_binds.h"

// The resource model of the graph is bookkeeping: it resolves a size from the
// description and the frame, it keeps the kind of every handle, it rotates a
// history and it keeps the declarations of a pass. None of that needs a
// rendering device, so this test runs at module startup and never touches the
// GPU.

namespace {

bool check(bool p_condition, const char *p_message, String &r_error) {
	if (p_condition) {
		return true;
	}
	r_error = String(p_message);
	return false;
}

TextureDesc make_explicit(const Vector2i &p_size) {
	TextureDesc desc;
	desc.size_mode = TEXTURE_SIZE_EXPLICIT;
	desc.size = p_size;
	return desc;
}

TextureDesc make_scaled(uint32_t p_downsample) {
	TextureDesc desc;
	desc.size_mode = TEXTURE_SIZE_SCALED;
	desc.downsample = p_downsample;
	return desc;
}

Vector3i divide_internal_size(const FrameSize &p_frame, void *p_userdata) {
	const int divisor = int(uintptr_t(p_userdata));
	return Vector3i(p_frame.internal_size.x / divisor,
			p_frame.internal_size.y / divisor, 1);
}

TextureDesc make_computed(uint32_t p_divisor) {
	TextureDesc desc;
	desc.size_mode = TEXTURE_SIZE_COMPUTED;
	desc.compute_size = divide_internal_size;
	desc.compute_size_userdata = reinterpret_cast<void *>(uintptr_t(p_divisor));
	return desc;
}

FrameSize make_frame(const Vector2i &p_internal) {
	FrameSize frame;
	frame.internal_size = p_internal;
	frame.target_size = p_internal;
	frame.view_count = 1;
	return frame;
}

// A history owner that only records what it was asked for. The buffers are the
// owner's business; the graph's promise is that it names the right frame.
class FakeHistory : public FrameGraphHistory {
public:
	struct Request {
		String name;
		uint32_t frames_back = 0;
	};

	Vector<Request> requests;

	RID get_buffer(const String &p_name, const TextureDesc &p_desc, const Vector3i &p_size,
			uint32_t p_buffer_count, uint32_t p_frames_back) override {
		(void)p_desc;
		(void)p_buffer_count;
		(void)p_size;
		Request request;
		request.name = p_name;
		request.frames_back = p_frames_back;
		requests.push_back(request);
		return RID();
	}
};

void mark_recorded(FrameGraph::PassContext &p_context, void *p_userdata) {
	(void)p_context;
	*static_cast<bool *>(p_userdata) = true;
}

} // namespace

bool run_frame_graph_resource_self_test(String &r_error) {
	FrameGraph graph;

	// One call, the four ways a size is written down.
	graph.begin_frame(make_frame(Vector2i(1000, 600)));
	if (!check(graph.is_frame_open(), "begin_frame did not open the call", r_error)) {
		return false;
	}

	TextureDesc explicit_desc = make_explicit(Vector2i(64, 32));
	explicit_desc.type = RD::TEXTURE_TYPE_3D;
	explicit_desc.depth = 8;
	const ResourceHandle explicit_texture = graph.create_texture("explicit", explicit_desc);
	const ResourceHandle internal_texture = graph.create_texture("internal", TextureDesc());
	const ResourceHandle scaled_texture = graph.create_texture("scaled", make_scaled(2));
	const ResourceHandle computed_texture = graph.create_texture("computed", make_computed(4));

	if (!check(graph.get_texture_size(explicit_texture) == Vector3i(64, 32, 8),
				"an explicit 3D size was not kept", r_error)) {
		return false;
	}
	if (!check(graph.get_texture_size(internal_texture) == Vector3i(1000, 600, 1),
				"an internal size did not follow the frame", r_error)) {
		return false;
	}
	if (!check(graph.get_texture_size(scaled_texture) == Vector3i(500, 300, 1),
				"a half size was not half the internal size", r_error)) {
		return false;
	}
	if (!check(graph.get_texture_size(computed_texture) == Vector3i(250, 150, 1),
				"a computed size did not call the feature", r_error)) {
		return false;
	}
	// A size that does not divide evenly rounds up, so a quarter of 1001 is 251.
	if (!check(make_scaled(4).resolve_size(make_frame(Vector2i(1001, 601))) == Vector3i(251, 151, 1),
				"a scaled size did not round up", r_error)) {
		return false;
	}

	// The next call: the derived sizes follow the frame, the explicit one does not.
	graph.begin_frame(make_frame(Vector2i(800, 400)));
	if (!check(graph.get_texture_size(graph.create_texture("explicit", explicit_desc)) == Vector3i(64, 32, 8),
				"an explicit size followed the frame", r_error)) {
		return false;
	}
	if (!check(graph.get_texture_size(graph.create_texture("internal", TextureDesc())) == Vector3i(800, 400, 1),
				"an internal size did not follow the new frame", r_error)) {
		return false;
	}
	if (!check(graph.get_texture_size(graph.create_texture("scaled", make_scaled(2))) == Vector3i(400, 200, 1),
				"a scaled size did not follow the new frame", r_error)) {
		return false;
	}
	if (!check(graph.get_texture_size(graph.create_texture("computed", make_computed(4))) == Vector3i(200, 100, 1),
				"a computed size did not follow the new frame", r_error)) {
		return false;
	}

	// A list is CPU storage the passes hand to each other.
	ListDesc list_desc;
	list_desc.type_name = "DrawItem";
	list_desc.element_size = 32;
	list_desc.capacity = 128;
	const ResourceHandle list = graph.create_list("items", list_desc);
	if (!check(graph.get_list_data(list) != nullptr, "a list has no storage", r_error)) {
		return false;
	}
	if (!check(graph.get_list_capacity(list) == 128, "a list lost its capacity", r_error)) {
		return false;
	}

	// An external resource keeps the RID it was registered with and is never a
	// transient.
	const ResourceHandle external = graph.external_buffer("external", RID());
	if (!check(graph.get_resource(external)->lifetime == LIFETIME_EXTERNAL,
				"an external resource was not marked external", r_error)) {
		return false;
	}

	// A history belongs to its owner. The graph records which frame a pass names and
	// asks the owner for that buffer; it holds no buffer of its own, so a viewport can
	// recreate its history on resize and a feature can rotate a world history once per
	// engine frame without the graph knowing.
	FakeHistory history_owner;
	TextureDesc history_desc;
	history_desc.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	graph.begin_frame(make_frame(Vector2i(320, 180)));
	const ResourceHandle history = graph.create_history_texture("history", history_desc, 3, &history_owner);
	FrameGraph::PassBuilder history_writer = graph.add_pass("HistoryWriter", PASS_COMPUTE, ANCHOR_OPAQUE);
	history_writer.write_history(history);
	FrameGraph::PassBuilder history_reader = graph.add_pass("HistoryReader", PASS_COMPUTE, ANCHOR_POST_OPAQUE);
	history_reader.read_history(history, 2);
	{
		String compile_error;
		if (!check(graph.compile(compile_error), "the compilation of a call with a history failed", r_error)) {
			return false;
		}
	}
	if (!check(graph.is_pass_live(history_writer.get_handle()),
				"a history write did not keep its pass", r_error)) {
		return false;
	}
	const FrameGraph::ResourceRecord *history_record = graph.get_resource(history);
	if (!check(history_record != nullptr && history_record->history_buffer_count == 3,
				"a history lost its buffer count", r_error)) {
		return false;
	}
	graph.get_history_rid(history, 2);
	graph.get_history_rid(history, 9);
	if (!check(history_owner.requests.size() == 2, "the owner was not asked for the frames", r_error) ||
			!check(history_owner.requests[0].name == "history" && history_owner.requests[0].frames_back == 2,
					"the named frame did not reach the owner", r_error) ||
			!check(history_owner.requests[1].frames_back == 2,
					"a frame past the buffer count was not clamped to the oldest", r_error)) {
		return false;
	}
	graph.end_frame();
	if (!check(!graph.is_frame_open(), "end_frame left the call open", r_error)) {
		return false;
	}

	// A pass states its kind and its anchor, declares what it uses and attaches the
	// callback that records it. The insertion order is what an anchor with no edge
	// falls back to.
	graph.begin_frame(make_frame(Vector2i(640, 360)));
	const ResourceHandle color = graph.create_texture("color", TextureDesc());
	const ResourceHandle depth = graph.create_texture("depth", TextureDesc());
	ListDesc pass_list_desc;
	pass_list_desc.type_name = "PassItem";
	pass_list_desc.element_size = 16;
	pass_list_desc.capacity = 8;
	const ResourceHandle pass_list = graph.create_list("pass_items", pass_list_desc);

	FrameGraph::PassBuilder opaque = graph.add_pass("Opaque", PASS_RASTER, ANCHOR_OPAQUE);
	opaque.write(color);
	opaque.write(depth);
	FrameGraph::PassBuilder lighting = graph.add_pass("Lighting", PASS_COMPUTE, ANCHOR_LIGHTING);
	lighting.read(color);
	lighting.read_optional(depth);
	FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
	present.read(pass_list);
	present.depends_on(lighting.get_handle());

	if (!check(graph.get_pass_count() == 3, "a pass was not registered", r_error)) {
		return false;
	}
	const FrameGraph::PassRecord *opaque_record = graph.get_pass(opaque.get_handle());
	if (!check(opaque_record != nullptr, "a pass handle does not resolve", r_error) ||
			!check(opaque_record->kind == PASS_RASTER, "a pass lost its kind", r_error) ||
			!check(opaque_record->anchor == ANCHOR_OPAQUE, "a pass lost its anchor", r_error) ||
			!check(opaque_record->insertion_index == 0, "a pass lost its insertion order", r_error) ||
			!check(opaque_record->writes.size() == 2, "a pass lost its writes", r_error)) {
		return false;
	}
	const FrameGraph::PassRecord *lighting_record = graph.get_pass(lighting.get_handle());
	if (!check(lighting_record != nullptr, "a second pass handle does not resolve", r_error) ||
			!check(lighting_record->reads.size() == 2, "a pass lost its reads", r_error) ||
			!check(!lighting_record->reads[0].optional, "a plain read became optional", r_error) ||
			!check(lighting_record->reads[1].optional, "an optional read was not marked", r_error)) {
		return false;
	}
	const FrameGraph::PassRecord *present_record = graph.get_pass(present.get_handle());
	if (!check(present_record != nullptr, "a third pass handle does not resolve", r_error) ||
			!check(present_record->kind == PASS_UNSAFE, "an unsafe pass lost its kind", r_error) ||
			!check(present_record->dependencies.size() == 1, "a dependency was not recorded", r_error) ||
			!check(present_record->dependencies[0] == lighting.get_handle(), "a dependency names the wrong pass", r_error)) {
		return false;
	}

	// The recording callback is kept with its user pointer, and the context hands
	// out the resources the pass declared without reaching for anything else.
	bool recorded = false;
	present.record(mark_recorded, &recorded);
	if (!check(graph.get_pass(present.get_handle())->record == mark_recorded,
				"a recording callback was not kept", r_error) ||
			!check(graph.get_pass(present.get_handle())->record_userdata == &recorded,
				"a recording callback lost its user pointer", r_error)) {
		return false;
	}
	FrameGraph::PassContext context;
	context.graph = &graph;
	context.pass = present.get_handle();
	context.name = "Present";
	context.kind = PASS_UNSAFE;
	context.anchor = ANCHOR_PRESENT;
	context.frame = graph.get_frame_size();
	if (!check(context.list(pass_list) == graph.get_list_data(pass_list),
				"the context handed out another list", r_error) ||
			!check(context.generation(color) == 0, "a fresh resource already has a generation", r_error)) {
		return false;
	}
	graph.get_pass(present.get_handle())->record(context, &recorded);
	if (!check(recorded, "the recording callback did not run", r_error)) {
		return false;
	}

	// The statistics count what the call holds.
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	graph.create_texture("a", TextureDesc());
	graph.create_texture("b", TextureDesc());
	graph.create_buffer("c", BufferDesc());
	graph.external_texture("d", RID());
	if (!check(graph.get_statistics().textures == 3, "the texture count is wrong", r_error) ||
			!check(graph.get_statistics().buffers == 1, "the buffer count is wrong", r_error) ||
			!check(graph.get_statistics().externals == 1, "the external count is wrong", r_error)) {
		return false;
	}
	graph.reset();
	if (!check(graph.get_resource_count() == 0, "reset left records behind", r_error) ||
			!check(graph.get_pass_count() == 0, "reset left passes behind", r_error)) {
		return false;
	}

	return true;
}

namespace {

PassHandle pass_of(FrameGraph::PassBuilder p_builder) {
	return p_builder.get_handle();
}

// A pass that produces something nobody reads is removed, and so is the whole
// chain behind it, while an unsafe pass and a pass that asks to be kept survive.
bool cull_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(128, 128)));
	const ResourceHandle unused = graph.create_texture("unused", TextureDesc());
	const ResourceHandle color = graph.create_texture("color", TextureDesc());
	const ResourceHandle scene_color = graph.external_texture("scene_color", RID());
	const ResourceHandle debug = graph.create_texture("debug", TextureDesc());

	FrameGraph::PassBuilder unused_producer = graph.add_pass("UnusedProducer", PASS_COMPUTE, ANCHOR_UPDATE);
	unused_producer.write(unused);
	FrameGraph::PassBuilder debug_pass = graph.add_pass("Debug", PASS_COMPUTE, ANCHOR_UPDATE);
	debug_pass.write(debug);
	FrameGraph::PassBuilder opaque = graph.add_pass("Opaque", PASS_RASTER, ANCHOR_OPAQUE);
	opaque.write(color);
	FrameGraph::PassBuilder lighting = graph.add_pass("Lighting", PASS_COMPUTE, ANCHOR_LIGHTING);
	lighting.read(color);
	lighting.write(scene_color);
	FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
	debug_pass.keep();

	String error;
	if (!check(graph.compile(error), "the compilation of a valid call failed", r_error)) {
		return false;
	}
	if (!check(!graph.is_pass_live(pass_of(unused_producer)),
				"a pass nothing reads survived", r_error) ||
			!check(graph.is_pass_live(pass_of(debug_pass)),
					"a pass that asked to be kept was removed", r_error) ||
			!check(graph.is_pass_live(pass_of(opaque)) && graph.is_pass_live(pass_of(lighting)),
					"a pass that feeds a sink was removed", r_error) ||
			!check(graph.is_pass_live(pass_of(present)),
					"an unsafe pass was removed", r_error) ||
			!check(graph.get_removed_passes().size() == 1,
					"the removal count is wrong", r_error) ||
			!check(graph.get_schedule().size() == 4, "the schedule size is wrong", r_error)) {
		return false;
	}
	return true;
}

// An edge may reorder two passes of one anchor, and a declaration never does.
bool order_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle first_out = graph.create_texture("first_out", TextureDesc());
	const ResourceHandle second_out = graph.create_texture("second_out", TextureDesc());
	const ResourceHandle scene = graph.external_texture("scene", RID());

	FrameGraph::PassBuilder first = graph.add_pass("First", PASS_COMPUTE, ANCHOR_UPDATE);
	first.write(first_out);
	FrameGraph::PassBuilder second = graph.add_pass("Second", PASS_COMPUTE, ANCHOR_UPDATE);
	second.write(second_out);
	first.depends_on(pass_of(second));
	FrameGraph::PassBuilder reader = graph.add_pass("Reader", PASS_COMPUTE, ANCHOR_OPAQUE);
	reader.read(first_out);
	reader.read(second_out);
	reader.write(scene);

	String error;
	if (!check(graph.compile(error), "the compilation of a reordered call failed", r_error)) {
		return false;
	}
	const Span<PassHandle> order = graph.get_pass_order();
	if (!check(order.size() == 3, "the order has the wrong length", r_error) ||
			!check(order[0] == pass_of(second), "the edge did not reorder inside the anchor", r_error) ||
			!check(order[1] == pass_of(first), "the dependent pass did not follow", r_error) ||
			!check(order[2] == pass_of(reader), "the anchor order was not kept", r_error)) {
		return false;
	}

	// The same call with two more declarations keeps its order.
	reader.read(first_out);
	reader.write(second_out);
	if (!check(graph.compile(error), "the second compilation failed", r_error)) {
		return false;
	}
	const Span<PassHandle> again = graph.get_pass_order();
	if (!check(again.size() == 3, "the second order has the wrong length", r_error) ||
			!check(again[0] == pass_of(second) && again[1] == pass_of(first) && again[2] == pass_of(reader),
					"a declaration changed the order", r_error)) {
		return false;
	}
	return true;
}

// An edge that names a pass of a later anchor contradicts the anchor chain.
bool edge_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	FrameGraph::PassBuilder early = graph.add_pass("Early", PASS_COMPUTE, ANCHOR_OPAQUE);
	FrameGraph::PassBuilder late = graph.add_pass("Late", PASS_COMPUTE, ANCHOR_PRESENT);
	early.depends_on(pass_of(late));

	String error;
	if (!check(!graph.compile(error), "an edge to a later anchor was accepted", r_error)) {
		return false;
	}
	if (!check(error.contains("later"), "the report does not say the anchor is later", r_error) ||
			!check(error.contains("OPAQUE") && error.contains("PRESENT"),
					"the report does not name both anchors", r_error) ||
			!check(error.contains("Early") && error.contains("Late"),
					"the report does not name both passes", r_error) ||
			!check(!graph.get_reports().is_empty() &&
							graph.get_reports()[0].kind == FrameGraph::ValidationReport::EDGE_TO_LATER_ANCHOR,
					"the report has the wrong kind", r_error)) {
		return false;
	}
	return true;
}

// Two passes of one anchor that name each other are a cycle.
bool cycle_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	FrameGraph::PassBuilder a = graph.add_pass("CycleA", PASS_COMPUTE, ANCHOR_UPDATE);
	FrameGraph::PassBuilder b = graph.add_pass("CycleB", PASS_COMPUTE, ANCHOR_UPDATE);
	a.depends_on(pass_of(b));
	b.depends_on(pass_of(a));
	// This one only waits behind the cycle. It is not part of it, so the report must
	// not blame it.
	FrameGraph::PassBuilder behind = graph.add_pass("BehindCycle", PASS_COMPUTE, ANCHOR_UPDATE);
	behind.depends_on(pass_of(a));

	String error;
	if (!check(!graph.compile(error), "a cycle was accepted", r_error)) {
		return false;
	}
	if (!check(error.contains("CycleA") && error.contains("CycleB"),
				"the cycle report does not name both passes", r_error)) {
		return false;
	}
	if (!check(!error.contains("BehindCycle"),
				"the cycle report blames a pass that only waits behind it", r_error)) {
		return false;
	}
	return true;
}

// The scan reports a read before its writer, a transient nobody writes and a
// resource with two writers, and it does not touch the order.
bool validation_self_test(String &r_error) {
	FrameGraph graph;
	graph.set_validation_enabled(true);
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle late_written = graph.create_texture("late_written", TextureDesc());
	const ResourceHandle orphan = graph.create_texture("orphan", TextureDesc());
	const ResourceHandle twice = graph.create_texture("twice", TextureDesc());
	const ResourceHandle scene = graph.external_texture("scene", RID());

	FrameGraph::PassBuilder reader = graph.add_pass("Reader", PASS_RASTER, ANCHOR_UPDATE);
	reader.read(late_written);
	reader.read(orphan);
	FrameGraph::PassBuilder writer = graph.add_pass("Writer", PASS_COMPUTE, ANCHOR_OPAQUE);
	writer.write(late_written);
	writer.write(scene);
	FrameGraph::PassBuilder first_writer = graph.add_pass("FirstWriter", PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
	first_writer.write(twice);
	FrameGraph::PassBuilder second_writer = graph.add_pass("SecondWriter", PASS_COMPUTE, ANCHOR_POST_OPAQUE);
	second_writer.write(twice);

	String error;
	if (!check(graph.compile(error), "the compilation of a call with reports failed", r_error)) {
		return false;
	}

	bool read_late = false;
	bool read_orphan = false;
	bool two_writers = false;
	for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
		read_late = read_late || report.kind == FrameGraph::ValidationReport::READ_OF_LATER_WRITER;
		read_orphan = read_orphan || report.kind == FrameGraph::ValidationReport::READ_WITHOUT_WRITER;
		two_writers = two_writers || report.kind == FrameGraph::ValidationReport::MULTIPLE_WRITERS;
	}
	if (!check(read_late, "a read before its writer was not reported", r_error) ||
			!check(read_orphan, "a transient with no writer was not reported", r_error) ||
			!check(two_writers, "a resource with two writers was not reported", r_error)) {
		return false;
	}
	if (!check(graph.get_pass_order()[0] == pass_of(reader),
				"a report changed the order", r_error)) {
		return false;
	}
	return true;
}

// Two transients with the same description and no overlap share one pooled
// resource, and the generation says so; one that overlaps gets its own.
bool pool_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle a = graph.create_texture("a", TextureDesc());
	const ResourceHandle b = graph.create_texture("b", TextureDesc());
	const ResourceHandle c = graph.create_texture("c", TextureDesc());
	const ResourceHandle scene_a = graph.external_texture("scene_a", RID());
	const ResourceHandle scene_b = graph.external_texture("scene_b", RID());

	FrameGraph::PassBuilder p1 = graph.add_pass("P1", PASS_COMPUTE, ANCHOR_UPDATE);
	p1.write(a);
	FrameGraph::PassBuilder p2 = graph.add_pass("P2", PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
	p2.read(a);
	p2.write(c);
	p2.write(scene_a);
	FrameGraph::PassBuilder p3 = graph.add_pass("P3", PASS_COMPUTE, ANCHOR_OPAQUE);
	p3.read(c);
	p3.write(b);
	p3.write(scene_b);

	String error;
	if (!check(graph.compile(error), "the compilation of the pool call failed", r_error)) {
		return false;
	}

	const FrameGraph::ResourceRecord *record_a = graph.get_resource(a);
	const FrameGraph::ResourceRecord *record_b = graph.get_resource(b);
	const FrameGraph::ResourceRecord *record_c = graph.get_resource(c);
	if (!check(record_a->pool_index != UINT32_MAX && record_b->pool_index != UINT32_MAX,
				"a transient was not assigned to the pool", r_error)) {
		return false;
	}
	if (!check(record_a->last_use == 1 && record_b->first_use == 2,
				"the lifetimes are not what the call states", r_error)) {
		return false;
	}
	if (!check(record_a->pool_index == record_b->pool_index,
				"two transients with disjoint lifetimes did not share a pooled resource", r_error)) {
		return false;
	}
	if (!check(record_b->generation == record_a->generation + 1,
				"sharing a pooled resource did not advance its generation", r_error)) {
		return false;
	}
	if (!check(record_c->pool_index != record_a->pool_index,
				"two overlapping transients shared a pooled resource", r_error)) {
		return false;
	}

	// A different format is a different resource, even with a free slot available.
	TextureDesc other_format;
	other_format.format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
	const ResourceHandle other = graph.create_texture("other_format", other_format);
	FrameGraph::PassBuilder p4 = graph.add_pass("P4", PASS_COMPUTE, ANCHOR_LIGHTING);
	p4.write(other);
	p4.write(scene_b);
	if (!check(graph.compile(error), "the compilation of the format call failed", r_error)) {
		return false;
	}
	const FrameGraph::ResourceRecord *record_other = graph.get_resource(other);
	if (!check(record_other->pool_index != record_a->pool_index,
				"a different format reused a pooled resource", r_error) ||
			!check(record_other->pool_index != record_c->pool_index,
					"a different format reused a pooled resource", r_error)) {
		return false;
	}
	return true;
}

// A pass a feature decided not to add never enters the graph, and the dump still
// says why it was not there.
bool skipped_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle scene = graph.external_texture("scene", RID());
	FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
	present.write(scene);
	graph.skip_pass("DeferredLighting", ANCHOR_LIGHTING, "the frame has no deferred draw item");
	graph.skip_pass("GpuSceneCommands", ANCHOR_PRE_OPAQUE, "no scene record was registered");

	String error;
	if (!check(graph.compile(error), "the compilation of a call with skipped passes failed", r_error)) {
		return false;
	}
	if (!check(graph.get_pass_count() == 1, "a skipped pass entered the graph", r_error)) {
		return false;
	}
	const Vector<FrameGraph::RemovedPass> &removed = graph.get_removed_passes();
	bool deferred_listed = false;
	bool commands_listed = false;
	for (const FrameGraph::RemovedPass &entry : removed) {
		deferred_listed = deferred_listed ||
				(entry.skipped_name == "DeferredLighting" &&
						entry.reason.contains("no deferred draw item"));
		commands_listed = commands_listed ||
				(entry.skipped_name == "GpuSceneCommands" &&
						entry.reason.contains("no scene record"));
	}
	if (!check(deferred_listed, "a skipped pass was not listed", r_error) ||
			!check(commands_listed, "a skipped pass lost its reason", r_error)) {
		return false;
	}
	return true;
}

// The pool outlives the call: the same description in the next frame gets the same
// slot and the same generation, which is what lets a cache keyed by both hit.
bool pool_persistence_self_test(String &r_error) {
	FrameGraph graph;
	uint32_t first_index = UINT32_MAX;
	uint32_t first_generation = 0;

	for (int call = 0; call < 2; call++) {
		graph.begin_frame(make_frame(Vector2i(64, 64)));
		const ResourceHandle a = graph.create_texture("a", TextureDesc());
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder writer = graph.add_pass("Writer", PASS_COMPUTE, ANCHOR_UPDATE);
		writer.write(a);
		FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
		present.read(a);
		present.write(scene);

		String error;
		if (!check(graph.compile(error), "the compilation of a repeated call failed", r_error)) {
			return false;
		}
		const FrameGraph::ResourceRecord *record = graph.get_resource(a);
		if (call == 0) {
			if (!check(record->pool_index != UINT32_MAX, "the first call did not pool", r_error)) {
				return false;
			}
			first_index = record->pool_index;
			first_generation = record->generation;
		} else {
			if (!check(record->pool_index == first_index,
						"the second call did not reuse the pooled slot", r_error) ||
					!check(record->generation == first_generation,
							"the second call advanced the generation of an unchanged slot", r_error)) {
				return false;
			}
		}
		graph.end_frame();
	}
	return true;
}

// A resize changes what a description resolves to, so the pooled target of the old
// size may not serve it. The entry has to be freed and rebuilt in that same call.
bool pool_resize_self_test(String &r_error) {
	FrameGraph graph;
	uint32_t first_count = 0;

	for (int call = 0; call < 2; call++) {
		const Vector2i internal = call == 0 ? Vector2i(64, 64) : Vector2i(128, 128);
		graph.begin_frame(make_frame(internal));
		const ResourceHandle a = graph.create_texture("a", TextureDesc());
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder writer = graph.add_pass("Writer", PASS_COMPUTE, ANCHOR_UPDATE);
		writer.write(a);
		FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
		present.read(a);
		present.write(scene);

		String error;
		if (!check(graph.compile(error), "the compilation of a resized call failed", r_error)) {
			return false;
		}
		const Vector3i expected(internal.x, internal.y, 1);
		if (!check(graph.get_pool_resolved_size(a) == expected,
					"a resized call did not get a target of the new size", r_error)) {
			return false;
		}
		if (call == 0) {
			first_count = graph.get_pool_entry_count();
			if (!check(first_count == 1, "the first call made the wrong number of entries", r_error)) {
				return false;
			}
		} else if (!check(graph.get_pool_entry_count() == first_count,
						   "a resize left the old target in the pool", r_error) ||
				!check(graph.get_generation(a) == 1,
						"a new target kept the generation of the old one", r_error)) {
			return false;
		}
		graph.end_frame();
	}
	return true;
}

// Two transients of one frame that overlap in time need two targets. A resize
// makes every slot of the pool the wrong size at once, so this is where a pool
// that renumbers its slots while it replaces them hands the same texture to both.
bool pool_resize_pair_self_test(String &r_error) {
	FrameGraph graph;

	for (int call = 0; call < 2; call++) {
		const Vector2i internal = call == 0 ? Vector2i(64, 64) : Vector2i(128, 128);
		graph.begin_frame(make_frame(internal));
		// The same description and the same lifetime on purpose: this is the shape of
		// a G-buffer, where several targets are alive together.
		const ResourceHandle a = graph.create_texture("a", TextureDesc());
		const ResourceHandle b = graph.create_texture("b", TextureDesc());
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder writer = graph.add_pass("Writer", PASS_COMPUTE, ANCHOR_UPDATE);
		writer.write(a);
		writer.write(b);
		FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
		present.read(a);
		present.read(b);
		present.write(scene);

		String error;
		if (!check(graph.compile(error), "the compilation of a two target call failed", r_error)) {
			return false;
		}
		const Vector3i expected(internal.x, internal.y, 1);
		if (!check(graph.get_pool_resolved_size(a) == expected,
					"one target of the resized call did not get the new size", r_error) ||
				!check(graph.get_pool_resolved_size(b) == expected,
						"the other target of the resized call did not get the new size", r_error)) {
			return false;
		}
		const FrameGraph::ResourceRecord *record_a = graph.get_resource(a);
		const FrameGraph::ResourceRecord *record_b = graph.get_resource(b);
		if (!check(record_a && record_b, "the call lost one of its targets", r_error)) {
			return false;
		}
		if (!check(record_a->pool_index != record_b->pool_index,
					"two live targets share one pool slot", r_error)) {
			return false;
		}
		if (!check(graph.get_pool_entry_count() == 2,
					"the call does not hold two pool slots for its two targets", r_error)) {
			return false;
		}
		graph.end_frame();
	}
	return true;
}

bool mixed_size_pool_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(128, 128)));
	TextureDesc half_desc;
	half_desc.size_mode = TEXTURE_SIZE_SCALED;
	half_desc.downsample = 2;
	const ResourceHandle full = graph.create_texture("full", TextureDesc());
	const ResourceHandle half = graph.create_texture("half", half_desc);
	auto early = graph.add_pass("Early", PASS_COMPUTE, ANCHOR_UPDATE);
	early.write(full);
	early.keep();
	auto late = graph.add_pass("Late", PASS_COMPUTE, ANCHOR_LIGHTING);
	late.write(half);
	late.keep();
	return graph.compile(r_error) &&
			check(graph.get_pool_resolved_size(full) == Vector3i(128, 128, 1), "later lifetime resized the first target", r_error) &&
			check(graph.get_pool_resolved_size(half) == Vector3i(64, 64, 1), "half target has the wrong size", r_error);
}

// A pass reaches only what it declared: the context refuses a resource it did not
// name and the validation mode reports the attempt. Without a device there is no RID
// to compare, so the check is the refusal and the report.
bool undeclared_access_self_test(String &r_error) {
	FrameGraph graph;
	graph.set_validation_enabled(true);
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle declared = graph.create_texture("declared", TextureDesc());
	const ResourceHandle undeclared = graph.create_texture("undeclared", TextureDesc());
	const ResourceHandle scene = graph.external_texture("scene", RID());
	FrameGraph::PassBuilder pass = graph.add_pass("Pass", PASS_COMPUTE, ANCHOR_UPDATE);
	pass.write(declared);
	pass.write(scene);

	String error;
	if (!check(graph.compile(error), "the call of the undeclared test did not compile", r_error)) {
		return false;
	}

	FrameGraph::PassContext context;
	context.graph = &graph;
	context.pass = pass.get_handle();
	context.name = "Pass";
	const RID reached = context.texture(undeclared);
	if (!check(!reached.is_valid(), "a pass reached a texture it did not declare", r_error)) {
		return false;
	}
	bool reported = false;
	for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
		reported = reported ||
				(report.kind == FrameGraph::ValidationReport::UNDECLARED_ACCESS &&
						report.message.contains("undeclared"));
	}
	if (!check(!context.check_binding(RID::from_uint64(42), "test binding") && !context.error.is_empty() &&
						graph.get_reports().size() >= 2, "a raw undeclared binding escaped validation", r_error)) {
		return false;
	}
	if (!check(reported, "the undeclared access was not reported", r_error)) {
		return false;
	}

	// With the switch off the pass is still refused; only the report is absent.
	FrameGraph quiet;
	quiet.set_validation_enabled(false);
	quiet.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle quiet_declared = quiet.create_texture("declared", TextureDesc());
	const ResourceHandle quiet_other = quiet.create_texture("other", TextureDesc());
	const ResourceHandle quiet_scene = quiet.external_texture("scene", RID());
	FrameGraph::PassBuilder quiet_pass = quiet.add_pass("Pass", PASS_COMPUTE, ANCHOR_UPDATE);
	quiet_pass.write(quiet_declared);
	quiet_pass.write(quiet_scene);
	String quiet_error;
	if (!check(quiet.compile(quiet_error), "the quiet call did not compile", r_error) ||
			!check(!quiet.is_validation_enabled(), "the scan is on by default", r_error)) {
		return false;
	}
	FrameGraph::PassContext quiet_context;
	quiet_context.graph = &quiet;
	quiet_context.pass = quiet_pass.get_handle();
	const RID quiet_reached = quiet_context.texture(quiet_other);
	if (!check(!quiet_reached.is_valid(),
				"a pass reached a texture it did not declare with the scan off", r_error) ||
			!check(quiet.get_reports().is_empty(),
					"the undeclared access was reported with the scan off", r_error)) {
		return false;
	}
	return true;
}

// One pooled slot that serves a different logical resource in the next frame has to
// advance its generation, so a cache keyed by (RID, generation) cannot keep the
// content of the previous owner.
bool pool_handover_self_test(String &r_error) {
	FrameGraph graph;
	uint32_t first_slot = UINT32_MAX;
	uint32_t first_generation = 0;

	for (int call = 0; call < 2; call++) {
		graph.begin_frame(make_frame(Vector2i(64, 64)));
		const String name = call == 0 ? "a" : "b";
		const ResourceHandle target = graph.create_texture(name, TextureDesc());
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder writer = graph.add_pass("Writer", PASS_COMPUTE, ANCHOR_UPDATE);
		writer.write(target);
		FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
		present.read(target);
		present.write(scene);

		String error;
		if (!check(graph.compile(error), "the compilation of the handed over call failed", r_error)) {
			return false;
		}
		const FrameGraph::ResourceRecord *record = graph.get_resource(target);
		if (!check(record != nullptr, "the call lost its target", r_error)) {
			return false;
		}
		if (call == 0) {
			first_slot = record->pool_index;
			first_generation = record->generation;
			if (!check(first_generation == 1,
						"a new slot did not start at generation one", r_error)) {
				return false;
			}
		} else if (!check(record->pool_index == first_slot,
						   "the second resource did not take the slot of the first", r_error) ||
				!check(record->generation == first_generation + 1,
						"the slot changed owner without advancing its generation", r_error)) {
			return false;
		}
		graph.end_frame();
	}
	return true;
}

// A traced pass has to name the structure it traces, which instances it may hit
// and how it traverses; a traced pass with no structure is a mistake the scan
// reports rather than a pass that silently traces nothing.
bool trace_self_test(String &r_error) {
	{
		FrameGraph graph;
		graph.set_validation_enabled(true);
		graph.begin_frame(make_frame(Vector2i(64, 64)));
		const ResourceHandle structure = graph.external_acceleration_structure("scene_tlas", RID());
		const ResourceHandle visibility = graph.create_texture("visibility", TextureDesc());
		FrameGraph::PassBuilder trace = graph.add_pass("Trace", PASS_RAYTRACE, ANCHOR_LIGHTING);
		trace.trace(structure, 0x04, RAY_FLAG_OPAQUE | RAY_FLAG_SKIP_AABBS);
		trace.write(visibility);
		FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
		present.read(visibility);

		String error;
		if (!check(graph.compile(error), "the traced call did not compile", r_error) ||
				!check(graph.is_pass_live(trace.get_handle()),
						"a traced pass was removed although its output is read", r_error)) {
			return false;
		}
		const FrameGraph::PassRecord *record = graph.get_pass(trace.get_handle());
		if (!check(record != nullptr, "the traced pass lost its record", r_error) ||
				!check(record->kind == PASS_RAYTRACE, "the traced pass lost its kind", r_error) ||
				!check(record->trace_structure.index == structure.index,
						"the traced pass does not name the structure", r_error) ||
				!check(record->trace_instance_mask == 0x04,
						"the traced pass lost its instance mask", r_error) ||
				!check(record->trace_flags == (RAY_FLAG_OPAQUE | RAY_FLAG_SKIP_AABBS),
						"the traced pass lost its ray flags", r_error) ||
				!check(record->reads.size() == 1,
						"the structure is not declared as an input of the traced pass", r_error)) {
			return false;
		}
		// The dump says what the traversal was asked to do.
		if (!check(graph.get_dump_text().contains("trace mask 0x04"),
					"the dump lost the instance mask of the traced pass", r_error)) {
			return false;
		}
	}

	{
		FrameGraph graph;
		graph.set_validation_enabled(true);
		graph.begin_frame(make_frame(Vector2i(64, 64)));
		const ResourceHandle visibility = graph.create_texture("visibility", TextureDesc());
		FrameGraph::PassBuilder trace = graph.add_pass("Trace", PASS_RAYTRACE, ANCHOR_LIGHTING);
		trace.write(visibility);
		FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
		present.read(visibility);

		String error;
		if (!check(graph.compile(error), "the untraced call did not compile", r_error)) {
			return false;
		}
		bool reported = false;
		for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
			reported = reported ||
					(report.kind == FrameGraph::ValidationReport::TRACE_WITHOUT_STRUCTURE &&
							report.message.contains("structure"));
		}
		auto unmasked = graph.add_pass("Unmasked", PASS_RAYTRACE, ANCHOR_LIGHTING);
		unmasked.trace(graph.external_acceleration_structure("other", RID()));
		unmasked.keep();
		if (!graph.compile(error)) {
			return false;
		}
		bool mask_reported = false;
		for (const auto &report : graph.get_reports()) {
			mask_reported |= report.kind == FrameGraph::ValidationReport::TRACE_INVALID_MASK;
		}
		if (!check(mask_reported, "an omitted ray mask went unreported", r_error)) {
			return false;
		}
		if (!check(reported, "a traced pass with no structure was not reported", r_error)) {
			return false;
		}
	}
	return true;
}

// A snapshot read of a resource a later pass overwrites gets a copy of the value
// the resource holds at that point, and a read of a resource nothing later writes
// needs no copy at all.
bool snapshot_self_test(String &r_error) {
	{
		FrameGraph graph;
		graph.set_validation_enabled(true);
		graph.begin_frame(make_frame(Vector2i(64, 64)));
		TextureDesc copyable;
		copyable.usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		const ResourceHandle color = graph.create_texture("color", copyable);
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder produce = graph.add_pass("Produce", PASS_COMPUTE, ANCHOR_OPAQUE);
		produce.write(color);
		FrameGraph::PassBuilder consume = graph.add_pass("Consume", PASS_COMPUTE, ANCHOR_POST_OPAQUE);
		consume.read_snapshot(color);
		consume.write(scene);
		// Later than the reader in the frame, and not only in the declaration order.
		FrameGraph::PassBuilder overwrite = graph.add_pass("Overwrite", PASS_COMPUTE, ANCHOR_TRANSPARENT);
		overwrite.write(color);
		overwrite.keep();

		String error;
		if (!check(graph.compile(error), "the snapshot call did not compile", r_error)) {
			return false;
		}

		int copy_order = -1;
		int consume_order = -1;
		const FrameGraph::ResourceRecord *copy_record = nullptr;
		for (const FrameGraph::ScheduleEntry &entry : graph.get_schedule()) {
			const FrameGraph::PassRecord *pass = graph.get_pass(entry.pass);
			if (pass->kind == PASS_COPY) {
				copy_order = int(entry.order);
				copy_record = graph.get_resource(pass->copy_target);
			}
			if (pass->name == "Consume") {
				consume_order = int(entry.order);
			}
		}
		if (!check(copy_order >= 0, "no copy pass was inserted for the snapshot", r_error) ||
				!check(consume_order >= 0, "the reader left the schedule", r_error) ||
				!check(copy_order < consume_order, "the copy runs after the pass that reads it", r_error)) {
			return false;
		}
		if (!check(copy_record != nullptr && copy_record->name == "color snapshot",
					"the copy does not write a resource of its own", r_error)) {
			return false;
		}

		// The reader reads the copy and no longer the source.
		bool reads_copy = false;
		bool reads_source = false;
		const FrameGraph::PassRecord *consume_record = graph.get_pass(consume.get_handle());
		for (const FrameGraph::PassAccess &access : consume_record->reads) {
			const FrameGraph::ResourceRecord *record = graph.get_resource(access.resource);
			if (!record) {
				continue;
			}
			if (record->name == "color snapshot") {
				reads_copy = true;
			}
			if (record->name == "color") {
				reads_source = true;
			}
		}
		if (!check(reads_copy, "the reader does not read the snapshot", r_error) ||
				!check(!reads_source, "the reader still reads the resource the snapshot was taken of", r_error)) {
			return false;
		}
		// An overwrite that a snapshot asks for is intentional, so it is not reported
		// as two writers fighting over one resource.
		for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
			if (report.kind == FrameGraph::ValidationReport::MULTIPLE_WRITERS) {
				r_error = "a snapshot read reported the overwrite as a mistake";
				return false;
			}
		}
	}

	// Nothing later writes the resource, so a copy would be pure cost.
	{
		FrameGraph graph;
		graph.begin_frame(make_frame(Vector2i(64, 64)));
		TextureDesc copyable;
		copyable.usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		const ResourceHandle color = graph.create_texture("color", copyable);
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder produce = graph.add_pass("Produce", PASS_COMPUTE, ANCHOR_OPAQUE);
		produce.write(color);
		FrameGraph::PassBuilder consume = graph.add_pass("Consume", PASS_COMPUTE, ANCHOR_POST_OPAQUE);
		consume.read_snapshot(color);
		consume.write(scene);

		String error;
		if (!check(graph.compile(error), "the unoverwritten call did not compile", r_error)) {
			return false;
		}
		int copies = 0;
		bool reads_source = false;
		for (const FrameGraph::ScheduleEntry &entry : graph.get_schedule()) {
			if (graph.get_pass(entry.pass)->kind == PASS_COPY) {
				copies++;
			}
		}
		for (const FrameGraph::PassAccess &access : graph.get_pass(consume.get_handle())->reads) {
			const FrameGraph::ResourceRecord *record = graph.get_resource(access.resource);
			if (record && record->name == "color") {
				reads_source = true;
			}
		}
		if (!check(copies == 0, "a copy was inserted although nothing overwrites the resource", r_error) ||
				!check(reads_source, "the reader does not read the resource it asked for", r_error)) {
			return false;
		}
	}
	return true;
}

// A history read has to name the frame it wants, a read of the frame this call
// writes is an ordinary read that has to see its writer, and the ring arithmetic
// that turns a frame number into a buffer index is checked here because it needs
// no device.
bool history_frame_self_test(String &r_error) {
	HistoryRing ring;
	ring.reset(3);
	if (!check(ring.index_for(0) == 0, "the frame this call writes is not the current slot", r_error) ||
			!check(ring.index_for(1) == 2, "the previous frame is not the one before the slot", r_error) ||
			!check(ring.index_for(2) == 1, "two frames back is not the oldest of three", r_error) ||
			!check(ring.index_for(9) == 1, "a frame past the oldest was not clamped to it", r_error)) {
		return false;
	}
	ring.advance();
	ring.advance();
	ring.advance();
	if (!check(ring.slot == 0, "three rotations of a three buffer ring did not return to its slot", r_error)) {
		return false;
	}
	ring.reset(0);
	if (!check(ring.index_for(2) == 0, "an empty ring handed out an index", r_error)) {
		return false;
	}

	FakeHistory owner;
	FrameGraph graph;
	graph.set_validation_enabled(true);
	graph.begin_frame(make_frame(Vector2i(320, 180)));
	const ResourceHandle history = graph.create_history_texture("history", TextureDesc(), 2, &owner);

	// A read without a frame: `read()` says nothing about which buffer it wants.
	FrameGraph::PassBuilder nameless = graph.add_pass("Nameless", PASS_COMPUTE, ANCHOR_OPAQUE);
	nameless.read(history);
	// A read of the frame this call writes, before the pass that writes it.
	FrameGraph::PassBuilder early = graph.add_pass("Early", PASS_COMPUTE, ANCHOR_OPAQUE);
	early.read_history(history, 0);
	FrameGraph::PassBuilder writer = graph.add_pass("Writer", PASS_COMPUTE, ANCHOR_LIGHTING);
	writer.write_history(history);
	// A read of a past frame is not ordered against this call at all.
	FrameGraph::PassBuilder past = graph.add_pass("Past", PASS_COMPUTE, ANCHOR_TRANSPARENT);
	past.read_history(history, 1);

	String error;
	if (!check(graph.compile(error), "the history call did not compile", r_error)) {
		return false;
	}

	int without_frame = 0;
	int later_writer = 0;
	for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
		if (report.kind == FrameGraph::ValidationReport::HISTORY_READ_WITHOUT_FRAME) {
			without_frame++;
		} else if (report.kind == FrameGraph::ValidationReport::READ_OF_LATER_WRITER) {
			later_writer++;
		}
	}
	if (!check(without_frame == 1, "a history read that names no frame was not reported once", r_error) ||
			!check(later_writer == 1, "a current frame history read before its writer was not reported", r_error)) {
		return false;
	}

	// The frame is part of the declaration: a pass that declared frame one and asks
	// for another one at record time gets nothing, and the mismatch is reported.
	const uint32_t before = owner.requests.size();
	FrameGraph::PassContext context;
	context.graph = &graph;
	context.pass = past.get_handle();
	context.name = "Past";
	const RID mismatched = context.history(history, 0);
	int frame_mismatch = 0;
	for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
		if (report.kind == FrameGraph::ValidationReport::HISTORY_FRAME_MISMATCH) {
			frame_mismatch++;
		}
	}
	if (!check(!mismatched.is_valid(), "a pass read a frame it did not declare", r_error) ||
			!check(frame_mismatch == 1, "the frame mismatch was not reported once", r_error) ||
			!check(owner.requests.size() == before,
					"the owner was asked for a frame the pass did not declare", r_error)) {
		return false;
	}
	return true;
}

// The validation switch really turns the scan off, the compilation stays inside its
// budget, and the executor refuses a graph that was never compiled.
bool settings_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle orphan = graph.create_texture("orphan", TextureDesc());
	const ResourceHandle scene = graph.external_texture("scene", RID());
	FrameGraph::PassBuilder reader = graph.add_pass("Reader", PASS_RASTER, ANCHOR_UPDATE);
	reader.read(orphan);
	FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
	present.write(scene);

	// A graph that was not compiled refuses to run and has nothing to run.
	if (!check(!graph.is_compiled(), "a fresh graph claims to be compiled", r_error) ||
			!check(graph.get_schedule().is_empty(), "a fresh graph has a schedule", r_error)) {
		return false;
	}

	String error;

	graph.set_validation_enabled(false);
	if (!check(graph.compile(error), "the compilation with the scan off failed", r_error) ||
			!check(graph.get_reports().is_empty(), "the scan reported with the switch off", r_error)) {
		return false;
	}

	graph.set_validation_enabled(true);
	if (!check(graph.compile(error), "the compilation with the scan on failed", r_error) ||
			!check(!graph.get_reports().is_empty(), "the scan reported nothing with the switch on", r_error)) {
		return false;
	}
	// The Present pass is live — it writes the exported target — and it attaches no
	// record callback, so it would run and do nothing.
	bool without_record = false;
	for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
		without_record = without_record ||
				(report.kind == FrameGraph::ValidationReport::PASS_WITHOUT_RECORD &&
						report.message.contains("Present"));
	}
	if (!check(without_record, "a live pass with no record callback was not reported", r_error)) {
		return false;
	}

	// The declaration cost of the call is measured next to the compilation, and a
	// call that declared nothing costs almost nothing.
	if (!check(graph.get_statistics().declare_usec < 100,
				"declaring this call took more than the 0.1 ms budget", r_error)) {
		return false;
	}

	// The budget of the design is 0.1 ms for declaring and compiling one call. The
	// six pass call below measures a few microseconds, so the bound has an order of
	// magnitude of headroom and still fails a compilation that went quadratic.
	if (!check(graph.get_statistics().compile_usec < 100,
				"the compilation is over the 0.1 ms budget", r_error)) {
		return false;
	}
	return true;
}

} // namespace

namespace {

// The dump has to say what the call is, in a form a log and a tool can both use,
// and it has to answer the question a dump is opened for: why is the frame empty.
bool dump_self_test(String &r_error) {
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(320, 180)));
	const ResourceHandle color = graph.create_texture("color", TextureDesc());
	const ResourceHandle unused = graph.create_texture("unused", TextureDesc());
	const ResourceHandle scene = graph.external_texture("scene_color", RID());
	graph.export_resource(scene);

	FrameGraph::PassBuilder opaque = graph.add_pass("Opaque", PASS_RASTER, ANCHOR_OPAQUE);
	opaque.write(color);
	FrameGraph::PassBuilder lighting = graph.add_pass("Lighting", PASS_COMPUTE, ANCHOR_LIGHTING);
	lighting.read(color);
	lighting.write(scene);
	lighting.depends_on(opaque.get_handle());
	FrameGraph::PassBuilder unused_producer = graph.add_pass("Unused", PASS_COMPUTE, ANCHOR_UPDATE);
	unused_producer.write(unused);
	FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);

	String error;
	if (!check(graph.compile(error), "the compilation of the dumped call failed", r_error)) {
		return false;
	}

	const String text = graph.get_dump_text();
	const String json = graph.get_dump_json();

	if (!check(text.contains("320x180"), "the dump lost the frame size", r_error) ||
			!check(text.begins_with(vformat("frame %d ", int(graph.get_frame_number()))),
					"the dump lost the frame number", r_error) ||
			!check(json.contains(vformat("\"frame\": %d", int(graph.get_frame_number()))),
					"the json lost the frame number", r_error) ||
			!check(text.contains("passes 3 scheduled, 1 removed"), "the dump lost the counts", r_error) ||
			!check(text.contains("schedule  0 Lighting") == false, "the order in the dump is not the schedule", r_error) ||
			!check(text.contains("Opaque"), "the dump lost a pass", r_error) ||
			!check(text.contains("removed Unused: nothing reads what it writes"),
					"the dump lost the reason a pass was removed", r_error) ||
			!check(text.contains("scene_color") && text.contains("exported"),
					"the dump lost the exported resource", r_error) ||
			!check(text.contains("black ") == false, "the dump reports a black frame that is not one", r_error)) {
		return false;
	}
	// `color` is written at order 0 and read at order 1, so its lifetime is 0..1.
	if (!check(text.contains("use 0..1"), "the dump lost a lifetime", r_error)) {
		return false;
	}
	// The edge the feature stated, the unsafe pass the graph cannot see into, the
	// resource flow of the call and the identity a capture would show.
	if (!check(text.contains("deps 0"), "the dump lost the edge a pass depends on", r_error) ||
			!check(text.contains("Present") && text.contains(" undeclared"),
					"the dump does not mark the unsafe pass as undeclared", r_error) ||
			!check(text.contains("flow color") &&
							text.contains("written by Opaque; read by Lighting"),
					"the dump lost who writes and reads a resource", r_error) ||
			!check(text.contains(" rid "), "the dump lost the resource identity", r_error)) {
		return false;
	}

	if (!check(json.begins_with("{\n"), "the json does not open as an object", r_error) ||
			!check(json.ends_with("}\n"), "the json does not close", r_error) ||
			!check(json.contains("\"scheduled\": 3"), "the json lost the schedule count", r_error) ||
			!check(json.contains("\"name\": \"Opaque\""), "the json lost a pass", r_error) ||
			!check(json.contains("\"anchor\": \"POST_OPAQUE\"") == false,
					"the json reports a pass at an anchor it is not at", r_error) ||
			!check(json.contains("\"black_frame\": []"), "the json reports a black frame that is not one", r_error)) {
		return false;
	}
	// Every brace the json opens, it closes.
	int depth = 0;
	for (int index = 0; index < json.length(); index++) {
		const char32_t character = json[index];
		depth += character == '{' ? 1 : 0;
		depth -= character == '}' ? 1 : 0;
		if (depth < 0) {
			break;
		}
	}
	if (!check(depth == 0, "the json braces are not balanced", r_error)) {
		return false;
	}

	// Two frames with different pass lists cannot produce the same dump: the one with
	// the extra pass says so in both forms.
	FrameGraph other;
	other.begin_frame(make_frame(Vector2i(320, 180)));
	const ResourceHandle other_color = other.create_texture("color", TextureDesc());
	const ResourceHandle other_scene = other.external_texture("scene_color", RID());
	other.export_resource(other_scene);
	FrameGraph::PassBuilder other_opaque = other.add_pass("Opaque", PASS_RASTER, ANCHOR_OPAQUE);
	other_opaque.write(other_color);
	FrameGraph::PassBuilder other_extra = other.add_pass("Extra", PASS_COMPUTE, ANCHOR_UPDATE);
	other_extra.write(other_color);
	other_extra.keep();
	FrameGraph::PassBuilder other_present = other.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
	other_present.write(other_scene);
	String other_error;
	if (!check(other.compile(other_error), "the compilation of the second call failed", r_error)) {
		return false;
	}
	if (!check(other.get_dump_text() != text, "two different pass lists dumped the same text", r_error) ||
			!check(other.get_dump_json() != json, "two different pass lists dumped the same json", r_error)) {
		return false;
	}

	// A call whose only pass writes something nobody reads has nothing to draw, and
	// the dump has to say why.
	FrameGraph empty;
	empty.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle lonely = empty.create_texture("lonely", TextureDesc());
	FrameGraph::PassBuilder lonely_pass = empty.add_pass("Lonely", PASS_COMPUTE, ANCHOR_UPDATE);
	lonely_pass.write(lonely);
	String empty_error;
	if (!check(empty.compile(empty_error), "the compilation of the empty call failed", r_error)) {
		return false;
	}
	const String empty_text = empty.get_dump_text();
	const String empty_json = empty.get_dump_json();
	if (!check(empty_text.contains("black the call has no pass in its schedule"),
				"the dump of an empty call does not say why", r_error) ||
			!check(empty_text.contains("black no scheduled pass writes an exported resource") == false,
					"the dump of an empty call reports two reasons where one applies", r_error) ||
			!check(empty_json.contains("\"black_frame\": [\"the call has no pass in its schedule\"]"),
					"the json of an empty call does not say why", r_error)) {
		return false;
	}

	// A call that draws nothing and reaches no target has its own reason.
	FrameGraph unwritten;
	unwritten.begin_frame(make_frame(Vector2i(64, 64)));
	const ResourceHandle kept = unwritten.create_texture("kept", TextureDesc());
	FrameGraph::PassBuilder kept_pass = unwritten.add_pass("Kept", PASS_COMPUTE, ANCHOR_UPDATE);
	kept_pass.write(kept);
	kept_pass.keep();
	String unwritten_error;
	if (!check(unwritten.compile(unwritten_error), "the compilation of the kept call failed", r_error)) {
		return false;
	}
	const String unwritten_text = unwritten.get_dump_text();
	if (!check(unwritten_text.contains("black no scheduled pass writes an exported resource"),
				"the dump does not report that nothing reaches a target", r_error) ||
			!check(unwritten_text.contains("Kept") && unwritten_text.contains("kept"),
					"the dump lost the pass that asked to be kept", r_error)) {
		return false;
	}
	return true;
}

} // namespace

// The device test runs inside a real frame, because a rendering device only exists
// there. It records the order the callbacks arrive in, which list each kind of pass
// got, and whether the callback of a removed pass stayed away.
namespace {

// What a sub-view case has to show: the child graph ran, the frame read what it
// wrote, and the texture carries the bytes the child put there.
struct SubViewProbe {
	RID output;
	ResourceHandle handle;
	ResourceHandle child_output;
	ResourceHandle scratch;
	Vector2i scratch_size;
	Projection child_projection;
	// texture_update fills a whole layer, so the child writes exactly the texture it
	// was given and not one byte more.
	uint32_t byte_count = 0;
	bool child_ran = false;
	bool parent_read = false;
	bool read_through_context = false;
};

void sub_view_fill(FrameGraph::PassContext &p_context, void *p_userdata) {
	SubViewProbe *probe = static_cast<SubViewProbe *>(p_userdata);
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	// A host upload is enough here: the case is about the handover of the texture and
	// the pass that reads it, not about a shader.
	Vector<uint8_t> bytes;
	bytes.resize(probe->byte_count);
	for (int index = 0; index < bytes.size(); index++) {
		bytes.write[index] = uint8_t(index);
	}
	const RD::TextureFormat scratch_format = rd->texture_get_format(p_context.texture(probe->scratch));
	probe->scratch_size = Vector2i(scratch_format.width, scratch_format.height);
	if (rd->texture_update(p_context.texture(probe->child_output), 0, bytes) != OK) {
		return;
	}
	probe->child_ran = true;
}

void sub_view_record(FrameGraph &p_graph, SceneContext &p_context, ResourceHandle p_output,
		void *p_userdata) {
	SubViewProbe *probe = static_cast<SubViewProbe *>(p_userdata);
	probe->child_output = p_output;
	probe->child_projection = p_context.get_view_projection();
	probe->scratch = p_graph.create_texture("Subview internal test target", TextureDesc());
	FrameGraph::PassBuilder fill = p_graph.add_pass("SubViewFill", PASS_UNSAFE, ANCHOR_UPDATE);
	fill.write(p_output);
	fill.write(probe->scratch);
	fill.record(sub_view_fill, probe);
}

void sub_view_read(FrameGraph::PassContext &p_context, void *p_userdata) {
	SubViewProbe *probe = static_cast<SubViewProbe *>(p_userdata);
	// The handle the frame was handed has to resolve, through the context, to the
	// texture the sub-view filled.
	probe->parent_read = true;
	const RID resolved = p_context.texture(probe->handle);
	probe->read_through_context = resolved.is_valid() && resolved == probe->output;
}

struct DeviceTestLog {
	Vector<int> calls;
	Vector<StageAnchor> anchors;
	bool dropped_called = false;
	bool lists_ok = true;
	bool traced_ran = false;
};

void device_log_list(DeviceTestLog *p_log, bool p_ok) {
	p_log->lists_ok = p_log->lists_ok && p_ok;
}

void device_first(FrameGraph::PassContext &p_context, void *p_userdata) {
	DeviceTestLog *log = static_cast<DeviceTestLog *>(p_userdata);
	log->calls.push_back(1);
	// A compute pass records inside a compute list and inside nothing else.
	device_log_list(log, p_context.compute_list != 0 && p_context.draw_list == 0 &&
							p_context.raytracing_list == 0);
}

void device_unsafe(FrameGraph::PassContext &p_context, void *p_userdata) {
	DeviceTestLog *log = static_cast<DeviceTestLog *>(p_userdata);
	log->calls.push_back(2);
	// An unsafe pass between two compute passes must see no list open at all.
	device_log_list(log, p_context.compute_list == 0 && p_context.draw_list == 0 &&
							p_context.raytracing_list == 0);
}

void device_second(FrameGraph::PassContext &p_context, void *p_userdata) {
	DeviceTestLog *log = static_cast<DeviceTestLog *>(p_userdata);
	log->calls.push_back(3);
	device_log_list(log, p_context.compute_list != 0 && p_context.draw_list == 0 &&
							p_context.raytracing_list == 0);
}

void device_dropped(FrameGraph::PassContext &, void *p_userdata) {
	static_cast<DeviceTestLog *>(p_userdata)->dropped_called = true;
}

void device_traced(FrameGraph::PassContext &p_context, void *p_userdata) {
	DeviceTestLog *log = static_cast<DeviceTestLog *>(p_userdata);
	// A traced pass records inside a raytracing list, which the engine refuses to open
	// while a compute list is active, so this is the path that used to be impossible.
	device_log_list(log, p_context.raytracing_list != 0 && p_context.compute_list == 0 &&
							p_context.draw_list == 0);
	log->traced_ran = true;
}

struct IndirectProbe {
	ResourceHandle list;
	ResourceHandle counter;
	ResourceHandle result;
	RID shader;
	RID pipeline;
	RID sets[2];
	~IndirectProbe() {
		RenderingDevice *rd = RD::get_singleton();
		for (RID set : sets) {
			if (set.is_valid() && rd->uniform_set_is_valid(set)) {
				rd->free_rid(set);
			}
		}
		if (pipeline.is_valid()) {
			rd->free_rid(pipeline);
		}
		if (shader.is_valid()) {
			rd->free_rid(shader);
		}
	}
};

void record_indirect_probe(FrameGraph::PassContext &p_context, void *p_data) {
	IndirectProbe &probe = *static_cast<IndirectProbe *>(p_data);
	const uint32_t shade = p_context.anchor == ANCHOR_LIGHTING;
	RenderingDevice *rd = RD::get_singleton();
	Vector<RD::Uniform> uniforms;
	for (uint32_t binding = 0; binding < 2; binding++) {
		RD::Uniform storage;
		storage.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		storage.binding = binding;
		storage.append_id(binding == 0 ? p_context.work_list(probe.list) :
										 p_context.buffer(shade ? probe.result : probe.counter));
		uniforms.push_back(storage);
	}
	probe.sets[shade] = rd->uniform_set_create(uniforms, probe.shader, 0);
	ERR_FAIL_COND(probe.sets[shade].is_null());
	rd->compute_list_bind_compute_pipeline(p_context.compute_list, probe.pipeline);
	rd->compute_list_bind_uniform_set(p_context.compute_list, probe.sets[shade], 0);
	rd->compute_list_set_push_constant(p_context.compute_list, &shade, sizeof(shade));
	if (shade) {
		rd->compute_list_dispatch_indirect(p_context.compute_list, p_context.buffer(probe.counter), 0);
	} else {
		rd->compute_list_dispatch(p_context.compute_list, 1, 1, 1);
	}
}

bool device_indirect_self_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	Ref<RDShaderFile> file;
	file.instantiate();
	const Error error = file->parse_versions_from_text(R"glsl(#[compute]
#version 450
#VERSION_DEFINES
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer Pixels { uint pixels[]; };
layout(set = 0, binding = 1, std430) buffer Output { uint values[]; };
layout(push_constant, std430) uniform Mode { uint shade; };
void main() {
	if (shade == 0u) {
		uint count = 0u;
		for (uint pixel = 0u; pixel < 8u; pixel += 2u) {
			pixels[count++] = pixel;
		}
		values[0] = count;
		values[1] = 1u;
		values[2] = 1u;
	} else {
		uint index = gl_GlobalInvocationID.x;
		values[index] = pixels[index] + 10u;
	}
}
)glsl");
	if (!check(error == OK, "indirect probe shader failed to compile", r_error)) {
		return false;
	}
	FrameGraph graph;
	graph.set_validation_enabled(true);
	graph.begin_frame(make_frame(Vector2i(8, 1)));
	IndirectProbe probe;
	probe.shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "FrameGraphIndirectProbe");
	if (!check(probe.shader.is_valid(), "indirect probe shader unavailable", r_error)) {
		return false;
	}
	probe.pipeline = rd->compute_pipeline_create(probe.shader);
	if (!check(probe.pipeline.is_valid(), "indirect probe pipeline unavailable", r_error)) {
		return false;
	}
	WorkListDesc items;
	items.element_size = sizeof(uint32_t);
	items.capacity = 8;
	probe.list = graph.create_work_list("pixel indices", items);
	BufferDesc counter;
	counter.size = 3 * sizeof(uint32_t);
	counter.usage = RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT;
	probe.counter = graph.create_buffer("dispatch arguments", counter);
	BufferDesc result;
	result.size = 4 * sizeof(uint32_t);
	probe.result = graph.create_buffer("shaded pixels", result);
	auto bin = graph.add_pass("Bin Pixels", PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
	bin.write(probe.list);
	bin.write(probe.counter);
	bin.record(record_indirect_probe, &probe);
	auto shade = graph.add_pass("Shade Bin", PASS_COMPUTE, ANCHOR_LIGHTING);
	shade.indirect_dispatch(probe.list, probe.counter);
	shade.write(probe.result);
	shade.keep();
	shade.record(record_indirect_probe, &probe);
	if (!graph.compile(r_error) || !graph.execute(r_error) ||
			!check(graph.get_reports().is_empty(), "indirect probe produced a validation report", r_error)) {
		return false;
	}
	const Vector<uint8_t> output = rd->buffer_get_data(graph.get_buffer_rid(probe.result));
	if (graph.should_dump()) {
		const Vector<uint8_t> counter_bytes = rd->buffer_get_data(graph.get_buffer_rid(probe.counter), 0, sizeof(uint32_t));
		uint32_t count = 0;
		if (counter_bytes.size() == sizeof(count)) {
			memcpy(&count, counter_bytes.ptr(), sizeof(count));
		}
		graph.set_pass_detail(shade.get_handle(), "counter_value", count);
	}
	const uint32_t expected[] = { 10, 12, 14, 16 };
	graph.end_frame();
	return check(output.size() == sizeof(expected) && memcmp(output.ptr(), expected, sizeof(expected)) == 0,
			"indirect consumer did not process the GPU-built bin", r_error);
}

bool device_history_self_test(String &r_error) {
	HistoryResource world;
	TextureDesc desc;
	desc.usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	const Vector3i size(4, 4, 1);
	auto slot = [&](uint32_t frames_back) {
		return world.get_buffer("world", desc, size, 3, frames_back);
	};
	HistoryResource viewport;
	const Vector2i extent(size.x, size.y);
	const RID initial = viewport.get_buffer("history", desc, size, 2, 0);
	viewport.commit_write("history");
	viewport.rotate();
	if (!check(initial.is_valid() && viewport.has_previous("history", extent) &&
						!viewport.has_previous("history", extent * 2), "history ignored resize or lost a committed write", r_error)) {
		return false;
	}
	viewport.rotate();
	if (!check(!viewport.has_previous("history", extent), "a skipped writer made old history valid", r_error)) {
		return false;
	}
	world.begin_world_frame(7);
	const RID first = slot(0);
	RD::get_singleton()->texture_clear(first, Color(1, 0, 0, 1), 0, 1, 0, 1);
	world.begin_world_frame(7);
	if (!check(slot(0) == first, "second viewport advanced world history", r_error)) {
		return false;
	}
	world.begin_world_frame(8);
	const RID second = slot(0);
	const Vector<uint8_t> previous = RD::get_singleton()->texture_get_data(slot(1), 0);
	if (!check(slot(1) == first && second != first && previous.size() == 64 && previous[0] == 255,
				"world history lost the previous frame", r_error)) {
		return false;
	}
	world.begin_world_frame(9);
	if (!check(slot(0) != first && slot(0) != second && slot(2) == first, "world history lost its oldest frame", r_error)) {
		return false;
	}
	world.begin_world_frame(10);
	if (!check(slot(0) == first, "three-buffer history failed to wrap", r_error)) {
		return false;
	}
	world.recreate();
	const RID resized = world.get_buffer("world", desc, Vector3i(8, 4, 1), 3, 0);
	return check(resized != first && RD::get_singleton()->texture_get_format(resized).width == 8,
			"history resize reused old storage", r_error);
}

class CounterSimulation : public FrameSimulation {
public:
	uint32_t steps = 0;

	bool advance(RID p_input, RID p_output, double p_fixed_delta) override {
		RenderingDevice *rd = RD::get_singleton();
		Vector<uint8_t> bytes = rd->buffer_get_data(p_input);
		if (bytes.size() != 4 || bytes[0] != steps || p_fixed_delta != 0.125) {
			return false;
		}
		bytes.write[0]++;
		if (rd->buffer_update(p_output, 0, bytes.size(), bytes.ptr()) != OK) {
			return false;
		}
		steps++;
		return true;
	}
};

bool device_simulation_self_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	const uint32_t zero = 0;
	const RID initial = rd->storage_buffer_create(4, Span(reinterpret_cast<const uint8_t *>(&zero), sizeof(zero)));
	const RID scratch = rd->storage_buffer_create(4);
	CounterSimulation simulation;
	if (!simulation.initialize(0.125, RESOURCE_BUFFER, initial, scratch)) {
		if (initial.is_valid()) {
			rd->free_rid(initial);
		}
		if (scratch.is_valid()) {
			rd->free_rid(scratch);
		}
		return false;
	}
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(1, 1)));
	if (!check(simulation.step(0.0625) && simulation.steps == 0, "simulation stepped before its tick", r_error) ||
			!check(simulation.step(0.25) && simulation.steps == 2, "simulation lost two ticks", r_error) ||
			!check(simulation.step(0.1875) && simulation.steps == 4, "simulation lost its remainder", r_error) ||
			!check(simulation.step(0.125) && simulation.steps == 5, "simulation state discontinuity", r_error)) {
		return false;
	}
	const ResourceHandle published = simulation.publish(graph, "simulation");
	return check(graph.get_resource(published)->external_rid == scratch, "simulation published the wrong state", r_error);
}

struct SnapshotProbe {
	ResourceHandle color;
	RID source;
	RID snapshot;
};

struct RayProbe {
	RID shader;
	RID pipeline;
	RID sbt;
	RID vertices;
	RID blas;
	RID tlas[2];
	RID sets[2];
	RID results[2];

	~RayProbe() {
		RenderingDevice *rd = RD::get_singleton();
		for (RID rid : { sets[0], sets[1], results[0], results[1], tlas[0], tlas[1], blas, vertices, sbt, pipeline, shader }) {
			if (rid.is_valid()) {
				rd->free_rid(rid);
			}
		}
	}

	bool draw(String &r_error) {
		RenderingDevice *rd = RD::get_singleton();
		Ref<RDShaderFile> file;
		file.instantiate();
		if (file->parse_versions_from_text(R"glsl(#[raygen]
#version 460
#extension GL_EXT_ray_tracing : require
layout(set = 0, binding = 0) uniform accelerationStructureEXT scene;
layout(set = 0, binding = 1, std430) buffer Result { uint value; };
layout(push_constant, std430) uniform Params { uint mask; uint flags; };
layout(location = 0) rayPayloadEXT uint payload;
void main() {
	payload = 0u;
	traceRayEXT(scene, flags, mask, 0, 0, 0, vec3(0, 0, 1), 0.001, vec3(0, 0, -1), 10.0, 0);
	value = payload;
}
#[miss]
#version 460
#extension GL_EXT_ray_tracing : require
layout(location = 0) rayPayloadInEXT uint payload;
void main() { payload = 17u; }
#[closest_hit]
#version 460
#extension GL_EXT_ray_tracing : require
layout(location = 0) rayPayloadInEXT uint payload;
void main() { payload = 42u; }
)glsl") != OK) {
			file->print_errors("GraphRayProbe");
			return false;
		}
		shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "GraphRayProbe");
		if (shader.is_null()) {
			return false;
		}
		RD::PipelineShader stage;
		stage.shader = shader;
		RD::HitGroup hit;
		hit.closest_hit_shader = stage;
		pipeline = rd->raytracing_pipeline_create(Span(&stage, 1), Span(&stage, 1), Span(&hit, 1), 1);
		if (pipeline.is_null()) {
			return false;
		}
		sbt = rd->hit_sbt_create(pipeline, 1);
		if (sbt.is_null()) {
			return false;
		}
		const auto range = rd->hit_sbt_range_alloc(sbt, 1);
		const uint32_t group = 0;
		if (!range || rd->hit_sbt_range_update(sbt, range, 0, Span(&group, 1)) != OK) {
			return false;
		}
		const float triangle[] = { -1, -1, 0, 1, -1, 0, 0, 1, 0 };
		vertices = rd->vertex_buffer_create(sizeof(triangle), Span(reinterpret_cast<const uint8_t *>(triangle), sizeof(triangle)),
				RD::BUFFER_CREATION_DEVICE_ADDRESS_BIT | RD::BUFFER_CREATION_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT);
		RD::AccelerationStructureGeometry geometry;
		geometry.vertex_buffer = vertices;
		geometry.vertex_format = RD::DATA_FORMAT_R32G32B32_SFLOAT;
		geometry.vertex_stride = 3 * sizeof(float);
		geometry.vertex_count = 3;
		blas = rd->blas_create(Span(&geometry, 1), {});
		if (blas.is_null() || rd->blas_build(blas) != OK) {
			return false;
		}
		FrameGraph graph;
		graph.begin_frame(make_frame(Vector2i(1, 1)));
		graph.set_validation_enabled(true);
		for (int i = 0; i < 2; ++i) {
			RD::AccelerationStructureInstance instance;
			instance.blas = blas;
			instance.mask = 1;
			instance.hit_sbt_range = range;
			tlas[i] = rd->tlas_create(1, {});
			if (tlas[i].is_null() || rd->tlas_build(tlas[i], Span(&instance, 1)) != OK) {
				return false;
			}
			results[i] = rd->storage_buffer_create(4);
			const auto structure = graph.external_acceleration_structure(i ? "Second TLAS" : "First TLAS", tlas[i]);
			const auto output = graph.external_buffer(i ? "Miss" : "Hit", results[i], 4);
			auto pass = graph.add_pass(i ? "Masked ray" : "Visible ray", PASS_RAYTRACE, ANCHOR_LIGHTING);
			pass.trace(structure, 1u << i, RAY_FLAG_OPAQUE);
			pass.write(output);
			pass.read_binding(pipeline);
			pass.read_binding(sbt);
			pass.record([](FrameGraph::PassContext &p, void *p_data) {
				auto &probe = *static_cast<RayProbe *>(p_data);
				const auto *record = p.graph->get_pass(p.pass);
				const uint32_t params[] = { record->trace_instance_mask, record->trace_flags };
				const int index = params[0] == 1 ? 0 : 1;
				RenderingDevice *device = RD::get_singleton();
				Vector<RD::Uniform> uniforms;
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_ACCELERATION_STRUCTURE, 0, p.acceleration_structure(record->trace_structure)));
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p.buffer(record->writes[0].resource)));
				probe.sets[index] = device->uniform_set_create(uniforms, probe.shader, 0);
				if (probe.sets[index].is_null() || !p.check_binding(probe.pipeline, "ray pipeline") || !p.check_binding(probe.sbt, "SBT")) {
					p.error = "Ray probe binding failure.";
					return;
				}
				device->raytracing_list_bind_raytracing_pipeline(p.raytracing_list, probe.pipeline);
				device->raytracing_list_bind_uniform_set(p.raytracing_list, probe.sets[index], 0);
				device->raytracing_list_set_push_constant(p.raytracing_list, params, sizeof(params));
				device->raytracing_list_trace_rays(p.raytracing_list, 0, probe.sbt, 1, 1, 1);
			}, this);
		}
		if (!graph.compile(r_error) || !graph.execute(r_error) || !graph.get_reports().is_empty()) {
			return false;
		}
		const auto visible = rd->buffer_get_data(results[0]);
		const auto masked = rd->buffer_get_data(results[1]);
		graph.end_frame();
		return visible.size() == 4 && masked.size() == 4 && visible[0] == 42 && masked[0] == 17;
	}
};

bool device_subpass_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	Ref<RDShaderFile> file;
	file.instantiate();
	if (file->parse_versions_from_text(R"glsl(#[vertex]
#version 450
void main() {
	const vec2 vertices[3] = vec2[](vec2(-1,-1), vec2(3,-1), vec2(-1,3));
	gl_Position = vec4(vertices[gl_VertexIndex], 0, 1);
}
#[fragment]
#version 450
layout(location = 0) out vec4 color;
layout(push_constant, std430) uniform Parameters { uint layer; };
void main() {
	if (layer == 1u && gl_FragCoord.x < 4.0) discard;
	color = layer == 0u ? vec4(1,0,0,1) : vec4(0,1,0,1);
}
)glsl") != OK) {
		r_error = "Subpass test shader failed to compile.";
		return false;
	}
	const RID shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "SubpassParity");
	Vector<uint8_t> reference;
	bool valid = shader.is_valid();
	for (int merged = 0; merged <= 1 && valid; ++merged) {
		FrameGraph graph;
		graph.begin_frame(make_frame(Vector2i(8, 8)));
		TextureDesc desc;
		desc.usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
		const auto color = graph.create_texture("Subpass color", desc);
		graph.export_resource(color);
		struct Draw {
			uint32_t layer;
			RID pipeline;
		} draws[2];
		PassHandle handles[2];
		for (uint32_t i = 0; i < 2; ++i) {
			auto pass = graph.add_pass(i ? "Green half" : "Red base", PASS_RASTER, ANCHOR_OPAQUE);
			handles[i] = pass.get_handle();
			pass.write(color);
			pass.render_target(Vector<ResourceHandle>{ color }, i ? RD::DRAW_DEFAULT_ALL : RD::DRAW_CLEAR_COLOR_0, { Color() });
			if (merged) {
				pass.allow_color_subpasses();
			}
			if (i) {
				pass.depends_on(handles[0]);
			}
			draws[i].layer = i;
			pass.record([](FrameGraph::PassContext &p, void *p_data) {
				const Draw &draw = *static_cast<Draw *>(p_data);
				RenderingDevice *device = RD::get_singleton();
				device->draw_list_bind_render_pipeline(p.draw_list, draw.pipeline);
				device->draw_list_set_push_constant(p.draw_list, &draw.layer, sizeof(uint32_t));
				device->draw_list_draw(p.draw_list, false, 1, 3);
			}, &draws[i]);
		}
		valid = graph.compile(r_error);
		for (int i = 0; i < 2 && valid; ++i) {
			const auto *pass = graph.get_pass(handles[i]);
			const RID fb = graph.get_pass_framebuffer(handles[i]);
			valid = fb.is_valid() && pass->subpass == uint32_t(i * merged) && pass->subpass_count == uint32_t(merged + 1);
			if (valid) {
				draws[i].pipeline = rd->render_pipeline_create(shader, rd->framebuffer_get_format(fb), RD::INVALID_FORMAT_ID,
						RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(),
						RD::PipelineDepthStencilState(), RD::PipelineColorBlendState::create_disabled(1), 0, pass->subpass);
				valid = draws[i].pipeline.is_valid();
			}
		}
		valid = valid && graph.execute(r_error);
		if (valid) {
			const Vector<uint8_t> pixels = rd->texture_get_data(graph.get_texture_rid(color), 0);
			valid = pixels.size() == 256 && pixels[0] == 255 && pixels[29] == 255 && (!merged || pixels == reference);
			reference = pixels;
		}
		for (const Draw &draw : draws) {
			if (draw.pipeline.is_valid()) {
				rd->free_rid(draw.pipeline);
			}
		}
		graph.end_frame();
	}
	if (shader.is_valid()) {
		rd->free_rid(shader);
	}
	return check(valid, "merged and unmerged color passes produced different pixels", r_error);
}

bool queue_assignment_test(String &r_error) {
	for (int scenario = 0; scenario < 4; ++scenario) {
		FrameGraph graph;
		graph.begin_frame(make_frame(Vector2i(8, 8)));
		graph.set_dump_suppressed(true);
		const RID first = RID::from_uint64(51);
		const RID second = RID::from_uint64(52);
		const auto produced = graph.external_buffer("Compute result", first);
		const auto independent = graph.external_buffer("Geometry", scenario == 2 ? first : second);
		auto compute = graph.add_pass("Async", PASS_ASYNC_COMPUTE, ANCHOR_PRE_OPAQUE);
		compute.write(produced);
		compute.record([](FrameGraph::PassContext &, void *) {});
		auto raster = graph.add_pass("Raster", PASS_RASTER, ANCHOR_OPAQUE);
		raster.read(scenario == 1 ? produced : independent);
		raster.keep();
		raster.record([](FrameGraph::PassContext &, void *) {});
		if (scenario == 3) {
			raster.depends_on(compute.get_handle());
		}
		if (!graph.compile(r_error) || graph.get_schedule().size() != 2 ||
				graph.get_schedule()[0].overlap_next != (scenario == 0)) {
			r_error = "Queue scheduling ignored a dependency or an external RID alias.";
			return false;
		}
	}
	return true;
}

bool device_alias_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	FrameGraph graph;
	graph.set_validation_enabled(true);
	// A persistent result is assembled from two temporaries whose lifetimes
	// do not overlap. Exercise both the separate and placed allocations.
	Ref<RDShaderFile> file;
	file.instantiate();
	if (file->parse_versions_from_text(R"glsl(#[compute]
#version 450
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) readonly buffer Source { uint colors[]; };
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D target;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	imageStore(target, p, unpackUnorm4x8(colors[(p.x + p.y) & 1]));
}
)glsl") != OK) {
		r_error = "Storage alias test shader failed.";
		return false;
	}
	struct Resolve {
		RID shader;
		RID pipeline;
		ResourceHandle input;
		ResourceHandle target;
	} resolve;
	resolve.shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "PlacementCheck");
	if (resolve.shader.is_valid()) {
		resolve.pipeline = rd->compute_pipeline_create(resolve.shader);
	}
	const RID result = rd->storage_buffer_create(8);
	bool valid = result.is_valid() && resolve.pipeline.is_valid();
	Vector<uint8_t> reference;
	bool placed = false;
	for (int run = 0; run < 3 && valid; ++run) {
		graph.set_storage_aliasing(run != 0);
		graph.begin_frame(make_frame(Vector2i(8, 8)));
		struct Scratch {
			ResourceHandle buffer;
			ResourceHandle output;
			uint32_t value;
			uint32_t offset;
		} scratch[2];
		for (uint32_t i = 0; i < 2; ++i) {
			auto &item = scratch[i];
			BufferDesc desc;
			desc.size = i ? 256 : 4096;
			item.buffer = graph.create_buffer(i ? "Tile scratch" : "Visibility scratch", desc);
			item.output = graph.external_buffer(i ? "Second pixel" : "First pixel", result, 8);
			item.value = i ? 0xff00ff00u : 0xff0000ffu;
			item.offset = 4 * i;
			auto write = graph.add_pass(i ? "Fill small" : "Fill large", PASS_COPY, ANCHOR_UPDATE);
			write.write(item.buffer);
			write.record([](FrameGraph::PassContext &p, void *p_data) {
				const auto &s = *static_cast<Scratch *>(p_data);
				if (RD::get_singleton()->buffer_update(p.buffer(s.buffer), 0, 4, &s.value) != OK) {
					p.error = "Failed to fill scratch.";
				}
			}, &item);
			auto read = graph.add_pass(i ? "Read small" : "Read large", PASS_COPY, ANCHOR_UPDATE);
			read.read(item.buffer);
			read.write(item.output);
			read.record([](FrameGraph::PassContext &p, void *p_data) {
				const auto &s = *static_cast<Scratch *>(p_data);
				if (RD::get_singleton()->buffer_copy(p.buffer(s.buffer), p.buffer(s.output), 0, s.offset, 4) != OK) {
					p.error = "Failed to copy scratch.";
				}
			}, &item);
		}
		TextureDesc target_desc;
		target_desc.usage_bits = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		resolve.target = graph.create_texture("Placement image", target_desc);
		graph.export_resource(resolve.target);
		resolve.input = scratch[1].output;
		auto paint = graph.add_pass("Resolve placement image", PASS_COMPUTE, ANCHOR_LIGHTING);
		paint.read(scratch[0].output);
		paint.read(resolve.input);
		paint.read_binding(resolve.pipeline);
		paint.write(resolve.target);
		paint.record([](FrameGraph::PassContext &p, void *p_data) {
			const auto &test = *static_cast<Resolve *>(p_data);
			Vector<RD::Uniform> uniforms;
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p.buffer(test.input)));
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, p.texture(test.target)));
			const RID set = p.uniform_set(test.shader, 0, uniforms, { test.input, test.target });
			if (set.is_null() || !p.check_binding(test.pipeline, "resolve pipeline")) {
				p.error = "Failed to bind placement resolve.";
				return;
			}
			RD *device = RD::get_singleton();
			device->compute_list_bind_compute_pipeline(p.compute_list, test.pipeline);
			device->compute_list_bind_uniform_set(p.compute_list, set, 0);
			device->compute_list_dispatch(p.compute_list, 8, 8, 1);
		}, &resolve);
		valid = graph.compile(r_error) && graph.execute(r_error) && graph.get_reports().is_empty();
		if (valid) {
			const auto *a = graph.get_resource(scratch[0].buffer);
			const auto *b = graph.get_resource(scratch[1].buffer);
			placed = b->placed;
			const uint32_t expected[] = { scratch[0].value, scratch[1].value };
			const auto image = rd->texture_get_data(graph.get_texture_rid(resolve.target), 0);
			if (!run) {
				reference = image;
			}
			const auto bytes = rd->buffer_get_data(result);
			valid = image.size() == 256 && image[0] == 255 && image[5] == 255 && image == reference &&
					bytes.size() == sizeof(expected) && memcmp(bytes.ptr(), expected, sizeof(expected)) == 0 &&
					graph.get_buffer_rid(scratch[0].buffer) != graph.get_buffer_rid(scratch[1].buffer) &&
					(placed == (a->pool_index == b->pool_index)) && (!placed || (run > 0 && graph.get_schedule()[2].alias_barrier));
		}
		graph.end_frame();
		if (!run) {
			graph.release();
		}
	}
	graph.release();
	for (const RID rid : { result, resolve.pipeline, resolve.shader }) {
		if (rid.is_valid()) {
			rd->free_rid(rid);
		}
	}
	print_line(placed ? "[FrameGraph] placed buffer handover exercised" : "[FrameGraph] placement unavailable, used separate buffers");
	return check(valid, "storage placement corrupted a live range", r_error);
}

bool device_external_snapshot_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	RD::TextureFormat format;
	format.width = 17;
	format.height = 9;
	format.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	const RID source = rd->texture_create(format, RD::TextureView());
	const uint32_t seed = 42;
	const RID data = rd->storage_buffer_create(sizeof(seed), Span(reinterpret_cast<const uint8_t *>(&seed), sizeof(seed)));
	FrameGraph graph;
	graph.set_dump_suppressed(true);
	graph.begin_frame(make_frame(Vector2i(64, 64)));
	graph.set_validation_enabled(true);
	struct Probe {
		ResourceHandle texture, buffer, exported, scratch;
		RID snapshot, copied;
	} probe;
	probe.texture = graph.external_texture("External", source);
	probe.buffer = graph.external_buffer("Data", data, sizeof(seed));
	probe.exported = graph.create_texture("Export", TextureDesc());
	probe.scratch = graph.create_texture("Scratch", TextureDesc());
	graph.export_resource(probe.exported);
	rd->texture_clear(source, Color(1, 0, 0, 1), 0, 1, 0, 1);
	auto read = graph.add_pass("Save", PASS_COPY, ANCHOR_UPDATE);
	read.read_snapshot(probe.texture);
	read.read_snapshot(probe.buffer);
	read.write(probe.exported);
	read.record([](FrameGraph::PassContext &p, void *p_data) {
		auto &test = *static_cast<Probe *>(p_data);
		test.snapshot = p.texture(test.texture);
		test.copied = p.buffer(test.buffer);
	}, &probe);
	auto overwrite = graph.add_pass("Replace", PASS_COPY, ANCHOR_OPAQUE);
	overwrite.write(probe.texture);
	overwrite.write(probe.buffer);
	overwrite.write(probe.scratch);
	overwrite.record([](FrameGraph::PassContext &p, void *p_data) {
		auto &test = *static_cast<Probe *>(p_data);
		RD::get_singleton()->texture_clear(p.texture(test.texture), Color(), 0, 1, 0, 1);
		RD::get_singleton()->buffer_clear(p.buffer(test.buffer), 0, 4);
	}, &probe);
	const bool ok = graph.compile(r_error) && graph.execute(r_error) &&
			graph.get_resource(probe.exported)->pool_index != graph.get_resource(probe.scratch)->pool_index &&
			rd->texture_get_format(probe.snapshot).format == format.format &&
			rd->texture_get_data(probe.snapshot, 0).size() == 17 * 9 * 8 &&
			rd->buffer_get_data(probe.copied)[0] == seed && rd->buffer_get_data(data)[0] == 0;
	graph.end_frame();
	rd->free_rid(source);
	rd->free_rid(data);
	return check(ok, "external snapshot lost its description or an exported resource was overwritten", r_error);
}

bool device_snapshot_self_test(String &r_error) {
	FrameGraph graph;
	graph.set_validation_enabled(true);
	graph.begin_frame(make_frame(Vector2i(8, 8)));
	TextureDesc desc;
	desc.mipmaps = 3;
	desc.usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	SnapshotProbe probe;
	probe.color = graph.create_texture("mipped", desc);

	auto seed = graph.add_pass("Seed", PASS_COPY, ANCHOR_UPDATE);
	seed.write(probe.color);
	seed.record([](FrameGraph::PassContext &ctx, void *data) {
		SnapshotProbe &p = *static_cast<SnapshotProbe *>(data);
		p.source = ctx.texture(p.color);
		RD::get_singleton()->texture_clear(p.source, Color(1, 0, 0, 1), 0, 3, 0, 1);
	}, &probe);
	auto replace = graph.add_pass("Replace", PASS_COPY, ANCHOR_UPDATE);
	replace.write(probe.color);
	replace.keep();
	replace.record([](FrameGraph::PassContext &ctx, void *data) {
		SnapshotProbe &p = *static_cast<SnapshotProbe *>(data);
		RD::get_singleton()->texture_clear(ctx.texture(p.color), Color(0, 1, 0, 1), 0, 3, 0, 1);
	}, &probe);
	auto observe = graph.add_pass("Observe", PASS_COPY, ANCHOR_UPDATE);
	observe.read_snapshot(probe.color);
	observe.keep();
	observe.record([](FrameGraph::PassContext &ctx, void *data) {
		SnapshotProbe &p = *static_cast<SnapshotProbe *>(data);
		p.snapshot = ctx.texture(p.color);
	}, &probe);
	replace.depends_on(observe.get_handle());
	if (!graph.compile(r_error) || !graph.compile(r_error) || !graph.execute(r_error) ||
			!check(probe.snapshot.is_valid() && probe.snapshot != probe.source,
					"snapshot consumer did not receive a copy", r_error) ||
			!check(graph.get_reports().is_empty(), "snapshot execution raised a validation report", r_error)) {
		return false;
	}
	const Vector<uint8_t> saved = RD::get_singleton()->texture_get_data(probe.snapshot, 0);
	const Vector<uint8_t> current = RD::get_singleton()->texture_get_data(probe.source, 0);
	if (!check(saved.size() == (64 + 16 + 4) * 4 && current.size() == saved.size(), "wrong mip chain size", r_error)) {
		return false;
	}
	for (int byte = 0; byte < saved.size(); byte += 4) {
		if (!check(saved[byte] == 255 && saved[byte + 1] == 0 && current[byte] == 0 && current[byte + 1] == 255,
					"snapshot lost a mip or captured the later writer", r_error)) {
			return false;
		}
	}
	graph.end_frame();
	return true;
}

void device_anchor(StageAnchor p_anchor, void *p_userdata) {
	static_cast<DeviceTestLog *>(p_userdata)->anchors.push_back(p_anchor);
}

} // namespace

bool run_frame_graph_backend_probe(String &r_error) {
	RD *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	print_line("[FrameGraph] backend probe on " + rd->get_device_api_name());
	if (!device_alias_test(r_error)) {
		return false;
	}
	if (!rd->supports_sampled_image_indexing()) {
		print_line("[FrameGraph] sampled image indexing unavailable");
		return true;
	}
	Ref<RDShaderFile> file;
	file.instantiate();
	if (file->parse_versions_from_text(R"glsl(#[compute]
#version 450
#extension GL_EXT_nonuniform_qualifier : require
layout(local_size_x = 2) in;
layout(set = 0, binding = 0) uniform sampler2D pages[2];
layout(set = 0, binding = 1, std430) buffer Results { uint colors[]; };
void main() {
	uint lane = gl_LocalInvocationIndex;
	colors[lane] = packUnorm4x8(texelFetch(pages[nonuniformEXT(1u - lane)], ivec2(0), 0));
}
)glsl") != OK) {
		file->print_errors("IndexedPageProbe");
		r_error = "Indexing probe shader compilation failed.";
		return false;
	}
	RD::TextureFormat format;
	format.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	format.width = format.height = 1;
	format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	const RID red = rd->texture_create(format, {}, { Vector<uint8_t>{ 255, 0, 0, 255 } });
	const RID green = rd->texture_create(format, {}, { Vector<uint8_t>{ 0, 255, 0, 255 } });
	const RID sampler = rd->sampler_create(RD::SamplerState());
	const RID output = rd->storage_buffer_create(8);
	const RID shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "IndexedPageProbe");
	RID pipeline;
	RID set;
	if (shader.is_valid() && red.is_valid() && green.is_valid() && sampler.is_valid() && output.is_valid()) {
		pipeline = rd->compute_pipeline_create(shader);
		Vector<RD::Uniform> uniforms;
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>{ sampler, red, sampler, green }));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, output));
		set = rd->uniform_set_create(uniforms, shader, 0);
	}
	bool valid = false;
	if (set.is_valid() && pipeline.is_valid()) {
		const RD::ComputeListID list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipeline);
		rd->compute_list_bind_uniform_set(list, set, 0);
		rd->compute_list_dispatch(list, 1, 1, 1);
		rd->compute_list_end();
		const uint32_t expected[] = { 0xff00ff00u, 0xff0000ffu };
		const Vector<uint8_t> bytes = rd->buffer_get_data(output);
		valid = bytes.size() == sizeof(expected) && memcmp(bytes.ptr(), expected, sizeof(expected)) == 0;
	}
	for (RID rid : { set, pipeline, shader, output, sampler, green, red }) {
		if (rid.is_valid()) {
			rd->free_rid(rid);
		}
	}
	if (valid) {
		print_line("[FrameGraph] non-uniform descriptor lane readback passed");
	}
	return check(valid, "Divergent texture descriptors did not select different pages.", r_error);
}

bool run_frame_graph_device_self_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V_MSG(rd, false, "the device test needs a rendering device.");

	DeviceTestLog log;
	FrameGraph graph;
	graph.begin_frame(make_frame(Vector2i(64, 64)));

	BufferDesc buffer_desc;
	buffer_desc.size = 64;
	const ResourceHandle first_buffer = graph.create_buffer("first", buffer_desc);
	const ResourceHandle second_buffer = graph.create_buffer("second", buffer_desc);
	const ResourceHandle dropped_target = graph.create_texture("dropped", TextureDesc());

	FrameGraph::PassBuilder first = graph.add_pass("First", PASS_COMPUTE, ANCHOR_UPDATE);
	first.write(first_buffer);
	first.record(device_first, &log);

	FrameGraph::PassBuilder unsafe = graph.add_pass("Unsafe", PASS_UNSAFE, ANCHOR_OPAQUE);
	unsafe.read(first_buffer);
	unsafe.record(device_unsafe, &log);

	// A traced pass needs a raytracing pipeline on the device, so it enters the call
	// only where the device says it has one.
	const bool trace_supported = rd->has_feature(RD::SUPPORTS_RAYTRACING_PIPELINE);
	const ResourceHandle structure = graph.external_acceleration_structure("tlas", RID());
	if (trace_supported) {
		FrameGraph::PassBuilder traced = graph.add_pass("Traced", PASS_RAYTRACE, ANCHOR_OPAQUE);
		traced.trace(structure, 0xFF, RAY_FLAG_OPAQUE);
		traced.keep();
		traced.record(device_traced, &log);
	}

	// Nobody reads what this pass writes, so the compilation drops it and its
	// callback must never run.
	FrameGraph::PassBuilder dropped = graph.add_pass("Dropped", PASS_COMPUTE, ANCHOR_LIGHTING);
	dropped.write(dropped_target);
	dropped.record(device_dropped, &log);

	FrameGraph::PassBuilder second = graph.add_pass("Second", PASS_COMPUTE, ANCHOR_TRANSPARENT);
	second.write(second_buffer);
	second.keep();
	second.record(device_second, &log);

	graph.set_anchor_hook(device_anchor, &log);

	String error;
	if (!check(graph.compile(error), "the device call did not compile", r_error)) {
		return false;
	}
	if (!check(graph.execute(error), "the device call did not execute", r_error)) {
		return false;
	}

	if (!check(log.calls.size() == 3, "the callbacks did not run once each", r_error) ||
			!check(log.calls[0] == 1 && log.calls[1] == 2 && log.calls[2] == 3,
					"the callbacks did not run in the schedule order", r_error)) {
		return false;
	}
	if (!check(!log.dropped_called, "the callback of a removed pass ran", r_error)) {
		return false;
	}
	if (!check(log.lists_ok, "a pass did not get the list of its kind", r_error)) {
		return false;
	}
	// A sub-view of another camera is a pass of the frame at UPDATE: the frame's own
	// schedule runs it, and the texture it filled is read by a pass of the frame that
	// asks for it through the context.
	{
		const uint32_t width = 4;
		const uint32_t height = 4;
		RD::TextureFormat sub_format;
		sub_format.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
		sub_format.width = width;
		sub_format.height = height;
		sub_format.usage_bits = RD::TEXTURE_USAGE_CAN_UPDATE_BIT |
				RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
		const RID sub_output = rd->texture_create(sub_format, RD::TextureView());

		SubViewProbe probe;
		probe.output = sub_output;
		probe.byte_count = width * height * 4;
		FrameGraph viewport_graph;
		SceneContext context;
		context.begin_inputs(viewport_graph, make_frame(Vector2i(64, 64)),
				RD::DATA_FORMAT_R8G8B8A8_UNORM, Transform3D(), Projection(), false, 0, 7);
		SceneContext::SubViewDesc desc;
		desc.name = "probe view";
		desc.frame_size = make_frame(Vector2i(width, height));
		desc.inputs.internal_size = Vector2i(2, 3);
		desc.inputs.jitter = Vector2(0.25, 0.5);
		desc.output = sub_output;
		const ResourceHandle output = context.render_sub_view(desc, sub_view_record, &probe);
		probe.handle = output;

		// The reader is a pass of this context's own graph and it takes the texture the
		// way a feature would: through the context, not through the test's own RID.
		FrameGraph::PassBuilder reader =
				context.get_graph().add_pass("ReadProbe", PASS_UNSAFE, ANCHOR_LIGHTING);
		reader.read(output);
		reader.keep();
		reader.record(sub_view_read, &probe);

		String context_error;
		if (!check(output.is_valid(), "the sub-view did not hand its output over", r_error) ||
				!check(context.get_sub_view_count() == 1, "the sub-view was not recorded", r_error) ||
				!check(context.get_graph().compile(context_error),
						"the frame with a sub-view did not compile", r_error) ||
				!check(context.get_graph().execute(context_error),
						"the frame with a sub-view did not run", r_error)) {
			context.end();
			rd->free_rid(sub_output);
			return false;
		}
		context.end();
		const Vector<uint8_t> written = rd->texture_get_data(sub_output, 0);
		if (!check(probe.child_ran, "the sub-view graph did not run", r_error) ||
				!check(probe.scratch_size == desc.inputs.internal_size &&
								context.get_internal_size() == Vector2i(64, 64),
						"the sub-view did not allocate its own internal texture size", r_error) ||
				!check(probe.child_projection == apply_subpixel_jitter(desc.camera_projection,
								desc.inputs.jitter, desc.inputs.internal_size, desc.camera_orthogonal),
						"the sub-view did not apply jitter at its own internal size", r_error) ||
				!check(probe.parent_read, "the frame did not read what the sub-view wrote",
						r_error) ||
				!check(probe.read_through_context,
						"the frame did not receive the texture through the context", r_error) ||
				!check(written.size() >= 4 && written[0] == 0 && written[3] == 3,
						"the texture does not hold what the sub-view wrote", r_error)) {
			rd->free_rid(sub_output);
			return false;
		}
		rd->free_rid(sub_output);
	}

	// A sub-view whose output no pass of the frame reads still runs: the pass that
	// carries it is a pass of UPDATE, not something a reader keeps.
	{
		const uint32_t width = 2;
		const uint32_t height = 2;
		RD::TextureFormat sub_format;
		sub_format.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
		sub_format.width = width;
		sub_format.height = height;
		sub_format.usage_bits = RD::TEXTURE_USAGE_CAN_UPDATE_BIT |
				RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		const RID unread_output = rd->texture_create(sub_format, RD::TextureView());

		SubViewProbe probe;
		probe.output = unread_output;
		probe.byte_count = width * height * 4;
		FrameGraph viewport_graph;
		SceneContext context;
		context.begin_inputs(viewport_graph, make_frame(Vector2i(64, 64)),
				RD::DATA_FORMAT_R8G8B8A8_UNORM, Transform3D(), Projection(), false, 0, 8);
		SceneContext::SubViewDesc desc;
		desc.name = "unread view";
		desc.frame_size = make_frame(Vector2i(width, height));
		desc.output = unread_output;
		const ResourceHandle output = context.render_sub_view(desc, sub_view_record, &probe);
		String context_error;
		const bool compiled = output.is_valid() && context.get_graph().compile(context_error) &&
				context.get_graph().execute(context_error);
		context.end();
		if (!check(compiled, "a frame with an unread sub-view did not run", r_error) ||
				!check(probe.child_ran, "an unread sub-view did not run", r_error)) {
			rd->free_rid(unread_output);
			return false;
		}
		rd->free_rid(unread_output);
	}

	if (trace_supported && !check(log.traced_ran,
									 "the traced pass did not run with a raytracing list", r_error)) {
		return false;
	}
	// The hook runs once per anchor the schedule enters, so the host step of 6.5 has
	// one place between two anchors.
	if (!check(log.anchors.size() == 3, "the anchor hook did not run once per anchor", r_error) ||
			!check(log.anchors[0] == ANCHOR_UPDATE && log.anchors[1] == ANCHOR_OPAQUE &&
							log.anchors[2] == ANCHOR_TRANSPARENT,
					"the anchor hook ran at the wrong anchors", r_error)) {
		return false;
	}
	graph.end_frame();
	if (trace_supported) {
		RayProbe probe;
		if (!check(probe.draw(r_error), "graph ray query did not return a hit and a masked miss", r_error)) {
			return false;
		}
		print_line("[FrameGraph] traced hit and masked miss passed");
	} else {
		print_line("[FrameGraph] ray pipeline unavailable, skipped trace probe");
	}
	return device_alias_test(r_error) && device_subpass_test(r_error) && device_external_snapshot_test(r_error) && device_snapshot_self_test(r_error) && device_simulation_self_test(r_error) &&
			device_history_self_test(r_error) && device_indirect_self_test(r_error) &&
			ShadingBindings::run_device_self_test(r_error) &&
			ShadingBindings::run_descriptor_self_test(r_error) &&
			OpaqueGBufferFeature::run_device_self_test(r_error);
}

bool run_frame_graph_compile_self_test(String &r_error) {
	if (!queue_assignment_test(r_error) || !cull_self_test(r_error)) {
		return false;
	}
	if (!order_self_test(r_error)) {
		return false;
	}
	if (!edge_self_test(r_error)) {
		return false;
	}
	if (!cycle_self_test(r_error)) {
		return false;
	}
	if (!validation_self_test(r_error)) {
		return false;
	}
	if (!pool_self_test(r_error)) {
		return false;
	}
	if (!skipped_self_test(r_error)) {
		return false;
	}
	if (!pool_persistence_self_test(r_error)) {
		return false;
	}
	if (!pool_resize_self_test(r_error)) {
		return false;
	}
	if (!pool_resize_pair_self_test(r_error) || !mixed_size_pool_self_test(r_error)) {
		return false;
	}
	if (!settings_self_test(r_error)) {
		return false;
	}
	if (!history_frame_self_test(r_error)) {
		return false;
	}
	if (!snapshot_self_test(r_error)) {
		return false;
	}
	if (!trace_self_test(r_error)) {
		return false;
	}
	if (!undeclared_access_self_test(r_error)) {
		return false;
	}
	if (!pool_handover_self_test(r_error)) {
		return false;
	}
	return true;
}

namespace {

// A compute pass bins into a work list and writes the counter, and a second pass
// dispatches from that counter. The producer has to survive because the consumer
// reads the buffer it wrote; a producer nobody consumes goes away; and a consumer
// that names no counter has to be reported.
bool work_list_self_test(String &r_error) {
	WorkListDesc list_desc;
	list_desc.element_size = 4;
	list_desc.capacity = 1024;
	list_desc.indirect_stride = 20;

	BufferDesc counter_desc;
	counter_desc.size = 16;
	counter_desc.usage = RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT;

	{
		FrameGraph graph;
		graph.set_validation_enabled(true);
		graph.begin_frame(make_frame(Vector2i(256, 256)));
		const ResourceHandle list = graph.create_work_list("visible", list_desc);
		const ResourceHandle counter = graph.create_buffer("visible_count", counter_desc);
		const ResourceHandle scene = graph.external_texture("scene", RID());

		FrameGraph::PassBuilder bin = graph.add_pass("Bin", PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
		bin.write(list);
		bin.write(counter);
		FrameGraph::PassBuilder draw = graph.add_pass("Draw", PASS_RASTER, ANCHOR_OPAQUE);
		draw.indirect_draw(list, counter);
		draw.write(scene);

		String error;
		if (!check(graph.compile(error), "the compilation of the indirect call failed", r_error)) {
			return false;
		}
		if (!check(graph.is_pass_live(bin.get_handle()),
					"the producer of a named counter was removed", r_error) ||
				!check(graph.is_pass_live(draw.get_handle()),
						"the indirect consumer was removed", r_error) ||
				!check(graph.get_statistics().work_lists == 1,
						"a work list was not counted", r_error)) {
			return false;
		}
		for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
			if (report.kind == FrameGraph::ValidationReport::INDIRECT_WITHOUT_COUNTER) {
				r_error = "a consumer that names a counter was reported as naming none";
				return false;
			}
		}
	}

	// The dispatch half of the pair: a compute pass dispatches from the counter of the
	// list another compute pass filled, and the counter keeps that producer alive just
	// as it does for a draw.
	{
		FrameGraph graph;
		graph.set_validation_enabled(true);
		graph.begin_frame(make_frame(Vector2i(256, 256)));
		const ResourceHandle list = graph.create_work_list("visible", list_desc);
		const ResourceHandle counter = graph.create_buffer("visible_count", counter_desc);
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder bin = graph.add_pass("Bin", PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
		bin.write(list);
		bin.write(counter);
		FrameGraph::PassBuilder shade = graph.add_pass("Shade", PASS_COMPUTE, ANCHOR_LIGHTING);
		shade.indirect_dispatch(list, counter);
		shade.write(scene);

		String error;
		const FrameGraph::PassRecord *shade_record = graph.get_pass(shade.get_handle());
		if (!check(graph.compile(error), "the compilation of the dispatch call failed", r_error) ||
				!check(graph.is_pass_live(bin.get_handle()),
						"the producer of a dispatched counter was removed", r_error) ||
				!check(shade_record != nullptr && !shade_record->indirect_without_counter,
						"a dispatch that names a counter was marked as naming none", r_error)) {
			return false;
		}
	}

	// The same producer, with nobody naming its counter, is removed as any other.
	{
		FrameGraph graph;
		graph.set_validation_enabled(true);
		graph.begin_frame(make_frame(Vector2i(256, 256)));
		const ResourceHandle list = graph.create_work_list("visible", list_desc);
		const ResourceHandle counter = graph.create_buffer("visible_count", counter_desc);
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder bin = graph.add_pass("Bin", PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
		bin.write(list);
		bin.write(counter);
		FrameGraph::PassBuilder present = graph.add_pass("Present", PASS_UNSAFE, ANCHOR_PRESENT);
		present.write(scene);

		String error;
		if (!check(graph.compile(error), "the compilation of the unconsumed call failed", r_error)) {
			return false;
		}
		if (!check(!graph.is_pass_live(bin.get_handle()),
					"a producer nobody consumes survived", r_error)) {
			return false;
		}
	}

	// A consumer that names no counter cannot know how many items it has.
	{
		FrameGraph graph;
		graph.set_validation_enabled(true);
		graph.begin_frame(make_frame(Vector2i(256, 256)));
		const ResourceHandle list = graph.create_work_list("visible", list_desc);
		const ResourceHandle scene = graph.external_texture("scene", RID());
		FrameGraph::PassBuilder bin = graph.add_pass("Bin", PASS_COMPUTE, ANCHOR_PRE_OPAQUE);
		bin.write(list);
		FrameGraph::PassBuilder draw = graph.add_pass("Draw", PASS_RASTER, ANCHOR_OPAQUE);
		draw.indirect_draw(list, ResourceHandle());
		draw.write(scene);

		String error;
		if (!check(graph.compile(error), "the compilation of the uncounted call failed", r_error)) {
			return false;
		}
		bool reported = false;
		for (const FrameGraph::ValidationReport &report : graph.get_reports()) {
			reported = reported ||
					(report.kind == FrameGraph::ValidationReport::INDIRECT_WITHOUT_COUNTER &&
							report.message.contains("counter"));
		}
		if (!check(reported, "an indirect consumer without a counter was not reported", r_error)) {
			return false;
		}
	}
	return true;
}

} // namespace

bool run_frame_graph_dump_self_test(String &r_error) {
	return dump_self_test(r_error);
}

bool run_frame_graph_work_list_self_test(String &r_error) {
	return work_list_self_test(r_error);
}
