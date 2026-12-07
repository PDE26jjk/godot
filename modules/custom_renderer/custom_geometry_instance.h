/**************************************************************************/
/*  custom_geometry_instance.h                                            */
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

#ifndef CUSTOM_GEOMETRY_INSTANCE_H
#define CUSTOM_GEOMETRY_INSTANCE_H

#include "core/os/os.h"
#include "custom_shadow_state.h"
#include "servers/rendering/renderer_geometry_instance.h"

#include "core/templates/hash_map.h"
#include "core/templates/vector.h"

#include <atomic>

// The instance counters of the shadow diagnostics cost a load and a store in
// every setter, so they are compiled in but only counted when switched on. The
// flag is read on first use: a namespace scope initialization would call into
// the engine before it exists.
static bool shadow_counters_enabled() {
	static const bool enabled =
			OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_SHADOW_DIAGNOSTICS") == "1";
	return enabled;
}

class CustomGeometryInstance : public RenderGeometryInstanceBase {
	static std::atomic<uint64_t> next_instance_id;
	static std::atomic<uint64_t> global_revision;
	uint64_t instance_id = 0;
	bool dirty = true;
	uint64_t dirty_serial = 0;
	uint64_t dependency_serial = 0;
	uint64_t surface_material_fingerprint = 0;
	uint32_t surface_material_count = 0;

	bool use_lightmap = false;
	RID lightmap_instance;
	Rect2 lightmap_uv_scale;
	int lightmap_slice_index = -1;
	bool has_lightmap_capture = false;
	Color lightmap_capture[9];

	Vector<RID> paired_lights;
	Vector<RID> paired_reflection_probes;
	Vector<RID> paired_decals;
	Vector<RID> paired_voxel_gis;
	bool softshadow = false;
	bool projector = false;

public:
	enum SceneChange : uint32_t {
		SCENE_CHANGE_TRANSFORM = 1u << 0,
		SCENE_CHANGE_SKELETON = 1u << 1,
		SCENE_CHANGE_MATERIAL_OVERRIDE = 1u << 2,
		SCENE_CHANGE_MATERIAL_OVERLAY = 1u << 3,
		SCENE_CHANGE_SURFACE_MATERIALS = 1u << 4,
	};

	// The registration is owned by the instance and describes the records the
	// GPU scene table holds for it. The change mask cannot be replaced by
	// `dirty`, because the shadow path clears `dirty` every frame.
	struct SceneRegistration {
		bool valid = false;
		uint32_t first_record = UINT32_MAX;
		uint32_t record_count = 0;
		uint64_t mesh_id = 0;
		uint64_t mesh_revision = 0;
		// Value of the geometry pool release serial for this mesh when the
		// registration was created. A later release invalidates the records.
		uint64_t mesh_release_serial = 0;
		// Epoch of the renderer when the registration was created. A release
		// window overflow invalidates every registration at once.
		uint64_t release_epoch = 0;
		float force_alpha = 1.0f;
		// Sum of the effective surface material RIDs at registration. A material
		// replaced on the mesh itself does not notify the instance, so the scan
		// compares this sum instead of a change flag.
		uint64_t surface_material_sum = 0;
		// One flag per surface of the mesh. A registration covers only the
		// surfaces the GPU path can draw; the other surfaces of the same
		// instance keep their draw items on every frame.
		Vector<uint8_t> surface_covered;
		// Groups the records of this registration occupy and how many records
		// each of them holds. Releasing the registration subtracts these.
		Vector<uint32_t> group_indices;
		Vector<uint32_t> group_counts;
	};

	struct DeformationSnapshot {
		uint64_t revision = 0;
		uint64_t frame = 0;
		uint32_t buffer = 0;
	};
	mutable HashMap<uint32_t, DeformationSnapshot> shadow_deformation_snapshots;

	CustomGeometryInstance();
	~CustomGeometryInstance();

	virtual void _mark_dirty() override;

	virtual void set_transform(const Transform3D &p_transform, const AABB &p_aabb, const AABB &p_transformed_aabb) override;
	virtual void set_skeleton(RID p_skeleton) override;
	virtual void set_material_override(RID p_override) override;
	virtual void set_material_overlay(RID p_overlay) override;
	virtual void set_surface_materials(const Vector<RID> &p_materials) override;
	virtual void set_pivot_data(float p_sorting_offset, bool p_use_aabb_center) override;
	virtual void set_lod_bias(float p_lod_bias) override;
	virtual void set_use_lightmap(RID p_lightmap_instance, const Rect2 &p_lightmap_uv_scale, int p_lightmap_slice_index) override;
	virtual void set_lightmap_capture(const Color *p_sh9) override;

	virtual void clear_light_instances() override;
	virtual void pair_light_instance(const RID p_light_instance, RSE::LightType light_type, uint32_t placement_idx) override;
	virtual void pair_reflection_probe_instances(const RID *p_reflection_probe_instances, uint32_t p_reflection_probe_instance_count) override;
	virtual void pair_decal_instances(const RID *p_decal_instances, uint32_t p_decal_instance_count) override;
	virtual void pair_voxel_gi_instances(const RID *p_voxel_gi_instances, uint32_t p_voxel_gi_instance_count) override;
	virtual void set_softshadow_projector_pairing(bool p_softshadow, bool p_projector) override;

	bool is_dirty() const { return dirty; }
	uint64_t get_instance_id() const { return instance_id; }
	// Raised by the two dependency callbacks when a mesh, material or shader the
	// instance depends on changes. The shadow candidate pass compares it instead
	// of the dirty flag, which the setters raise for an unchanged value too.
	void mark_dependency_changed() {
		static const bool skip = OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_TEST_SKIP_DEPENDENCY_SERIAL") == "1";
		if (!skip) {
			dependency_serial++;
		}
		_mark_dirty();
	}
	uint64_t get_dependency_serial() const {
		return dependency_serial;
	}
	// Order sensitive fingerprint of the surface material array, computed by the
	// setter so the candidate pass compares two integers instead of the array.
	uint64_t get_surface_material_fingerprint() const {
		return surface_material_fingerprint;
	}
	uint32_t get_surface_material_count() const {
		return surface_material_count;
	}

	// Diagnostics for the shadow candidate pass: how many instances were marked
	// dirty this frame and how many transforms were written with an unchanged
	// value, which is what keeps the whole list cache from being reused.
	struct ShadowDiagnostics {
		uint32_t dirty_marks = 0;
		uint32_t transform_calls = 0;
		uint32_t transform_unchanged = 0;
	};
	static ShadowDiagnostics &get_shadow_diagnostics() {
		static ShadowDiagnostics diagnostics;
		return diagnostics;
	}
	static uint64_t get_global_revision() {
		return global_revision.load(std::memory_order_acquire);
	}
	uint64_t get_dirty_serial() const { return dirty_serial; }
	void clear_dirty() { dirty = false; }

	bool has_lightmap() const { return use_lightmap; }
	bool has_lightmap_capture_data() const { return has_lightmap_capture; }
	const Color *get_lightmap_capture_data() const { return lightmap_capture; }
	bool uses_softshadow() const { return softshadow; }
	bool uses_projector() const { return projector; }

	uint32_t take_scene_change_mask();
	void mark_scene_change(uint32_t p_flags) { scene_change_mask |= p_flags; }
	SceneRegistration &get_scene_registration() { return scene_registration; }
	const SceneRegistration &get_scene_registration() const { return scene_registration; }
	ShadowInstanceState &get_shadow_state() { return shadow_state; }
	const ShadowInstanceState &get_shadow_state() const { return shadow_state; }

	// Owned the way the scene registration is: the entry lives as long as the
	// instance, so freeing the instance frees the entry.
	ShadowInstanceState shadow_state;

private:
	uint32_t scene_change_mask = 0;
	SceneRegistration scene_registration;
};

#endif // CUSTOM_GEOMETRY_INSTANCE_H
