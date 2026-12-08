/**************************************************************************/
/*  custom_geometry_instance.cpp                                          */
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

#include "core/custom_geometry_instance.h"

#include "gpu/gpu_scene_culling.h"

std::atomic<uint64_t> CustomGeometryInstance::next_instance_id = { 1 };
std::atomic<uint64_t> CustomGeometryInstance::global_revision = { 1 };

CustomGeometryInstance::CustomGeometryInstance() {
	instance_id = next_instance_id.fetch_add(1, std::memory_order_relaxed);
	data = memnew(Data);
}

CustomGeometryInstance::~CustomGeometryInstance() {
	if (scene_registration.valid && GPUScene::active_store &&
			GPUScene::active_culling) {
		for (uint32_t position = 0;
				position < uint32_t(scene_registration.group_indices.size());
				position++) {
			GPUScene::active_culling->remove_group_records(
					scene_registration.group_indices[position],
					scene_registration.group_counts[position]);
		}
		GPUScene::active_store->free_records(
				scene_registration.first_record, scene_registration.record_count);
	}
	global_revision.fetch_add(1, std::memory_order_release);
	memdelete(data);
}

void CustomGeometryInstance::_mark_dirty() {
	dirty = true;
	dirty_serial++;
	global_revision.fetch_add(1, std::memory_order_release);
	if (shadow_counters_enabled()) {
		get_shadow_diagnostics().dirty_marks++;
	}
}

uint32_t CustomGeometryInstance::take_scene_change_mask() {
	const uint32_t mask = scene_change_mask;
	scene_change_mask = 0;
	return mask;
}

void CustomGeometryInstance::set_transform(const Transform3D &p_transform, const AABB &p_aabb, const AABB &p_transformed_aabb) {
	if (shadow_counters_enabled()) {
		// The counters are read once per frame and written from the setters, so
		// they are kept out of the path unless diagnostics are switched on.
		ShadowDiagnostics &diagnostics = get_shadow_diagnostics();
		diagnostics.transform_calls++;
		if (data && transform == p_transform) {
			diagnostics.transform_unchanged++;
		}
	}
	RenderGeometryInstanceBase::set_transform(p_transform, p_aabb, p_transformed_aabb);
	mark_scene_change(SCENE_CHANGE_TRANSFORM);
	_mark_dirty();
}

void CustomGeometryInstance::set_skeleton(RID p_skeleton) {
	RenderGeometryInstanceBase::set_skeleton(p_skeleton);
	mark_scene_change(SCENE_CHANGE_SKELETON);
}

void CustomGeometryInstance::set_material_override(RID p_override) {
	RenderGeometryInstanceBase::set_material_override(p_override);
	mark_scene_change(SCENE_CHANGE_MATERIAL_OVERRIDE);
}

void CustomGeometryInstance::set_material_overlay(RID p_overlay) {
	RenderGeometryInstanceBase::set_material_overlay(p_overlay);
	mark_scene_change(SCENE_CHANGE_MATERIAL_OVERLAY);
}

void CustomGeometryInstance::set_surface_materials(const Vector<RID> &p_materials) {
	RenderGeometryInstanceBase::set_surface_materials(p_materials);
	// A swapped pair of materials over two surfaces keeps the sum but not the
	// order, so the fingerprint hashes every RID in order.
	uint64_t fingerprint = 0xCBF29CE484222325ULL;
	for (const RID &material : p_materials) {
		uint64_t value = material.get_id();
		value ^= value >> 33;
		value *= 0xFF51AFD7ED558CCDULL;
		value ^= value >> 33;
		fingerprint ^= value;
		fingerprint *= 0x100000001B3ULL;
	}
	surface_material_fingerprint = fingerprint;
	surface_material_count = uint32_t(p_materials.size());
	mark_scene_change(SCENE_CHANGE_SURFACE_MATERIALS);
}

void CustomGeometryInstance::set_pivot_data(float p_sorting_offset, bool p_use_aabb_center) {
	RenderGeometryInstanceBase::set_pivot_data(p_sorting_offset, p_use_aabb_center);
	_mark_dirty();
}

void CustomGeometryInstance::set_lod_bias(float p_lod_bias) {
	RenderGeometryInstanceBase::set_lod_bias(p_lod_bias);
	_mark_dirty();
}

void CustomGeometryInstance::set_use_lightmap(RID p_lightmap_instance, const Rect2 &p_lightmap_uv_scale, int p_lightmap_slice_index) {
	lightmap_instance = p_lightmap_instance;
	lightmap_uv_scale = p_lightmap_uv_scale;
	lightmap_slice_index = p_lightmap_slice_index;
	use_lightmap = p_lightmap_instance.is_valid();
	_mark_dirty();
}

void CustomGeometryInstance::set_lightmap_capture(const Color *p_sh9) {
	has_lightmap_capture = p_sh9 != nullptr;
	if (has_lightmap_capture) {
		for (int i = 0; i < 9; i++) {
			lightmap_capture[i] = p_sh9[i];
		}
	}
	_mark_dirty();
}

void CustomGeometryInstance::clear_light_instances() {
	paired_lights.clear();
}

void CustomGeometryInstance::pair_light_instance(const RID p_light_instance, RSE::LightType p_light_type, uint32_t p_placement_idx) {
	paired_lights.push_back(p_light_instance);
}

void CustomGeometryInstance::pair_reflection_probe_instances(const RID *p_reflection_probe_instances, uint32_t p_reflection_probe_instance_count) {
	paired_reflection_probes.clear();
	for (uint32_t i = 0; i < p_reflection_probe_instance_count; i++) {
		paired_reflection_probes.push_back(p_reflection_probe_instances[i]);
	}
}

void CustomGeometryInstance::pair_decal_instances(const RID *p_decal_instances, uint32_t p_decal_instance_count) {
	paired_decals.clear();
	for (uint32_t i = 0; i < p_decal_instance_count; i++) {
		paired_decals.push_back(p_decal_instances[i]);
	}
}

void CustomGeometryInstance::pair_voxel_gi_instances(const RID *p_voxel_gi_instances, uint32_t p_voxel_gi_instance_count) {
	paired_voxel_gis.clear();
	for (uint32_t i = 0; i < p_voxel_gi_instance_count; i++) {
		paired_voxel_gis.push_back(p_voxel_gi_instances[i]);
	}
}

void CustomGeometryInstance::set_softshadow_projector_pairing(bool p_softshadow, bool p_projector) {
	if (softshadow == p_softshadow && projector == p_projector) {
		return;
	}
	softshadow = p_softshadow;
	projector = p_projector;
	_mark_dirty();
}
