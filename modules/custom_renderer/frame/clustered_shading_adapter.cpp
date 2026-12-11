/**************************************************************************/
/*  clustered_shading_adapter.cpp                                             */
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


#include "frame/clustered_shading_strategy.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

RID CustomShadingStrategy::Frame::get_color_texture() const {
	const Ref<RenderSceneBuffersRD> &buffers = render_data->render_buffers;
	return buffers->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED ?
			buffers->get_internal_texture() : buffers->get_color_msaa();
}

RID CustomShadingStrategy::Frame::get_depth_texture() const {
	const Ref<RenderSceneBuffersRD> &buffers = render_data->render_buffers;
	return buffers->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED ?
			buffers->get_depth_texture() : buffers->get_depth_msaa();
}

bool ClusteredShadingStrategy::prepare(Frame &p_frame) {
	frame_passes = FramePasses();
	if (!_begin_scene(p_frame.render_data)) {
		return false;
	}
	surface_routing.collect(p_frame.render_data, p_frame.framebuffer);
	deferred_active = deferred_lighting.prepare(p_frame.framebuffer);
	p_frame.begin(gpu_storage->get_current_slot());
	frame_passes.frame = &p_frame;
	render_features.build(p_frame.context);

	p_frame.graph.export_resource(frame_passes.scene_color);
	String error;
	if (!p_frame.graph.compile(error)) {
		frame_passes.frame = nullptr;
		ERR_FAIL_V_MSG(false, error);
	}
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_SCENE_CONTEXT_LOG") == "1") {
		print_line(p_frame.context.describe());
	}
	return true;
}

bool ClusteredShadingStrategy::render(Frame &p_frame) {
	String error;
	const bool recorded = p_frame.graph.execute(error);
	frame_passes.frame = nullptr;
	clustered_light_builder->frame_end();
	pipeline_cache->frame_end();
	ERR_FAIL_COND_V_MSG(!recorded, false, error);
	return true;
}
