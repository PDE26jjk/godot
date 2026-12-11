/**************************************************************************/
/*  batching_material_pages.h                                             */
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
/* The above copyright notice and this permission notice shall be        */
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

#ifndef BATCHING_MATERIAL_PAGES_H
#define BATCHING_MATERIAL_PAGES_H

#include "core/math/color.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "core/variant/dictionary.h"
#include "gpu/gpu_batching_abi.h"
#include "servers/rendering/rendering_device.h"

class BatchingMaterialPagePool {
public:
	static constexpr uint32_t INVALID_PAGE = UINT32_MAX;
	static constexpr uint32_t MAX_PAGE_LAYERS = 32;

	enum BudgetClass {
		BUDGET_CLASS_ALBEDO,
		BUDGET_CLASS_NORMAL,
		BUDGET_CLASS_PBR,
		BUDGET_CLASS_EMISSION,
		BUDGET_CLASS_COUNT,
	};

	struct Placement {
		uint32_t page = INVALID_PAGE;
		uint32_t layer = UINT32_MAX;
	};

	// What a material resolved to: where its textures live in the pages, which
	// textures they are, and the flags the draw needs. It belongs to the pool for
	// the same reason the surface cache belongs to the geometry pool: every
	// placement in it is a page allocation.
	struct Resolution {
		Color albedo;
		Color emission;
		Placement page;
		Placement normal_page;
		Placement roughness_page;
		Placement metallic_page;
		Placement ao_page;
		Placement emission_page;
		RID texture;
		RID normal_texture;
		RID roughness_texture;
		RID metallic_texture;
		RID emission_texture;
		RID ao_texture;
		uint64_t texture_revision = 0;
		uint64_t normal_revision = 0;
		uint64_t roughness_revision = 0;
		uint64_t metallic_revision = 0;
		uint64_t emission_revision = 0;
		uint64_t ao_revision = 0;
		uint64_t material_revision = 0;
		uint32_t revision_check_serial = 0;
		uint32_t last_used_frame = 0;
		uint32_t last_resolved_frame = 0;
		bool texture_is_render_target = false;
		uint32_t material_id = 0;
		uint32_t sampler_class = 5;
		uint32_t material_flags = 0;
		RD::PolygonCullMode cull_mode = RD::POLYGON_CULL_BACK;
		float roughness = 1.0f;
		float metallic = 0.0f;
		float specular = 0.5f;
		float ao = 1.0f;
		uint32_t blend_mode = 0;
		float alpha_scissor_threshold = 0.0f;
		Vector2 uv1_scale = Vector2(1.0f, 1.0f);
		Vector2 uv1_offset;
		bool transparent = false;
		bool unshaded = false;
		bool depth_test = true;
		bool depth_write = true;
		bool use_point_size = false;
		bool use_vertex_color = false;
		bool vertex_color_srgb = false;
		bool billboard = false;
		bool fixed_size = false;
		int32_t render_priority = 0;
		float point_size = 1.0f;
		uint32_t overlay_flags = 0;
		bool page_rendering = true;
		bool deferred_textures_paged = true;
		bool standard_shader_compatible = true;
		bool deferred_parameter_compatible = true;
		bool deferred_compatible = true;
	};

	struct Stats {
		uint32_t page_count = 0;
		uint32_t material_layers = 0;
		uint32_t texture_count = 0;
		uint32_t rejected_textures = 0;
		uint32_t page_growths = 0;
		// Pages created since the frame opened, which is what a budget check needs
		// to read without comparing two totals.
		uint32_t frame_page_growths = 0;
		uint64_t source_bytes = 0;
		uint64_t page_bytes = 0;
		uint64_t duplicate_bytes = 0;
		uint64_t upload_usec = 0;
		uint64_t class_source_bytes[BUDGET_CLASS_COUNT] = {};
		uint64_t class_page_bytes[BUDGET_CLASS_COUNT] = {};
	};

private:
	struct TextureKey {
		uint64_t texture_id = 0;
		uint64_t revision = 0;
		uint32_t sampler_class = 0;

		bool operator==(const TextureKey &p_other) const {
			return texture_id == p_other.texture_id &&
					revision == p_other.revision &&
					sampler_class == p_other.sampler_class;
		}

		static uint32_t hash(const TextureKey &p_key) {
			uint64_t hash = p_key.texture_id;
			hash ^= p_key.revision * 0xD6E8FEB86659FD93ULL;
			hash ^= uint64_t(p_key.sampler_class) << 40;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct PageKey {
		uint64_t format = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t mipmaps = 0;
		uint32_t sampler_class = 0;

		bool operator==(const PageKey &p_other) const {
			return format == p_other.format &&
					width == p_other.width &&
					height == p_other.height &&
					mipmaps == p_other.mipmaps &&
					sampler_class == p_other.sampler_class;
		}

		static uint32_t hash(const PageKey &p_key) {
			uint64_t hash = p_key.format;
			hash ^= uint64_t(p_key.width) * 0x9E3779B97F4A7C15ULL;
			hash ^= uint64_t(p_key.height) * 0xC2B2AE3D27D4EB4FULL;
			hash ^= uint64_t(p_key.mipmaps) << 32;
			hash ^= uint64_t(p_key.sampler_class) << 48;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct Page {
		RID texture;
		PageKey key;
		BudgetClass budget_class = BUDGET_CLASS_ALBEDO;
		uint32_t used_layers = 0;
		uint64_t allocation_bytes = 0;
	};

	Vector<Page> pages;
	HashMap<TextureKey, Placement, TextureKey> textures;
	HashMap<uint64_t, uint64_t> texture_revisions;
	HashSet<uint64_t> unique_source_textures;
	HashMap<String, uint32_t> rejection_reasons;
	Placement fallback;
	Stats stats;
	HashMap<RID, Resolution> resolutions;
	uint32_t page_limit = GPUBatching::Budgets::MAX_MATERIAL_PAGES;
	uint64_t aggregate_byte_budget = GPUBatching::Budgets::MATERIAL_AGGREGATE_BYTE_BUDGET;
	uint64_t class_byte_budgets[BUDGET_CLASS_COUNT] = {
		GPUBatching::Budgets::MATERIAL_ALBEDO_BYTE_BUDGET,
		GPUBatching::Budgets::MATERIAL_NORMAL_BYTE_BUDGET,
		GPUBatching::Budgets::MATERIAL_PBR_BYTE_BUDGET,
		GPUBatching::Budgets::MATERIAL_EMISSION_BYTE_BUDGET,
	};

	RID _create_fallback_page();
	uint32_t _create_texture_page(const PageKey &p_key, BudgetClass p_budget_class,
			uint64_t p_source_byte_delta, String &r_reason);
	bool _budget_fits(BudgetClass p_budget_class, uint64_t p_source_byte_delta,
			uint64_t p_page_byte_delta, String &r_reason) const;

public:
	BatchingMaterialPagePool();
	~BatchingMaterialPagePool();

	bool initialize(String &r_error);
	bool ensure_texture(RID p_texture, uint64_t p_revision, bool p_render_target,
			uint32_t p_sampler_class, BudgetClass p_budget_class,
			Placement &r_placement, String &r_reason);
	Placement get_fallback() const;
	RID get_page_texture(uint32_t p_page) const;
	uint32_t get_page_sampler_class(uint32_t p_page) const;
	uint32_t get_page_count() const;
	Stats get_stats() const;
	String get_rejection_summary() const;
	Dictionary get_diagnostics() const;
	// The per material cache of the placements, keyed by the material RID.
	Resolution *find_resolution(RID p_material);
	Resolution &store_resolution(RID p_material, const Resolution &p_resolution);
	void remove_resolution(RID p_material);
	// Drops the materials nobody drew for p_retention frames.
	void prune_resolutions(uint32_t p_current_frame, uint32_t p_retention);
	void clear_resolutions();

	void frame_begin();
	void frame_end();
	void release();

	static bool run_self_test(String &r_error);
};

#endif // BATCHING_MATERIAL_PAGES_H
