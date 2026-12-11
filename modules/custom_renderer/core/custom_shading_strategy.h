/**************************************************************************/
/*  custom_shading_strategy.h                                             */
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

#ifndef CUSTOM_SHADING_STRATEGY_H
#define CUSTOM_SHADING_STRATEGY_H

#include "frame/scene_context.h"
#include "frame/scene_host.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

class CustomGeometryInstance;
class BatchingGeometryPool;
class ForwardSceneMaterialPass;

class CustomShadingStrategy {
protected:
	SceneHost *scene_host = nullptr;

public:
	struct Frame {
		SceneHost *host;
		RenderDataRD *render_data;
		RID framebuffer;
		Color clear_color;
		HistoryResource &texture_history;
		ViewportFrameHistory &camera_history;
		FrameGraph &graph;
		uint64_t frame_number;
		double time;
		SceneContext context;
		ResourceHandle shadow_atlases[2] = {};
		bool scene_owners_closed = true;

		RID get_color_texture() const;
		RID get_depth_texture() const;

		void begin(uint32_t p_storage_slot) {
			context.begin(render_data, p_storage_slot, &texture_history, &camera_history,
					time, frame_number, graph);
		}
	};

	virtual ~CustomShadingStrategy() {}

	virtual String get_name() const = 0;
	virtual bool prepare(Frame &p_frame) = 0;
	virtual bool render(Frame &p_frame) = 0;
	void set_scene_host(SceneHost *p_host) { scene_host = p_host; }
	virtual void release() = 0;
	virtual void set_forward_material_compatibility_pass(
			ForwardSceneMaterialPass *p_pass) {
		(void)p_pass;
	}
	virtual BatchingGeometryPool *get_geometry_pool() { return nullptr; }
	virtual uint32_t get_surface_pass_index(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const {
		return 0;
	}
	virtual int32_t get_surface_order_priority(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const {
		return 0;
	}
};

#endif // CUSTOM_SHADING_STRATEGY_H
