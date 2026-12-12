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
#include "frame/render_feature.h"
#include "frame/surface_outputs.h"

struct ClusteredFramePasses;
struct ClusteredSurfaceResources;

class OpaqueGBufferFeature : public RenderFeature {
	ClusteredFramePasses &passes;
	ClusteredSurfaceResources &resources;
	Vector<Color> clears;
	struct MeshPage {
		StringName vertex_name;
		StringName index_name;
		ResourceHandle vertices;
		ResourceHandle indices;
		RID set;
	};
	LocalVector<MeshPage> mesh_pages;
	void _record(FrameGraph::PassContext &p_pass);

public:
	explicit OpaqueGBufferFeature(ClusteredFramePasses &p_passes, ClusteredSurfaceResources &p_resources) :
			passes(p_passes), resources(p_resources) {}
	StringName get_name() const override { return SNAME("opaque_gbuffer"); }
	Vector<StringName> get_requirements() const override {
		return { StringName("surface_routing"), StringName("gpu_scene_command") };
	}
	static bool has_work(uint32_t p_deferred_draws, bool p_has_records);
	void add_passes(FrameGraph &p_graph, SceneContext &p_scene) override;
	// One selection feeds both the shader and the framebuffer in the same order.
	struct Variant {
		Vector<SurfaceOutputs::Chunk> outputs;
		String shader_source;
		uint64_t source_hash = 0;
		ShadingFeatureMask features = 0;
		uint32_t base_color_count = 0;

		void apply_to_pipeline_identity(CustomPipelineCache::Identity &r_identity) const;
	};

	class VariantCache {
	public:
		struct Pipeline {
			RID shader;
			RID pipeline;
		};

		struct WarmupRequest {
			const Variant *variant = nullptr;
			CustomPipelineCache::Identity identity;
		};

		explicit VariantCache(uint32_t p_budget) : budget(p_budget) {}
		~VariantCache();
		VariantCache(const VariantCache &) = delete;
		VariantCache &operator=(const VariantCache &) = delete;

		void frame_begin(uint64_t p_engine_frame);
		void frame_end();
		RID warm_shader(const Variant &p_variant, String &r_error);
		Pipeline get_pipeline(const Variant &p_variant, const CustomPipelineCache::Identity &p_identity,
				RSE::PipelineSource p_source, String &r_error);
		bool warm_up(const Vector<WarmupRequest> &p_requests, String &r_error);
		void release();
		uint32_t get_live_count() const { return entries.size(); }

	private:
		struct Entry {
			String source;
			ShadingFeatureMask features = 0;
			RID shader;
			CustomPipelineCache pipelines{ false };
			uint64_t last_frame = 0;
			uint64_t last_use = 0;

			~Entry();
		};

		Entry *_acquire(const Variant &p_variant, String &r_error);
		Vector<Entry *> entries;
		uint32_t budget = 0;
		uint64_t engine_frame = 0;
		uint64_t use_count = 0;
		bool frame_open = false;

		static RID _compile_shader(const String &p_source, String &r_error);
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
