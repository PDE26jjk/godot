/**************************************************************************/
/*  clustered_shading_strategy.cpp                                       */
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

#ifndef CLUSTERED_SHADING_STRATEGY_INTERNAL_H
#define CLUSTERED_SHADING_STRATEGY_INTERNAL_H

#include "core/math/color.h"
#include "core/math/vector2.h"
#include "core/math/vector3.h"
#include "core/string/ustring.h"

// Types shared by the translation units the shading strategy is split into.
// They describe the uniform layouts the shaders read, so a change here and a
// change in the shader have to be made together.
namespace ClusteredInternal {

struct alignas(16) CameraData {
	float view_projection[16];
	float clear_color[4];
	float camera_position[4]; // xyz: world position, w: frame exposure normalization.
	uint32_t light_count = 0;
	uint32_t padding_0 = 0;
	uint32_t cluster_tile_size = 0;
	uint32_t padding_2 = 0;
	float view_matrix[16];
	float cluster_params[4];
	float cluster_depth[4];
};

struct DirectDrawData {
	float transform[12];
	float albedo[4];
	float uv_transform[4];
	uint32_t sampler_class = 5;
	uint32_t flags = 0;
};

struct BatchDrawIndex {
	uint32_t instance_index = 0;
};

// All documented editor-reserved overlay layers use the same material contract.
constexpr uint32_t EDITOR_OVERLAY_LAYER_MASK =
		(1U << 24) | (1U << 25) | (1U << 26) | (1U << 27) | (1U << 28) |
		(1U << 29) | (1U << 30);

constexpr uint32_t OVERLAY_FLAG_VERTEX_COLOR = 1U << 0;
constexpr uint32_t OVERLAY_FLAG_SRGB_VERTEX_COLOR = 1U << 1;
constexpr uint32_t OVERLAY_FLAG_POINT_SIZE = 1U << 2;
constexpr uint32_t OVERLAY_FLAG_BILLBOARD = 1U << 3;
constexpr uint32_t OVERLAY_FLAG_FIXED_SIZE = 1U << 4;

static_assert(sizeof(DirectDrawData) == 88);
static_assert(sizeof(CameraData) == 208);
static_assert(sizeof(ClusteredDeferred::LightRecord) == 80);
static_assert(sizeof(ClusteredDeferred::ShadowViewRecord) == 128);

inline uint64_t material_shader_semantic_hash(const char *p_source) {
	return (String(p_source) + "|material_abi=" + itos(GPUBatching::ABI_VERSION)).hash64();
}

inline void store_projection(const Projection &p_projection, float *r_matrix) {
	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			r_matrix[column * 4 + row] = p_projection.columns[column][row];
		}
	}
}

inline void store_affine_transform(const Transform3D &p_transform, float *r_matrix) {
	for (int row = 0; row < 3; row++) {
		r_matrix[row * 4 + 0] = p_transform.basis.rows[row][0];
		r_matrix[row * 4 + 1] = p_transform.basis.rows[row][1];
		r_matrix[row * 4 + 2] = p_transform.basis.rows[row][2];
		r_matrix[row * 4 + 3] = p_transform.origin[row];
	}
}

inline RD::RenderPrimitive get_render_primitive(RSE::PrimitiveType p_primitive) {
	switch (p_primitive) {
		case RSE::PRIMITIVE_POINTS:
			return RD::RENDER_PRIMITIVE_POINTS;
		case RSE::PRIMITIVE_LINES:
			return RD::RENDER_PRIMITIVE_LINES;
		case RSE::PRIMITIVE_LINE_STRIP:
			return RD::RENDER_PRIMITIVE_LINESTRIPS;
		case RSE::PRIMITIVE_TRIANGLES:
			return RD::RENDER_PRIMITIVE_TRIANGLES;
		case RSE::PRIMITIVE_TRIANGLE_STRIP:
			return RD::RENDER_PRIMITIVE_TRIANGLE_STRIPS;
		default:
			return RD::RENDER_PRIMITIVE_MAX;
	}
}

} // namespace ClusteredInternal

using namespace ClusteredInternal;

#endif // CLUSTERED_SHADING_STRATEGY_INTERNAL_H
