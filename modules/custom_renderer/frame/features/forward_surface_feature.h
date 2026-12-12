/**************************************************************************/
/*  forward_surface_feature.h                                                 */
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


#ifndef FORWARD_SURFACE_FEATURE_H
#define FORWARD_SURFACE_FEATURE_H

#include "frame/render_feature.h"

struct ClusteredFramePasses;
struct ClusteredDrawState;

class ForwardSurfaceFeature : public RenderFeature {
	struct DrawCommand {
		uint32_t index;
		bool batch;
	};

	ClusteredFramePasses &passes;
	ClusteredDrawState &resources;
	LocalVector<int32_t> group_by_draw;
	LocalVector<DrawCommand> draw_commands[2];
	ResourceHandle commands_by_pass[2];

	void _record(FrameGraph::PassContext &p_pass, bool p_transparent);

public:
	explicit ForwardSurfaceFeature(ClusteredFramePasses &p_passes, ClusteredDrawState &p_resources) :
			passes(p_passes), resources(p_resources) {}
	StringName get_name() const override { return SNAME("forward_surface"); }
	Vector<StringName> get_requirements() const override { return { StringName("deferred_lighting") }; }
	void prepare_resources(SceneContext &p_scene) override;
	void declare_bindings(ShadingBindings &p_bindings) override {
		p_bindings.declare_optional("indirect_lighting", ShadingBindings::BLACK_TEXTURE);
	}
	void add_passes(FrameGraph &p_graph, SceneContext &p_scene) override;
};

#endif // FORWARD_SURFACE_FEATURE_H
