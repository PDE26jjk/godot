/**************************************************************************/
/*  custom_shadow_state.h                                                 */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/**************************************************************************/

#ifndef CUSTOM_SHADOW_STATE_H
#define CUSTOM_SHADOW_STATE_H

#include "gpu_shadow_caster_store.h"

#include "core/math/aabb.h"
#include "core/math/transform_3d.h"

// The shadow state an instance owns. The candidate pass reaches it without a
// lookup and compares values instead of a list wide signature.

struct ShadowCasterSlot {
	bool resolved = false;
	bool eligible = false;
	bool written = false;
	uint32_t caster_index = GPUShadowCasterStore::INVALID_RECORD_INDEX;
	uint32_t geometry_page = UINT32_MAX;
	uint32_t first_index = 0;
	uint32_t index_count = 0;
};

struct ShadowInstanceState {
	// Stamps of the values the slots were resolved from. A repeated write of a
	// value the instance already had keeps the stamps equal.
	bool resolved = false;
	Transform3D transform;
	AABB transformed_aabb;
	RID mesh;
	RID mesh_instance;
	RID skeleton;
	RID material_override;
	RID material_overlay;
	// Fingerprint and count of the surface material array, so a material
	// replaced on the mesh itself resolves the entry again.
	uint64_t surface_material_fingerprint = 0;
	uint32_t surface_material_count = 0;
	uint32_t layer_mask = 0;
	bool double_sided = false;
	uint64_t dependency_serial = 0;

	// The resolved slots, sorted by surface index.
	Vector<uint32_t> caster_indices;
	Vector<GPUShadowCasterStore::CasterKey> caster_keys;
	Vector<ShadowCasterSlot> candidate_values;

	// Set when a surface of this instance was still converting when the entry was
	// resolved, so a frame in which that conversion completes resolves it again.
	bool pending = false;
	// Set when a conversion that this entry was waiting for completed.
	bool conversion_invalidated = false;
	// The release serial of the mesh the entry was resolved from, and the release
	// epoch of the frame, so a release that happened while the instance was
	// hidden still invalidates it.
	uint64_t mesh_release_serial = 0;
	uint32_t release_epoch = 0;
	bool requires_cpu = true;
	uint64_t last_used_frame = 0;
};

#endif // CUSTOM_SHADOW_STATE_H
