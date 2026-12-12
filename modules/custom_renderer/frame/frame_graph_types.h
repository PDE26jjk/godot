/**************************************************************************/
/*  frame_graph_types.h                                                   */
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

#ifndef FRAME_GRAPH_TYPES_H
#define FRAME_GRAPH_TYPES_H

#include "core/math/vector2i.h"
#include "core/math/vector3i.h"
#include "core/string/ustring.h"
#include "core/templates/rid.h"
#include "servers/rendering/rendering_device.h"

using ShadingFeatureMask = uint64_t;

// The frame graph has one record per resource and one per pass, and passes name
// the records by handle. A handle carries the index and the kind it names, so a
// buffer handle can never be read as a texture one; the kind is checked wherever
// a handle is resolved instead of being trusted.
enum ResourceKind {
	RESOURCE_TEXTURE,
	RESOURCE_BUFFER,
	RESOURCE_ACCELERATION_STRUCTURE,
	RESOURCE_LIST,
	// A work list is a storage buffer plus the shape of the indirect records it feeds.
	// Its counter is an ordinary buffer that the producer writes and the consumer
	// names, so the removal rule keeps that producer without a special case.
	RESOURCE_WORK_LIST,
	RESOURCE_KIND_COUNT,
};

enum PassKind {
	PASS_RASTER,
	PASS_COMPUTE,
	PASS_ASYNC_COMPUTE,
	PASS_COPY,
	PASS_RAYTRACE,
	PASS_UNSAFE,
	PASS_KIND_COUNT,
};

// What a traced pass says about its traversal. The values mirror the Vulkan ray
// flags, because that is what the backend hands to the shader; the graph records
// them so that the dump can show what a traced pass was asked to do.
enum RayFlag {
	RAY_FLAG_NONE = 0,
	RAY_FLAG_OPAQUE = 1 << 0,
	RAY_FLAG_NO_OPAQUE = 1 << 1,
	RAY_FLAG_TERMINATE_ON_FIRST_HIT = 1 << 2,
	RAY_FLAG_CULL_FRONT_FACING = 1 << 5,
	RAY_FLAG_CULL_BACK_FACING = 1 << 4,
	RAY_FLAG_SKIP_TRIANGLES = 1 << 8,
	RAY_FLAG_SKIP_AABBS = 1 << 9,
};

// The anchors of design decision 5, in the position of the engine callback they
// mirror. A pass may only name an anchor, never a number, so the order of the
// frame is written down once. POST_OPAQUE sits after LIGHTING because that is
// where the opaque colour is complete: in the deferred path it is the lighting
// pass that fills it.
enum StageAnchor {
	ANCHOR_UPDATE = 0,
	ANCHOR_SHADOWS,
	ANCHOR_PRE_OPAQUE,
	ANCHOR_DEPTH_PREPASS,
	ANCHOR_OPAQUE,
	ANCHOR_LIGHTING_INPUTS,
	ANCHOR_LIGHTING,
	ANCHOR_POST_OPAQUE,
	ANCHOR_SKY,
	ANCHOR_POST_SKY,
	ANCHOR_PRE_TRANSPARENT,
	ANCHOR_FORWARD,
	ANCHOR_TRANSPARENT_PREPASS,
	ANCHOR_TRANSPARENT_INPUTS,
	ANCHOR_TRANSPARENT,
	ANCHOR_POST_TRANSPARENT,
	ANCHOR_UPSCALE,
	ANCHOR_PRESENT,
	ANCHOR_COUNT,
};

// A transient lives for one frame and is handed out by the pool. An external
// resource is owned by someone else and only enters the graph. A history keeps
// its buffers across frames and rotates at the end of the call.
enum ResourceLifetime {
	LIFETIME_TRANSIENT,
	LIFETIME_EXTERNAL,
	LIFETIME_HISTORY,
};

// How a transient texture gets its size. `TEXTURE_SIZE_INTERNAL` follows the
// frame, `TEXTURE_SIZE_SCALED` divides that size, `TEXTURE_SIZE_EXPLICIT` is the
// number the feature wrote down, and `TEXTURE_SIZE_COMPUTED` asks the feature.
enum TextureSizeMode {
	TEXTURE_SIZE_INTERNAL,
	TEXTURE_SIZE_SCALED,
	TEXTURE_SIZE_EXPLICIT,
	TEXTURE_SIZE_COMPUTED,
};

// What every pass of a frame has to agree on and no feature may set: the renderer
// fixes them at startup, a pass reads them from the context, and a pass that says it
// assumes something else is reported by the validation mode.
struct FrameConventions {
	// Reversed Z: the renderer clears depth to zero, so a nearer sample compares
	// greater and a depth test is "greater".
	bool reversed_depth = true;
	float depth_clear = 0.0f;

	// Luminance is in nits and exposure in EV100.
	enum LuminanceUnit { NITS, RELATIVE };
	LuminanceUnit luminance_unit = NITS;
	float exposure_min_ev = -10.0f;
	float exposure_max_ev = 20.0f;

	// The largest finite half. A value that accumulates in a half precision target
	// stays below it, or the sum becomes an infinity that no later pass can undo.
	float half_max = 65504.0f;

	// The tile of the tile and binning passes.
	uint32_t tile_size = 32;

	// How a pass that produces a half resolution input samples it: four taps on a
	// rotated grid, in pixels of the full resolution.
	enum HalfResPattern {
		HALF_RES_ROTATED_GRID_4,
	};
	HalfResPattern half_res_pattern = HALF_RES_ROTATED_GRID_4;

	// Fixed at startup: one instance for the life of the renderer.
	static const FrameConventions &get() {
		static const FrameConventions conventions;
		return conventions;
	}

	float clamp_for_half_accumulation(float p_value) const {
		return CLAMP(p_value, -half_max, half_max);
	}

	// One of the four taps of the rotated grid, as an offset in pixels of the full
	// resolution, so the caller adds it to a full resolution pixel coordinate.
	Vector2 half_res_offset(uint32_t p_index) const {
		static const real_t offsets[4][2] = {
			{ -0.375f, -0.125f },
			{ 0.125f, -0.375f },
			{ 0.375f, 0.125f },
			{ -0.125f, 0.375f },
		};
		const uint32_t index = p_index % 4;
		return Vector2(offsets[index][0], offsets[index][1]);
	}

	FrameConventions() = default;

	bool operator==(const FrameConventions &p_other) const {
		return reversed_depth == p_other.reversed_depth &&
				depth_clear == p_other.depth_clear &&
				luminance_unit == p_other.luminance_unit &&
				exposure_min_ev == p_other.exposure_min_ev &&
				exposure_max_ev == p_other.exposure_max_ev &&
				half_max == p_other.half_max &&
				tile_size == p_other.tile_size &&
				half_res_pattern == p_other.half_res_pattern;
	}

	// Which fields differ, for the report. Empty when nothing does.
	Vector<String> describe_differences(const FrameConventions &p_other) const;
};

// The sizes one call renders into. A feature that derives a size reads them from
// here instead of the render buffers, so a sub-view can size its own targets.
struct FrameSize {
	Vector2i internal_size;
	Vector2i target_size;
	uint32_t view_count = 1;

	bool operator==(const FrameSize &p_other) const {
		return internal_size == p_other.internal_size &&
				target_size == p_other.target_size &&
				view_count == p_other.view_count;
	}
};

struct ResourceHandle {
	uint64_t call = 0;
	uint32_t index = UINT32_MAX;
	uint32_t kind = RESOURCE_KIND_COUNT;

	bool is_valid() const { return index != UINT32_MAX; }
	void invalidate() {
		index = UINT32_MAX;
		kind = RESOURCE_KIND_COUNT;
	}

	bool operator==(const ResourceHandle &p_other) const {
		return call == p_other.call && index == p_other.index && kind == p_other.kind;
	}
	bool operator!=(const ResourceHandle &p_other) const {
		return !(*this == p_other);
	}
};

struct PassHandle {
	uint32_t index = UINT32_MAX;

	bool is_valid() const { return index != UINT32_MAX; }
	void invalidate() { index = UINT32_MAX; }

	bool operator==(const PassHandle &p_other) const { return index == p_other.index; }
	bool operator!=(const PassHandle &p_other) const { return index != p_other.index; }
};

// A callback the graph calls to derive a size or to record a pass. It is a
// function pointer and a user pointer rather than a std::function on purpose:
// Godot's Vector relocates its elements with memmove and assumes they are
// trivially relocatable, while a std::function with a small target keeps a
// pointer into its own storage and breaks the moment the vector grows.
typedef Vector3i (*TextureSizeFunction)(const FrameSize &p_frame, void *p_userdata);

// What a feature describes for one transient texture. The description is what
// the pool matches on, so it holds every property that makes two textures
// interchangeable; anything that is not here cannot be pooled together.
struct TextureDesc {
	RD::TextureType type = RD::TEXTURE_TYPE_2D;
	RD::DataFormat format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	uint32_t usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	uint32_t mipmaps = 1;
	uint32_t array_layers = 1;
	// Only a 3D texture uses this; a 2D array states its layer count instead.
	uint32_t depth = 1;

	TextureSizeMode size_mode = TEXTURE_SIZE_INTERNAL;
	Vector2i size; // TEXTURE_SIZE_EXPLICIT only.
	uint32_t downsample = 1; // TEXTURE_SIZE_SCALED: 2 is half, 4 is quarter.
	TextureSizeFunction compute_size = nullptr;
	void *compute_size_userdata = nullptr;

	// Fills a two dimensional size and the third dimension from the description,
	// so a caller never has to know which mode was used.
	Vector3i resolve_size(const FrameSize &p_frame) const;
};

struct BufferDesc {
	uint32_t size = 0;
	BitField<RD::StorageBufferUsage> usage = {};
};

// An acceleration structure is built by the feature that owns the scene data,
// because a bottom level one needs its geometry and a top level one needs its
// instances. It enters the graph as an external resource only; what a traced
// pass adds is the instance mask and the ray flags it declares.

// What holds the buffers of a history. The graph does not own them: the lifetime
// table of the design gives the viewport history to the render buffer custom data,
// which recreates it on resize, and the world history to the feature that owns the
// effect, which rotates it once per engine frame. The graph only names the frame
// it wants and the owner resolves it.
class FrameGraphHistory {
public:
	virtual ~FrameGraphHistory() = default;
	virtual int get_slot(const String &p_name) const { return -1; }

	// The buffer of `p_frames_back` frames ago; zero is the frame the call writes.
	// A call that names more frames than the history holds gets the oldest one. The
	// size is already resolved against the call, because the owner is the one that
	// creates the texture and it must not resolve a description of an earlier call.
	virtual RID get_buffer(const String &p_name, const TextureDesc &p_desc,
			const Vector3i &p_size, uint32_t p_buffer_count, uint32_t p_frames_back) = 0;
};

// The shape of a work list: how many items it holds, how large one is, and the
// bytes between two indirect records, as the host lays them out.
struct WorkListDesc {
	uint32_t element_size = 0;
	uint32_t capacity = 0;
	uint32_t indirect_stride = 0;
};

// A CPU-side list. The surface pass writes one and the passes that draw from it
// read it, so the graph has to know who produces and who consumes it even though
// no GPU resource is involved.
struct ListDesc {
	StringName type_name;
	uint32_t element_size = 0;
	uint32_t capacity = 0;
};

// Names for the dump, the validation reports and the self-test messages, so that
// one spelling of a kind or an anchor exists.
const char *get_pass_kind_name(PassKind p_kind);
const char *get_stage_anchor_name(StageAnchor p_anchor);

#endif // FRAME_GRAPH_TYPES_H
