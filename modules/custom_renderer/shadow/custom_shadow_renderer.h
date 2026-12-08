/**************************************************************************/
/*  custom_shadow_renderer.h                                              */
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

#ifndef CUSTOM_SHADOW_RENDERER_H
#define CUSTOM_SHADOW_RENDERER_H

#include "core/custom_shadow_state.h"
#include "shadow/gpu_shadow_abi.h"
#include "shadow/gpu_shadow_caster_store.h"
#include "shadow/gpu_shadow_culling.h"

#include "core/object/ref_counted.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "core/variant/variant.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/rendering_device.h"

namespace RendererRD {
class CopyEffects;
}

class CustomGeometryInstance;
class BatchingGeometryPool;
class ShadowDiagnosticReceiver;

class CustomShadowRenderer {
public:
	using ViewType = GPUShadow::ViewType;
	using CasterPath = GPUShadow::CasterPath;

	struct ShadowViewHandoff {
		uint64_t view_id = 0;
		ViewType type = ViewType::DIRECTIONAL_CASCADE;
		RID light;
		uint32_t pass = 0;
		uint64_t scene_pass = 0;
		uint64_t view_revision = 0;
		RID framebuffer;
		Rect2i target_rect;
		Projection world_to_light;
		uint32_t plane_count = 0;
		Plane planes[6];
		float range = 0.0f;
		uint32_t caster_mask = UINT32_MAX;
		const PagedArray<RenderGeometryInstance *> *cpu_instances = nullptr;
		// Set instead of cpu_instances while the scene cull hands the candidates
		// over directly instead of filling the per-pass array.
		const Vector<RenderGeometryInstance *> *handoff_instances = nullptr;
		const Vector<RenderGeometryInstance *> *scene_instances = nullptr;
		uint32_t candidate_count = 0;
		RID gpu_compact_indices;
		RID gpu_commands;
		RID gpu_count;
		uint32_t max_draw_count = 0;
		CasterPath path = CasterPath::CPU;
	};

	struct ShadowFrame {
		uint64_t scene_pass = 0;
		uint64_t revision = 0;
		Vector<ShadowViewHandoff> views;
	};

	struct Stats {
		uint32_t views = 0;
		uint32_t directional_views = 0;
		uint32_t cube_views = 0;
		uint32_t dual_paraboloid_views = 0;
		uint32_t spot_views = 0;
		uint32_t candidate_instances = 0;
		uint32_t draw_surfaces = 0;
		uint32_t skipped_unsupported = 0;
		uint32_t opaque_surfaces = 0;
		uint32_t alpha_scissor_surfaces = 0;
		uint32_t alpha_hash_surfaces = 0;
		uint32_t depth_prepass_surfaces = 0;
		uint32_t double_sided_surfaces = 0;
		uint32_t reverse_cull_surfaces = 0;
		uint32_t mesh_instance_surfaces = 0;
		uint32_t gpu_caster_writes = 0;
		uint32_t gpu_caster_fallbacks = 0;
		uint32_t gpu_path_selected = 0;
		uint32_t gpu_caster_count = 0;
		uint32_t gpu_accepted_casters = 0;
		uint32_t gpu_rejected_casters = 0;
		uint32_t gpu_command_capacity = 0;
		uint32_t gpu_cull_cache_hit = 0;
		uint32_t cpu_fallback_draws = 0;
		uint32_t positional_lights = 0;
		uint32_t positional_faces = 0;
		uint32_t positional_render_faces = 0;
		uint32_t positional_unshadowed_faces = 0;
		uint32_t positional_min_face_size = 0;
		uint32_t positional_max_face_size = 0;
		uint32_t gpu_diagnostic_pending = 0;
		uint64_t gpu_diagnostic_frame = 0;
		uint64_t gpu_diagnostic_latency_frames = 0;
		uint64_t gpu_working_set_bytes = 0;
		uint64_t shadow_target_bytes = 0;
		uint64_t directional_target_bytes = 0;
		uint64_t positional_target_bytes = 0;
		uint64_t directional_target_budget_bytes =
				GPUShadow::Budgets::DIRECTIONAL_TARGET_BUDGET_BYTES;
		uint64_t positional_target_budget_bytes =
				GPUShadow::Budgets::POSITIONAL_TARGET_BUDGET_BYTES;
		String gpu_path_reason;
		String storage_path;
		String cache_state;
		// Diagnostics: whether the candidate list changed order or membership
		// since the frame the cache was built for.
		String target_budget_state;
		uint32_t shadow_geometry_ready = 0;
		uint32_t geometry_pending = 0;
		uint32_t caster_store_active = 0;
		uint32_t caster_store_free = 0;
		uint32_t caster_store_stale = 0;
		uint64_t view_build_usec = 0;
		uint64_t primary_view_usec = 0;
		uint64_t reuse_view_usec = 0;
		uint64_t gpu_setup_usec = 0;
		uint64_t gpu_cull_usec = 0;
		uint64_t gpu_shadow_usec = 0;
		uint64_t submit_usec = 0;
		uint64_t cpu_usec = 0;
		// The scene pass this line describes, so a log can be read frame by frame.
		uint64_t scene_pass = 0;
		// Hash of the emitted caster list, so two frames can be compared.
		uint64_t caster_list_hash = 0;
	};

private:
	friend class ShadowDiagnosticReceiver;

	struct alignas(16) PushConstant {
		float transform[12];
		float shadow_matrix[16];
		uint32_t sampler_class = 5;
		uint32_t flags = 0;
		float alpha_threshold = 0.0f;
		float depth_scale = 0.0f;
		float alpha_hash_scale = 1.0f;
		float albedo_alpha = 1.0f;
	};

	struct TextureUniformKey {
		RID shader;
		RID texture;

		bool operator==(const TextureUniformKey &p_other) const {
			return shader == p_other.shader && texture == p_other.texture;
		}

		static uint32_t hash(const TextureUniformKey &p_key) {
			uint64_t hash = p_key.shader.get_id();
			hash ^= p_key.texture.get_id() * 0x9E3779B97F4A7C15ULL;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct PipelineKey {
		RID shader;
		RD::FramebufferFormatID framebuffer_format = RD::INVALID_FORMAT_ID;
		RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
		RD::RenderPrimitive primitive = RD::RENDER_PRIMITIVE_MAX;
		RD::PolygonCullMode cull_mode = RD::POLYGON_CULL_DISABLED;

		bool operator==(const PipelineKey &p_other) const {
			return shader == p_other.shader &&
					framebuffer_format == p_other.framebuffer_format &&
					vertex_format == p_other.vertex_format &&
					primitive == p_other.primitive &&
					cull_mode == p_other.cull_mode;
		}

		static uint32_t hash(const PipelineKey &p_key) {
			uint64_t hash = p_key.shader.get_id();
			hash ^= uint64_t(p_key.framebuffer_format) * 0xD6E8FEB86659FD93ULL;
			hash ^= uint64_t(p_key.vertex_format) * 0xA24BAED4963EE407ULL;
			hash ^= uint64_t(p_key.primitive) << 32;
			hash ^= uint64_t(p_key.cull_mode) << 40;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct ShadowDraw {
		RID pipeline;
		RID uniform_set;
		RID vertex_array;
		RID index_array;
		PushConstant push_constant;
		uint32_t vertex_count = 0;
		uint32_t index_count = 0;
		uint32_t caster_index = GPUShadowCasterStore::INVALID_RECORD_INDEX;
		uint32_t geometry_page = UINT32_MAX;
		uint64_t deformation_revision = 0;
		uint64_t deformation_frame = 0;
		uint32_t deformation_buffer = 0;
		bool gpu_eligible = false;
	};

	struct alignas(16) IndirectPushConstant {
		float shadow_matrix[16];
		float depth_scale = 0.0f;
		uint32_t flags = 0;
		uint32_t padding[2] = {};
	};

	struct IndirectShadowDraw {
		bool enabled = false;
		RID commands;
		RID count;
		RID vertex_array;
		RID index_array;
		RID pipeline;
		RID uniform_set;
		IndirectPushConstant push_constant;
		uint32_t command_offset = 0;
		uint32_t count_offset = 0;
		uint32_t max_draw_count = 0;
	};

	struct ShadowView {
		ShadowViewHandoff handoff;
		Projection shadow_matrix;
		float z_far = 1.0f;
		bool dual_paraboloid = false;
		bool dual_paraboloid_flip = false;
		bool flip_y = true;
		bool reverse_cull = false;
		RID copy_source;
		RID copy_destination;
		Rect2 copy_rect;
		Rect2 copy_rect_second;
		Vector2 copy_size;
		float copy_z_near = 0.0f;
		bool copy_cube_to_dp = false;
	};

	struct GPUCandidateCache {
		bool resolved = false;
		bool eligible = false;
		bool written = false;
		uint32_t caster_index = GPUShadowCasterStore::INVALID_RECORD_INDEX;
		uint32_t geometry_page = UINT32_MAX;
		uint32_t first_index = 0;
		uint32_t index_count = 0;
	};

	struct InstanceCandidateSummary {
		bool resolved = false;
		bool requires_cpu = true;
	};



	RID standard_shader;
	RID dual_paraboloid_shader;
	RID indirect_shader;
	RID indirect_dual_paraboloid_shader;
	RID samplers[6];
	RID white_texture;
	HashMap<TextureUniformKey, RID, TextureUniformKey> uniform_sets;
	HashMap<PipelineKey, RID, PipelineKey> pipelines;
	HashMap<GPUShadowCasterStore::CasterKey, GPUCandidateCache, GPUShadowCasterStore::CasterKey> frame_gpu_candidates;
	HashMap<uint64_t, InstanceCandidateSummary> frame_instance_candidates;
	HashMap<RID, uint64_t> frame_mesh_signature_cache;
	Vector<CustomGeometryInstance *> frame_cpu_fallback_instances;
	HashMap<RID, MaterialShadowInfo> frame_material_info;
	HashMap<RID, RID> indirect_uniform_sets;
	HashMap<RID, RID> indirect_dual_paraboloid_uniform_sets;
	Vector<uint32_t> cached_gpu_caster_indices;
	Vector<GPUShadowCasterStore::CasterKey> cached_gpu_caster_keys;
	Vector<uint32_t> cached_gpu_caster_page_indices;
	Vector<uint32_t> cached_gpu_caster_base_cull_modes;
	Vector<uint32_t> cached_gpu_geometry_pages;
	Vector<uint32_t> cached_gpu_pipeline_classes;
	Vector<uint32_t> cached_gpu_view_pipeline_remaps;
	GPUShadowCasterStore *caster_store = nullptr;
	GPUShadowCulling *gpu_culling = nullptr;
	Ref<ShadowDiagnosticReceiver> diagnostic_receiver;
	uint64_t standard_shader_hash = 0;
	uint64_t dual_paraboloid_shader_hash = 0;
	uint64_t indirect_shader_hash = 0;
	uint64_t indirect_dual_paraboloid_shader_hash = 0;
	bool initialized = false;
	bool diagnostics_printed = false;
	bool gpu_command_dump_done = false;
	bool gpu_count_read_pending = false;
	bool depth_dump_done = false;
	bool depth_view_dump_done = false;
	bool shadow_geometry_ready = false;
	bool allow_gpu_candidates = false;
	bool shadow_verbose_diagnostics_enabled = false;
	bool dynamic_input_diagnostics_enabled = false;
	uint32_t last_geometry_pending = 0;
	// Conversions the geometry pool completed, used as the trigger that resolves
	// the entries that were waiting for one.
	uint32_t last_completed_conversions = 0;
	// One entry per material a caster slot uses: the version the values were read
	// at, so the pass notices a material changed in place without reading it.
	struct MaterialRegistryEntry {
		uint64_t version = 0;
		MaterialShadowInfo info;
	};
	HashMap<RID, MaterialRegistryEntry> material_registry;
	// Materials whose values changed in this frame, computed once per material.
	HashSet<RID> frame_changed_materials;
	// One bit per changed material, so an entry can skip the set lookup on the
	// frames where nothing changed, which is almost every frame.
	uint64_t frame_changed_material_filter = 0;
	// Frames in which the GPU metadata was built instead of reused.
	uint64_t gpu_metadata_rebuilds = 0;
	// The self-test reports a clean frame once per run, not on every frame.
	bool shadow_selftest_reported_clean = false;
	// Set by _append_surface_draws when a surface of the instance it resolves is
	// still converting, so the entry can be marked and resolved again later.
	bool resolve_had_pending = false;
	// Cursor of the geometry pool release window for the shadow entries.
	uint64_t shadow_release_serial_seen = 0;
	// Cursor of the MeshStorage change window, and the meshes it named for this
	// frame with a bit filter to skip the lookup.
	uint64_t mesh_change_serial_seen = 0;
	HashSet<uint64_t> frame_changed_meshes;
	uint64_t frame_changed_mesh_filter = 0;
	bool frame_all_meshes_changed = false;
	// Release serial of each mesh the pool released, so an entry can tell that
	// its mesh was released while the instance was not a candidate.
	HashMap<uint64_t, uint64_t> shadow_mesh_release_serial;
	// One bit per mesh in that table, so an entry skips the lookup.
	uint64_t shadow_mesh_release_filter = 0;
	// Rises when the release window of the pool moved past the cursor, which
	// invalidates every entry regardless of its mesh.
	uint32_t shadow_release_epoch = 0;
	uint64_t cached_shadow_culling_budget_bytes =
			GPUShadow::Budgets::CULLING_WORKING_SET_BYTES;
	uint64_t cached_directional_target_budget_bytes =
			GPUShadow::Budgets::DIRECTIONAL_TARGET_BUDGET_BYTES;
	uint64_t cached_positional_target_budget_bytes =
			GPUShadow::Budgets::POSITIONAL_TARGET_BUDGET_BYTES;
	uint32_t cached_max_shadowed_positional_lights =
			GPUShadow::Budgets::MAX_SHADOWED_POSITIONAL_LIGHTS;
	uint64_t cached_gpu_input_signature = 0;
	uint64_t cached_gpu_result_signature = 0;
	uint64_t gpu_count_request_frame = 0;
	uint64_t gpu_count_next_request_frame = 0;
	uint64_t diagnostic_accepted_casters = 0;
	uint64_t diagnostic_rejected_casters = 0;
	uint64_t diagnostic_frame = 0;
	uint64_t diagnostic_latency_frames = 0;
	uint64_t diagnostic_gpu_cull_usec = 0;
	uint64_t diagnostic_gpu_shadow_usec = 0;
	uint32_t gpu_count_request_views = 0;
	uint32_t gpu_count_request_casters = 0;
	uint32_t gpu_count_request_groups = 0;
	HashSet<String> reported_gpu_path_reasons;
	HashSet<uint64_t> dynamic_revision_diagnostic_keys;
	Stats stats;

	void _initialize();
	void _release();
	RID _get_uniform_set(RID p_shader, RID p_texture);
	RID _get_indirect_uniform_set(
			RID p_caster_buffer,
			bool p_dual_paraboloid);
	MaterialShadowInfo _get_material_shadow_info(RID p_material);
	// The shadow info of the material a surface of the instance uses, computed at
	// most once per material per frame.
	MaterialShadowInfo _surface_material_shadow_info(
			const CustomGeometryInstance &p_instance, uint32_t p_surface_index);
	// The material a surface draws with, override, surface material or the
	// material of the mesh surface itself.
	RID _surface_material(
			const CustomGeometryInstance &p_instance, uint32_t p_surface_index);
	void _on_gpu_count_readback(const PackedByteArray &p_data);
	RID _get_pipeline(RID p_shader, RID p_framebuffer, RD::VertexFormatID p_vertex_format, RD::RenderPrimitive p_primitive, RD::PolygonCullMode p_cull_mode);
	bool _append_surface_draws(
			const CustomGeometryInstance *p_instance,
			const ShadowView &p_view,
			BatchingGeometryPool *p_geometry_pool,
			Vector<ShadowDraw> &r_draws,
			bool p_gpu_fallback_filter = false,
			Vector<GPUShadowCasterStore::CasterKey> *r_new_caster_keys = nullptr,
			const ShadowInstanceState *p_entry = nullptr);
	void _render_view(
			const ShadowView &p_view,
			Vector<ShadowDraw> &p_draws,
			RendererRD::CopyEffects *p_copy_effects,
			const Vector<IndirectShadowDraw> &p_indirect_draws);
	void _dump_shadow_depth(
			const RenderDataRD *p_render_data,
			RendererRD::LightStorage *p_light_storage,
			const Vector<ShadowView> &p_views);
	void _dump_shadow_view_depth(
			const ShadowView &p_view,
			uint32_t p_view_index,
			RendererRD::LightStorage *p_light_storage);
	bool _build_view(const RenderDataRD *p_render_data, const RendererSceneRender::RenderShadowData &p_shadow_data, uint64_t p_scene_pass, ShadowView &r_view);
	bool _warm_shadow_geometry_pool(
			const Vector<RenderGeometryInstance *> *p_instances,
			BatchingGeometryPool *p_geometry_pool);

public:
	CustomShadowRenderer();
	~CustomShadowRenderer();

	void reset();
	void render(
			RenderDataRD *p_render_data,
			uint64_t p_scene_pass,
			RendererRD::CopyEffects *p_copy_effects,
			BatchingGeometryPool *p_geometry_pool);
	static bool run_handoff_self_test(String &r_error);
	static bool run_runtime_self_test(String &r_error, String &r_report);
	Stats get_stats() const { return stats; }
	bool is_shadow_geometry_ready() const { return shadow_geometry_ready; }
};

#endif // CUSTOM_SHADOW_RENDERER_H
