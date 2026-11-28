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

#include "batching_gpu_storage.h"
#include "batching_geometry_pool.h"
#include "batching_material_pages.h"
#include "clustered_deferred_contracts.h"
#include "custom_pipeline_cache.h"
#include "custom_shading_strategy.h"

class CustomGeometryInstance;

class BaseColorShadingStrategy : public CustomShadingStrategy {
	enum ShaderMode {
		SHADER_MODE_DIRECT,
		SHADER_MODE_PAGE,
		SHADER_MODE_BATCH,
	};

	struct PipelineBucketKey {
		RD::VertexFormatID vertex_format = RD::INVALID_ID;
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_MAX;
		bool transparent = false;
		ShaderMode shader_mode = SHADER_MODE_DIRECT;
		RD::PolygonCullMode cull_mode = RD::POLYGON_CULL_DISABLED;

		bool operator==(const PipelineBucketKey &p_other) const {
			return vertex_format == p_other.vertex_format &&
					primitive == p_other.primitive &&
					transparent == p_other.transparent &&
					shader_mode == p_other.shader_mode &&
					cull_mode == p_other.cull_mode;
		}

		static uint32_t hash(const PipelineBucketKey &p_key) {
			uint64_t hash = uint64_t(p_key.vertex_format);
			hash ^= uint64_t(p_key.primitive) * 0x9E3779B97F4A7C15ULL;
			hash ^= uint64_t(p_key.transparent) << 32;
			hash ^= uint64_t(p_key.shader_mode) << 33;
			hash ^= uint64_t(p_key.cull_mode) << 34;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct DrawItem {
		RID pipeline;
		RID deferred_pipeline;
		RID shader;
		uint64_t shader_semantic_hash = 0;
		RID vertex_array;
		RID index_array;
		RID material_uniform_set;
		RID deferred_uniform_set;
		RID texture;
		PipelineBucketKey pipeline_key;
		Transform3D transform;
		Color albedo;
		uint32_t instance_index = BatchingGPUStorage::INVALID_RECORD_INDEX;
		uint32_t material_index = BatchingGPUStorage::INVALID_RECORD_INDEX;
		uint32_t object_id = 0;
		uint32_t material_id = 0;
		uint32_t vertex_count = 0;
		uint32_t sampler_class = 5;
		uint32_t material_flags = 0;
		float depth = 0.0f;
		bool transparent = false;
		bool pooled_geometry = false;
		bool page_rendering = false;
		bool deferred_eligible = false;
		uint32_t geometry_page = UINT32_MAX;
		GPUBatching::GeometryRange geometry_range;
		uint32_t pass_index = 0;
		int32_t order_priority = 0;

		static bool compare(const DrawItem &p_a, const DrawItem &p_b) {
			if (p_a.pass_index != p_b.pass_index) {
				return p_a.pass_index < p_b.pass_index;
			}
			if (p_a.order_priority != p_b.order_priority) {
				return p_a.order_priority < p_b.order_priority;
			}
			if (p_a.transparent != p_b.transparent) {
				return !p_a.transparent;
			}
			if (!p_a.transparent) {
				return p_a.depth < p_b.depth;
			}
			return p_a.depth > p_b.depth;
		}
	};

	struct BatchGroupKey {
		PipelineBucketKey pipeline_key;
		uint32_t geometry_page = UINT32_MAX;
		uint32_t pass_index = 0;
		int32_t order_priority = 0;

		bool operator==(const BatchGroupKey &p_other) const {
			return pipeline_key == p_other.pipeline_key &&
					geometry_page == p_other.geometry_page &&
					pass_index == p_other.pass_index &&
					order_priority == p_other.order_priority;
		}

		static uint32_t hash(const BatchGroupKey &p_key) {
			uint64_t hash = PipelineBucketKey::hash(p_key.pipeline_key);
			hash ^= uint64_t(p_key.geometry_page) * 0x9E3779B97F4A7C15ULL;
			hash ^= uint64_t(uint32_t(p_key.pass_index)) << 32;
			hash ^= uint64_t(uint32_t(p_key.order_priority)) << 48;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct BatchGroup {
		PipelineBucketKey pipeline_key;
		RID pipeline;
		RID uniform_set;
		RID vertex_array;
		RID index_array;
		uint32_t geometry_page = UINT32_MAX;
		uint32_t pass_index = 0;
		int32_t order_priority = 0;
		uint32_t command_offset = 0;
		uint32_t command_count = 0;
		uint32_t first_item_index = UINT32_MAX;
		Vector<uint32_t> item_indices;
	};

	struct DrawItemComparator {
		bool operator()(const DrawItem &p_a, const DrawItem &p_b) const {
			return DrawItem::compare(p_a, p_b);
		}
	};

	struct TextureUniformSetKey {
		RID texture;
		uint32_t frame_slot = 0;

		bool operator==(const TextureUniformSetKey &p_other) const {
			return texture == p_other.texture && frame_slot == p_other.frame_slot;
		}

		static uint32_t hash(const TextureUniformSetKey &p_key) {
			uint64_t hash = p_key.texture.get_id();
			hash ^= uint64_t(p_key.frame_slot) << 32;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct DeferredTextureUniformSetKey {
		RID albedo;
		RID normal;
		RID roughness;
		RID metallic;
		RID emission;
		RID ao;
		uint32_t frame_slot = 0;

		bool operator==(const DeferredTextureUniformSetKey &p_other) const {
			return albedo == p_other.albedo &&
					normal == p_other.normal &&
					roughness == p_other.roughness &&
					metallic == p_other.metallic &&
					emission == p_other.emission &&
					ao == p_other.ao &&
					frame_slot == p_other.frame_slot;
		}

		static uint32_t hash(const DeferredTextureUniformSetKey &p_key) {
			uint64_t hash = p_key.albedo.get_id();
			hash ^= p_key.normal.get_id() * 0x9E3779B97F4A7C15ULL;
			hash ^= p_key.roughness.get_id() * 0xC2B2AE3D27D4EB4FULL;
			hash ^= p_key.metallic.get_id() * 0x165667B19E3779F9ULL;
			hash ^= p_key.emission.get_id() * 0xD6E8FEB86659FD93ULL;
			hash ^= p_key.ao.get_id() * 0xA24BAED4963EE407ULL;
			hash ^= uint64_t(p_key.frame_slot) << 48;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct MaterialResolution {
		Color albedo;
		Color emission;
		BatchingMaterialPagePool::Placement page;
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
		bool texture_is_render_target = false;
		uint32_t material_id = 0;
		uint32_t sampler_class = 5;
		uint32_t material_flags = 0;
		RD::PolygonCullMode cull_mode = RD::POLYGON_CULL_BACK;
		float roughness = 1.0f;
		float metallic = 0.0f;
		float specular = 0.5f;
		float ao = 1.0f;
		float alpha_scissor_threshold = 0.0f;
		bool transparent = false;
		bool page_rendering = true;
		bool deferred_compatible = true;
	};

	RID shader;
	RID page_shader;
	RID batch_shader;
	RID deferred_surface_shader;
	RID deferred_lighting_shader;
	RID deferred_dfg_shader;
	RID deferred_dfg_pipeline;
	RID deferred_dfg_texture;
	RID deferred_dfg_uniform_set;
	RID camera_uniform_buffer;
	RID deferred_light_buffer;
	RID samplers[6];
	RID white_texture;
	RID deferred_dfg_sampler;
	HashMap<TextureUniformSetKey, RID, TextureUniformSetKey> texture_uniform_sets;
	HashMap<DeferredTextureUniformSetKey, RID, DeferredTextureUniformSetKey> deferred_texture_uniform_sets;
	RID page_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	uint32_t page_uniform_set_page_counts[GPUBatching::Budgets::FRAMES_IN_FLIGHT] = {};
	RID batch_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	uint32_t batch_uniform_set_page_counts[GPUBatching::Budgets::FRAMES_IN_FLIGHT] = {};
	RID deferred_position_texture;
	RID deferred_normal_roughness_texture;
	RID deferred_albedo_texture;
	RID deferred_material_texture;
	RID deferred_emission_texture;
	RID deferred_depth_texture;
	RID deferred_framebuffer;
	RID deferred_lighting_uniform_set;
	RID deferred_lighting_pipeline;
	HashMap<RID, MaterialResolution> material_resolutions;
	CustomPipelineCache *pipeline_cache = nullptr;
	BatchingGPUStorage *gpu_storage = nullptr;
	BatchingGeometryPool *geometry_pool = nullptr;
	BatchingMaterialPagePool *material_page_pool = nullptr;
	Vector<DrawItem> draw_items;
	Vector<BatchGroup> batch_groups;
	uint64_t shader_semantic_hash = 0;
	uint64_t page_shader_semantic_hash = 0;
	uint64_t batch_shader_semantic_hash = 0;
	uint64_t deferred_surface_shader_semantic_hash = 0;
	uint64_t deferred_lighting_shader_semantic_hash = 0;
	bool batching_enabled = true;
	bool deferred_enabled = true;
	bool deferred_active = false;
	bool force_single_indirect = false;
	bool force_first_instance_unavailable = false;
	bool force_order_split = false;
	bool force_batch_pipeline_failure = false;
	bool batch_failure_diagnostic_printed = false;
	bool first_instance_diagnostic_printed = false;
	bool batch_capacity_diagnostic_printed = false;
	bool invalid_indices_diagnostic_printed = false;
	bool geometry_fallback_diagnostic_printed = false;
	bool material_page_failure_diagnostic_printed = false;
	bool deferred_fallback_diagnostic_printed = false;

	bool initialized = false;
	bool batching_spike_completed = false;
	uint32_t last_surface_count = 0;
	uint32_t last_deferred_count = 0;
	uint32_t last_transparent_count = 0;
	uint32_t last_skinned_count = 0;
	uint32_t deferred_light_count = 0;
	Vector2i deferred_size;
	uint64_t deferred_lighting_framebuffer_format = UINT64_MAX;

	void _initialize();
	void _free_resources();
	RID _get_texture_uniform_set(RID p_texture, uint32_t p_frame_slot);
	RID _get_deferred_texture_uniform_set(const MaterialResolution &p_material, uint32_t p_frame_slot);
	RID _get_page_uniform_set(uint32_t p_frame_slot);
	RID _get_batch_uniform_set(uint32_t p_frame_slot);
	Color _get_material_color(RID p_material) const;
	Color _get_material_color_param(RID p_material, const StringName &p_name, const Color &p_default) const;
	float _get_material_float_param(RID p_material, const StringName &p_name, float p_default) const;
	uint32_t _get_material_texture_channel(RID p_material, const StringName &p_name) const;
	RID _get_material_texture(RID p_material, const StringName &p_name,
			bool p_srgb, uint64_t *r_revision = nullptr,
			bool *r_render_target = nullptr);
	MaterialResolution _resolve_material(RID p_material);
	bool _ensure_deferred_targets(RenderDataRD *p_render_data);
	void _free_deferred_targets();
	void _collect_deferred_lights(RenderDataRD *p_render_data);
	uint32_t _get_material_id(RID p_material) const;
	uint32_t _get_object_id(const CustomGeometryInstance *p_instance) const;
	void _publish_batching_statistics() const;
	void _publish_geometry_statistics() const;
	void _publish_material_page_statistics() const;
	CustomPipelineCache::Identity _build_pipeline_identity(
			RID p_shader,
			uint64_t p_shader_semantic_hash,
			RD::VertexFormatID p_vertex_format,
			RD::FramebufferFormatID p_framebuffer_format,
			RD::TextureSamples p_samples,
			RSE::PrimitiveType p_primitive,
			RD::PolygonCullMode p_cull_mode,
			bool p_transparent,
			uint32_t p_view_count,
			uint32_t p_input_mask,
			RD::DataFormat p_color_format,
			RD::DataFormat p_depth_format,
			bool p_vrs_enabled,
			uint32_t p_color_attachment_count = 1) const;

public:
	BaseColorShadingStrategy();
	virtual ~BaseColorShadingStrategy() override;

	virtual String get_name() const override { return "base_color"; }
	virtual bool prepare(RenderDataRD *p_render_data, RID p_framebuffer) override;
	virtual void render(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) override;
	virtual void release() override;
	virtual BatchingGeometryPool *get_geometry_pool() override { return geometry_pool; }
	virtual uint32_t get_surface_pass_index(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const override;
	virtual int32_t get_surface_order_priority(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const override;
};

#endif // BASE_COLOR_SHADING_STRATEGY_H
