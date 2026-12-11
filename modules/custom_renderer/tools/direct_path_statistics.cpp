/**************************************************************************/
/*  direct_path_statistics.cpp                                            */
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

#include "tools/direct_path_statistics.h"

#include "core/variant/variant.h"

Dictionary DirectPathFrameCounters::to_dictionary() const {
	Dictionary result;
	result["visible_surfaces"] = visible_surfaces;
	result["opaque_draws"] = opaque_draws;
	result["transparent_draws"] = transparent_draws;
	result["skinned_draws"] = skinned_draws;
	result["direct_fallback_draws"] = direct_fallback_draws;
	result["pipeline_binds"] = pipeline_binds;
	result["material_binds"] = material_binds;
	result["vertex_array_binds"] = vertex_array_binds;
	result["pipeline_cache_hits"] = pipeline_cache_hits;
	result["pipeline_cache_misses"] = pipeline_cache_misses;
	result["pipeline_creation_requests"] = pipeline_creation_requests;
	result["pipeline_creation_successes"] = pipeline_creation_successes;
	result["pipeline_creation_failures"] = pipeline_creation_failures;
	result["pipeline_failed_identity_reuses"] = pipeline_failed_identity_reuses;
	result["pipeline_cache_evictions"] = pipeline_cache_evictions;
	result["pipeline_draw_list_violations"] = pipeline_draw_list_violations;
	result["pipeline_cache_limit"] = pipeline_cache_limit;
	result["batching_frame_slot"] = batching_frame_slot;
	result["batching_instance_records"] = batching_instance_records;
	result["batching_material_records"] = batching_material_records;
	result["batching_instance_records_updated"] = batching_instance_records_updated;
	result["batching_material_records_updated"] = batching_material_records_updated;
	result["batching_instance_update_ranges"] = batching_instance_update_ranges;
	result["batching_material_update_ranges"] = batching_material_update_ranges;
	result["batching_invalid_indices"] = batching_invalid_indices;
	result["batching_stable_instance_keys"] = batching_stable_instance_keys;
	result["batching_stable_material_keys"] = batching_stable_material_keys;
	result["geometry_pool_pages"] = geometry_pool_pages;
	result["geometry_pool_ranges"] = geometry_pool_ranges;
	result["geometry_pool_range_reuses"] = geometry_pool_range_reuses;
	result["geometry_pool_conversion_fallbacks"] = geometry_pool_conversion_fallbacks;
	result["geometry_pool_surfaces"] = geometry_pool_surfaces;
	result["geometry_direct_fallback_surfaces"] = geometry_direct_fallback_surfaces;
	result["geometry_skinned_surfaces"] = geometry_skinned_surfaces;
	result["geometry_blend_shape_surfaces"] = geometry_blend_shape_surfaces;
	result["geometry_unsupported_layout_surfaces"] = geometry_unsupported_layout_surfaces;
	result["geometry_lod0_ranges"] = geometry_lod0_ranges;
	result["geometry_generated_lod_ranges"] = geometry_generated_lod_ranges;
	result["geometry_vertex_reserved_bytes"] = geometry_vertex_reserved_bytes;
	result["geometry_index_reserved_bytes"] = geometry_index_reserved_bytes;
	result["geometry_source_bytes"] = geometry_source_bytes;
	result["geometry_destination_bytes"] = geometry_destination_bytes;
	result["geometry_conversion_usec"] = geometry_conversion_usec;
	result["geometry_upload_usec"] = geometry_upload_usec;
	result["geometry_pending_conversions"] = geometry_pending_conversions;
	result["geometry_completed_conversions"] = geometry_completed_conversions;
	result["geometry_failed_conversions"] = geometry_failed_conversions;
	result["material_page_count"] = material_page_count;
	result["material_page_layers"] = material_page_layers;
	result["material_page_textures"] = material_page_textures;
	result["material_page_rejected_textures"] = material_page_rejected_textures;
	result["material_page_growths"] = material_page_growths;
	result["material_page_source_bytes"] = material_page_source_bytes;
	result["material_page_page_bytes"] = material_page_page_bytes;
	result["material_page_duplicate_bytes"] = material_page_duplicate_bytes;
	result["material_page_upload_usec"] = material_page_upload_usec;
	result["batch_pipeline_groups"] = batch_pipeline_groups;
	result["batch_eligible_surfaces"] = batch_eligible_surfaces;
	result["batch_indirect_commands"] = batch_indirect_commands;
	result["batch_indirect_submissions"] = batch_indirect_submissions;
	result["batch_degraded_submissions"] = batch_degraded_submissions;
	result["batch_command_range_errors"] = batch_command_range_errors;
	result["scene_registered_instances"] = scene_registered_instances;
	result["scene_registered_records"] = scene_registered_records;
	result["scene_drawn_records"] = scene_drawn_records;
	result["scene_group_count"] = scene_group_count;
	result["scene_registrations"] = scene_registrations;
	result["scene_overflows"] = scene_overflows;
	result["scene_cpu_frames"] = scene_cpu_frames;
	result["scene_gate_reason"] = scene_gate_reason;
	result["pipeline_pre_draw_wait_usec"] = pipeline_pre_draw_wait_usec;
	result["active_pipeline_cache_size"] = active_pipeline_cache_size;
	result["live_surface_variants"] = live_surface_variants;
	result["frame_graph_declare_usec"] = frame_graph_declare_usec;
	result["frame_graph_compile_usec"] = frame_graph_compile_usec;
	result["deferred_surfaces"] = deferred_surfaces;
	result["forward_pbr_surfaces"] = forward_pbr_surfaces;
	result["deferred_fallbacks"] = deferred_fallbacks;
	result["shadowed_lights"] = shadowed_lights;
	result["cluster_cells"] = cluster_cells;
	result["cluster_global_lights"] = cluster_global_lights;
	result["cluster_overflow"] = cluster_overflow;
	result["cluster_references"] = cluster_references;
	result["cluster_maximum_cell"] = cluster_maximum_cell;
	result["cluster_memory_bytes"] = cluster_memory_bytes;
	result["shadow_views"] = shadow_views;
	result["shadow_directional_views"] = shadow_directional_views;
	result["shadow_cube_views"] = shadow_cube_views;
	result["shadow_dual_paraboloid_views"] = shadow_dual_paraboloid_views;
	result["shadow_spot_views"] = shadow_spot_views;
	result["shadow_candidate_instances"] = shadow_candidate_instances;
	result["shadow_draw_surfaces"] = shadow_draw_surfaces;
	result["shadow_cpu_fallback_draws"] = shadow_cpu_fallback_draws;
	result["shadow_gpu_caster_fallbacks"] = shadow_gpu_caster_fallbacks;
	result["shadow_gpu_path_selected"] = shadow_gpu_path_selected;
	result["shadow_gpu_caster_count"] = shadow_gpu_caster_count;
	result["shadow_storage_path"] = shadow_storage_path;
	result["shadow_gpu_path_reason"] = shadow_gpu_path_reason;
	result["shadow_geometry_pending"] = shadow_geometry_pending;
	result["shadow_view_build_usec"] = shadow_view_build_usec;
	result["shadow_primary_view_usec"] = shadow_primary_view_usec;
	result["shadow_reuse_view_usec"] = shadow_reuse_view_usec;
	result["shadow_gpu_setup_usec"] = shadow_gpu_setup_usec;
	result["shadow_submit_usec"] = shadow_submit_usec;
	result["shadow_cpu_usec"] = shadow_cpu_usec;
	result["device_pipeline_cache_enabled"] = device_pipeline_cache_enabled;
	result["device_pipeline_cache_uuid"] = device_pipeline_cache_uuid;
	return result;
}

RendererStatistics &RendererStatistics::get_singleton() {
	static RendererStatistics statistics;
	return statistics;
}

void RendererStatistics::begin_frame() {
	draw_list_active = false;
	const bool device_cache_enabled = frame_counters.device_pipeline_cache_enabled;
	const String device_cache_uuid = frame_counters.device_pipeline_cache_uuid;
	const uint32_t cache_limit = frame_counters.pipeline_cache_limit;
	frame_counters = DirectPathFrameCounters();
	frame_counters.device_pipeline_cache_enabled = device_cache_enabled;
	frame_counters.device_pipeline_cache_uuid = device_cache_uuid;
	frame_counters.pipeline_cache_limit = cache_limit;
}

void RendererStatistics::set_visible_surfaces(uint32_t p_count) {
	frame_counters.visible_surfaces = p_count;
}

void RendererStatistics::set_skinned_draws(uint32_t p_count) {
	frame_counters.skinned_draws = p_count;
}

void RendererStatistics::record_opaque_draw(uint32_t p_count) {
	frame_counters.opaque_draws += p_count;
}

void RendererStatistics::record_transparent_draw() {
	frame_counters.transparent_draws++;
}

void RendererStatistics::record_pipeline_bind() {
	frame_counters.pipeline_binds++;
}

void RendererStatistics::record_material_bind() {
	frame_counters.material_binds++;
}

void RendererStatistics::record_vertex_array_bind() {
	frame_counters.vertex_array_binds++;
}

void RendererStatistics::record_direct_fallback_draw() {
	frame_counters.direct_fallback_draws++;
}

void RendererStatistics::record_pipeline_cache_hit() {
	frame_counters.pipeline_cache_hits++;
}

void RendererStatistics::record_pipeline_cache_miss() {
	frame_counters.pipeline_cache_misses++;
}

void RendererStatistics::record_pipeline_creation_request() {
	frame_counters.pipeline_creation_requests++;
}

void RendererStatistics::record_pipeline_creation_success() {
	frame_counters.pipeline_creation_successes++;
}

void RendererStatistics::record_pipeline_creation_failure() {
	frame_counters.pipeline_creation_failures++;
}

void RendererStatistics::record_pipeline_failed_identity_reuse() {
	frame_counters.pipeline_failed_identity_reuses++;
}

void RendererStatistics::record_pipeline_cache_evictions(uint32_t p_count) {
	frame_counters.pipeline_cache_evictions += p_count;
}

void RendererStatistics::record_pipeline_draw_list_violation() {
	frame_counters.pipeline_draw_list_violations++;
}

void RendererStatistics::record_pipeline_pre_draw_wait(uint64_t p_usec) {
	frame_counters.pipeline_pre_draw_wait_usec += p_usec;
}

void RendererStatistics::set_pipeline_cache_limit(uint32_t p_limit) {
	frame_counters.pipeline_cache_limit = p_limit;
}

void RendererStatistics::set_active_pipeline_cache_size(uint32_t p_size) {
	frame_counters.active_pipeline_cache_size = p_size;
}

void RendererStatistics::set_live_surface_variants(uint32_t p_size) {
	frame_counters.live_surface_variants = p_size;
}

void RendererStatistics::set_frame_graph_timings(uint64_t p_declare_usec, uint64_t p_compile_usec) {
	frame_counters.frame_graph_declare_usec = p_declare_usec;
	frame_counters.frame_graph_compile_usec = p_compile_usec;
}

void RendererStatistics::set_device_pipeline_cache_info(bool p_enabled, const String &p_uuid) {
	frame_counters.device_pipeline_cache_enabled = p_enabled;
	frame_counters.device_pipeline_cache_uuid = p_uuid;
}

void RendererStatistics::set_batching_storage_snapshot(
		uint32_t p_frame_slot,
		uint32_t p_instance_records,
		uint32_t p_material_records,
		uint32_t p_instance_records_updated,
		uint32_t p_material_records_updated,
		uint32_t p_instance_update_ranges,
		uint32_t p_material_update_ranges,
		uint32_t p_invalid_indices,
		uint32_t p_stable_instance_keys,
		uint32_t p_stable_material_keys) {
	frame_counters.batching_frame_slot = p_frame_slot;
	frame_counters.batching_instance_records = p_instance_records;
	frame_counters.batching_material_records = p_material_records;
	frame_counters.batching_instance_records_updated = p_instance_records_updated;
	frame_counters.batching_material_records_updated = p_material_records_updated;
	frame_counters.batching_instance_update_ranges = p_instance_update_ranges;
	frame_counters.batching_material_update_ranges = p_material_update_ranges;
	frame_counters.batching_invalid_indices = p_invalid_indices;
	frame_counters.batching_stable_instance_keys = p_stable_instance_keys;
	frame_counters.batching_stable_material_keys = p_stable_material_keys;
}

void RendererStatistics::set_geometry_pool_snapshot(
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
		uint32_t p_failed_conversions) {
	frame_counters.geometry_pool_pages = p_pages;
	frame_counters.geometry_pool_ranges = p_ranges;
	frame_counters.geometry_pool_range_reuses = p_range_reuses;
	frame_counters.geometry_pool_conversion_fallbacks = p_conversion_fallbacks;
	frame_counters.geometry_lod0_ranges = p_lod0_ranges;
	frame_counters.geometry_generated_lod_ranges = p_generated_lod_ranges;
	frame_counters.geometry_vertex_reserved_bytes = p_vertex_reserved_bytes;
	frame_counters.geometry_index_reserved_bytes = p_index_reserved_bytes;
	frame_counters.geometry_source_bytes = p_source_bytes;
	frame_counters.geometry_destination_bytes = p_destination_bytes;
	frame_counters.geometry_conversion_usec = p_conversion_usec;
	frame_counters.geometry_upload_usec = p_upload_usec;
	frame_counters.geometry_pending_conversions = p_pending_conversions;
	frame_counters.geometry_completed_conversions = p_completed_conversions;
	frame_counters.geometry_failed_conversions = p_failed_conversions;
}

void RendererStatistics::set_geometry_surface_counts(
		uint32_t p_pool_surfaces,
		uint32_t p_direct_fallback_surfaces,
		uint32_t p_skinned_surfaces,
		uint32_t p_blend_shape_surfaces,
		uint32_t p_unsupported_layout_surfaces) {
	frame_counters.geometry_pool_surfaces = p_pool_surfaces;
	frame_counters.geometry_direct_fallback_surfaces = p_direct_fallback_surfaces;
	frame_counters.geometry_skinned_surfaces = p_skinned_surfaces;
	frame_counters.geometry_blend_shape_surfaces = p_blend_shape_surfaces;
	frame_counters.geometry_unsupported_layout_surfaces = p_unsupported_layout_surfaces;
}

void RendererStatistics::set_material_page_snapshot(
		uint32_t p_pages,
		uint32_t p_layers,
		uint32_t p_textures,
		uint32_t p_rejected_textures,
		uint32_t p_page_growths,
		uint64_t p_source_bytes,
		uint64_t p_page_bytes,
		uint64_t p_duplicate_bytes,
		uint64_t p_upload_usec) {
	frame_counters.material_page_count = p_pages;
	frame_counters.material_page_layers = p_layers;
	frame_counters.material_page_textures = p_textures;
	frame_counters.material_page_rejected_textures = p_rejected_textures;
	frame_counters.material_page_growths = p_page_growths;
	frame_counters.material_page_source_bytes = p_source_bytes;
	frame_counters.material_page_page_bytes = p_page_bytes;
	frame_counters.material_page_duplicate_bytes = p_duplicate_bytes;
	frame_counters.material_page_upload_usec = p_upload_usec;
}

void RendererStatistics::set_scene_snapshot(
		uint32_t p_registered_instances,
		uint32_t p_registered_records,
		uint32_t p_drawn_records,
		uint32_t p_group_count,
		uint32_t p_registrations,
		uint32_t p_overflows,
		uint32_t p_cpu_frames,
		uint32_t p_gate_reason) {
	frame_counters.scene_registered_instances = p_registered_instances;
	frame_counters.scene_registered_records = p_registered_records;
	frame_counters.scene_drawn_records = p_drawn_records;
	frame_counters.scene_group_count = p_group_count;
	frame_counters.scene_registrations = p_registrations;
	frame_counters.scene_overflows = p_overflows;
	frame_counters.scene_cpu_frames = p_cpu_frames;
	frame_counters.scene_gate_reason = p_gate_reason;
}

void RendererStatistics::set_batch_snapshot(
		uint32_t p_pipeline_groups,
		uint32_t p_eligible_surfaces,
		uint32_t p_indirect_commands,
		uint32_t p_indirect_submissions,
		uint32_t p_degraded_submissions,
		uint32_t p_command_range_errors) {
	frame_counters.batch_pipeline_groups = p_pipeline_groups;
	frame_counters.batch_eligible_surfaces = p_eligible_surfaces;
	frame_counters.batch_indirect_commands = p_indirect_commands;
	frame_counters.batch_indirect_submissions = p_indirect_submissions;
	frame_counters.batch_degraded_submissions = p_degraded_submissions;
	frame_counters.batch_command_range_errors = p_command_range_errors;
}

void RendererStatistics::set_deferred_snapshot(
		uint32_t p_deferred_surfaces,
		uint32_t p_forward_pbr_surfaces,
		uint32_t p_deferred_fallbacks,
		uint32_t p_shadowed_lights,
		uint32_t p_cluster_cells,
		uint32_t p_cluster_global_lights,
		uint32_t p_cluster_overflow,
		uint32_t p_cluster_references,
		uint32_t p_cluster_maximum_cell,
		uint64_t p_cluster_memory_bytes) {
	frame_counters.deferred_surfaces = p_deferred_surfaces;
	frame_counters.forward_pbr_surfaces = p_forward_pbr_surfaces;
	frame_counters.deferred_fallbacks = p_deferred_fallbacks;
	frame_counters.shadowed_lights = p_shadowed_lights;
	frame_counters.cluster_cells = p_cluster_cells;
	frame_counters.cluster_global_lights = p_cluster_global_lights;
	frame_counters.cluster_overflow = p_cluster_overflow;
	frame_counters.cluster_references = p_cluster_references;
	frame_counters.cluster_maximum_cell = p_cluster_maximum_cell;
	frame_counters.cluster_memory_bytes = p_cluster_memory_bytes;
}

void RendererStatistics::set_shadow_snapshot(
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
		uint64_t p_cpu_usec) {
	frame_counters.shadow_views = p_views;
	frame_counters.shadow_directional_views = p_directional_views;
	frame_counters.shadow_cube_views = p_cube_views;
	frame_counters.shadow_dual_paraboloid_views = p_dual_paraboloid_views;
	frame_counters.shadow_spot_views = p_spot_views;
	frame_counters.shadow_candidate_instances = p_candidate_instances;
	frame_counters.shadow_draw_surfaces = p_draw_surfaces;
	frame_counters.shadow_cpu_fallback_draws = p_cpu_fallback_draws;
	frame_counters.shadow_gpu_caster_fallbacks = p_gpu_caster_fallbacks;
	frame_counters.shadow_gpu_path_selected = p_gpu_path_selected;
	frame_counters.shadow_gpu_caster_count = p_gpu_caster_count;
	frame_counters.shadow_storage_path = p_storage_path;
	frame_counters.shadow_gpu_path_reason = p_gpu_path_reason;
	frame_counters.shadow_geometry_pending = p_geometry_pending;
	frame_counters.shadow_view_build_usec = p_view_build_usec;
	frame_counters.shadow_primary_view_usec = p_primary_view_usec;
	frame_counters.shadow_reuse_view_usec = p_reuse_view_usec;
	frame_counters.shadow_gpu_setup_usec = p_gpu_setup_usec;
	frame_counters.shadow_submit_usec = p_submit_usec;
	frame_counters.shadow_cpu_usec = p_cpu_usec;
}

void RendererStatistics::set_draw_list_active(bool p_active) {
	draw_list_active = p_active;
}

bool RendererStatistics::is_draw_list_active() const {
	return draw_list_active;
}

DirectPathFrameCounters RendererStatistics::get_frame_snapshot() const {
	return frame_counters;
}
