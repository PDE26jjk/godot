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

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

class CustomGeometryInstance;
class BatchingGeometryPool;
class ForwardSceneMaterialPass;

class CustomShadingStrategy {
public:
	virtual ~CustomShadingStrategy() {}

	virtual String get_name() const = 0;
	virtual bool prepare(RenderDataRD *p_render_data, RID p_framebuffer) = 0;
	// The storage slot selected by the last successful prepare().
	virtual uint32_t get_prepared_frame_slot() const { return 0; }
	virtual void render(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) = 0;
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
