/**************************************************************************/
/*  clustered_shading_strategy_statistics.cpp                                         */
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

#include "frame/clustered_shading_strategy.h"
#include "frame/clustered_shading_strategy_internal.h"

#include "shaders/clustered_deferred_shaders.h"
#include "core/custom_geometry_instance.h"
#include "frame/custom_renderer_profiling.h"
#include "tools/direct_path_statistics.h"
#include "shaders/forward_pbr_shaders.h"
#include "gpu/gpu_scene_culling.h"
#include "shaders/surface_fallback.glsl.gen.h"
#include "shaders/surface_batched.glsl.gen.h"
#include "shaders/surface_material_page.glsl.gen.h"

#include "core/config/engine.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "core/templates/hash_set.h"
#include "core/templates/hashfuncs.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device_binds.h"
#include "servers/rendering/rendering_server_globals.h"


void ClusteredShadingStrategy::_publish_batching_statistics() const {
	if (!gpu_storage) {
		return;
	}
	const BatchingGPUStorage::Snapshot snapshot = gpu_storage->get_snapshot();
	RendererStatistics::get_singleton().set_batching_storage_snapshot(
			snapshot.frame_slot,
			snapshot.instance_record_count,
			snapshot.material_record_count,
			snapshot.instance_records_updated,
			snapshot.material_records_updated,
			snapshot.instance_update_ranges,
			snapshot.material_update_ranges,
			snapshot.invalid_instance_indices + snapshot.invalid_material_indices,
			snapshot.stable_instance_keys,
			snapshot.stable_material_keys);
}

void ClusteredShadingStrategy::_publish_geometry_statistics() const {
	if (!geometry_pool) {
		return;
	}
	const BatchingGeometryPool::Stats stats = geometry_pool->get_stats();
	RendererStatistics::get_singleton().set_geometry_pool_snapshot(
			stats.page_count,
			stats.active_ranges,
			stats.range_reuses,
			stats.conversion_fallbacks,
			stats.lod0_ranges,
			stats.generated_lod_ranges,
			stats.vertex_reserved_bytes,
			stats.index_reserved_bytes,
			stats.source_bytes,
			stats.destination_bytes,
			stats.conversion_usec,
			stats.upload_usec,
			stats.pending_conversions,
			stats.completed_conversions,
			stats.failed_conversions);
}

void ClusteredShadingStrategy::_publish_material_page_statistics() const {
	if (!material_page_pool) {
		return;
	}
	const BatchingMaterialPagePool::Stats stats = material_page_pool->get_stats();
	RendererStatistics::get_singleton().set_material_page_snapshot(
			stats.page_count,
			stats.material_layers,
			stats.texture_count,
			stats.rejected_textures,
			stats.page_growths,
			stats.source_bytes,
			stats.page_bytes,
			stats.duplicate_bytes,
			stats.upload_usec);
}

uint32_t ClusteredShadingStrategy::_get_material_id(RID p_material) const {
	if (p_material.is_null()) {
		return 0;
	}
	return hash_murmur3_one_64(p_material.get_id());
}

uint32_t ClusteredShadingStrategy::_get_object_id(const CustomGeometryInstance *p_instance) const {
	if (!p_instance) {
		return 0;
	}
	return hash_murmur3_one_64(uint64_t(reinterpret_cast<uintptr_t>(p_instance)));
}

uint32_t ClusteredShadingStrategy::get_surface_pass_index(
		const RenderDataRD *p_render_data,
		const CustomGeometryInstance *p_instance,
		uint32_t p_surface_index) const {
	if (!force_order_split) {
		return 0;
	}
	return (_get_object_id(p_instance) + p_surface_index) & 1;
}

int32_t ClusteredShadingStrategy::get_surface_order_priority(
		const RenderDataRD *p_render_data,
		const CustomGeometryInstance *p_instance,
		uint32_t p_surface_index) const {
	if (!force_order_split) {
		return 0;
	}
	return int32_t((_get_object_id(p_instance) >> 1) & 1);
}
