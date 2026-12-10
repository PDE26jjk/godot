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

	// A history with three buffers rotates once per call and wraps.
	TextureDesc history_desc;
	history_desc.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	for (int call = 0; call < 4; call++) {
		graph.begin_frame(make_frame(Vector2i(320, 180)));
		const ResourceHandle history = graph.create_history_texture("history", history_desc, 3);
		const FrameGraph::ResourceRecord *record = graph.get_resource(history);
		if (!check(record != nullptr, "a history was not registered", r_error)) {
			return false;
		}
		if (!check(record->history_slot == uint32_t(call % 3),
					"a history did not rotate the way a three buffer history has to", r_error)) {
			return false;
		}
		graph.end_frame();
	}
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
