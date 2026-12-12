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
#include "frame/shading_bindings.h"

class HistoryResource;
class SurfaceOutputs;
class RenderDataRD;
class RenderSceneDataRD;

// What a frame needs from the frame before it: the camera matrices, both as the
// passes of that frame read them and as the camera really stood, and the time. A
// temporal method takes its motion from the difference, and the unjittered pair is
// what keeps the jitter out of it.
struct PreviousFrameState {
	Transform3D camera_transform;
	Projection camera_projection;
	Projection jittered_projection;
	double time = 0.0;
	bool valid = false;
};

// Calls in the same engine frame all read the preceding successful frame.
class ViewportFrameHistory {
	PreviousFrameState previous;
	PreviousFrameState latest;
	uint64_t latest_frame = 0;

public:
	const PreviousFrameState &get_previous(uint64_t p_frame) const;
	void commit(uint64_t p_frame, const PreviousFrameState &p_state);
};

// The inputs the whole frame shares. A feature sets them while the scene is updated
// and they are applied once, before the first pass of the call is declared.
struct FrameWideInputs {
	// The sub-pixel offset, in the convention of the projection: a fraction of a
	// pixel, so the shift in clip space is twice that over the internal size.
	Vector2 jitter;
	float exposure_normalization = 1.0f;
	// Zero means the size the engine handed the call.
	Vector2i internal_size;

	bool has_jitter() const { return !jitter.is_zero_approx(); }
};

// The projection a pass of this frame uses: the camera's own, moved by the sub-pixel
// jitter. A frame without a jitter gets the camera's projection unchanged.
Projection apply_subpixel_jitter(const Projection &p_projection, const Vector2 &p_jitter,
		const Vector2i &p_size, bool p_orthogonal);

// One `_render_scene()` call. It holds the engine's data, the identity of the frame
// and the graph of the call, and it lives on the stack of the call so that the graph
// is closed on every return path.
//
// The graph is borrowed, not owned: it belongs to the viewport, because its pool of
// transient resources is what a call reuses from the call before it. A graph that
// lived as long as a context would hand every call a fresh pool and free it again.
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
	// p_graph is the viewport's graph: this call closes it but does not own it.
	void begin(RenderDataRD *p_render_data, uint32_t p_frame_slot,
			HistoryResource *p_viewport_history, ViewportFrameHistory *p_frame_history,
			double p_time, uint64_t p_frame_number, FrameGraph &p_graph);
	// The same opening from the values themselves. begin() reads them from the engine
	// and calls this; a test calls it directly, because the jitter rule is about these
	// values and not about the engine.
	void begin_inputs(FrameGraph &p_graph, const FrameSize &p_size,
			RD::DataFormat p_target_format, const Transform3D &p_camera_transform,
			const Projection &p_camera_projection, bool p_camera_orthogonal,
			uint32_t p_frame_slot, uint64_t p_frame_number = UINT64_MAX);
	// Publishes history after the caller has rendered successfully.
	void complete();
	// Closes the graph. Safe to leave to the destructor, which every return path does.
	void end();

	// Binds the graph of the viewport. It outlives this call and keeps its pool.
	void bind_graph(FrameGraph &p_graph) { graph = &p_graph; }
	bool is_open() const { return open; }
	bool has_graph() const { return graph && graph->is_frame_open(); }

	RenderDataRD *get_render_data() const { return render_data; }
	RenderSceneDataRD *get_scene_data() const { return scene_data; }
	HistoryResource *get_viewport_history() const { return viewport_history; }

	FrameGraph &get_graph() { return *graph; }
	const FrameGraph &get_graph() const { return *graph; }

	// The slot of the frame in flight, which is what a per-frame buffer and a history
	// array are indexed by.
	uint32_t get_frame_slot() const { return frame_slot; }
	// The number the dump knows this call by.
	uint64_t get_frame_number() const { return graph ? graph->get_frame_number() : 0; }

	const Transform3D &get_camera_transform() const { return camera_transform; }
	// The camera's projection without the sub-pixel jitter: the matrix the light and
	// decal buffers were built from.
	const Projection &get_camera_projection() const { return camera_projection; }
	// The projection the passes of this frame read.
	const Projection &get_view_projection() const { return jittered_projection; }
	// The transform the engine built its light and decal buffers from, before this
	// call opened. The jitter never touches it, so a jittered frame keeps the buffers
	// of the unjittered camera instead of rebuilding them.
	const Transform3D &get_light_buffer_transform() const { return camera_transform; }
	bool is_camera_orthogonal() const { return camera_orthogonal; }

	// The conventions every pass of the frame has to agree on. Fixed at startup, so
	// this is the same object for every call.
	const FrameConventions &get_conventions() const { return FrameConventions::get(); }

	// A feature sets these while the scene is updated; the adapter applies them once.
	void set_jitter(const Vector2 &p_jitter);
	void set_exposure_normalization(float p_exposure);
	void set_internal_size(const Vector2i &p_internal_size);
	const FrameWideInputs &get_frame_inputs() const { return inputs; }
	float get_exposure_normalization() const { return inputs.exposure_normalization; }
	// Applies what a feature set. Idempotent, so a second call before anything changed
	// does nothing and every pass of the call reads the same matrices.
	void apply_frame_wide_inputs();

	// The frame before this one, which is invalid for the first call of a viewport.
	const PreviousFrameState &get_previous_frame() const { return previous; }
	ShadingBindings::Frame &get_shading_bindings() { return shading_bindings; }
	void publish_surface_output(const StringName &p_name, ResourceHandle p_handle) { output_handles.insert(p_name, p_handle); }
	ResourceHandle get_surface_output(const StringName &p_name) const {
		const ResourceHandle *handle = output_handles.getptr(p_name);
		return handle ? *handle : ResourceHandle();
	}
	void set_surface_outputs(const SurfaceOutputs &p_outputs) { surface_outputs = &p_outputs; }
	const SurfaceOutputs *get_surface_outputs() const { return surface_outputs; }
	double get_time() const { return time; }

	const Vector2i &get_internal_size() const { return frame_size.internal_size; }
	const Vector2i &get_target_size() const { return frame_size.target_size; }
	uint32_t get_view_count() const { return frame_size.view_count; }
	RD::DataFormat get_target_format() const { return target_format; }

	// A camera other than the frame's: its own context, its own graph and its own
	// history. The output is a texture the requesting feature created, which enters
	// this graph as an external resource, so a pass here reads it like any other. The
	// sub-view is compiled when it is added and run by a pass of this call at UPDATE.
	struct SubViewDesc {
		String name;
		FrameSize frame_size;
		// Applied before the output and the recorder's resources are declared.
		FrameWideInputs inputs;
		Transform3D camera_transform;
		Projection camera_projection;
		RID output;
		// A sub-view of another camera states its own, which may differ from the frame's.
		bool camera_orthogonal = false;
		// Not the viewport's history: a sub-view of another camera has its own.
		HistoryResource *history = nullptr;
	};

	// Records the passes of a sub-view. It receives the sub-view's graph and context,
	// so the code that fills the main graph can fill this one with a different camera.
	typedef void (*SubViewRecorder)(FrameGraph &p_graph, SceneContext &p_context,
			ResourceHandle p_output, void *p_userdata);

	// Builds and compiles the sub-view, then adds the pass that runs it and returns the
	// handle of its output in this graph, or an invalid one when it did not compile.
	ResourceHandle render_sub_view(const SubViewDesc &p_desc, SubViewRecorder p_record,
			void *p_userdata);

	// One line for the log: what the call was given and what it built so far.
	String describe() const;

	// What a sub-view of this call did, for the dump and the self-tests.
	uint32_t get_sub_view_count() const { return sub_views.size(); }

	// Exercises what a frame hands the next one and what the jitter does to the
	// projection, without a device and without a render call.
	static bool run_self_test(String &r_error);

private:
	RenderDataRD *render_data = nullptr;
	RenderSceneDataRD *scene_data = nullptr;
	HistoryResource *viewport_history = nullptr;
	// Borrowed: the viewport owns it, and its pool is what a call reuses.
	FrameGraph *graph = nullptr;
	FrameSize frame_size;
	RD::DataFormat target_format = RD::DATA_FORMAT_MAX;
	Transform3D camera_transform;
	Projection camera_projection;
	ViewportFrameHistory *frame_history = nullptr;
	PreviousFrameState previous;
	ShadingBindings::Frame shading_bindings;
	HashMap<StringName, ResourceHandle> output_handles;
	const SurfaceOutputs *surface_outputs = nullptr;
	FrameWideInputs inputs;
	Projection jittered_projection;
	double time = 0.0;
	uint32_t frame_slot = 0;
	bool camera_orthogonal = false;
	bool inputs_applied = false;
	bool completed = false;
	bool open = false;

	// A sub-view this call owns: its context, its name, and the graph it compiled. The
	// pass that runs it holds the pointer, so it lives until the call ends.
	struct SubView {
		SceneContext *context = nullptr;
		// A sub-view has no viewport of its own, so it brings a graph and keeps it
		// while the call that asked for it lives.
		FrameGraph *graph = nullptr;
		String name;
		bool executed = false;
	};
	static void _run_sub_view(FrameGraph::PassContext &p_pass_context, void *p_userdata);
	Vector<SubView *> sub_views;
};

#endif // SCENE_CONTEXT_H
