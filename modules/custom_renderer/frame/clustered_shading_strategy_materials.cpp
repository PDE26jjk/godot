/**************************************************************************/
/*  clustered_shading_strategy_materials.cpp                               */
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

#include "frame/clustered_shading_strategy.h"
#include "frame/clustered_shading_strategy_internal.h"

#include "core/custom_geometry_instance.h"
#include "frame/custom_renderer_profiling.h"
#include "tools/direct_path_statistics.h"
#include "gpu/gpu_scene_culling.h"
#include "shaders/surface_fallback.glsl.gen.h"
#include "shaders/surface_batched.glsl.gen.h"
#include "shaders/surface_material_page.glsl.gen.h"

#include "core/config/engine.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "core/templates/hash_set.h"
#include "core/templates/hashfuncs.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device_binds.h"
#include "servers/rendering/rendering_server_globals.h"


// Material parameter parsing and the material record a surface is shaded with.
// Kept apart from the frame flow so the record layout and the parameter names
// can be read in one place.


Color ClusteredSurfaceResources::_get_material_color(RID p_material) const {
	return _get_material_color_param(
			p_material, SNAME("albedo"), Color(0.75f, 0.75f, 0.75f));
}

Color ClusteredSurfaceResources::_get_material_color_param(
		RID p_material,
		const StringName &p_name,
		const Color &p_default) const {
	if (p_material.is_null()) {
		return p_default;
	}

	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	const Variant value = material_storage->material_get_param(p_material, p_name);
	if (value.get_type() == Variant::COLOR) {
		return value;
	}
	return p_default;
}

float ClusteredSurfaceResources::_get_material_float_param(
		RID p_material,
		const StringName &p_name,
		float p_default) const {
	if (p_material.is_null()) {
		return p_default;
	}
	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(
			p_material, p_name);
	if (value.get_type() == Variant::FLOAT) {
		return value;
	}
	if (value.get_type() == Variant::INT) {
		return int(value);
	}
	return p_default;
}

bool ClusteredSurfaceResources::_get_material_bool_param(
		RID p_material,
		const StringName &p_name,
		bool p_default) const {
	if (p_material.is_null()) {
		return p_default;
	}
	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(
			p_material, p_name);
	if (value.get_type() == Variant::BOOL) {
		return value;
	}
	if (value.get_type() == Variant::INT) {
		return int(value) != 0;
	}
	return p_default;
}

uint32_t ClusteredSurfaceResources::_get_material_texture_channel(
		RID p_material,
		const StringName &p_channel_name,
		const StringName &p_texture_name) const {
	if (p_material.is_null()) {
		return 0;
	}
	RendererRD::MaterialStorage *material_storage =
			RendererRD::MaterialStorage::get_singleton();
	if (p_texture_name == SNAME("texture_roughness")) {
		const uint32_t texture_channel =
				material_storage->material_get_texture_channel(
						p_material, p_texture_name);
		if (texture_channel <= 4) {
			return texture_channel;
		}
	}
	const Variant value = material_storage->material_get_param(
			p_material, p_channel_name);
	if (value.get_type() == Variant::INT) {
		return uint32_t(CLAMP(int(value), 0, 4));
	}
	if (value.get_type() == Variant::VECTOR4) {
		const Vector4 mask = value;
		const float components[4] = { mask.x, mask.y, mask.z, mask.w };
		uint32_t selected = 0;
		for (uint32_t channel = 1; channel < 4; channel++) {
			if (components[channel] > components[selected]) {
				selected = channel;
			}
		}
		if (components[selected] >= 0.999f) {
			return selected;
		}
		for (uint32_t channel = 0; channel < 4; channel++) {
			if (components[channel] > 0.0001f) {
				return 4;
			}
		}
	}

	const uint32_t texture_channel =
			material_storage->material_get_texture_channel(
					p_material, p_texture_name);
	return texture_channel <= 4 ? texture_channel : 0;
}

RID ClusteredSurfaceResources::_get_material_texture(
		RID p_material,
		const StringName &p_name,
		bool p_srgb,
		uint64_t *r_revision,
		bool *r_render_target) const {
	if (p_material.is_null()) {
		return RID();
	}

	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(
			p_material, p_name);
	if (value.get_type() != Variant::RID) {
		return RID();
	}
	const RID texture = value;
	if (texture.is_null()) {
		return RID();
	}
	if (r_revision) {
		*r_revision = RendererRD::TextureStorage::get_singleton()->texture_get_revision(texture);
	}
	if (r_render_target) {
		*r_render_target = RendererRD::TextureStorage::get_singleton()->texture_is_render_target(texture);
	}
	return RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(
			texture, p_srgb);
}

bool ClusteredSurfaceResources::_material_textures_changed(
		RID p_material,
		const MaterialResolution &p_resolution) const {
	if (RendererRD::MaterialStorage::get_singleton()->material_is_standard_shader(
				p_material) != p_resolution.standard_shader_compatible) {
		return true;
	}
	uint64_t revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_albedo"), true, &revision) !=
					p_resolution.texture ||
			revision != p_resolution.texture_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_normal"), false, &revision) !=
					p_resolution.normal_texture ||
			revision != p_resolution.normal_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_roughness"), false, &revision) !=
					p_resolution.roughness_texture ||
			revision != p_resolution.roughness_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_metallic"), false, &revision) !=
					p_resolution.metallic_texture ||
			revision != p_resolution.metallic_revision) {
		return true;
	}
	revision = 0;
	if (_get_material_texture(
				p_material, SNAME("texture_emission"), true, &revision) !=
					p_resolution.emission_texture ||
			revision != p_resolution.emission_revision) {
		return true;
	}
	revision = 0;
	return _get_material_texture(
				   p_material, SNAME("texture_ambient_occlusion"), false, &revision) !=
			p_resolution.ao_texture ||
			revision != p_resolution.ao_revision;
}

void ClusteredSurfaceResources::_set_material_texture_placement(
		GPUBatching::MaterialRecord &r_record,
		uint32_t p_channel,
		const BatchingMaterialPagePool::Placement &p_placement) const {
	const uint32_t channel_in_word =
			p_channel % GPUBatching::MATERIAL_TEXTURE_PLACEMENTS_PER_WORD;
	const uint32_t shift =
			channel_in_word * GPUBatching::MATERIAL_TEXTURE_PLACEMENT_BITS;
	uint32_t &word =
			p_channel < GPUBatching::MATERIAL_TEXTURE_PLACEMENTS_PER_WORD
			? r_record.texture_placements_low
			: r_record.texture_placements_high;
	const uint32_t packed =
			(p_placement.page & GPUBatching::MATERIAL_TEXTURE_PAGE_MASK) |
			((p_placement.layer & 0x1FU) << GPUBatching::MATERIAL_TEXTURE_LAYER_SHIFT);
	word = (word & ~(GPUBatching::MATERIAL_TEXTURE_PLACEMENT_MASK << shift)) |
			((packed & GPUBatching::MATERIAL_TEXTURE_PLACEMENT_MASK) << shift);
}

GPUBatching::MaterialRecord ClusteredSurfaceResources::_build_material_record(
		const MaterialResolution &p_resolution, float p_alpha) const {
	// Value-initialized so that the padding bytes are stable for the comparison
	// that decides whether a material record has to be written again.
	GPUBatching::MaterialRecord record = {};
	record.albedo[0] = p_resolution.albedo.r;
	record.albedo[1] = p_resolution.albedo.g;
	record.albedo[2] = p_resolution.albedo.b;
	record.albedo[3] = p_alpha;
	record.texture_placements_low = 0;
	record.texture_placements_high = 0;
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_ALBEDO, p_resolution.page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_NORMAL, p_resolution.normal_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_ROUGHNESS, p_resolution.roughness_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_METALLIC, p_resolution.metallic_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_AO, p_resolution.ao_page);
	_set_material_texture_placement(
			record, GPUBatching::MATERIAL_TEXTURE_EMISSION, p_resolution.emission_page);
	record.flags = p_resolution.material_flags;
	record.emission[0] = p_resolution.emission.r;
	record.emission[1] = p_resolution.emission.g;
	record.emission[2] = p_resolution.emission.b;
	record.emission[3] = p_resolution.specular;
	record.roughness = p_resolution.roughness;
	record.metallic = p_resolution.metallic;
	record.ao = p_resolution.ao;
	record.alpha_scissor_threshold = p_resolution.alpha_scissor_threshold;
	record.padding = 0;
	record.uv1_scale[0] = p_resolution.uv1_scale.x;
	record.uv1_scale[1] = p_resolution.uv1_scale.y;
	record.uv1_scale[2] = 0.0f;
	record.uv1_scale[3] = 0.0f;
	record.uv1_offset[0] = p_resolution.uv1_offset.x;
	record.uv1_offset[1] = p_resolution.uv1_offset.y;
	record.uv1_offset[2] = 0.0f;
	record.uv1_offset[3] = 0.0f;
	return record;
}

uint32_t ClusteredSurfaceResources::_scene_cull_class(RD::PolygonCullMode p_cull_mode) {
	switch (p_cull_mode) {
		case RD::POLYGON_CULL_FRONT:
			return GPUScene::CULL_CLASS_FRONT;
		case RD::POLYGON_CULL_DISABLED:
			return GPUScene::CULL_CLASS_DISABLED;
		default:
			return GPUScene::CULL_CLASS_BACK;
	}
}

void ClusteredSurfaceResources::_consume_scene_releases() {
	if (!geometry_pool) {
		return;
	}
	const uint64_t serial = geometry_pool->get_release_serial();
	if (serial == scene_store->registrations.scene_release_serial_seen) {
		return;
	}
	const uint64_t first_serial = geometry_pool->get_recent_release_first_serial();
	const Vector<BatchingGeometryPool::ReleasedRange> &releases =
			geometry_pool->get_recent_releases();
	if (scene_store->registrations.scene_release_serial_seen < first_serial) {
		// The window of the pool moved past the last consumed entry, so the
		// released meshes are unknown. Every registration is dropped instead of
		// keeping records that may point into a reused range.
		scene_store->registrations.scene_release_epoch++;
		scene_store->registrations.scene_released_range_count += uint32_t(serial - scene_store->registrations.scene_release_serial_seen);
		scene_store->registrations.scene_release_serial_seen = serial;
		return;
	}
	for (uint64_t entry_serial = scene_store->registrations.scene_release_serial_seen; entry_serial < serial;
			entry_serial++) {
		const int index = int(entry_serial - first_serial);
		if (index < 0 || index >= releases.size()) {
			break;
		}
		scene_store->registrations.scene_mesh_release_serial.insert(releases[index].mesh_id, entry_serial + 1);
		scene_store->registrations.scene_released_range_count++;
	}
	scene_store->registrations.scene_release_serial_seen = serial;
}

void ClusteredSurfaceResources::_rewrite_scene_material_index(
		uint32_t p_previous, uint32_t p_current) {
	if (!scene_store || p_previous == BatchingGPUStorage::INVALID_RECORD_INDEX ||
			p_previous == p_current) {
		return;
	}
	const uint32_t capacity = scene_store->get_capacity();
	for (uint32_t index = 0; index < capacity; index++) {
		if (!scene_store->is_record_allocated(index)) {
			continue;
		}
		const GPUScene::SceneRecord *existing = scene_store->get_record(index);
		if (!existing || existing->material_index != p_previous) {
			continue;
		}
		GPUScene::SceneRecord record = *existing;
		record.material_index = p_current;
		scene_store->write_record(index, record);
	}
}

void ClusteredSurfaceResources::_refresh_scene_materials() {
	if (!scene_store || !gpu_storage || scene_store->registrations.scene_materials.is_empty()) {
		return;
	}
	scene_store->registrations.scene_material_frame++;
	for (KeyValue<BatchingGPUStorage::MaterialKey, SceneMaterialEntry> &iteration :
			scene_store->registrations.scene_materials) {
		const BatchingGPUStorage::MaterialKey &key = iteration.key;
		SceneMaterialEntry &material_entry = iteration.value;
		if (material_entry.last_refreshed_frame == scene_store->registrations.scene_material_frame) {
			continue;
		}
		material_entry.last_refreshed_frame = scene_store->registrations.scene_material_frame;

		// Every entry is visited, including the entries of instances that are not
		// visible in this frame: BatchingGPUStorage recycles a material index that
		// was not written for FRAMES_IN_FLIGHT frames, and a record would then
		// point at the material of another surface.
		const MaterialResolution &resolution = _resolve_material(key.material);
		if (!resolution.deferred_compatible || !resolution.deferred_textures_paged) {
			continue;
		}
		float alpha = 0.0f;
		memcpy(&alpha, &key.alpha_bits, sizeof(float));
		const GPUBatching::MaterialRecord record =
				_build_material_record(resolution, alpha);

		uint32_t index = gpu_storage->get_frame_material_index(key);
		if (index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
			index = gpu_storage->write_material(key, record);
		} else if (memcmp(&record, &material_entry.record,
						   sizeof(GPUBatching::MaterialRecord)) != 0) {
			index = gpu_storage->write_material_forced(key, record);
		}
		if (index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
			continue;
		}
		if (index != material_entry.material_index) {
			if (material_entry.material_index !=
					BatchingGPUStorage::INVALID_RECORD_INDEX) {
				scene_store->registrations.scene_material_keys_by_index.erase(material_entry.material_index);
			}
			_rewrite_scene_material_index(material_entry.material_index, index);
			scene_store->registrations.scene_material_keys_by_index.insert(index, key);
			material_entry.material_index = index;
		}
		material_entry.record = record;
	}
}

uint64_t ClusteredSurfaceResources::_scene_working_set_bytes(
		uint32_t p_records, uint32_t p_groups) const {
	// One record buffer and one command per record per slot, one entry per
	// record, and one count plus one table pair per group.
	const uint64_t per_slot = uint64_t(p_records) * sizeof(GPUScene::SceneRecord) +
			uint64_t(p_records) * sizeof(GPUBatching::IndirectIndexedCommand) +
			uint64_t(p_records) * sizeof(GPUScene::VisibleInstance) +
			(mesh_surfaces ? uint64_t(p_records) * sizeof(uint32_t) : 0) +
			uint64_t(p_groups) * sizeof(uint32_t) * 3;
	return per_slot * GPUBatching::Budgets::FRAMES_IN_FLIGHT;
}

void ClusteredSurfaceResources::_withdraw_ineligible_scene_materials() {
	if (!scene_store || scene_store->registrations.scene_materials.is_empty()) {
		return;
	}
	scene_store->registrations.scene_material_withdrawals = 0;
	for (KeyValue<BatchingGPUStorage::MaterialKey, SceneMaterialEntry> &iteration :
			scene_store->registrations.scene_materials) {
		SceneMaterialEntry &material_entry = iteration.value;
		if (material_entry.material_index ==
				BatchingGPUStorage::INVALID_RECORD_INDEX) {
			continue;
		}
		const MaterialResolution &resolution =
				_resolve_material(iteration.key.material);
		if (resolution.deferred_compatible &&
				resolution.deferred_textures_paged && !resolution.transparent) {
			continue;
		}
		// Dropping the index makes the scan of this same frame reject the records
		// that reference it, so the surfaces fall back to the CPU path immediately
		// instead of drawing in the opaque pass with a recycled material.
		scene_store->registrations.scene_material_keys_by_index.erase(material_entry.material_index);
		material_entry.material_index = BatchingGPUStorage::INVALID_RECORD_INDEX;
		material_entry.record = GPUBatching::MaterialRecord();
		scene_store->registrations.scene_material_withdrawals++;
	}
}

bool ClusteredSurfaceResources::_scene_gpu_gate() {
	scene_gate_reason = "active";
	scene_gate_reason_code = 0;
	if (!scene_gpu_requested) {
		scene_gate_reason = "switched off";
	scene_gate_reason_code = 1;
		return false;
	}
	if (!deferred_active) {
		scene_gate_reason = "deferred path inactive";
	scene_gate_reason_code = 2;
		return false;
	}
	if (force_first_instance_unavailable) {
		scene_gate_reason = "first instance unsupported";
	scene_gate_reason_code = 3;
		return false;
	}
	// Editor viewports churn registrations and keep the overlay layer on its
	// own path, so the GPU path is limited to game processes.
	if (Engine::get_singleton()->is_editor_hint()) {
		scene_gate_reason = "editor viewport";
	scene_gate_reason_code = 4;
		return false;
	}
	if (!geometry_pool || !gpu_storage || !scene_store || !scene_culling) {
		scene_gate_reason = "buffers missing";
	scene_gate_reason_code = 5;
		return false;
	}
	// A finite retention releases the pooled range of a registered surface that
	// nothing touches, which the records cannot observe.
	if (geometry_pool->get_retention_frames() != UINT32_MAX) {
		scene_gate_reason = "geometry pool retention is finite";
	scene_gate_reason_code = 6;
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	// Every group draws with a device written count above one and the whole
	// command buffer is issued as one multi draw.
	const bool multi_draw_available =
			!force_multi_draw_indirect_unavailable && rd &&
			rd->has_feature(RenderingDevice::SUPPORTS_MULTI_DRAW_INDIRECT);
	if (!rd || !rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_COUNT) ||
			!rd->has_feature(RenderingDevice::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE) ||
			!multi_draw_available) {
		scene_gate_reason = "device features missing";
		scene_gate_reason_code = 7;
		return false;
	}
	if (!scene_surface_shader.is_valid()) {
		scene_gate_reason = "scene shader variant missing";
	scene_gate_reason_code = 8;
		return false;
	}
	if (scene_record_capacity == 0) {
		scene_gate_reason = "record capacity is zero";
	scene_gate_reason_code = 9;
		return false;
	}
	const uint32_t pages = MAX(1u, geometry_pool->get_page_count());
	scene_store->registrations.scene_working_set_bytes = _scene_working_set_bytes(
			scene_record_capacity, pages * GPUScene::CULL_CLASS_COUNT);
	if (scene_store->registrations.scene_working_set_bytes > scene_working_set_budget) {
		scene_gate_reason = "working set exceeds the budget";
	scene_gate_reason_code = 10;
		return false;
	}
	return true;
}

void ClusteredSurfaceResources::_release_scene_registration(
		CustomGeometryInstance *p_instance) {
	CustomGeometryInstance::SceneRegistration &registration =
			p_instance->get_scene_registration();
	if (!registration.valid) {
		return;
	}
	if (scene_culling) {
		for (uint32_t position = 0;
				position < uint32_t(registration.group_indices.size()); position++) {
			scene_culling->remove_group_records(
					registration.group_indices[position],
					registration.group_counts[position]);
		}
	}
	if (scene_store &&
			registration.first_record != GPUSceneStore::INVALID_RECORD_INDEX) {
		for (uint32_t offset = 0; offset < registration.record_count; offset++) {
			const GPUScene::SceneRecord *record =
					scene_store->get_record(registration.first_record + offset);
			if (!record) {
				continue;
			}
			HashMap<uint32_t, BatchingGPUStorage::MaterialKey>::Iterator key =
					scene_store->registrations.scene_material_keys_by_index.find(record->material_index);
			if (key == scene_store->registrations.scene_material_keys_by_index.end()) {
				continue;
			}
			HashMap<BatchingGPUStorage::MaterialKey, SceneMaterialEntry,
					BatchingGPUStorage::MaterialKey>::Iterator entry =
					scene_store->registrations.scene_materials.find(key->value);
			if (entry == scene_store->registrations.scene_materials.end()) {
				continue;
			}
			if (entry->value.reference_count > 1) {
				entry->value.reference_count--;
			} else {
				scene_store->registrations.scene_material_keys_by_index.remove(key);
				scene_store->registrations.scene_materials.remove(entry);
			}
		}
		scene_store->free_records(registration.first_record, registration.record_count);
	}
	registration = CustomGeometryInstance::SceneRegistration();
	if (scene_store && scene_store->registrations.scene_live_instances > 0) {
		--scene_store->registrations.scene_live_instances;
	}
}

bool ClusteredSurfaceResources::_validate_scene_registration(
		CustomGeometryInstance *p_instance, uint64_t p_mesh_revision,
		const RID *p_mesh_materials, uint32_t p_surface_count) {
	CustomGeometryInstance::SceneRegistration &registration =
			p_instance->get_scene_registration();
	if (!scene_store || !registration.valid || !p_instance->data) {
		return false;
	}

	const uint32_t change_mask = p_instance->take_scene_change_mask();
	if ((change_mask & (CustomGeometryInstance::SCENE_CHANGE_SKELETON |
							   CustomGeometryInstance::SCENE_CHANGE_MATERIAL_OVERRIDE |
							   CustomGeometryInstance::SCENE_CHANGE_MATERIAL_OVERLAY |
							   CustomGeometryInstance::SCENE_CHANGE_SURFACE_MATERIALS)) != 0) {
		return false;
	}
	if (registration.mesh_id != p_instance->data->base.get_id() ||
			registration.mesh_revision != p_mesh_revision) {
		return false;
	}
	// The pool releases a range when the generation of its surface changes, which
	// the mesh revision does not report.
	if (registration.release_epoch != scene_store->registrations.scene_release_epoch) {
		return false;
	}
	const HashMap<uint64_t, uint64_t>::ConstIterator release_entry =
			scene_store->registrations.scene_mesh_release_serial.find(registration.mesh_id);
	if (release_entry != scene_store->registrations.scene_mesh_release_serial.end() &&
			release_entry->value > registration.mesh_release_serial) {
		return false;
	}
	// A material that left the opaque paged path drops its index from the set
	// before the scan, so the records of this registration no longer own one.
	// The check only runs in a frame that withdrew something: otherwise the set
	// is the one the records were built against.
	if (scene_store->registrations.scene_material_withdrawals > 0) {
		if (!scene_store) {
			return false;
		}
		for (uint32_t offset = 0; offset < registration.record_count; offset++) {
			const GPUScene::SceneRecord *existing =
					scene_store->get_record(registration.first_record + offset);
			if (!existing ||
					!scene_store->registrations.scene_material_keys_by_index.has(existing->material_index)) {
				return false;
			}
		}
	}
	// mesh_surface_set_material() does not notify the instance, so compare the
	// material sum of the covered surfaces against the one at registration. The
	// array comes from the scan, so this costs one loop and no engine call.
	const uint32_t covered_surfaces =
			MIN(uint32_t(registration.surface_covered.size()), p_surface_count);
	uint64_t surface_material_sum = 0;
	for (uint32_t surface = 0; surface < covered_surfaces; surface++) {
		if (!registration.surface_covered[surface]) {
			continue;
		}
		surface_material_sum += p_mesh_materials[surface].get_id();
	}
	if (surface_material_sum != registration.surface_material_sum) {
		return false;
	}
	uint32_t alpha_bits = 0;
	uint32_t stored_alpha_bits = 0;
	memcpy(&alpha_bits, &p_instance->force_alpha, sizeof(float));
	memcpy(&stored_alpha_bits, &registration.force_alpha, sizeof(float));
	if (alpha_bits != stored_alpha_bits) {
		return false;
	}

	if ((change_mask & CustomGeometryInstance::SCENE_CHANGE_TRANSFORM) != 0) {
		if (!scene_store) {
			return false;
		}
		for (uint32_t offset = 0; offset < registration.record_count; offset++) {
			const GPUScene::SceneRecord *existing =
					scene_store->get_record(registration.first_record + offset);
			if (!existing) {
				return false;
			}
			GPUScene::SceneRecord record = *existing;
			store_affine_transform(p_instance->transform, record.transform_0);
			scene_store->write_record(registration.first_record + offset, record);
		}
	}
	return true;
}

bool ClusteredSurfaceResources::_register_scene_instance(
		CustomGeometryInstance *p_instance,
		uint64_t p_mesh_revision,
		const Vector<uint8_t> &p_surface_covered,
		const Vector<GPUScene::SceneRecord> &p_records,
		const Vector<BatchingGPUStorage::MaterialKey> &p_keys,
		const Vector<GPUBatching::MaterialRecord> &p_material_records,
		uint32_t &r_first_record) {
	r_first_record = GPUSceneStore::INVALID_RECORD_INDEX;
	if (!scene_store || !scene_culling || !gpu_storage || !p_instance->data ||
			p_records.is_empty() || p_keys.size() != p_records.size() ||
			p_material_records.size() != p_records.size() ||
			p_surface_covered.is_empty()) {
		return false;
	}

	uint32_t first_record = GPUSceneStore::INVALID_RECORD_INDEX;
	if (!scene_store->allocate_records(p_records.size(), first_record)) {
		scene_store->registrations.scene_overflow_count++;
		return false;
	}

	CustomGeometryInstance::SceneRegistration &registration =
			p_instance->get_scene_registration();
	registration.group_indices.clear();
	registration.group_counts.clear();

	for (uint32_t index = 0; index < uint32_t(p_records.size()); index++) {
		const BatchingGPUStorage::MaterialKey &key = p_keys[index];
		HashMap<BatchingGPUStorage::MaterialKey, SceneMaterialEntry,
				BatchingGPUStorage::MaterialKey>::Iterator entry =
				scene_store->registrations.scene_materials.find(key);
		if (entry == scene_store->registrations.scene_materials.end()) {
			const uint32_t material_index = gpu_storage->write_material(
					key, p_material_records[index]);
			if (material_index == BatchingGPUStorage::INVALID_RECORD_INDEX) {
				scene_store->free_records(first_record, p_records.size());
				scene_store->registrations.scene_overflow_count++;
				return false;
			}
			SceneMaterialEntry created;
			created.material_index = material_index;
			created.record = p_material_records[index];
			created.reference_count = 1;
			scene_store->registrations.scene_materials.insert(key, created);
			scene_store->registrations.scene_material_keys_by_index.insert(material_index, key);
			entry = scene_store->registrations.scene_materials.find(key);
		} else {
			entry->value.reference_count++;
		}

		GPUScene::SceneRecord record = p_records[index];
		record.material_index = entry->value.material_index;
		scene_store->write_record(first_record + index, record);

		const uint32_t group = record.geometry_page * GPUScene::CULL_CLASS_COUNT +
				record.cull_class;
		bool group_found = false;
		for (uint32_t position = 0;
				position < uint32_t(registration.group_indices.size()); position++) {
			if (registration.group_indices[position] == group) {
				registration.group_counts.write[position] += 1;
				group_found = true;
				break;
			}
		}
		if (!group_found) {
			registration.group_indices.push_back(group);
			registration.group_counts.push_back(1);
		}
	}
	for (uint32_t position = 0;
			position < uint32_t(registration.group_indices.size()); position++) {
		scene_culling->add_group_records(
				registration.group_indices[position],
				registration.group_counts[position]);
	}

	uint64_t surface_material_sum = 0;
	if (RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton()) {
		const RID registered_mesh = p_instance->data->base;
		for (uint32_t surface = 0;
				surface < uint32_t(p_surface_covered.size()); surface++) {
			if (!p_surface_covered[surface]) {
				continue;
			}
			surface_material_sum +=
					mesh_storage->mesh_surface_get_material(registered_mesh, surface)
							.get_id();
		}
	}
	registration.surface_material_sum = surface_material_sum;
	registration.valid = true;
	registration.first_record = first_record;
	registration.record_count = p_records.size();
	registration.mesh_id = p_instance->data->base.get_id();
	registration.mesh_revision = p_mesh_revision;
	registration.release_epoch = scene_store->registrations.scene_release_epoch;
	const HashMap<uint64_t, uint64_t>::ConstIterator release_entry =
			scene_store->registrations.scene_mesh_release_serial.find(registration.mesh_id);
	registration.mesh_release_serial = release_entry != scene_store->registrations.scene_mesh_release_serial.end()
			? release_entry->value
			: 0;
	registration.force_alpha = p_instance->force_alpha;
	registration.surface_covered = p_surface_covered;
	p_instance->take_scene_change_mask();
	scene_store->registrations.scene_registered_instances++;
	scene_store->registrations.scene_live_instances++;
	scene_store->registrations.scene_registered_records += p_records.size();
	r_first_record = first_record;
	return true;
}

const ClusteredSurfaceResources::MaterialResolution &ClusteredSurfaceResources::_resolve_material(RID p_material) {
	BatchingMaterialPagePool::Resolution *existing = material_page_pool->find_resolution(p_material);
	if (existing != nullptr) {
		existing->last_used_frame = material_resolution_frame;
		if (existing->last_resolved_frame ==
				material_resolution_frame) {
			return *existing;
		}
	}
	const uint64_t material_revision =
			RendererRD::MaterialStorage::get_singleton()->material_get_version(p_material);
	if (existing != nullptr) {
		if (existing->material_revision == material_revision) {
			if (existing->revision_check_serial ==
					material_resolution_check_serial) {
				existing->last_resolved_frame =
						material_resolution_frame;
				return *existing;
			}
			if (!_material_textures_changed(p_material, *existing)) {
				existing->revision_check_serial =
						material_resolution_check_serial;
				existing->last_resolved_frame =
						material_resolution_frame;
				return *existing;
			}
		}
		material_page_pool->remove_resolution(p_material);
		existing = nullptr;
	}

	MaterialResolution resolution;
	resolution.last_used_frame = material_resolution_frame;
	resolution.last_resolved_frame = material_resolution_frame;
	resolution.material_revision = material_revision;
	resolution.revision_check_serial = material_resolution_check_serial;
	resolution.albedo =
			_get_material_color(p_material).srgb_to_linear();
	Variant albedo_value = p_material.is_null()
			? Variant()
			: RendererRD::MaterialStorage::get_singleton()->material_get_param(
					  p_material, SNAME("albedo"));
	if (albedo_value.get_type() != Variant::COLOR) {
		const Color albedo_color = _get_material_color_param(
				p_material, SNAME("albedo_color"), resolution.albedo);
		resolution.albedo = albedo_color.srgb_to_linear();
	}
	resolution.emission = _get_material_color_param(
			p_material,
			SNAME("emission"),
			Color(0.0f, 0.0f, 0.0f, 1.0f))
								  .srgb_to_linear();
	const float emission_energy = _get_material_float_param(
			p_material, SNAME("emission_energy_multiplier"), 1.0f);
	resolution.emission.r *= emission_energy;
	resolution.emission.g *= emission_energy;
	resolution.emission.b *= emission_energy;
	bool normal_is_render_target = false;
	bool roughness_is_render_target = false;
	bool metallic_is_render_target = false;
	bool emission_is_render_target = false;
	bool ao_is_render_target = false;
	resolution.texture = _get_material_texture(
			p_material, SNAME("texture_albedo"),
			true,
			&resolution.texture_revision, &resolution.texture_is_render_target);
	resolution.normal_texture = _get_material_texture(
			p_material, SNAME("texture_normal"), false,
			&resolution.normal_revision, &normal_is_render_target);
	resolution.roughness_texture = _get_material_texture(
			p_material, SNAME("texture_roughness"), false,
			&resolution.roughness_revision, &roughness_is_render_target);
	resolution.metallic_texture = _get_material_texture(
			p_material, SNAME("texture_metallic"), false,
			&resolution.metallic_revision, &metallic_is_render_target);
	resolution.emission_texture = _get_material_texture(
			p_material, SNAME("texture_emission"), true,
			&resolution.emission_revision, &emission_is_render_target);
	resolution.ao_texture = _get_material_texture(
			p_material, SNAME("texture_ambient_occlusion"), false,
			&resolution.ao_revision, &ao_is_render_target);
	resolution.material_id = _get_material_id(p_material);
	resolution.sampler_class = CLAMP(
			RendererRD::MaterialStorage::get_singleton()->material_get_sampler_class(
					p_material),
			0U, SAMPLER_CLASS_COUNT - 1);
	resolution.roughness = CLAMP(
			_get_material_float_param(p_material, SNAME("roughness"), 1.0f),
			0.04f, 1.0f);
	resolution.metallic = CLAMP(
			_get_material_float_param(p_material, SNAME("metallic"), 0.0f),
			0.0f, 1.0f);
	resolution.blend_mode = RendererRD::MaterialStorage::get_singleton()
									->material_get_standard_blend_mode(p_material);
	resolution.render_priority =
			RendererRD::MaterialStorage::get_singleton()
					->material_get_render_priority(p_material);
	const String material_shader_code =
			RendererRD::MaterialStorage::get_singleton()
					->material_get_shader_code(p_material);
	if (RendererRD::MaterialStorage::get_singleton()
					->material_is_standard_shader(p_material)) {
		if (!material_shader_code.contains("Emission: Enabled")) {
			resolution.emission = Color(0.0f, 0.0f, 0.0f, 1.0f);
			resolution.emission_texture = RID();
		}
		if (!material_shader_code.contains("Normal Map: Enabled")) {
			resolution.normal_texture = RID();
		}
		if (!material_shader_code.contains(
					"Ambient Occlusion: Enabled")) {
			resolution.ao_texture = RID();
		}
	}
	const int billboard_mode = int(_get_material_float_param(
			p_material, SNAME("params_billboard_mode"),
			_get_material_float_param(
					p_material, SNAME("billboard_mode"), 0.0f)));
	resolution.unshaded = material_shader_code.contains("unshaded");
	resolution.depth_test = !material_shader_code.contains(
			"depth_test_disabled");
	resolution.depth_write =
			resolution.depth_test &&
			!material_shader_code.contains("depth_draw_never");
	resolution.use_vertex_color =
			material_shader_code.contains(
					"Vertex Color Use as Albedo: Enabled");
	resolution.vertex_color_srgb =
			material_shader_code.contains(
					"Vertex Color is sRGB: Enabled");
	resolution.use_point_size =
			material_shader_code.contains("Use Point Size: Enabled");
	resolution.point_size = MAX(
			_get_material_float_param(
					p_material,
					SNAME("params_point_size"),
					_get_material_float_param(
							p_material, SNAME("point_size"), 1.0f)),
			1.0f);
	resolution.billboard = billboard_mode != 0;
	resolution.fixed_size =
			material_shader_code.contains("Fixed Size: Enabled");
	resolution.overlay_flags = 0;
	resolution.overlay_flags |= resolution.use_vertex_color
			? OVERLAY_FLAG_VERTEX_COLOR
			: 0;
	resolution.overlay_flags |= resolution.vertex_color_srgb
			? OVERLAY_FLAG_SRGB_VERTEX_COLOR
			: 0;
	resolution.overlay_flags |= resolution.use_point_size
			? OVERLAY_FLAG_POINT_SIZE
			: 0;
	resolution.overlay_flags |= resolution.billboard
			? OVERLAY_FLAG_BILLBOARD
			: 0;
	resolution.overlay_flags |= resolution.fixed_size
			? OVERLAY_FLAG_FIXED_SIZE
			: 0;
	resolution.specular = CLAMP(
			_get_material_float_param(
					p_material, SNAME("specular"), 0.5f),
			0.0f, 1.0f);
	resolution.ao = 1.0f;
	resolution.alpha_scissor_threshold = 0.0f;
	// The cull mode is a fixed pipeline state of the standard material, not a
	// shader uniform, and its enum is not the BaseMaterial3D property order:
	// RSE::CullMode is disabled/front/back. Reading the parameter returned NIL
	// and every surface ended up back face culled.
	const RSE::CullMode cull_mode =
			p_material.is_valid()
			? RendererRD::MaterialStorage::get_singleton()
					->material_get_cull_mode(p_material)
			: RSE::CULL_MODE_BACK;
	resolution.cull_mode = cull_mode == RSE::CULL_MODE_DISABLED
			? RD::POLYGON_CULL_DISABLED
			: cull_mode == RSE::CULL_MODE_FRONT
			? RD::POLYGON_CULL_FRONT
			: RD::POLYGON_CULL_BACK;
	resolution.material_flags = resolution.texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_ALBEDO_TEXTURE
			: 0;
	resolution.material_flags |= resolution.normal_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_NORMAL_TEXTURE
			: 0;
	resolution.material_flags |= cull_mode == RSE::CULL_MODE_DISABLED
			? GPUBatching::MATERIAL_FLAG_DOUBLE_SIDED
			: 0;
	resolution.material_flags |= resolution.roughness_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_ROUGHNESS_TEXTURE
			: 0;
	resolution.material_flags |= resolution.metallic_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_METALLIC_TEXTURE
			: 0;
	resolution.material_flags |= resolution.ao_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_AO_TEXTURE
			: 0;
	resolution.material_flags |= resolution.emission_texture.is_valid()
			? GPUBatching::MATERIAL_FLAG_HAS_EMISSION_TEXTURE
			: 0;
	resolution.material_flags |=
			material_shader_code.contains("Emission Operator: Multiply")
			? GPUBatching::MATERIAL_FLAG_EMISSION_OP_MULTIPLY
			: 0;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material,
					 SNAME("metallic_texture_channel"),
					 SNAME("texture_metallic")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_METALLIC_CHANNEL_SHIFT;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material,
					 SNAME("roughness_texture_channel"),
					 SNAME("texture_roughness")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_ROUGHNESS_CHANNEL_SHIFT;
	resolution.material_flags |=
			(_get_material_texture_channel(
					 p_material,
					 SNAME("ao_texture_channel"),
					 SNAME("texture_ambient_occlusion")) &
					GPUBatching::MATERIAL_CHANNEL_MASK)
			<< GPUBatching::MATERIAL_AO_CHANNEL_SHIFT;
	const Vector3 uv1_scale = p_material.is_null()
			? Vector3(1.0f, 1.0f, 1.0f)
			: Vector3(RendererRD::MaterialStorage::get_singleton()->material_get_param(
					  p_material, SNAME("uv1_scale")));
	const Vector3 uv1_offset = p_material.is_null()
			? Vector3()
			: Vector3(RendererRD::MaterialStorage::get_singleton()->material_get_param(
					  p_material, SNAME("uv1_offset")));
	resolution.uv1_scale = Vector2(uv1_scale.x, uv1_scale.y);
	resolution.uv1_offset = Vector2(uv1_offset.x, uv1_offset.y);
	resolution.standard_shader_compatible =
			RendererRD::MaterialStorage::get_singleton()->material_is_standard_shader(
					p_material);
	resolution.deferred_parameter_compatible =
			RendererRD::MaterialStorage::get_singleton()
					->material_is_standard_shader_deferred_compatible(p_material);
	resolution.deferred_compatible =
			resolution.standard_shader_compatible &&
			resolution.deferred_parameter_compatible;
	if (!resolution.standard_shader_compatible) {
		resolution.use_vertex_color =
				resolution.use_vertex_color ||
				material_shader_code.contains("COLOR.");
		resolution.vertex_color_srgb =
				resolution.vertex_color_srgb ||
				material_shader_code.contains("OUTPUT_IS_SRGB");
		resolution.overlay_flags |= resolution.use_vertex_color
				? OVERLAY_FLAG_VERTEX_COLOR
				: 0;
		resolution.overlay_flags |= resolution.vertex_color_srgb
				? OVERLAY_FLAG_SRGB_VERTEX_COLOR
				: 0;
		if (material_shader_code.contains("ALPHA")) {
			resolution.transparent = true;
			resolution.depth_write = false;
		}
	}
	const BatchingMaterialPagePool::Placement fallback =
			material_page_pool->get_fallback();
	resolution.page = fallback;
	resolution.normal_page = fallback;
	resolution.roughness_page = fallback;
	resolution.metallic_page = fallback;
	resolution.ao_page = fallback;
	resolution.emission_page = fallback;
	if (!p_material.is_null()) {
		const Variant transparency = RendererRD::MaterialStorage::get_singleton()->material_get_param(
				p_material, SNAME("transparency"));
		resolution.transparent =
				resolution.transparent ||
				(transparency.get_type() == Variant::INT &&
						(int(transparency) == 1 ||
								int(transparency) >= 3));
		resolution.alpha_scissor_threshold = _get_material_float_param(
				p_material, SNAME("alpha_scissor_threshold"), 0.5f);
		const int transparency_mode = transparency.get_type() == Variant::INT
				? int(transparency)
				: 0;
		if (transparency_mode != 2) {
			resolution.alpha_scissor_threshold = 0.0f;
		}
	}
	if (!resolution.transparent) {
		resolution.transparent = resolution.albedo.a < 0.999f;
	}
	if (resolution.transparent) {
		resolution.depth_write = false;
	}
	String page_reason;
	auto ensure_page = [&](RID p_texture, uint64_t p_revision, bool p_render_target,
							   BatchingMaterialPagePool::BudgetClass p_budget_class,
							   BatchingMaterialPagePool::Placement &r_page) {
		if (p_texture.is_null()) {
			return true;
		}
		return material_page_pool->ensure_texture(
				p_texture, p_revision, p_render_target,
				resolution.sampler_class, p_budget_class,
				r_page, page_reason);
	};
	resolution.page_rendering = ensure_page(
			resolution.texture, resolution.texture_revision,
			resolution.texture_is_render_target,
			BatchingMaterialPagePool::BUDGET_CLASS_ALBEDO,
			resolution.page);
	resolution.deferred_textures_paged = resolution.page_rendering;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.normal_texture, resolution.normal_revision,
					normal_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_NORMAL,
					resolution.normal_page) &&
			resolution.deferred_textures_paged;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.roughness_texture,
					resolution.roughness_revision,
					roughness_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_PBR,
					resolution.roughness_page) &&
			resolution.deferred_textures_paged;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.metallic_texture,
					resolution.metallic_revision,
					metallic_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_PBR,
					resolution.metallic_page) &&
			resolution.deferred_textures_paged;
	resolution.deferred_textures_paged =
			ensure_page(
					resolution.ao_texture, resolution.ao_revision,
					ao_is_render_target,
					BatchingMaterialPagePool::BUDGET_CLASS_PBR,
					resolution.ao_page) &&
			resolution.deferred_textures_paged;
	const bool emission_page_ready = ensure_page(
			resolution.emission_texture,
			resolution.emission_revision,
			emission_is_render_target,
			BatchingMaterialPagePool::BUDGET_CLASS_EMISSION,
			resolution.emission_page);
	resolution.deferred_textures_paged =
			emission_page_ready && resolution.deferred_textures_paged;
	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_EMISSION_DIAGNOSTICS") == "1" &&
			resolution.emission_texture.is_valid()) {
		print_line(vformat(
				"[CustomRendererEmission] material=0x%x texture=0x%x "
				"page=%d layer=%d ready=%d reason=%s flags=0x%x "
				"color=%s specular=%f",
				p_material.get_id(),
				resolution.emission_texture.get_id(),
				resolution.emission_page.page,
				resolution.emission_page.layer,
				emission_page_ready ? 1 : 0,
				page_reason,
				resolution.material_flags,
				resolution.emission,
				resolution.specular));
	}
	return material_page_pool->store_resolution(p_material, resolution);
}
