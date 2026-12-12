/**************************************************************************/
/*  clustered_shading_strategy.h                                         */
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

#ifndef CLUSTERED_SHADING_STRATEGY_H
#define CLUSTERED_SHADING_STRATEGY_H

#include <array>

#include "gpu/batching_geometry_pool.h"
#include "gpu/batching_gpu_storage.h"
#include "gpu/batching_material_pages.h"
#include "gpu/clustered_deferred_contracts.h"
#include "lights/clustered_light_builder.h"
#include "core/custom_pipeline_cache.h"
#include "core/custom_shading_strategy.h"
#include "core/forward_material_compatibility.h"
#include "frame/render_feature.h"
#include "frame/features/surface_routing_feature.h"
#include "frame/features/deferred_lighting_feature.h"
#include "frame/features/fallback_surface_feature.h"
#include "frame/features/forward_surface_feature.h"
#include "frame/features/gpu_scene_command_feature.h"
#include "frame/features/light_cluster_feature.h"
#include "frame/features/material_compatibility_feature.h"
#include "frame/features/opaque_gbuffer_feature.h"
#include "frame/features/present_feature.h"
#include "frame/features/shadow_map_feature.h"
#include "gpu/gpu_scene_culling.h"

class CustomGeometryInstance;
class ClusterStatisticsReceiver;
class SceneCountReceiver;

struct ClusteredFramePasses {
	CustomShadingStrategy::Frame *frame = nullptr;
	uint32_t deferred_draws = 0;
	std::array<ResourceHandle, 5> clusters;
	std::array<ResourceHandle, 5> gbuffer;
	ResourceHandle depth;
	ResourceHandle lighting_camera;
	PassHandle command_pass;
	FrameGraph::PassBuilder async_clusters;
	ResourceHandle lit_color;
	ResourceHandle scene_color;
	ResourceHandle scene_records;
	ResourceHandle scene_commands;
	ResourceHandle scene_counts;
	ResourceHandle mesh_records;
	Vector<ResourceHandle> mesh_vertices;
	Vector<ResourceHandle> mesh_indices;
	ResourceHandle batch_commands;
	RID scene_surface_set;
	RID scene_cull_set;
	bool scene_draw_active = false;
	SurfaceRoutingFeature::Lists routed;
	ShadingBindings::DescriptorSet deferred_inputs;
	ShadingBindings::DescriptorSet forward_inputs[2];
};

struct ClusteredDrawState {
	enum ShaderMode {
		SHADER_MODE_FALLBACK,
		SHADER_MODE_MATERIAL_PAGE,
		SHADER_MODE_BATCHED,
		SHADER_MODE_FORWARD_LIT,
	};

	struct PipelineBucketKey {
		RD::VertexFormatID vertex_format = RD::INVALID_ID;
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_MAX;
		bool transparent = false;
		ShaderMode shader_mode = SHADER_MODE_FALLBACK;
		RD::PolygonCullMode cull_mode = RD::POLYGON_CULL_DISABLED;
		uint32_t blend_mode = 0;
		bool depth_test = true;
		bool depth_write = true;
		uint32_t overlay_flags = 0;

		bool operator==(const PipelineBucketKey &p_other) const {
			return vertex_format == p_other.vertex_format &&
					primitive == p_other.primitive &&
					transparent == p_other.transparent &&
					shader_mode == p_other.shader_mode &&
					cull_mode == p_other.cull_mode &&
					blend_mode == p_other.blend_mode &&
					depth_test == p_other.depth_test &&
					depth_write == p_other.depth_write &&
					overlay_flags == p_other.overlay_flags;
		}

		static uint32_t hash(const PipelineBucketKey &p_key) {
			uint64_t hash = uint64_t(p_key.vertex_format);
			hash ^= uint64_t(p_key.primitive) * 0x9E3779B97F4A7C15ULL;
			hash ^= uint64_t(p_key.transparent) << 32;
			hash ^= uint64_t(p_key.shader_mode) << 33;
			hash ^= uint64_t(p_key.cull_mode) << 34;
			hash ^= uint64_t(p_key.blend_mode) << 35;
			hash ^= uint64_t(p_key.depth_test) << 39;
			hash ^= uint64_t(p_key.depth_write) << 40;
			hash ^= uint64_t(p_key.overlay_flags) << 41;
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
		uint64_t input_mask = 0;
		uint64_t deformation_revision = 0;
		uint64_t deformation_frame = 0;
		uint32_t deformation_buffer = 0;
		RD::VertexFormatID active_vertex_format = RD::INVALID_FORMAT_ID;
		uint32_t sampler_class = 5;
		uint32_t material_flags = 0;
		uint32_t overlay_flags = 0;
		uint32_t blend_mode = 0;
		float point_size = 1.0f;
		float alpha_scissor_threshold = 0.0f;
		Vector2 uv1_scale = Vector2(1.0f, 1.0f);
		Vector2 uv1_offset;
		float depth = 0.0f;
		bool transparent = false;
		bool pooled_geometry = false;
		bool page_rendering = false;
		bool deferred_eligible = false;
		bool forward_pbr_eligible = false;
		// true when the vertices come from MeshStorage's deformed buffer, which
		// packs the axis and the tangent instead of writing SNORM attributes
		bool packed_vertex = false;
		bool point_size_emulated = false;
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

	RID forward_pbr_shader;
	// MeshStorage deformed vertices carry a packed axis and tangent.
	RID forward_pbr_packed_shader;
	RID indirect_sampler;

	void declare_draw_bindings(FrameGraph::PassBuilder &p_pass) const;
	struct LightingSets {
		ClusteredDrawState &resources;
		FrameGraph::PassContext &pass;
		const ShadingBindings::DescriptorSet &inputs;
		RID sets[2] = {};
		bool bind(bool p_packed);
	};
	Vector<DrawItem> draw_items;
	Vector<BatchGroup> batch_groups;
	BatchingGPUStorage *gpu_storage = nullptr;
	bool force_single_indirect = false;
	bool deferred_active = false;
};

struct ClusteredLightingState {
	uint32_t deferred_light_count = 0;
	uint32_t deferred_unsupported_light_count = 0;
	uint32_t deferred_shadowed_light_count = 0;
	uint32_t cluster_global_light_count = 0;
	uint32_t cluster_overflow = 0;
	uint32_t cluster_reference_count = 0;
	uint32_t cluster_maximum_cell = 0;
	bool cluster_statistics_read_pending = false;
	bool cluster_statistics_read_in_flight = false;
	Ref<ClusterStatisticsReceiver> cluster_statistics_receiver;
	uint32_t light_frame_serial = 1;
	uint32_t light_records_recycled = 0;
	uint32_t light_records_updated = 0;
	uint32_t deferred_shadow_record_count = 0;
	HashMap<RID, uint32_t> light_record_slots;
	Vector<ClusteredDeferred::LightRecord> light_record_cache;
	Vector<uint32_t> light_record_last_used;
	Vector<uint8_t> light_record_present;
	Vector<uint8_t> light_record_valid;
	Vector<uint32_t> free_light_record_slots;
	Vector<uint32_t> deferred_visible_light_indices;
	ClusteredLightBuilder *clustered_light_builder = nullptr;
	RID camera_uniform_buffer;
	RID deferred_light_buffer;
	RID deferred_visible_light_buffer;
	RID deferred_shadow_view_buffer;
	RID deferred_lighting_shader;
	RID deferred_dfg_sampler;
	uint64_t deferred_lighting_framebuffer_format = UINT64_MAX;
	RID deferred_lighting_pipeline;
	RID deferred_lighting_uniform_set;
	RID deferred_framebuffer;
	bool deferred_missing_shadow_diagnostic_printed = false;
	bool deferred_shadow_mapping_diagnostic_printed = false;
	void _collect_deferred_shadow_views(RenderDataRD *p_render_data);
};

// Owns the material, surface and scene pipelines, independently of the adapter.
struct ClusteredSurfaceResources : ClusteredDrawState, ClusteredLightingState {
	using SceneMaterialEntry = GPUSceneStore::Registrations::SceneMaterialEntry;
	explicit ClusteredSurfaceResources(const RenderFeatureRegistry &p_registry);
	const RenderFeatureRegistry &registry;
	OpaqueGBufferFeature::VariantCache surface_variants{ 16 };
	OpaqueGBufferFeature::Variant surface_variant;
	OpaqueGBufferFeature::Variant records_variant;
	Vector<RID> extra_attachments;
	uint32_t color_count() const { return 5 + surface_variant.outputs.size(); }
	void release();
	static constexpr uint32_t SAMPLER_CLASS_COUNT = 12;

	ForwardSceneMaterialPass *forward_material_compatibility_pass = nullptr;
	bool _begin_scene(RenderDataRD *p_render_data);
	void _read_scene_command_counts(Span<GPUScene::VisibleInstance> p_instances);
	LocalVector<ForwardSceneMaterialPass::DrawItem> forward_material_items;

	struct TextureUniformSetKey {
		RID texture;
		uint32_t frame_slot = 0;

		bool operator==(const TextureUniformSetKey &p_other) const {
			return texture == p_other.texture &&
					frame_slot == p_other.frame_slot;
		}

		static uint32_t hash(const TextureUniformSetKey &p_key) {
			uint64_t hash = p_key.texture.get_id();
			hash ^= uint64_t(p_key.frame_slot) << 32;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	// The map lives in the material page pool, because what it holds is a set of
	// page placements; this name is how the strategy refers to it.
	typedef BatchingMaterialPagePool::Resolution MaterialResolution;

	RID shader;
	RID page_shader;
	RID batch_shader;
	RID deferred_surface_shader;
	// Variant of the deferred surface shader that reads the persistent scene
	// record at gl_InstanceIndex.
	RID scene_surface_shader;
	RID scene_group_pipelines[GPUScene::CULL_CLASS_COUNT];
	RD::FramebufferFormatID scene_group_pipeline_format = RD::INVALID_FORMAT_ID;
	uint64_t scene_group_pipeline_vertex_format = 0;
	RID scene_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	uint32_t scene_uniform_set_page_counts[GPUBatching::Budgets::FRAMES_IN_FLIGHT] = {};
	RID scene_uniform_set_record_buffers[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	RID deferred_dfg_shader;
	RID deferred_dfg_pipeline;
	RID deferred_dfg_texture;
	RID deferred_dfg_uniform_set;
	RID samplers[SAMPLER_CLASS_COUNT];
	RID white_texture;
	HashMap<TextureUniformSetKey, RID, TextureUniformSetKey> texture_uniform_sets;
	RID page_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	uint32_t page_uniform_set_page_counts[GPUBatching::Budgets::FRAMES_IN_FLIGHT] = {};
	RID batch_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	uint32_t batch_uniform_set_page_counts[GPUBatching::Budgets::FRAMES_IN_FLIGHT] = {};
	RID forward_pbr_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	RID forward_pbr_packed_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	// Each variant carries its own dependencies: the two uniform sets are created
	// from the same layout but not at the same time, so sharing the bookkeeping
	// let one variant accept a set built from older pages.
	struct ForwardPBRUniformSetState {
		uint32_t page_count = 0;
		uint32_t generation = 0;
		RID directional_shadow;
		RID positional_shadow;
	};
	ForwardPBRUniformSetState
			forward_pbr_uniform_set_states[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	ForwardPBRUniformSetState
			forward_pbr_packed_uniform_set_states[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	RID deferred_page_uniform_sets[GPUBatching::Budgets::FRAMES_IN_FLIGHT];
	uint32_t deferred_page_uniform_set_page_counts[GPUBatching::Budgets::FRAMES_IN_FLIGHT] = {};
	RID deferred_position_texture;
	RID deferred_normal_roughness_texture;
	RID deferred_albedo_texture;
	RID deferred_material_texture;
	RID deferred_emission_texture;
	RID deferred_depth_texture;
	RID deferred_directional_shadow_texture;
	RID deferred_positional_shadow_texture;
	uint32_t deferred_lighting_uniform_generation = UINT32_MAX;
	CustomPipelineCache *pipeline_cache = nullptr;
	BatchingGeometryPool *geometry_pool = nullptr;
	BatchingMaterialPagePool *material_page_pool = nullptr;
	GPUSceneStore *scene_store = nullptr;
	GPUSceneCulling *scene_culling = nullptr;
	Ref<SceneCountReceiver> scene_count_receiver;
	bool scene_count_read_pending = false;
	uint32_t scene_count_request_frame = 0;
	uint32_t scene_drawn_records = 0;
	uint32_t scene_cpu_frames = 0;
	bool scene_statistics_enabled = false;
	bool scene_selftest_enabled = false;
	uint32_t scene_selftest_mismatches = 0;
	// Expected commands per group of the frame whose counts are in flight.
	Vector<uint32_t> scene_expected_counts;
	bool scene_gpu_requested = false;
	bool scene_gpu_active = false;
	// Reason the gate selected the CPU path, or "active" when it did not.
	const char *scene_gate_reason = "not evaluated";
	// Stable code of scene_gate_reason for the statistics counters.
	uint32_t scene_gate_reason_code = 255;
	uint32_t scene_record_capacity = GPUSceneStore::DEFAULT_RECORD_CAPACITY;
	uint64_t scene_working_set_budget = 64ULL * 1024ULL * 1024ULL;
	bool scene_gate_diagnostic_printed = false;
	uint64_t shader_semantic_hash = 0;
	uint64_t page_shader_semantic_hash = 0;
	uint64_t batch_shader_semantic_hash = 0;
	uint64_t forward_pbr_shader_semantic_hash = 0;
	uint64_t forward_pbr_packed_shader_semantic_hash = 0;
	uint64_t deferred_surface_shader_semantic_hash = 0;
	uint64_t scene_surface_shader_semantic_hash = 0;
	uint64_t deferred_lighting_shader_semantic_hash = 0;
	uint32_t material_resolution_check_serial = 0;
	uint32_t material_resolution_frame = 0;
	bool batching_enabled = true;
	bool deferred_enabled = true;
	bool deferred_capable = true;
	bool force_first_instance_unavailable = false;
	bool force_multi_draw_indirect_unavailable = false;
	bool force_order_split = false;
	bool force_unclustered_lighting = false;
	bool forward_pbr_enabled = true;
	bool pcss_enabled = false;
	bool force_batch_pipeline_failure = false;
	bool batch_failure_diagnostic_printed = false;
	bool first_instance_diagnostic_printed = false;
	bool batch_capacity_diagnostic_printed = false;
	bool invalid_indices_diagnostic_printed = false;
	bool geometry_fallback_diagnostic_printed = false;
	bool material_page_failure_diagnostic_printed = false;
	bool material_page_diagnostics_printed = false;
	bool deferred_fallback_diagnostic_printed = false;
	bool deferred_material_fallback_diagnostic_printed = false;
	bool deferred_unsupported_light_diagnostic_printed = false;
	bool deferred_cluster_fallback_diagnostic_printed = false;
	HashSet<uint64_t> dynamic_input_diagnostic_keys;
	HashSet<uint64_t> dynamic_fallback_diagnostic_keys;

	bool initialized = false;
	uint32_t last_surface_count = 0;
	uint32_t last_deferred_count = 0;
	uint32_t last_transparent_count = 0;
	uint32_t last_skinned_count = 0;
	bool statistics_log_initialized = false;
	uint64_t statistics_log_last_msec = 0;
	Vector2i deferred_size;

	void _initialize();
	void _free_resources();
	void _on_cluster_statistics_readback(const PackedByteArray &p_data);
	void _on_scene_counts_readback(const PackedByteArray &p_data);
	bool indexed_pages = false;
	bool mesh_surfaces = false;
	void _append_material_pages(Vector<RD::Uniform> &r_uniforms) const;
	RID _get_texture_uniform_set(
			RID p_texture,
			uint32_t p_frame_slot);
	RID _get_deferred_page_uniform_set(uint32_t p_frame_slot);
	RID _get_page_uniform_set(uint32_t p_frame_slot);
	RID _get_batch_uniform_set(uint32_t p_frame_slot);
	RID _get_forward_pbr_uniform_set(uint32_t p_frame_slot, bool p_packed);
	bool _create_deferred_lighting_uniform_set(RenderDataRD *p_render_data);
	Color _get_material_color(RID p_material) const;
	Color _get_material_color_param(RID p_material, const StringName &p_name, const Color &p_default) const;
	float _get_material_float_param(RID p_material, const StringName &p_name, float p_default) const;
	bool _get_material_bool_param(RID p_material, const StringName &p_name, bool p_default) const;
	uint32_t _get_material_texture_channel(RID p_material, const StringName &p_channel_name,
			const StringName &p_texture_name) const;
	RID _get_material_texture(RID p_material, const StringName &p_name,
			bool p_srgb, uint64_t *r_revision = nullptr,
			bool *r_render_target = nullptr) const;
	const MaterialResolution &_resolve_material(RID p_material);
	GPUBatching::MaterialRecord _build_material_record(
			const MaterialResolution &p_resolution, float p_alpha) const;
	static uint32_t _scene_cull_class(RD::PolygonCullMode p_cull_mode);
	bool _scene_gpu_gate();
	// Drops the records whose material left the opaque paged path before the scan
	// of the same frame, so the CPU path picks the surfaces up immediately.
	void _withdraw_ineligible_scene_materials();
	uint64_t _scene_working_set_bytes(uint32_t p_records, uint32_t p_groups) const;
	void _consume_scene_releases();
	RID _get_scene_uniform_set(uint32_t p_frame_slot);
	bool _ensure_scene_pipelines(
			RD::FramebufferFormatID p_framebuffer_format,
			RD::VertexFormatID p_vertex_format,
			uint64_t p_input_mask);
	void _refresh_scene_materials();
	void _rewrite_scene_material_index(uint32_t p_previous, uint32_t p_current);
	bool _validate_scene_registration(
			CustomGeometryInstance *p_instance, uint64_t p_mesh_revision,
			const RID *p_mesh_materials, uint32_t p_surface_count);
	void _release_scene_registration(CustomGeometryInstance *p_instance);
	bool _register_scene_instance(
			CustomGeometryInstance *p_instance,
			uint64_t p_mesh_revision,
			const Vector<uint8_t> &p_surface_covered,
			const Vector<GPUScene::SceneRecord> &p_records,
			const Vector<BatchingGPUStorage::MaterialKey> &p_keys,
			const Vector<GPUBatching::MaterialRecord> &p_material_records,
			uint32_t &r_first_record);
	bool _material_textures_changed(RID p_material, const MaterialResolution &p_resolution) const;
	void _set_material_texture_placement(GPUBatching::MaterialRecord &r_record,
			uint32_t p_channel, const BatchingMaterialPagePool::Placement &p_placement) const;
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
			uint32_t p_color_attachment_count = 1,
			uint32_t p_blend_mode = 0,
			bool p_depth_test = true,
			bool p_depth_write = true) const;

	uint32_t get_surface_pass_index(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const;
	int32_t get_surface_order_priority(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const;
};

// One composition root. Features receive only the frame and their resource owners.
class ClusteredShadingStrategy : public CustomShadingStrategy {
	RenderFeatureRegistry render_features;
	ClusteredSurfaceResources resources{ render_features };
	ClusteredFramePasses frame_passes;
	SurfaceRoutingFeature surface_routing{ frame_passes, resources };
	ShadowMapFeature shadow_maps{ frame_passes };
	LightClusterFeature light_clusters{ frame_passes, resources, resources.deferred_active };
	GPUSceneCommandFeature gpu_commands{ frame_passes, resources };
	OpaqueGBufferFeature opaque_gbuffer{ frame_passes, resources };
	DeferredLightingFeature deferred_lighting{ frame_passes, resources, resources.deferred_active };
	ForwardSurfaceFeature forward_surfaces{ frame_passes, resources };
	FallbackSurfaceFeature fallback_surfaces{ frame_passes, resources };
	MaterialCompatibilityFeature compatibility{ frame_passes, resources.forward_material_compatibility_pass };
	PresentFeature present{ frame_passes };

	void _end_graph_frame(Frame &p_frame);

public:
	ClusteredShadingStrategy();
	virtual ~ClusteredShadingStrategy() override;

	virtual String get_name() const override { return "clustered"; }
	virtual bool prepare(Frame &p_frame) override;
	virtual bool render(Frame &p_frame) override;
	virtual void release() override;
	virtual void set_forward_material_compatibility_pass(
			ForwardSceneMaterialPass *p_pass) override {
		resources.forward_material_compatibility_pass = p_pass;
	}
	virtual BatchingGeometryPool *get_geometry_pool() override { return resources.geometry_pool; }
	virtual uint32_t get_surface_pass_index(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const override {
		return resources.get_surface_pass_index(p_render_data, p_instance, p_surface_index);
	}
	virtual int32_t get_surface_order_priority(
			const RenderDataRD *p_render_data,
			const CustomGeometryInstance *p_instance,
			uint32_t p_surface_index) const override {
		return resources.get_surface_order_priority(p_render_data, p_instance, p_surface_index);
	}
};

#endif // CLUSTERED_SHADING_STRATEGY_H
