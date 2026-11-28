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

constexpr uint32_t ABI_VERSION = 2;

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
	MATERIAL_METALLIC_CHANNEL_SHIFT = 8,
	MATERIAL_ROUGHNESS_CHANNEL_SHIFT = 11,
	MATERIAL_AO_CHANNEL_SHIFT = 14,
	MATERIAL_CHANNEL_MASK = 0x7U,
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
	uint32_t albedo_page;
	uint32_t albedo_layer;
	uint32_t sampler_class;
	uint32_t flags;
	float roughness;
	float metallic;
	float ao;
	float alpha_scissor_threshold;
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

constexpr uint64_t MATERIAL_PAGE_BYTE_BUDGET = 512ULL * 1024ULL * 1024ULL;
constexpr uint64_t GEOMETRY_VERTEX_BYTE_BUDGET = 256ULL * 1024ULL * 1024ULL;
constexpr uint64_t GEOMETRY_INDEX_BYTE_BUDGET = 128ULL * 1024ULL * 1024ULL;
constexpr uint32_t MAX_MATERIAL_PAGES = 16;
constexpr uint32_t FRAMES_IN_FLIGHT = 2;

} // namespace Budgets

static_assert(sizeof(InstanceRecord) == 64);
static_assert(alignof(InstanceRecord) == 16);
static_assert(offsetof(InstanceRecord, material_index) == 48);
static_assert(offsetof(InstanceRecord, padding) == 60);

static_assert(sizeof(MaterialRecord) == 64);
static_assert(alignof(MaterialRecord) == 16);
static_assert(offsetof(MaterialRecord, albedo_page) == 32);
static_assert(offsetof(MaterialRecord, roughness) == 48);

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
