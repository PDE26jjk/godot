/**************************************************************************/
/*  shading_bindings.h                                                        */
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


#ifndef SHADING_BINDINGS_H
#define SHADING_BINDINGS_H

#include "frame/frame_graph.h"

class RenderFeatureRegistry;

// Binding declarations are shared by every view. The resources a view publishes
// live in its own Frame and use handles from its own graph.
class ShadingBindings {
public:
	enum Fallback {
		NO_FALLBACK,
		BLACK_TEXTURE,
		WHITE_TEXTURE,
		EMPTY_STORAGE_BUFFER,
		FALLBACK_COUNT,
	};

	class Frame {
		friend class RenderFeatureRegistry;

		ShadingBindings *bindings = nullptr;
		FrameGraph *graph = nullptr;
		StringName publisher;
		HashMap<StringName, ResourceHandle> published;
		ResourceHandle defaults[FALLBACK_COUNT];

		void _begin(ShadingBindings &p_bindings, FrameGraph &p_graph);

	public:
		void clear();
		bool publish(const StringName &p_name, ResourceHandle p_resource);
		ResourceHandle read_optional(FrameGraph::PassBuilder &p_pass, const StringName &p_name);
	};

	~ShadingBindings();

	// These declarations are collected from enabled features at startup.
	void declare_optional(const StringName &p_name, Fallback p_fallback);
	void offer(const StringName &p_name, ResourceKind p_kind);
	void release();

	static bool run_device_self_test(String &r_error);

private:
	friend class RenderFeatureRegistry;

	struct Binding {
		ResourceKind kind = RESOURCE_TEXTURE;
		Fallback fallback = NO_FALLBACK;
		StringName producer;
	};

	HashMap<StringName, Binding> entries;
	StringName declaring_feature;
	String declaration_error;
	RID fallback_rids[FALLBACK_COUNT];

	RID _get_fallback(Fallback p_fallback);
};

#endif // SHADING_BINDINGS_H
