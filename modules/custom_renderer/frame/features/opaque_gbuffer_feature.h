/**************************************************************************/
/*  opaque_gbuffer_feature.h                                                  */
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


#ifndef OPAQUE_GBUFFER_FEATURE_H
#define OPAQUE_GBUFFER_FEATURE_H

#include "core/custom_pipeline_cache.h"
#include "frame/frame_graph.h"
#include "frame/surface_outputs.h"

class OpaqueGBufferFeature {
public:
	// One selection feeds both the shader and the framebuffer in the same order.
	struct Variant {
		Vector<SurfaceOutputs::Chunk> outputs;
		String shader_source;
		ShadingFeatureMask features = 0;
		uint32_t base_color_count = 0;

		void apply_to_pipeline_identity(CustomPipelineCache::Identity &r_identity) const;
	};

	static bool build_variant(const SurfaceOutputs &p_outputs, const Vector<StringName> &p_enabled,
			const String &p_shader_source, uint32_t p_base_color_count, ShadingFeatureMask p_features,
			Variant &r_variant, String &r_error);
	static Vector<ResourceHandle> declare_targets(FrameGraph &p_graph, FrameGraph::PassBuilder &p_pass,
			const Vector<ResourceHandle> &p_base_colors, ResourceHandle p_depth,
			const Variant &p_variant, RD::DrawFlags p_flags);

	static bool run_device_self_test(String &r_error);
};

#endif // OPAQUE_GBUFFER_FEATURE_H
