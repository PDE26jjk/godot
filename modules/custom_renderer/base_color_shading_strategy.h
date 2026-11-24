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

#include "custom_shading_strategy.h"

class BaseColorShadingStrategy : public CustomShadingStrategy {
	struct PipelineKey {
		RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
		RD::FramebufferFormatID framebuffer_format = RD::INVALID_FORMAT_ID;
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_MAX;
		RD::TextureSamples samples = RD::TEXTURE_SAMPLES_1;
		bool transparent = false;

		bool operator==(const PipelineKey &p_other) const {
			return vertex_format == p_other.vertex_format &&
					framebuffer_format == p_other.framebuffer_format &&
					primitive == p_other.primitive &&
					samples == p_other.samples &&
					transparent == p_other.transparent;
		}

		static uint32_t hash(const PipelineKey &p_key) {
			uint64_t h = uint64_t(p_key.vertex_format);
			h ^= uint64_t(p_key.framebuffer_format) * 0x9E3779B97F4A7C15ULL;
			h ^= uint64_t(p_key.primitive) << 9;
			h ^= uint64_t(p_key.samples) << 21;
			h ^= uint64_t(p_key.transparent) << 29;
			h ^= h >> 33;
			h *= 0xff51afd7ed558ccdULL;
			h ^= h >> 33;
			return uint32_t(h);
		}
	};

	struct DrawData {
		float model[16];
		float modulate[4];
	};

	struct DrawItem {
		RID pipeline;
		RID vertex_array;
		RID index_array;
		RID material_uniform_set;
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
	HashMap<PipelineKey, RID, PipelineKey> pipelines;
	Vector<DrawItem> draw_items;

	bool initialized = false;
	uint32_t last_surface_count = 0;
	uint32_t last_transparent_count = 0;
	uint32_t last_skinned_count = 0;

	void _initialize();
	void _free_resources();
	RID _get_texture_uniform_set(RID p_texture);
	RID _get_pipeline(const PipelineKey &p_key);
	Color _get_material_color(RID p_material) const;
	RID _get_material_texture(RID p_material);
	bool _material_is_transparent(RID p_material) const;
	void _clear_pipeline_cache();

public:
	BaseColorShadingStrategy();
	virtual ~BaseColorShadingStrategy() override;

	virtual String get_name() const override { return "base_color"; }
	virtual bool prepare(RenderDataRD *p_render_data, RID p_framebuffer) override;
	virtual void render(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) override;
	virtual void release() override;
};

#endif // BASE_COLOR_SHADING_STRATEGY_H
