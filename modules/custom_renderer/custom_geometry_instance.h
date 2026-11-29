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

#include "servers/rendering/renderer_geometry_instance.h"

#include "core/templates/hash_map.h"

#include <atomic>

class CustomGeometryInstance : public RenderGeometryInstanceBase {
	static std::atomic<uint64_t> next_instance_id;
	static std::atomic<uint64_t> global_revision;
	uint64_t instance_id = 0;
	bool dirty = true;
	uint64_t dirty_serial = 0;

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
};

#endif // CUSTOM_GEOMETRY_INSTANCE_H
