/**************************************************************************/
/*  base_color_shading_strategy.h                                         */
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

#ifndef BASE_COLOR_SHADING_STRATEGY_H
#define BASE_COLOR_SHADING_STRATEGY_H

#include "custom_pipeline_cache.h"
#include "custom_shading_strategy.h"

class BaseColorShadingStrategy : public CustomShadingStrategy {
	struct DrawData {
		float model[16];
		float modulate[4];
	};

	struct PipelineBucketKey {
		RD::VertexFormatID vertex_format = RD::INVALID_ID;
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_MAX;
		bool transparent = false;

		bool operator==(const PipelineBucketKey &p_other) const {
			return vertex_format == p_other.vertex_format &&
					primitive == p_other.primitive &&
					transparent == p_other.transparent;
		}

		static uint32_t hash(const PipelineBucketKey &p_key) {
			uint64_t hash = uint64_t(p_key.vertex_format);
			hash ^= uint64_t(p_key.primitive) * 0x9E3779B97F4A7C15ULL;
			hash ^= uint64_t(p_key.transparent) << 32;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct DrawItem {
		RID pipeline;
		RID vertex_array;
		RID index_array;
		RID material_uniform_set;
		PipelineBucketKey pipeline_key;
		DrawData draw_data;
		uint32_t vertex_count = 0;
		float depth = 0.0f;
		bool transparent = false;

		static bool compare(const DrawItem &p_a, const DrawItem &p_b) {
			if (p_a.transparent != p_b.transparent) {
				return !p_a.transparent;
			}
			if (!p_a.transparent) {
				return p_a.depth < p_b.depth;
			}
			return p_a.depth > p_b.depth;
		}
	};

	struct DrawItemComparator {
		bool operator()(const DrawItem &p_a, const DrawItem &p_b) const {
			return DrawItem::compare(p_a, p_b);
		}
	};

	RID shader;
	RID camera_uniform_buffer;
	RID sampler;
	RID white_texture;
	HashMap<RID, RID> texture_uniform_sets;
	CustomPipelineCache *pipeline_cache = nullptr;
	Vector<DrawItem> draw_items;
	uint64_t shader_semantic_hash = 0;

	bool initialized = false;
	uint32_t last_surface_count = 0;
	uint32_t last_transparent_count = 0;
	uint32_t last_skinned_count = 0;

	void _initialize();
	void _free_resources();
	RID _get_texture_uniform_set(RID p_texture);
	Color _get_material_color(RID p_material) const;
	RID _get_material_texture(RID p_material);
	bool _material_is_transparent(RID p_material) const;
	CustomPipelineCache::Identity _build_pipeline_identity(
			RD::VertexFormatID p_vertex_format,
			RD::FramebufferFormatID p_framebuffer_format,
			RD::TextureSamples p_samples,
			RSE::PrimitiveType p_primitive,
			bool p_transparent,
			uint32_t p_view_count,
			uint32_t p_input_mask,
			RD::DataFormat p_color_format,
			RD::DataFormat p_depth_format,
			bool p_vrs_enabled) const;

public:
	BaseColorShadingStrategy();
	virtual ~BaseColorShadingStrategy() override;

	virtual String get_name() const override { return "base_color"; }
	virtual bool prepare(RenderDataRD *p_render_data, RID p_framebuffer) override;
	virtual void render(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) override;
	virtual void release() override;
};

#endif // BASE_COLOR_SHADING_STRATEGY_H
