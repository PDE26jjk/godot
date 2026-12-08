/**************************************************************************/
/*  gpu_batching_abi.h                                                    */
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

#ifndef GPU_BATCHING_ABI_H
#define GPU_BATCHING_ABI_H

#include <cstddef>
#include <cstdint>

namespace GPUBatching {

constexpr uint32_t ABI_VERSION = 4;

constexpr uint32_t CANONICAL_VERTEX_STRIDE = 32;

enum InstanceFlags : uint32_t {
	INSTANCE_FLAG_OPAQUE = 1U << 0,
};

enum MaterialFlags : uint32_t {
	MATERIAL_FLAG_HAS_ALBEDO_TEXTURE = 1U << 0,
	MATERIAL_FLAG_HAS_NORMAL_TEXTURE = 1U << 1,
	MATERIAL_FLAG_DOUBLE_SIDED = 1U << 2,
	MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE = 1U << 3,
	MATERIAL_FLAG_HAS_METALLIC_TEXTURE = 1U << 4,
	MATERIAL_FLAG_HAS_AO_TEXTURE = 1U << 5,
	MATERIAL_FLAG_HAS_EMISSION_TEXTURE = 1U << 6,
	MATERIAL_FLAG_EMISSION_OP_MULTIPLY = 1U << 25,
	MATERIAL_METALLIC_CHANNEL_SHIFT = 8,
	MATERIAL_ROUGHNESS_CHANNEL_SHIFT = 11,
	MATERIAL_AO_CHANNEL_SHIFT = 14,
	MATERIAL_CHANNEL_MASK = 0x7U,
};

enum MaterialTextureChannel : uint32_t {
	MATERIAL_TEXTURE_ALBEDO = 0,
	MATERIAL_TEXTURE_NORMAL = 1,
	MATERIAL_TEXTURE_ROUGHNESS = 2,
	MATERIAL_TEXTURE_METALLIC = 3,
	MATERIAL_TEXTURE_AO = 4,
	MATERIAL_TEXTURE_EMISSION = 5,
	MATERIAL_TEXTURE_CHANNEL_COUNT = 6,
	MATERIAL_TEXTURE_PLACEMENTS_PER_WORD = 3,
	MATERIAL_TEXTURE_PLACEMENT_BITS = 9,
	MATERIAL_TEXTURE_PLACEMENT_MASK = (1U << MATERIAL_TEXTURE_PLACEMENT_BITS) - 1U,
	MATERIAL_TEXTURE_PAGE_MASK = 0x0FU,
	MATERIAL_TEXTURE_LAYER_SHIFT = 4U,
};

struct alignas(16) InstanceRecord {
	float transform[12];
	uint32_t material_index;
	uint32_t object_id;
	uint32_t flags;
	uint32_t padding;
};

struct alignas(16) MaterialRecord {
	float albedo[4];
	float emission[4]; // RGB: emission, alpha: material specular.
	uint32_t texture_placements_low;
	uint32_t texture_placements_high;
	uint32_t flags;
	float roughness;
	float metallic;
	float ao;
	float alpha_scissor_threshold;
	uint32_t padding;
	float uv1_scale[4];
	float uv1_offset[4];
};

struct alignas(16) GeometryRange {
	uint32_t vertex_offset;
	uint32_t vertex_count;
	uint32_t first_index;
	uint32_t index_count;
};

struct alignas(4) IndirectIndexedCommand {
	uint32_t index_count;
	uint32_t instance_count;
	uint32_t first_index;
	int32_t vertex_offset;
	uint32_t first_instance;
};

namespace Budgets {

constexpr uint64_t MATERIAL_AGGREGATE_BYTE_BUDGET = 1536ULL * 1024ULL * 1024ULL;
constexpr uint64_t MATERIAL_ALBEDO_BYTE_BUDGET = 512ULL * 1024ULL * 1024ULL;
constexpr uint64_t MATERIAL_NORMAL_BYTE_BUDGET = 768ULL * 1024ULL * 1024ULL;
constexpr uint64_t MATERIAL_PBR_BYTE_BUDGET = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t MATERIAL_EMISSION_BYTE_BUDGET = 192ULL * 1024ULL * 1024ULL;
constexpr uint64_t GEOMETRY_VERTEX_BYTE_BUDGET = 256ULL * 1024ULL * 1024ULL;
constexpr uint64_t GEOMETRY_INDEX_BYTE_BUDGET = 128ULL * 1024ULL * 1024ULL;
constexpr uint32_t MAX_MATERIAL_PAGES = 16;
constexpr uint32_t FRAMES_IN_FLIGHT = 2;

static_assert(MATERIAL_ALBEDO_BYTE_BUDGET +
				MATERIAL_NORMAL_BYTE_BUDGET +
				MATERIAL_PBR_BYTE_BUDGET +
				MATERIAL_EMISSION_BYTE_BUDGET ==
		MATERIAL_AGGREGATE_BYTE_BUDGET);

} // namespace Budgets

static_assert(sizeof(InstanceRecord) == 64);
static_assert(alignof(InstanceRecord) == 16);
static_assert(offsetof(InstanceRecord, material_index) == 48);
static_assert(offsetof(InstanceRecord, padding) == 60);

static_assert(sizeof(MaterialRecord) == 96);
static_assert(alignof(MaterialRecord) == 16);
static_assert(offsetof(MaterialRecord, texture_placements_low) == 32);
static_assert(offsetof(MaterialRecord, texture_placements_high) == 36);
static_assert(offsetof(MaterialRecord, flags) == 40);
static_assert(offsetof(MaterialRecord, roughness) == 44);
static_assert(offsetof(MaterialRecord, alpha_scissor_threshold) == 56);
static_assert(offsetof(MaterialRecord, uv1_scale) == 64);
static_assert(offsetof(MaterialRecord, uv1_offset) == 80);

static_assert(sizeof(GeometryRange) == 16);
static_assert(alignof(GeometryRange) == 16);

static_assert(sizeof(IndirectIndexedCommand) == 20);
static_assert(alignof(IndirectIndexedCommand) == 4);
static_assert(offsetof(IndirectIndexedCommand, first_instance) == 16);

static_assert(CANONICAL_VERTEX_STRIDE == 32);

static_assert(sizeof(float) * 3 + sizeof(uint32_t) * 2 + sizeof(float) * 2 <=
				CANONICAL_VERTEX_STRIDE);

} // namespace GPUBatching

#endif // GPU_BATCHING_ABI_H
