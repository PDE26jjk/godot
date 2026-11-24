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
	result["active_pipeline_cache_size"] = active_pipeline_cache_size;
	return result;
}

DirectPathStatistics &DirectPathStatistics::get_singleton() {
	static DirectPathStatistics statistics;
	return statistics;
}

void DirectPathStatistics::begin_frame() {
	frame_counters = DirectPathFrameCounters();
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

void DirectPathStatistics::set_active_pipeline_cache_size(uint32_t p_size) {
	frame_counters.active_pipeline_cache_size = p_size;
}

DirectPathFrameCounters DirectPathStatistics::get_frame_snapshot() const {
	return frame_counters;
}
