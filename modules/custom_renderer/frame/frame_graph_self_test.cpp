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
// description and the frame, it keeps the kind of every handle and it rotates a
// history. None of that needs a rendering device, so this test runs at module
// startup and never touches the GPU.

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

TextureDesc make_computed(uint32_t p_divisor) {
	TextureDesc desc;
	desc.size_mode = TEXTURE_SIZE_COMPUTED;
	desc.compute_size = [p_divisor](const FrameSize &p_frame) {
		return Vector3i(p_frame.internal_size.x / int(p_divisor),
				p_frame.internal_size.y / int(p_divisor), 1);
	};
	return desc;
}

FrameSize make_frame(const Vector2i &p_internal) {
	FrameSize frame;
	frame.internal_size = p_internal;
	frame.target_size = p_internal;
	frame.view_count = 1;
	return frame;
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
	if (!check(graph.get_resource_count() == 0, "reset left records behind", r_error)) {
		return false;
	}

	return true;
}
