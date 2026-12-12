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
#include "core/io/json.h"
#include "gpu/clustered_deferred_contracts.h"

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"

SceneContext::~SceneContext() {
	end();
}

const PreviousFrameState &ViewportFrameHistory::get_previous(uint64_t p_frame) const {
	return p_frame > latest_frame ? latest : previous;
}

void ViewportFrameHistory::commit(uint64_t p_frame, const PreviousFrameState &p_state) {
	if (p_frame != latest_frame) {
		previous = latest;
		latest_frame = p_frame;
	}
	latest = p_state;
}

Projection apply_subpixel_jitter(const Projection &p_projection, const Vector2 &p_jitter,
		const Vector2i &p_size, bool p_orthogonal) {
	if (p_jitter.is_zero_approx() || p_size.x == 0 || p_size.y == 0) {
		return p_projection;
	}
	// Clip space spans two units across the screen, so a shift of one pixel is two
	// over the size; the jitter is a fraction of a pixel.
	Projection result = p_projection;
	const double x = 2.0 * p_jitter.x / double(p_size.x);
	const double y = 2.0 * p_jitter.y / double(p_size.y);
	if (p_orthogonal) {
		// An orthographic projection carries no w, so the shift is a constant in the
		// last row; adding it to the third column would scale it with depth.
		result.columns[3].x += x;
		result.columns[3].y += y;
	} else {
		result.columns[2].x += x;
		result.columns[2].y += y;
	}
	return result;
}

void SceneContext::begin(RenderDataRD *p_render_data, uint32_t p_frame_slot,
		HistoryResource *p_viewport_history, ViewportFrameHistory *p_frame_history,
		double p_time, uint64_t p_frame_number, FrameGraph &p_graph) {
	ERR_FAIL_NULL(p_render_data);
	ERR_FAIL_COND_MSG(open, "begin: the context of this call is already open.");

	render_data = p_render_data;
	scene_data = p_render_data->scene_data;
	FrameSize engine_size;
	RD::DataFormat engine_format = RD::DATA_FORMAT_MAX;
	Transform3D engine_transform;
	Projection engine_projection;
	bool engine_orthogonal = false;
	Ref<RenderSceneBuffersRD> buffers = p_render_data->render_buffers;
	if (buffers.is_valid()) {
		engine_size.internal_size = buffers->get_internal_size();
		engine_size.target_size = buffers->get_target_size();
		engine_size.view_count = buffers->get_view_count();
		engine_format = buffers->get_base_data_format();
	}
	if (p_render_data->scene_data) {
		engine_transform = p_render_data->scene_data->cam_transform;
		engine_projection = p_render_data->scene_data->cam_projection;
		engine_orthogonal = p_render_data->scene_data->cam_orthogonal;
	}
	begin_inputs(p_graph, engine_size, engine_format, engine_transform,
			engine_projection, engine_orthogonal, p_frame_slot, p_frame_number);

	viewport_history = p_viewport_history;
	frame_history = p_frame_history;
	if (frame_history) {
		previous = frame_history->get_previous(p_frame_number);
	}
	time = p_time;
}

void SceneContext::begin_inputs(FrameGraph &p_graph, const FrameSize &p_size,
		RD::DataFormat p_target_format, const Transform3D &p_camera_transform,
		const Projection &p_camera_projection, bool p_camera_orthogonal,
		uint32_t p_frame_slot, uint64_t p_frame_number) {
	ERR_FAIL_COND_MSG(open, "begin_inputs: the context of this call is already open.");
	graph = &p_graph;

	frame_size = p_size;
	target_format = p_target_format;
	// The transform is kept exactly as the engine gave it: the light and decal buffers
	// were built from it before this call, and the jitter only ever reaches the
	// projection.
	camera_transform = p_camera_transform;
	camera_projection = p_camera_projection;
	camera_orthogonal = p_camera_orthogonal;
	frame_slot = p_frame_slot;

	// A sub-view is not a frame of the engine, so it is dumped under the number of the
	// call that asked for it instead of taking a number of its own.
	graph->set_frame_number(p_frame_number);
	graph->begin_frame(frame_size);
	inputs = FrameWideInputs();
	jittered_projection = camera_projection;
	viewport_history = nullptr;
	frame_history = nullptr;
	previous = PreviousFrameState();
	time = 0.0;
	inputs_applied = false;
	completed = false;
	open = true;
}

void SceneContext::complete() {
	if (!open || completed) {
		return;
	}
	completed = true;
	apply_frame_wide_inputs();
	if (frame_history) {
		frame_history->commit(get_frame_number(), { camera_transform, camera_projection, jittered_projection, time, true });
	}
	if (viewport_history) {
		if (graph->get_statistics().histories > 0) {
			for (const FrameGraph::ScheduleEntry &entry : graph->get_schedule()) {
				if (!entry.executed) {
					continue;
				}
				for (const auto &write : graph->get_pass(entry.pass)->writes) {
					if (write.history) {
						const auto *resource = graph->get_resource(write.resource);
						if (resource && resource->history_owner == viewport_history) {
							viewport_history->commit_write(resource->name);
						}
					}
				}
			}
		}
		viewport_history->rotate();
	}
	for (SubView *owned : sub_views) {
		if (owned->executed) {
			owned->context->complete();
		}
	}
}

void SceneContext::end() {
	if (!open) {
		return;
	}
	for (SubView *owned : sub_views) {
		if (owned->context) {
			owned->context->end();
			memdelete(owned->context);
		}
		if (owned->graph) {
			memdelete(owned->graph);
		}
		memdelete(owned);
	}
	sub_views.clear();
	if (graph) {
		graph->end_frame();
	}
	shading_bindings.clear();
	surface_outputs = nullptr;
	output_handles.clear();
	open = false;
}

void SceneContext::set_jitter(const Vector2 &p_jitter) {
	ERR_FAIL_COND_MSG(inputs_applied || (graph && graph->get_pass_count() > 0),
			"set_jitter: the frame inputs have already been applied or passes have been declared.");
	inputs.jitter = p_jitter;
}

void SceneContext::set_exposure_normalization(float p_exposure) {
	ERR_FAIL_COND_MSG(inputs_applied || (graph && graph->get_pass_count() > 0),
			"set_exposure_normalization: the frame inputs have already been applied or passes have been declared.");
	inputs.exposure_normalization = p_exposure;
}

void SceneContext::set_internal_size(const Vector2i &p_internal_size) {
	ERR_FAIL_COND_MSG(inputs_applied || (graph && graph->get_pass_count() > 0),
			"set_internal_size: the frame inputs have already been applied or passes have been declared.");
	inputs.internal_size = p_internal_size;
}

void SceneContext::apply_frame_wide_inputs() {
	if (inputs_applied) {
		return;
	}
	inputs_applied = true;

	// The internal size is resolved before any pass is declared, because every
	// transient of the call is measured against it.
	if (inputs.internal_size.x > 0 && inputs.internal_size.y > 0 &&
			inputs.internal_size != frame_size.internal_size) {
		// The graph refuses once something measured itself against the old size, and the
		// context only follows it when it accepted, so the two never disagree.
		FrameSize resized = frame_size;
		resized.internal_size = inputs.internal_size;
		if (graph->set_frame_size(resized)) {
			frame_size = resized;
		}
	}
	jittered_projection = apply_subpixel_jitter(camera_projection, inputs.jitter,
			frame_size.internal_size, camera_orthogonal);
	if (graph->should_dump()) {
		graph->set_dump_input("target_format", int(target_format));
		graph->set_dump_input("jitter_pixels", Array{ inputs.jitter.x, inputs.jitter.y });
		graph->set_dump_input("exposure_normalization", inputs.exposure_normalization);
		graph->set_dump_input("projection", String(jittered_projection));
		graph->set_dump_input("unjittered_projection", String(camera_projection));
		graph->set_dump_input("transform", String(camera_transform));
		graph->set_dump_input("previous_valid", previous.valid);
		graph->set_dump_input("previous_time", previous.time);
	}
}

Vector<String> FrameConventions::describe_differences(const FrameConventions &p_other) const {
	Vector<String> differences;
	if (reversed_depth != p_other.reversed_depth) {
		differences.push_back("depth convention");
	}
	if (depth_clear != p_other.depth_clear) {
		differences.push_back("depth clear");
	}
	if (luminance_unit != p_other.luminance_unit) {
		differences.push_back("luminance unit");
	}
	if (exposure_min_ev != p_other.exposure_min_ev || exposure_max_ev != p_other.exposure_max_ev) {
		differences.push_back("exposure range");
	}
	if (half_max != p_other.half_max) {
		differences.push_back("half accumulation clamp");
	}
	if (tile_size != p_other.tile_size) {
		differences.push_back("tile size");
	}
	if (half_res_pattern != p_other.half_res_pattern) {
		differences.push_back("half resolution sampling");
	}
	return differences;
}

namespace {

bool check(bool p_condition, const char *p_message, String &r_error) {
	if (p_condition) {
		return true;
	}
	r_error = String(p_message);
	return false;
}

} // namespace

bool SceneContext::run_self_test(String &r_error) {
	Projection base;
	base.set_perspective(60.0, 1280.0 / 720.0, 0.05, 1000.0);
	const Vector2i size(1280, 720);

	// A frame without a jitter carries none: the passes read the camera's projection.
	const Projection unjittered = apply_subpixel_jitter(base, Vector2(), size, false);
	if (!check(Math::is_equal_approx(unjittered.columns[2].x, base.columns[2].x) &&
						Math::is_equal_approx(unjittered.columns[2].y, base.columns[2].y),
				"a frame without a jitter moved the projection", r_error)) {
		return false;
	}

	// A jitter is a fraction of a pixel and clip space spans two units, so the shift
	// of the projection is twice the jitter over the internal size.
	const Vector2 jitter(0.25, -0.25);
	const Projection jittered = apply_subpixel_jitter(base, jitter, size, false);
	const real_t expected_x = base.columns[2].x + 2.0 * jitter.x / float(size.x);
	const real_t expected_y = base.columns[2].y + 2.0 * jitter.y / float(size.y);
	if (!check(Math::is_equal_approx(jittered.columns[2].x, expected_x) &&
						Math::is_equal_approx(jittered.columns[2].y, expected_y),
				"the jitter did not move the projection by the sub-pixel offset", r_error) ||
			!check(Math::is_equal_approx(jittered.columns[0].x, base.columns[0].x) &&
							Math::is_equal_approx(jittered.columns[1].y, base.columns[1].y),
					"the jitter moved more than the last column of the projection", r_error)) {
		return false;
	}

	// A bigger internal size moves the same jitter less, which is what keeps a
	// half-resolution input on the same sample grid as the frame it belongs to.
	const Projection half = apply_subpixel_jitter(base, jitter, size / 2, false);
	if (!check(Math::abs(half.columns[2].x - base.columns[2].x) >
						Math::abs(jittered.columns[2].x - base.columns[2].x),
				"half the internal size did not double the jitter", r_error)) {
		return false;
	}

	ViewportFrameHistory history;
	FrameGraph history_graph;
	history_graph.set_dump_suppressed(true);
	SceneContext context;
	RenderDataRD render_data;
	RenderSceneDataRD camera;
	render_data.scene_data = &camera;
	camera.cam_projection = base;
	camera.cam_transform = Transform3D(Basis(), Vector3(1.0, 2.0, 3.0));
	context.begin(&render_data, 0, nullptr, &history, 12.5, 0, history_graph);
	if (!check(!context.get_previous_frame().valid && context.get_frame_number() == 0,
				"the first engine frame did not start without a previous frame", r_error)) {
		return false;
	}
	context.set_internal_size(size);
	context.set_jitter(jitter);
	context.complete();
	context.end();

	camera.cam_transform = Transform3D();
	context.begin(&render_data, 1, nullptr, &history, 16.6, 1, history_graph);
	const PreviousFrameState read = context.get_previous_frame();
	if (!check(read.valid && Math::is_equal_approx(read.time, 12.5) &&
							read.camera_projection == base &&
							read.jittered_projection == jittered &&
							read.camera_transform.origin == Vector3(1.0, 2.0, 3.0),
				"the previous frame lost its camera state", r_error)) {
		return false;
	}
	context.complete();
	context.end();

	context.begin(&render_data, 0, nullptr, &history, 16.7, 1, history_graph);
	if (!check(context.get_previous_frame().time == read.time,
				"a second call in one frame read the current camera state", r_error)) {
		return false;
	}
	context.end();
	context.begin(&render_data, 1, nullptr, &history, 17.0, 2, history_graph);
	FrameGraph::PassBuilder first = history_graph.add_pass("first", PASS_COMPUTE, ANCHOR_OPAQUE);
	FrameGraph::PassBuilder second = history_graph.add_pass("second", PASS_COMPUTE, ANCHOR_OPAQUE);
	first.depends_on(second.get_handle());
	second.depends_on(first.get_handle());
	String compile_error;
	if (!check(!history_graph.compile(compile_error), "the failed history frame compiled", r_error)) {
		return false;
	}
	context.end();
	context.begin(&render_data, 0, nullptr, &history, 18.0, 3, history_graph);
	if (!check(context.get_previous_frame().time == 16.6 &&
							context.get_previous_frame().jittered_projection == base,
				"an aborted call published its camera state", r_error)) {
		return false;
	}
	context.end();

	// The internal size a frame is given is the one every transient resolves against.
	FrameSize frame;
	frame.internal_size = size;
	frame.target_size = size;
	frame.view_count = 1;
	FrameGraph graph;
	graph.begin_frame(frame);
	FrameSize smaller = frame;
	smaller.internal_size = Vector2i(640, 360);
	graph.set_frame_size(smaller);
	TextureDesc desc;
	if (!check(desc.resolve_size(smaller) == Vector3i(640, 360, 1),
				"a transient did not take the internal size of the frame", r_error)) {
		return false;
	}
	graph.end_frame();

	// The conventions are one object fixed at startup, and a value that accumulates
	// in half precision stays inside the range they name.
	const FrameConventions &conventions = FrameConventions::get();
	if (!check(&conventions == &FrameConventions::get(),
				"the conventions are not one fixed object", r_error) ||
			!check(Math::is_equal_approx(conventions.clamp_for_half_accumulation(70000.0f),
							conventions.half_max),
					"an accumulated value was not clamped to the half range", r_error) ||
			!check(Math::is_equal_approx(conventions.clamp_for_half_accumulation(-70000.0f),
							-conventions.half_max),
					"a negative accumulated value was not clamped", r_error) ||
			!check(conventions.tile_size == ClusteredDeferred::TILE_SIZE,
					"the tile convention disagrees with the tile the passes use", r_error)) {
		return false;
	}

	// A pass that assumes another convention is reported, and the report names the
	// pass and the field; a pass that assumes the frame's is not.
	FrameGraph assumed_graph;
	assumed_graph.set_validation_enabled(true);
	assumed_graph.begin_frame(frame);
	const ResourceHandle assumed_target = assumed_graph.create_texture("target", TextureDesc());
	const ResourceHandle assumed_scene = assumed_graph.external_texture("scene", RID());
	FrameGraph::PassBuilder agreeing =
			assumed_graph.add_pass("Agreeing", PASS_COMPUTE, ANCHOR_OPAQUE);
	agreeing.write(assumed_target);
	agreeing.keep();
	agreeing.assume_conventions(conventions);
	FrameConventions other = conventions;
	other.reversed_depth = false;
	FrameGraph::PassBuilder wrong =
			assumed_graph.add_pass("Wrong", PASS_COMPUTE, ANCHOR_POST_OPAQUE);
	wrong.write(assumed_scene);
	wrong.assume_conventions(other);

	String assumed_error;
	if (!assumed_graph.compile(assumed_error)) {
		r_error = assumed_error;
		return false;
	}
	int mismatches = 0;
	for (const FrameGraph::ValidationReport &report : assumed_graph.get_reports()) {
		if (report.kind != FrameGraph::ValidationReport::CONVENTION_MISMATCH) {
			continue;
		}
		mismatches++;
		if (!report.message.contains("Wrong") ||
				!report.message.contains("depth convention")) {
			r_error = "the convention report does not name the pass and the field";
			return false;
		}
	}
	if (!check(mismatches == 1, "the pass that assumes another convention was not reported once",
				r_error)) {
		return false;
	}
	assumed_graph.end_frame();

	// The jitter reaches the projection and nothing else. The transform the engine
	// built its light and decal buffers from is the one the call opened with, value
	// for value, so a jittered frame keeps those buffers instead of rebuilding them.
	{
		SceneContext jittered_context;
		FrameGraph jittered_graph;
		const Transform3D camera(Basis::from_euler(Vector3(0.2, 0.4, 0.1)), Vector3(4.0, 5.0, 6.0));
		jittered_context.begin_inputs(jittered_graph, frame, RD::DATA_FORMAT_R8G8B8A8_UNORM,
				camera, base, false, 3);
		jittered_context.set_jitter(Vector2(0.25, -0.5));
		jittered_context.apply_frame_wide_inputs();
		const Projection &view = jittered_context.get_view_projection();
		if (!check(jittered_context.get_camera_transform() == camera,
					"the jitter moved the camera transform", r_error) ||
				!check(jittered_context.get_light_buffer_transform() == camera,
						"the light buffer transform is not the unjittered one", r_error) ||
				!check(!Math::is_equal_approx(view.columns[2].x, base.columns[2].x),
						"a jittered frame kept the unjittered projection", r_error) ||
				!check(Math::is_equal_approx(view.columns[0].x, base.columns[0].x) &&
								Math::is_equal_approx(view.columns[1].y, base.columns[1].y) &&
								Math::is_equal_approx(view.columns[3].w, base.columns[3].w),
						"the jitter moved more than the last column of the projection", r_error)) {
			return false;
		}
		jittered_context.end();
	}
	return true;
}

ResourceHandle SceneContext::render_sub_view(const SubViewDesc &p_desc,
		SubViewRecorder p_record, void *p_userdata) {
	ERR_FAIL_COND_V_MSG(!open, ResourceHandle(),
			"render_sub_view: the call is not open.");
	ERR_FAIL_COND_V_MSG(p_desc.name.is_empty(), ResourceHandle(),
			"render_sub_view: the sub-view needs a name.");
	ERR_FAIL_COND_V_MSG(!p_desc.output.is_valid(), ResourceHandle(),
			"render_sub_view: the sub-view needs the texture it renders into.");
	ERR_FAIL_NULL_V(p_record, ResourceHandle());

	// The sub-view is compiled now and run by a pass of this call at UPDATE. That is
	// what makes it a pass rather than a second render: the call's own schedule orders
	// it against the other passes of UPDATE, the dump shows it, the removal rule sees
	// it, and a call that fails to compile records no command of it.
	SubView *owned = memnew(SubView);
	owned->name = p_desc.name;
	owned->graph = memnew(FrameGraph);
	owned->context = memnew(SceneContext);
	owned->context->begin_inputs(*owned->graph, p_desc.frame_size, target_format,
			p_desc.camera_transform, p_desc.camera_projection, p_desc.camera_orthogonal,
			frame_slot, get_frame_number());
	owned->context->viewport_history = p_desc.history;
	owned->context->inputs = p_desc.inputs;
	owned->context->apply_frame_wide_inputs();
	// The frame writes the dump of this call; a sub-view of it does not take the file
	// name the frame would have got.
	owned->context->get_graph().set_nested_dump(true);

	// The output enters the sub-view first, so the recorder declares a pass against a
	// resource the sub-view already knows.
	const ResourceHandle sub_output = owned->context->get_graph().external_texture(
			p_desc.name, p_desc.output);
	p_record(owned->context->get_graph(), *owned->context, sub_output, p_userdata);

	String error;
	if (!owned->context->get_graph().compile(error)) {
		ERR_PRINT(vformat("render_sub_view: %s did not compile: %s", p_desc.name, error));
		memdelete(owned->context);
		memdelete(owned->graph);
		memdelete(owned);
		return ResourceHandle();
	}

	// The same texture enters this graph, where the requesting feature reads it.
	const ResourceHandle output = graph->external_texture(p_desc.name, p_desc.output);
	FrameGraph::PassBuilder runner = graph->add_pass(
			vformat("SubView %s", p_desc.name), PASS_UNSAFE, ANCHOR_UPDATE);
	runner.write(output);
	runner.record(_run_sub_view, owned);
	sub_views.push_back(owned);
	return output;
}

void SceneContext::_run_sub_view(FrameGraph::PassContext &p_pass_context, void *p_userdata) {
	SubView *owned = static_cast<SubView *>(p_userdata);
	ERR_FAIL_NULL(owned);
	String error;
	owned->executed = owned->context->get_graph().execute(error);
	if (p_pass_context.graph->should_dump()) {
		p_pass_context.graph->set_pass_detail(p_pass_context.pass, "sub_view",
				JSON::parse_string(owned->graph->get_dump_json()));
	}
	if (!owned->executed) {
		p_pass_context.error = vformat("Sub-view %s did not execute: %s", owned->name, error);
	}
}

String SceneContext::describe() const {
	return vformat("[SceneContext] frame %d slot %d open %s internal %dx%d target %dx%d views %d graph %s passes %d",
			int(get_frame_number()), int(frame_slot), open ? "yes" : "no",
			frame_size.internal_size.x, frame_size.internal_size.y,
			frame_size.target_size.x, frame_size.target_size.y,
			int(frame_size.view_count),
			graph ? vformat("%08x", uint32_t(reinterpret_cast<uintptr_t>(graph))) : String("none"),
			int(graph ? graph->get_pass_count() : 0));
}
