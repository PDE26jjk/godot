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

#include "direct_path_statistics.h"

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
	result["pipeline_pre_draw_wait_usec"] = pipeline_pre_draw_wait_usec;
	result["active_pipeline_cache_size"] = active_pipeline_cache_size;
	result["device_pipeline_cache_enabled"] = device_pipeline_cache_enabled;
	result["device_pipeline_cache_uuid"] = device_pipeline_cache_uuid;
	return result;
}

DirectPathStatistics &DirectPathStatistics::get_singleton() {
	static DirectPathStatistics statistics;
	return statistics;
}

void DirectPathStatistics::begin_frame() {
	draw_list_active = false;
	const bool device_cache_enabled = frame_counters.device_pipeline_cache_enabled;
	const String device_cache_uuid = frame_counters.device_pipeline_cache_uuid;
	const uint32_t cache_limit = frame_counters.pipeline_cache_limit;
	frame_counters = DirectPathFrameCounters();
	frame_counters.device_pipeline_cache_enabled = device_cache_enabled;
	frame_counters.device_pipeline_cache_uuid = device_cache_uuid;
	frame_counters.pipeline_cache_limit = cache_limit;
}

void DirectPathStatistics::set_visible_surfaces(uint32_t p_count) {
	frame_counters.visible_surfaces = p_count;
}

void DirectPathStatistics::set_skinned_draws(uint32_t p_count) {
	frame_counters.skinned_draws = p_count;
}

void DirectPathStatistics::record_opaque_draw() {
	frame_counters.opaque_draws++;
}

void DirectPathStatistics::record_transparent_draw() {
	frame_counters.transparent_draws++;
}

void DirectPathStatistics::record_pipeline_bind() {
	frame_counters.pipeline_binds++;
}

void DirectPathStatistics::record_material_bind() {
	frame_counters.material_binds++;
}

void DirectPathStatistics::record_vertex_array_bind() {
	frame_counters.vertex_array_binds++;
}

void DirectPathStatistics::record_direct_fallback_draw() {
	frame_counters.direct_fallback_draws++;
}

void DirectPathStatistics::record_pipeline_cache_hit() {
	frame_counters.pipeline_cache_hits++;
}

void DirectPathStatistics::record_pipeline_cache_miss() {
	frame_counters.pipeline_cache_misses++;
}

void DirectPathStatistics::record_pipeline_creation_request() {
	frame_counters.pipeline_creation_requests++;
}

void DirectPathStatistics::record_pipeline_creation_success() {
	frame_counters.pipeline_creation_successes++;
}

void DirectPathStatistics::record_pipeline_creation_failure() {
	frame_counters.pipeline_creation_failures++;
}

void DirectPathStatistics::record_pipeline_failed_identity_reuse() {
	frame_counters.pipeline_failed_identity_reuses++;
}

void DirectPathStatistics::record_pipeline_cache_evictions(uint32_t p_count) {
	frame_counters.pipeline_cache_evictions += p_count;
}

void DirectPathStatistics::record_pipeline_draw_list_violation() {
	frame_counters.pipeline_draw_list_violations++;
}

void DirectPathStatistics::record_pipeline_pre_draw_wait(uint64_t p_usec) {
	frame_counters.pipeline_pre_draw_wait_usec += p_usec;
}

void DirectPathStatistics::set_pipeline_cache_limit(uint32_t p_limit) {
	frame_counters.pipeline_cache_limit = p_limit;
}

void DirectPathStatistics::set_active_pipeline_cache_size(uint32_t p_size) {
	frame_counters.active_pipeline_cache_size = p_size;
}

void DirectPathStatistics::set_device_pipeline_cache_info(bool p_enabled, const String &p_uuid) {
	frame_counters.device_pipeline_cache_enabled = p_enabled;
	frame_counters.device_pipeline_cache_uuid = p_uuid;
}

void DirectPathStatistics::set_draw_list_active(bool p_active) {
	draw_list_active = p_active;
}

bool DirectPathStatistics::is_draw_list_active() const {
	return draw_list_active;
}

DirectPathFrameCounters DirectPathStatistics::get_frame_snapshot() const {
	return frame_counters;
}
