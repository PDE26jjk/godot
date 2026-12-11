/**************************************************************************/
/*  scene_context.h                                                           */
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


#ifndef SCENE_CONTEXT_H
#define SCENE_CONTEXT_H

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "frame/frame_graph.h"

class HistoryResource;
class RenderDataRD;
class RenderSceneDataRD;

// One `_render_scene()` call. It holds the engine's data, the identity of the frame
// and the graph of the call, and it lives on the stack of the call so that the graph
// is closed on every return path. It owns the graph and borrows everything else: the
// engine's data, the viewport and the histories outlive it.
//
// A pass reads the frame through this context and never through the renderer, which
// is what lets a second context (a sub-view) exist beside the first.
class SceneContext {
public:
	SceneContext() = default;
	~SceneContext();

	SceneContext(const SceneContext &) = delete;
	SceneContext &operator=(const SceneContext &) = delete;

	// Opens the frame of the call: copies the inputs that cannot change during it and
	// resolves the sizes. The engine's data and the history are only borrowed.
	void begin(RenderDataRD *p_render_data, uint32_t p_frame_slot,
			HistoryResource *p_viewport_history);
	// Closes the graph. Safe to leave to the destructor, which every return path does.
	void end();

	bool is_open() const { return open; }
	bool has_graph() const { return graph.is_frame_open(); }

	RenderDataRD *get_render_data() const { return render_data; }
	RenderSceneDataRD *get_scene_data() const { return scene_data; }
	HistoryResource *get_viewport_history() const { return viewport_history; }

	FrameGraph &get_graph() { return graph; }
	const FrameGraph &get_graph() const { return graph; }

	// The slot of the frame in flight, which is what a per-frame buffer and a history
	// array are indexed by.
	uint32_t get_frame_slot() const { return frame_slot; }
	// The number the dump knows this call by.
	uint64_t get_frame_number() const { return graph.get_frame_number(); }

	const Transform3D &get_camera_transform() const { return camera_transform; }
	const Projection &get_camera_projection() const { return camera_projection; }
	bool is_camera_orthogonal() const { return camera_orthogonal; }

	const Vector2i &get_internal_size() const { return frame_size.internal_size; }
	const Vector2i &get_target_size() const { return frame_size.target_size; }
	uint32_t get_view_count() const { return frame_size.view_count; }
	RD::DataFormat get_target_format() const { return target_format; }

	// One line for the log: what the call was given and what it built so far.
	String describe() const;

private:
	RenderDataRD *render_data = nullptr;
	RenderSceneDataRD *scene_data = nullptr;
	HistoryResource *viewport_history = nullptr;
	FrameGraph graph;
	FrameSize frame_size;
	RD::DataFormat target_format = RD::DATA_FORMAT_MAX;
	Transform3D camera_transform;
	Projection camera_projection;
	uint32_t frame_slot = 0;
	bool camera_orthogonal = false;
	bool open = false;
};

#endif // SCENE_CONTEXT_H
