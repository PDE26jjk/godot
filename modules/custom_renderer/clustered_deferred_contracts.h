/**************************************************************************/
/*  clustered_deferred_contracts.h                                        */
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

#ifndef CLUSTERED_DEFERRED_CONTRACTS_H
#define CLUSTERED_DEFERRED_CONTRACTS_H

#include <cstddef>
#include <cstdint>

namespace ClusteredDeferred {

constexpr uint32_t CONTRACT_VERSION = 1;
constexpr uint32_t TILE_SIZE = 16;
constexpr uint32_t DEPTH_SLICES = 32;
constexpr uint32_t MAX_LIGHT_RECORDS = 16384;
constexpr uint32_t MAX_LIGHT_INDICES_PER_CELL = 256;
constexpr uint32_t MAX_GLOBAL_LIGHT_INDICES = 8388608;
constexpr uint32_t MAX_LOCAL_LIGHT_INDICES = 8388608;
constexpr uint32_t MAX_SCAN_LEVELS = 4;

enum LightType : uint32_t {
	LIGHT_TYPE_DIRECTIONAL = 1,
	LIGHT_TYPE_OMNI = 2,
	LIGHT_TYPE_SPOT = 3,
};

enum LightFlags : uint32_t {
	LIGHT_FLAG_SHADOWED = 1U << 0,
	LIGHT_FLAG_NEGATIVE = 1U << 1,
};

struct alignas(16) LightRecord {
	float position[4];
	float direction[4]; // xyz: direction, w: light specular amount.
	float color[4];
	uint32_t type = 0;
	uint32_t flags = 0;
	float range = 0.0f;
	float attenuation = 0.0f;
	float cos_outer = -1.0f;
	float spot_attenuation = 1.0f;
	uint32_t shadow_index = UINT32_MAX;
	uint32_t revision = 0;
};

struct alignas(16) ShadowViewRecord {
	float view_projection[16];
	float atlas_rect[4];
	float parameters[4]; // bias, normal bias, atlas UV texel size, camera-space split.
	float extra[4]; // dual-paraboloid offset xy, opacity, valid flag.
	float soft[4]; // light size, shadow blur, reserved, reserved.
};

struct alignas(16) ClusterHeader {
	uint32_t tile_count_x = 0;
	uint32_t tile_count_y = 0;
	uint32_t depth_slice_count = DEPTH_SLICES;
	uint32_t padding = 0;
};

struct alignas(16) SurfaceDescription {
	float world_position[4];
	float shading_normal[4];
	float albedo[4];
	float material[4];
	float emission[4];
};

struct alignas(16) LargeLightList {
	uint32_t offset = 0;
	uint32_t count = 0;
	uint32_t capacity = 0;
	uint32_t flags = 0;
};

static_assert(CONTRACT_VERSION == 1);
static_assert(sizeof(LightRecord) == 80);
static_assert(alignof(LightRecord) == 16);
static_assert(offsetof(LightRecord, type) == 48);
static_assert(offsetof(LightRecord, cos_outer) == 64);
static_assert(sizeof(ShadowViewRecord) == 128);
static_assert(alignof(ShadowViewRecord) == 16);
static_assert(sizeof(ClusterHeader) == 16);
static_assert(sizeof(SurfaceDescription) == 80);
static_assert(sizeof(LargeLightList) == 16);

} // namespace ClusteredDeferred

#endif // CLUSTERED_DEFERRED_CONTRACTS_H
