/**************************************************************************/
/*  batching_geometry_pool.h                                              */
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

#ifndef BATCHING_GEOMETRY_POOL_H
#define BATCHING_GEOMETRY_POOL_H

#include "core/object/worker_thread_pool.h"
#include "core/templates/hash_map.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "core/variant/dictionary.h"
#include "gpu/gpu_batching_abi.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_types.h"

class BatchingGeometryPool {
public:
	static constexpr uint32_t INVALID_PAGE = UINT32_MAX;
	static constexpr uint32_t VERTEX_STRIDE = GPUBatching::CANONICAL_VERTEX_STRIDE;
	static constexpr uint32_t VERTEX_LAYOUT_VERSION = 2;
	// Releases are published in a bounded window. A consumer that falls behind
	// the window has to treat every cached range as released.
	static constexpr uint32_t MAX_RECENT_RELEASES = 4096;

	// One entry per range the pool released. A consumer that keeps state derived
	// from a pooled range uses it to learn that the range is gone.
	struct ReleasedRange {
		uint64_t mesh_id = 0;
		uint32_t surface = 0;
	};

	struct Allocation {
		uint32_t page = INVALID_PAGE;
		GPUBatching::GeometryRange range;
		uint32_t source_lod_count = 0;
		RID index_array;
	};

	// What a surface resolved to the last time it was drawn: the arrays, the
	// format, the range inside a page and the revisions it was built from. It is
	// the pool's cache, because everything it holds comes from a pool allocation,
	// and it lives beside the pages so that the two are released together.
	struct SurfaceInputs {
		RID mesh;
		RID material;
		RID vertex_array;
		RID index_array;
		RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
		GPUBatching::GeometryRange geometry_range;
		uint64_t structure_revision = 0;
		uint64_t surface_generation = 0;
		uint32_t vertex_count = 0;
		uint32_t geometry_page = UINT32_MAX;
		// The frame the surface was last drawn on, which is what the prune reads.
		uint32_t last_used_frame = 0;
		bool pooled_geometry = false;
	};

	struct Stats {
		uint32_t page_count = 0;
		uint32_t active_ranges = 0;
		uint32_t reusable_ranges = 0;
		uint32_t invalidated_ranges = 0;
		uint32_t range_reuses = 0;
		uint32_t shared_instance_reuses = 0;
		uint32_t conversion_fallbacks = 0;
		uint32_t lod0_ranges = 0;
		uint32_t generated_lod_ranges = 0;
		uint64_t vertex_reserved_bytes = 0;
		uint64_t index_reserved_bytes = 0;
		uint64_t source_bytes = 0;
		uint64_t destination_bytes = 0;
		uint64_t conversion_usec = 0;
		uint64_t upload_usec = 0;
		uint32_t pending_conversions = 0;
		uint32_t completed_conversions = 0;
		uint32_t failed_conversions = 0;
	};

private:
	struct SurfaceKey {
		uint64_t mesh_id = 0;
		uint64_t mesh_revision = 0;
		uint32_t surface_index = 0;

		bool operator==(const SurfaceKey &p_other) const {
			return mesh_id == p_other.mesh_id &&
					mesh_revision == p_other.mesh_revision &&
					surface_index == p_other.surface_index;
		}

		static uint32_t hash(const SurfaceKey &p_key) {
			uint64_t hash = p_key.mesh_id;
			hash ^= p_key.mesh_revision * 0xD6E8FEB86659FD93ULL;
			hash ^= uint64_t(p_key.surface_index) * 0x9E3779B97F4A7C15ULL;
			hash ^= hash >> 33;
			return uint32_t(hash);
		}
	};

	struct FreeSpan {
		uint32_t offset = 0;
		uint32_t size = 0;
		uint64_t reusable_frame = 0;
	};

	struct Page {
		RID vertex_buffer;
		RID index_buffer;
		RID vertex_array;
		RID index_array;
		uint32_t vertex_capacity = 0;
		uint32_t index_capacity = 0;
		uint32_t vertex_used = 0;
		uint32_t index_used = 0;
		Vector<FreeSpan> vertex_free;
		Vector<FreeSpan> index_free;
	};

	struct Entry {
		uint64_t generation = 0;
		Allocation allocation;
		RID index_array;
		uint32_t unused_frames = 0;
		uint64_t source_bytes = 0;
		uint64_t destination_bytes = 0;
		uint64_t last_used_frame = UINT64_MAX;
		bool generated_lod = false;
	};

	struct ConversionJob {
		SurfaceKey key;
		RID mesh;
		uint64_t mesh_revision = 0;
		uint32_t surface_index = 0;
		uint64_t generation = 0;
		uint32_t page = INVALID_PAGE;
		uint32_t vertex_offset = 0;
		uint32_t index_offset = 0;
		uint32_t vertex_count = 0;
		uint32_t index_count = 0;
		uint32_t index_stride = 0;
		bool synthesize_indices = false;
		RenderingServerTypes::SurfaceData surface_data;
		Vector<uint8_t> canonical_vertices;
		Vector<uint8_t> canonical_indices;
		WorkerThreadPool::TaskID task_id = WorkerThreadPool::INVALID_TASK_ID;
		uint64_t conversion_usec = 0;
		String error;
		bool success = false;

		static void run(void *p_userdata);
	};

	Vector<Page> pages;
	HashMap<SurfaceKey, Entry, SurfaceKey> entries;
	HashMap<SurfaceKey, ConversionJob *, SurfaceKey> conversion_jobs;
	// Keyed by the caller's surface identity, which is what the caller can name
	// before the pool has an entry for the surface.
	HashMap<uint64_t, SurfaceInputs> surface_inputs;
	HashMap<String, uint32_t> fallback_reasons;
	Vector<RID> retired_index_arrays;
	Vector<uint64_t> retired_index_array_frames;
	Vector<ReleasedRange> recent_releases;
	uint64_t release_serial = 0;
	uint64_t recent_release_first_serial = 0;
	uint32_t initial_vertex_page_bytes = 4 * 1024 * 1024;
	uint32_t initial_index_page_bytes = 4 * 1024 * 1024;
	uint32_t retention_frames = UINT32_MAX;
	uint32_t max_conversion_jobs = 64;
	// The completion budget keeps the frame time stable by trickling the
	// conversions in. At startup the whole scene is queued, and the same budget
	// stretches the warm-up over hundreds of frames. A wider budget for the first
	// frames of a session costs a few milliseconds per frame and finishes the
	// warm-up much sooner.
	uint64_t conversion_completion_budget_usec = 500;
	uint32_t warmup_frames = 240;
	uint32_t warmup_max_conversion_jobs = 128;
	uint64_t warmup_completion_budget_usec = 4000;
	uint64_t vertex_byte_budget = GPUBatching::Budgets::GEOMETRY_VERTEX_BYTE_BUDGET;
	uint64_t index_byte_budget = GPUBatching::Budgets::GEOMETRY_INDEX_BYTE_BUDGET;
	uint64_t current_frame = 0;
	uint64_t frame_serial = 0;
	uint64_t canonical_vertex_format = UINT64_MAX;
	Stats stats;
	bool resources_ok = true;

	uint32_t _create_page(uint32_t p_vertex_bytes, uint32_t p_index_bytes, String &r_error);
	bool _allocate_in_page(uint32_t p_page, uint32_t p_vertex_bytes, uint32_t p_index_bytes,
			uint32_t &r_vertex_offset, uint32_t &r_index_offset);
	void _release_range(const Allocation &p_allocation, uint64_t p_reusable_frame, RID p_index_array, bool p_was_active,
			uint64_t p_source_bytes = 0, uint64_t p_destination_bytes = 0, bool p_generated_lod = false);
	void _free_ready_retired_arrays();
	void _mark_fallback(const String &p_reason);
	void _publish_release(uint64_t p_mesh_id, uint32_t p_surface);
	bool _enqueue_conversion(const SurfaceKey &p_key, RID p_mesh, uint64_t p_mesh_revision, uint32_t p_surface, uint64_t p_generation,
			const RenderingServerTypes::SurfaceData &p_surface_data, uint32_t p_index_stride, bool p_synthesize_indices, String &r_reason);
	bool _finalize_conversion(ConversionJob *p_job);
	void _poll_completed_conversions();

public:
	BatchingGeometryPool();
	~BatchingGeometryPool();

	void frame_begin();
	void frame_end();
	bool ensure_surface(RID p_mesh, uint32_t p_surface, Allocation &r_allocation, String &r_reason);
	void record_fallback(const String &p_reason);
	void invalidate_mesh(RID p_mesh);
	void invalidate_surface(RID p_mesh, uint32_t p_surface);
	void release();

	// The per surface cache of what the pool handed out last time. A hit is only a
	// hit when the caller's own revisions still match, so the caller checks them.
	SurfaceInputs *find_surface(uint64_t p_key);
	void store_surface(uint64_t p_key, const SurfaceInputs &p_inputs);
	// Drops the entries nobody drew for p_retention frames.
	void prune_surfaces(uint32_t p_current_frame, uint32_t p_retention);
	void clear_surfaces();

	bool storage_geometry = false;
	RID get_page_vertices(uint32_t p_page) const { return pages[p_page].vertex_buffer; }
	RID get_page_indices(uint32_t p_page) const { return pages[p_page].index_buffer; }
	RID get_page_vertex_array(uint32_t p_page) const;
	RID get_page_index_array(uint32_t p_page) const;
	RID get_allocation_index_array(const Allocation &p_allocation) const;
	uint64_t get_canonical_vertex_format() const;
	uint32_t get_max_conversion_jobs() const { return max_conversion_jobs; }
	uint32_t get_page_count() const { return pages.size(); }
	uint32_t get_retention_frames() const { return retention_frames; }
	uint64_t get_release_serial() const { return release_serial; }
	uint64_t get_recent_release_first_serial() const { return recent_release_first_serial; }
	const Vector<ReleasedRange> &get_recent_releases() const { return recent_releases; }
	Stats get_stats() const;
	String get_fallback_summary() const;
	Dictionary get_diagnostics() const;

	static bool can_batch_static_surface(RID p_mesh, bool p_skinned, String &r_reason);
	static bool run_self_test(String &r_error);
};

#endif // BATCHING_GEOMETRY_POOL_H
