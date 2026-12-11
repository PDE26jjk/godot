/**************************************************************************/
/*  scene_context.cpp                                                         */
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


#include "frame/scene_context.h"

#include "frame/history_resource.h"

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"

SceneContext::~SceneContext() {
	end();
}

void SceneContext::begin(RenderDataRD *p_render_data, uint32_t p_frame_slot,
		HistoryResource *p_viewport_history) {
	ERR_FAIL_NULL(p_render_data);
	ERR_FAIL_COND_MSG(open, "begin: the context of this call is already open.");

	render_data = p_render_data;
	scene_data = p_render_data->scene_data;
	viewport_history = p_viewport_history;
	frame_slot = p_frame_slot;

	// The sizes are resolved once: a call cannot change them, and every target the
	// call creates is measured against them.
	Ref<RenderSceneBuffersRD> buffers = p_render_data->render_buffers;
	if (buffers.is_valid()) {
		frame_size.internal_size = buffers->get_internal_size();
		frame_size.target_size = buffers->get_target_size();
		frame_size.view_count = buffers->get_view_count();
		target_format = buffers->get_base_data_format();
	}

	if (scene_data) {
		camera_transform = scene_data->cam_transform;
		camera_projection = scene_data->cam_projection;
		camera_orthogonal = scene_data->cam_orthogonal;
	}

	graph.begin_frame(frame_size);
	open = true;
}

void SceneContext::end() {
	if (!open) {
		return;
	}
	graph.end_frame();
	open = false;
}

String SceneContext::describe() const {
	return vformat("[SceneContext] frame %d slot %d open %s internal %dx%d target %dx%d views %d graph passes %d",
			int(get_frame_number()), int(frame_slot), open ? "yes" : "no",
			frame_size.internal_size.x, frame_size.internal_size.y,
			frame_size.target_size.x, frame_size.target_size.y,
			int(frame_size.view_count), int(graph.get_pass_count()));
}
