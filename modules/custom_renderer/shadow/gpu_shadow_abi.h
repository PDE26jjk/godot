/**************************************************************************/
/*  gpu_shadow_abi.h                                                      */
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

#ifndef GPU_SHADOW_ABI_H
#define GPU_SHADOW_ABI_H

#include <cstddef>
#include <cstdint>

namespace GPUShadow {

constexpr uint32_t ABI_VERSION = 1;

enum class ViewType : uint32_t {
	DIRECTIONAL_CASCADE,
	OMNI_CUBE,
	OMNI_DUAL_PARABOLOID,
	SPOT,
};

enum class CasterPath : uint32_t {
	CPU,
	GPU,
};

enum CasterFlags : uint32_t {
	CASTER_FLAG_INDEXED = 1U << 0,
	CASTER_FLAG_DOUBLE_SIDED = 1U << 1,
	CASTER_FLAG_REVERSE_CULL = 1U << 2,
	CASTER_FLAG_ALPHA_SCISSOR = 1U << 3,
	CASTER_FLAG_MESH_INSTANCE = 1U << 4,
	CASTER_FLAG_VISIBLE = 1U << 5,
};

enum BatchFlags : uint32_t {
	BATCH_FLAG_HAS_CPU_FALLBACK = 1U << 0,
	BATCH_FLAG_HAS_GPU_CASTERS = 1U << 1,
	BATCH_FLAG_STATIC_CACHE = 1U << 2,
};

struct alignas(16) CasterRecord {
	float transform[12];
	float bounds_center[4];
	float bounds_extent[4];
	uint32_t layer_mask;
	uint32_t caster_mask;
	uint32_t surface_index;
	uint32_t geometry_page;
	uint32_t first_index;
	uint32_t index_count;
	uint32_t primitive;
	uint32_t index_format;
	uint32_t pipeline_class;
	uint32_t cull_mode;
	uint32_t flags;
	uint32_t object_id;
	uint32_t record_index;
	uint32_t transform_revision;
	uint32_t visibility_revision;
	uint32_t mask_revision;
	uint32_t light_revision;
	uint32_t mesh_revision;
	uint32_t surface_revision;
	uint32_t material_revision;
	uint32_t geometry_revision;
	uint32_t pipeline_revision;
	uint32_t padding;
};

struct alignas(16) ViewRecord {
	float world_to_light[16];
	float planes[6][4];
	float range;
	uint32_t type;
	uint32_t cascade_or_face;
	uint32_t caster_mask;
	uint32_t receiver_mask;
	uint32_t flags;
	uint32_t max_draw_count;
	uint64_t scene_revision;
	uint64_t view_revision;
};

using CompactIndex = uint32_t;
using DrawCount = uint32_t;

struct alignas(4) IndirectIndexedCommand {
	uint32_t index_count;
	uint32_t instance_count;
	uint32_t first_index;
	int32_t vertex_offset;
	uint32_t first_instance;
};

struct alignas(16) BatchRange {
	uint32_t command_offset;
	uint32_t command_count;
	uint32_t compact_offset;
	uint32_t compact_count;
	uint32_t pipeline_class;
	uint32_t path;
	uint32_t flags;
	uint32_t padding;
};

struct CasterRevisions {
	uint32_t transform = 0;
	uint32_t visibility = 0;
	uint32_t mask = 0;
	uint32_t light = 0;
	uint32_t mesh = 0;
	uint32_t surface = 0;
	uint32_t material = 0;
	uint32_t geometry = 0;
	uint32_t pipeline = 0;

	bool operator==(const CasterRevisions &p_other) const {
		return transform == p_other.transform &&
				visibility == p_other.visibility &&
				mask == p_other.mask &&
				light == p_other.light &&
				mesh == p_other.mesh &&
				surface == p_other.surface &&
				material == p_other.material &&
				geometry == p_other.geometry &&
				pipeline == p_other.pipeline;
	}
};

inline CasterRevisions get_caster_revisions(const CasterRecord &p_record) {
	CasterRevisions revisions;
	revisions.transform = p_record.transform_revision;
	revisions.visibility = p_record.visibility_revision;
	revisions.mask = p_record.mask_revision;
	revisions.light = p_record.light_revision;
	revisions.mesh = p_record.mesh_revision;
	revisions.surface = p_record.surface_revision;
	revisions.material = p_record.material_revision;
	revisions.geometry = p_record.geometry_revision;
	revisions.pipeline = p_record.pipeline_revision;
	return revisions;
}

namespace Budgets {

constexpr uint64_t CULLING_WORKING_SET_BYTES = 128ULL * 1024ULL * 1024ULL;
constexpr uint64_t DIRECTIONAL_TARGET_BUDGET_BYTES = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t POSITIONAL_TARGET_BUDGET_BYTES = 256ULL * 1024ULL * 1024ULL;
constexpr uint32_t MAX_DIRECTIONAL_CASCADES = 4;
constexpr uint32_t OMNI_CUBE_FACE_COUNT = 6;
constexpr uint32_t MAX_SHADOWED_POSITIONAL_LIGHTS = 32;

} // namespace Budgets

struct MemoryUsage {
	uint64_t caster_records = 0;
	uint64_t view_records = 0;
	uint64_t commands = 0;
	uint64_t compact_indices = 0;
	uint64_t counts = 0;
	uint64_t total = 0;
};

constexpr MemoryUsage get_full_capacity_memory_usage(uint32_t p_caster_count, uint32_t p_view_count) {
	MemoryUsage usage;
	usage.caster_records = uint64_t(p_caster_count) * sizeof(CasterRecord);
	usage.view_records = uint64_t(p_view_count) * sizeof(ViewRecord);
	usage.commands = uint64_t(p_caster_count) * uint64_t(p_view_count) * sizeof(IndirectIndexedCommand);
	usage.compact_indices = uint64_t(p_caster_count) * uint64_t(p_view_count) * sizeof(CompactIndex);
	usage.counts = uint64_t(p_view_count) * sizeof(DrawCount);
	usage.total = usage.caster_records + usage.view_records + usage.commands +
			usage.compact_indices + usage.counts;
	return usage;
}

constexpr bool fits_full_capacity_budget(uint32_t p_caster_count, uint32_t p_view_count) {
	return get_full_capacity_memory_usage(p_caster_count, p_view_count).total <=
			Budgets::CULLING_WORKING_SET_BYTES;
}

static_assert(sizeof(CasterRecord) == 176);
static_assert(alignof(CasterRecord) == 16);
static_assert(offsetof(CasterRecord, bounds_center) == 48);
static_assert(offsetof(CasterRecord, layer_mask) == 80);
static_assert(offsetof(CasterRecord, flags) == 120);
static_assert(offsetof(CasterRecord, transform_revision) == 132);
static_assert(offsetof(CasterRecord, pipeline_revision) == 164);

static_assert(sizeof(ViewRecord) == 208);
static_assert(alignof(ViewRecord) == 16);
static_assert(offsetof(ViewRecord, planes) == 64);
static_assert(offsetof(ViewRecord, range) == 160);
static_assert(offsetof(ViewRecord, type) == 164);
static_assert(offsetof(ViewRecord, scene_revision) == 192);

static_assert(sizeof(IndirectIndexedCommand) == 20);
static_assert(alignof(IndirectIndexedCommand) == 4);
static_assert(offsetof(IndirectIndexedCommand, first_instance) == 16);

static_assert(sizeof(BatchRange) == 32);
static_assert(alignof(BatchRange) == 16);
static_assert(offsetof(BatchRange, pipeline_class) == 16);
static_assert(offsetof(BatchRange, flags) == 24);

static_assert(fits_full_capacity_budget(12000, 196));
static_assert(!fits_full_capacity_budget(12000, 4096));

} // namespace GPUShadow

#endif // GPU_SHADOW_ABI_H
