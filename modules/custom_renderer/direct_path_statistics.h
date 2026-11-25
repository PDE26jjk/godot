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
	uint64_t pipeline_pre_draw_wait_usec = 0;
	uint32_t active_pipeline_cache_size = 0;
	bool device_pipeline_cache_enabled = false;
	String device_pipeline_cache_uuid;

	Dictionary to_dictionary() const;
};

class DirectPathStatistics {
	DirectPathFrameCounters frame_counters;
	bool draw_list_active = false;

public:
	static DirectPathStatistics &get_singleton();

	void begin_frame();
	void set_visible_surfaces(uint32_t p_count);
	void set_skinned_draws(uint32_t p_count);
	void record_opaque_draw();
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
	void set_device_pipeline_cache_info(bool p_enabled, const String &p_uuid);
	void set_draw_list_active(bool p_active);
	bool is_draw_list_active() const;

	DirectPathFrameCounters get_frame_snapshot() const;
};

#endif // DIRECT_PATH_STATISTICS_H
