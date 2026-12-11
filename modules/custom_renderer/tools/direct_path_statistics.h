/**************************************************************************/
/*  direct_path_statistics.h                                              */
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

#ifndef DIRECT_PATH_STATISTICS_H
#define DIRECT_PATH_STATISTICS_H

#include "core/string/ustring.h"
#include "core/variant/dictionary.h"

struct DirectPathFrameCounters {
	uint32_t visible_surfaces = 0;
	uint32_t opaque_draws = 0;
	uint32_t transparent_draws = 0;
	uint32_t skinned_draws = 0;
	uint32_t direct_fallback_draws = 0;
	uint32_t pipeline_binds = 0;
	uint32_t material_binds = 0;
	uint32_t vertex_array_binds = 0;
	uint32_t pipeline_cache_hits = 0;
	uint32_t pipeline_cache_misses = 0;
	uint32_t pipeline_creation_requests = 0;
	uint32_t pipeline_creation_successes = 0;
	uint32_t pipeline_creation_failures = 0;
	uint32_t pipeline_failed_identity_reuses = 0;
	uint32_t pipeline_cache_evictions = 0;
	uint32_t pipeline_draw_list_violations = 0;
	uint32_t pipeline_cache_limit = 0;
	uint32_t batching_frame_slot = 0;
	uint32_t batching_instance_records = 0;
	uint32_t batching_material_records = 0;
	uint32_t batching_instance_records_updated = 0;
	uint32_t batching_material_records_updated = 0;
	uint32_t batching_instance_update_ranges = 0;
	uint32_t batching_material_update_ranges = 0;
	uint32_t batching_invalid_indices = 0;
	uint32_t batching_stable_instance_keys = 0;
	uint32_t batching_stable_material_keys = 0;
	uint32_t geometry_pool_pages = 0;
	uint32_t geometry_pool_ranges = 0;
	uint32_t geometry_pool_range_reuses = 0;
	uint32_t geometry_pool_conversion_fallbacks = 0;
	uint32_t geometry_pool_surfaces = 0;
	uint32_t geometry_direct_fallback_surfaces = 0;
	uint32_t geometry_skinned_surfaces = 0;
	uint32_t geometry_blend_shape_surfaces = 0;
	uint32_t geometry_unsupported_layout_surfaces = 0;
	uint32_t geometry_lod0_ranges = 0;
	uint32_t geometry_generated_lod_ranges = 0;
	uint64_t geometry_vertex_reserved_bytes = 0;
	uint64_t geometry_index_reserved_bytes = 0;
	uint64_t geometry_source_bytes = 0;
	uint64_t geometry_destination_bytes = 0;
	uint64_t geometry_conversion_usec = 0;
	uint64_t geometry_upload_usec = 0;
	uint32_t geometry_pending_conversions = 0;
	uint32_t geometry_completed_conversions = 0;
	uint32_t geometry_failed_conversions = 0;
	uint32_t material_page_count = 0;
	uint32_t material_page_layers = 0;
	uint32_t material_page_textures = 0;
	uint32_t material_page_rejected_textures = 0;
	uint32_t material_page_growths = 0;
	uint64_t material_page_source_bytes = 0;
	uint64_t material_page_page_bytes = 0;
	uint64_t material_page_duplicate_bytes = 0;
	uint64_t material_page_upload_usec = 0;
	uint32_t batch_pipeline_groups = 0;
	uint32_t batch_eligible_surfaces = 0;
	uint32_t batch_indirect_commands = 0;
	uint32_t batch_indirect_submissions = 0;
	uint32_t batch_degraded_submissions = 0;
	uint32_t batch_command_range_errors = 0;
	uint32_t scene_registered_instances = 0;
	uint32_t scene_registered_records = 0;
	uint32_t scene_drawn_records = 0;
	uint32_t scene_group_count = 0;
	uint32_t scene_registrations = 0;
	uint32_t scene_overflows = 0;
	uint32_t scene_cpu_frames = 0;
	uint32_t scene_gate_reason = 255;
	uint64_t pipeline_pre_draw_wait_usec = 0;
	uint32_t active_pipeline_cache_size = 0;
	uint32_t live_surface_variants = 0;
	uint64_t frame_graph_declare_usec = 0;
	uint64_t frame_graph_compile_usec = 0;
	uint32_t deferred_surfaces = 0;
	uint32_t forward_pbr_surfaces = 0;
	uint32_t deferred_fallbacks = 0;
	uint32_t shadowed_lights = 0;
	uint32_t cluster_cells = 0;
	uint32_t cluster_global_lights = 0;
	uint32_t cluster_overflow = 0;
	uint32_t cluster_references = 0;
	uint32_t cluster_maximum_cell = 0;
	uint64_t cluster_memory_bytes = 0;
	uint32_t shadow_views = 0;
	uint32_t shadow_directional_views = 0;
	uint32_t shadow_cube_views = 0;
	uint32_t shadow_dual_paraboloid_views = 0;
	uint32_t shadow_spot_views = 0;
	uint32_t shadow_candidate_instances = 0;
	uint32_t shadow_draw_surfaces = 0;
	uint32_t shadow_cpu_fallback_draws = 0;
	uint32_t shadow_gpu_caster_fallbacks = 0;
	uint32_t shadow_gpu_path_selected = 0;
	uint32_t shadow_gpu_caster_count = 0;
	String shadow_storage_path;
	String shadow_gpu_path_reason;
	uint32_t shadow_geometry_pending = 0;
	uint64_t shadow_view_build_usec = 0;
	uint64_t shadow_primary_view_usec = 0;
	uint64_t shadow_reuse_view_usec = 0;
	uint64_t shadow_gpu_setup_usec = 0;
	uint64_t shadow_submit_usec = 0;
	uint64_t shadow_cpu_usec = 0;
	bool device_pipeline_cache_enabled = false;
	String device_pipeline_cache_uuid;

	Dictionary to_dictionary() const;
};

class RendererStatistics {
	DirectPathFrameCounters frame_counters;
	bool draw_list_active = false;

public:
	static RendererStatistics &get_singleton();

	void begin_frame();
	void set_visible_surfaces(uint32_t p_count);
	void set_skinned_draws(uint32_t p_count);
	void record_opaque_draw(uint32_t p_count = 1);
	void record_transparent_draw();
	void record_pipeline_bind();
	void record_material_bind();
	void record_vertex_array_bind();
	void record_direct_fallback_draw();
	void record_pipeline_cache_hit();
	void record_pipeline_cache_miss();
	void record_pipeline_creation_request();
	void record_pipeline_creation_success();
	void record_pipeline_creation_failure();
	void record_pipeline_failed_identity_reuse();
	void record_pipeline_cache_evictions(uint32_t p_count);
	void record_pipeline_draw_list_violation();
	void record_pipeline_pre_draw_wait(uint64_t p_usec);
	void set_pipeline_cache_limit(uint32_t p_limit);
	void set_active_pipeline_cache_size(uint32_t p_size);
	void set_live_surface_variants(uint32_t p_size);
	void set_frame_graph_timings(uint64_t p_declare_usec, uint64_t p_compile_usec);
	void set_device_pipeline_cache_info(bool p_enabled, const String &p_uuid);
	void set_batching_storage_snapshot(
			uint32_t p_frame_slot,
			uint32_t p_instance_records,
			uint32_t p_material_records,
			uint32_t p_instance_records_updated,
			uint32_t p_material_records_updated,
			uint32_t p_instance_update_ranges,
			uint32_t p_material_update_ranges,
			uint32_t p_invalid_indices,
			uint32_t p_stable_instance_keys,
			uint32_t p_stable_material_keys);
	void set_geometry_pool_snapshot(
			uint32_t p_pages,
			uint32_t p_ranges,
			uint32_t p_range_reuses,
			uint32_t p_conversion_fallbacks,
			uint32_t p_lod0_ranges,
			uint32_t p_generated_lod_ranges,
			uint64_t p_vertex_reserved_bytes,
			uint64_t p_index_reserved_bytes,
			uint64_t p_source_bytes,
			uint64_t p_destination_bytes,
			uint64_t p_conversion_usec,
			uint64_t p_upload_usec,
			uint32_t p_pending_conversions,
			uint32_t p_completed_conversions,
			uint32_t p_failed_conversions);
	void set_geometry_surface_counts(
			uint32_t p_pool_surfaces,
			uint32_t p_direct_fallback_surfaces,
			uint32_t p_skinned_surfaces,
			uint32_t p_blend_shape_surfaces,
			uint32_t p_unsupported_layout_surfaces);
	void set_material_page_snapshot(
			uint32_t p_pages,
			uint32_t p_layers,
			uint32_t p_textures,
			uint32_t p_rejected_textures,
			uint32_t p_page_growths,
			uint64_t p_source_bytes,
			uint64_t p_page_bytes,
			uint64_t p_duplicate_bytes,
			uint64_t p_upload_usec);
	void set_batch_snapshot(
			uint32_t p_pipeline_groups,
			uint32_t p_eligible_surfaces,
			uint32_t p_indirect_commands,
			uint32_t p_indirect_submissions,
			uint32_t p_degraded_submissions,
			uint32_t p_command_range_errors);
	void set_scene_snapshot(
			uint32_t p_registered_instances,
			uint32_t p_registered_records,
			uint32_t p_drawn_records,
			uint32_t p_group_count,
			uint32_t p_registrations,
			uint32_t p_overflows,
			uint32_t p_cpu_frames,
			uint32_t p_gate_reason);
	void set_deferred_snapshot(			uint32_t p_deferred_surfaces,
			uint32_t p_forward_pbr_surfaces,
			uint32_t p_deferred_fallbacks,
			uint32_t p_shadowed_lights,
			uint32_t p_cluster_cells,
			uint32_t p_cluster_global_lights,
			uint32_t p_cluster_overflow,
			uint32_t p_cluster_references,
			uint32_t p_cluster_maximum_cell,
			uint64_t p_cluster_memory_bytes);
	void set_shadow_snapshot(
			uint32_t p_views,
			uint32_t p_directional_views,
			uint32_t p_cube_views,
			uint32_t p_dual_paraboloid_views,
			uint32_t p_spot_views,
			uint32_t p_candidate_instances,
			uint32_t p_draw_surfaces,
			uint32_t p_cpu_fallback_draws,
			uint32_t p_gpu_caster_fallbacks,
			uint32_t p_gpu_path_selected,
			uint32_t p_gpu_caster_count,
			const String &p_storage_path,
			const String &p_gpu_path_reason,
			uint32_t p_geometry_pending,
			uint64_t p_view_build_usec,
			uint64_t p_primary_view_usec,
			uint64_t p_reuse_view_usec,
			uint64_t p_gpu_setup_usec,
			uint64_t p_submit_usec,
			uint64_t p_cpu_usec);
	void set_draw_list_active(bool p_active);
	bool is_draw_list_active() const;

	DirectPathFrameCounters get_frame_snapshot() const;
};

#endif // DIRECT_PATH_STATISTICS_H
