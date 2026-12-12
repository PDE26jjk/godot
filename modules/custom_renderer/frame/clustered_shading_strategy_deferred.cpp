/**************************************************************************/
/*  clustered_shading_strategy_deferred.cpp                                         */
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


bool ClusteredSurfaceResources::_ensure_deferred_targets(RenderDataRD *p_render_data) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	ERR_FAIL_NULL_V(p_render_data, false);
	ERR_FAIL_COND_V(p_render_data->render_buffers.is_null(), false);

	Ref<RenderSceneBuffersRD> render_buffers = p_render_data->render_buffers;
	if (render_buffers->get_view_count() != 1 ||
			render_buffers->get_texture_samples() != RD::TEXTURE_SAMPLES_1) {
		return false;
	}
	const Vector2i size = render_buffers->get_internal_size();
	if (size.x <= 0 || size.y <= 0) {
		return false;
	}
	const RID depth_texture = render_buffers->get_depth_texture();
	if (depth_texture.is_null()) {
		return false;
	}
	if (deferred_framebuffer.is_valid() && deferred_size == size &&
			deferred_depth_texture == depth_texture) {
		return true;
	}

	_free_deferred_targets();
	auto create_texture = [&](RD::DataFormat p_format) {
		RD::TextureFormat format;
		format.width = size.x;
		format.height = size.y;
		format.depth = 1;
		format.array_layers = 1;
		format.mipmaps = 1;
		format.texture_type = RD::TEXTURE_TYPE_2D;
		format.format = p_format;
		format.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT |
				RD::TEXTURE_USAGE_SAMPLING_BIT;
		return rd->texture_create(format, RD::TextureView());
	};

	deferred_position_texture = create_texture(RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
	deferred_normal_roughness_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	deferred_albedo_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	deferred_material_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	deferred_emission_texture = create_texture(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	if (deferred_position_texture.is_null() ||
			deferred_normal_roughness_texture.is_null() ||
			deferred_albedo_texture.is_null() ||
			deferred_material_texture.is_null() ||
			deferred_emission_texture.is_null()) {
		_free_deferred_targets();
		return false;
	}

	Vector<RID> attachments{ deferred_position_texture, deferred_normal_roughness_texture,
		deferred_albedo_texture, deferred_material_texture, deferred_emission_texture };
	for (const SurfaceOutputs::Chunk &chunk : surface_variant.outputs) {
		const TextureDesc &desc = chunk.attachment;
		if (desc.type != RD::TEXTURE_TYPE_2D || desc.size_mode != TEXTURE_SIZE_INTERNAL ||
				desc.mipmaps != 1 || desc.array_layers != 1) {
			_free_deferred_targets();
			ERR_FAIL_V_MSG(false, "A surface output must match the base G-buffer extent and layers.");
		}
		RD::TextureFormat format;
		format.width = size.x;
		format.height = size.y;
		format.format = desc.format;
		format.usage_bits = desc.usage_bits | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
		const RID texture = rd->texture_create(format, RD::TextureView());
		if (texture.is_null()) {
			_free_deferred_targets();
			return false;
		}
		extra_attachments.push_back(texture);
		attachments.push_back(texture);
	}
	attachments.push_back(depth_texture);
	deferred_framebuffer = FramebufferCacheRD::get_singleton()->get_cache_multipass(attachments, {}, 1);
	if (deferred_framebuffer.is_null()) {
		_free_deferred_targets();
		return false;
	}

	deferred_size = size;
	deferred_depth_texture = depth_texture;
	deferred_lighting_uniform_set = RID();
	return true;
}

bool ClusteredSurfaceResources::_create_deferred_lighting_uniform_set(
		RenderDataRD *p_render_data) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	ERR_FAIL_NULL_V(p_render_data, false);
	if (!clustered_light_builder || !clustered_light_builder->is_ready()) {
		return false;
	}
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	const RID directional_shadow_texture = light_storage
			? light_storage->directional_shadow_get_texture()
			: RID();
	const RID positional_shadow_texture =
			light_storage && p_render_data->shadow_atlas.is_valid()
			? light_storage->shadow_atlas_get_texture(
					  p_render_data->shadow_atlas)
			: RID();
	if (deferred_lighting_uniform_set.is_valid() &&
			deferred_lighting_uniform_generation ==
					clustered_light_builder->get_resource_generation() &&
			deferred_directional_shadow_texture == directional_shadow_texture &&
			deferred_positional_shadow_texture == positional_shadow_texture) {
		return true;
	}
	if (deferred_lighting_uniform_set.is_valid() &&
			rd->uniform_set_is_valid(deferred_lighting_uniform_set)) {
		rd->free_rid(deferred_lighting_uniform_set);
	}
	deferred_lighting_uniform_set = RID();

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	for (RID texture : extra_attachments) {
		rd->free_rid(texture);
	}
	extra_attachments.clear();
	const RID textures[5] = {
		deferred_position_texture,
		deferred_normal_roughness_texture,
		deferred_albedo_texture,
		deferred_material_texture,
		deferred_emission_texture,
	};
	for (uint32_t texture = 0; texture < 5; texture++) {
		RD::Uniform texture_uniform;
		texture_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		texture_uniform.binding = 1 + texture;
		texture_uniform.append_id(samplers[5]);
		texture_uniform.append_id(textures[texture]);
		uniforms.push_back(texture_uniform);
	}

	RD::Uniform light_uniform;
	light_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	light_uniform.binding = 6;
	light_uniform.append_id(deferred_light_buffer);
	uniforms.push_back(light_uniform);
	RD::Uniform visible_light_uniform;
	visible_light_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	visible_light_uniform.binding = 8;
	visible_light_uniform.append_id(deferred_visible_light_buffer);
	uniforms.push_back(visible_light_uniform);
	RD::Uniform dfg_uniform;
	dfg_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	dfg_uniform.binding = 7;
	dfg_uniform.append_id(deferred_dfg_sampler);
	dfg_uniform.append_id(deferred_dfg_texture);
	uniforms.push_back(dfg_uniform);
	RD::Uniform cluster_offsets;
	cluster_offsets.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_offsets.binding = 9;
	cluster_offsets.append_id(clustered_light_builder->get_offsets_buffer());
	uniforms.push_back(cluster_offsets);
	RD::Uniform cluster_counts;
	cluster_counts.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_counts.binding = 10;
	cluster_counts.append_id(clustered_light_builder->get_counts_buffer());
	uniforms.push_back(cluster_counts);
	RD::Uniform local_indices;
	local_indices.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	local_indices.binding = 11;
	local_indices.append_id(clustered_light_builder->get_local_index_buffer());
	uniforms.push_back(local_indices);
	RD::Uniform global_indices;
	global_indices.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	global_indices.binding = 12;
	global_indices.append_id(clustered_light_builder->get_global_index_buffer());
	uniforms.push_back(global_indices);
	RD::Uniform cluster_runtime;
	cluster_runtime.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_runtime.binding = 13;
	cluster_runtime.append_id(clustered_light_builder->get_runtime_state_buffer());
	uniforms.push_back(cluster_runtime);
	RD::Uniform directional_shadow;
	directional_shadow.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	directional_shadow.binding = 14;
	directional_shadow.append_id(samplers[5]);
	directional_shadow.append_id(
			directional_shadow_texture.is_valid()
					? directional_shadow_texture
					: white_texture);
	uniforms.push_back(directional_shadow);
	RD::Uniform positional_shadow;
	positional_shadow.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	positional_shadow.binding = 15;
	positional_shadow.append_id(samplers[5]);
	positional_shadow.append_id(
			positional_shadow_texture.is_valid()
					? positional_shadow_texture
					: white_texture);
	uniforms.push_back(positional_shadow);
	RD::Uniform shadow_records;
	shadow_records.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	shadow_records.binding = 16;
	shadow_records.append_id(deferred_shadow_view_buffer);
	uniforms.push_back(shadow_records);
	deferred_lighting_uniform_set = rd->uniform_set_create(
			uniforms, deferred_lighting_shader, 0);
	deferred_directional_shadow_texture = directional_shadow_texture;
	deferred_positional_shadow_texture = positional_shadow_texture;
	deferred_lighting_uniform_generation =
			clustered_light_builder->get_resource_generation();
	return deferred_lighting_uniform_set.is_valid();
}

void ClusteredSurfaceResources::_free_deferred_targets() {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		return;
	}
	if (deferred_lighting_uniform_set.is_valid() &&
			rd->uniform_set_is_valid(deferred_lighting_uniform_set)) {
		if (OS::get_singleton()->get_environment(
					"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
			print_line(vformat(
					"[ClusteredDeferred] free uniform_set=0x%x",
					deferred_lighting_uniform_set.get_id()));
		}
		rd->free_rid(deferred_lighting_uniform_set);
	}
	deferred_lighting_uniform_set = RID();
	deferred_framebuffer = RID();
	for (RID texture : extra_attachments) {
		rd->free_rid(texture);
	}
	extra_attachments.clear();
	const RID textures[5] = {
		deferred_position_texture,
		deferred_normal_roughness_texture,
		deferred_albedo_texture,
		deferred_material_texture,
		deferred_emission_texture,
	};
	for (const RID &texture : textures) {
		if (texture.is_valid()) {
			if (OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_DEFERRED_LIFECYCLE_DIAGNOSTICS") == "1") {
				print_line(vformat(
						"[ClusteredDeferred] free texture=0x%x",
						texture.get_id()));
			}
			rd->free_rid(texture);
		}
	}
	deferred_position_texture = RID();
	deferred_normal_roughness_texture = RID();
	deferred_albedo_texture = RID();
	deferred_material_texture = RID();
	deferred_emission_texture = RID();
	deferred_depth_texture = RID();
	deferred_size = Vector2i();
}

void ClusteredSurfaceResources::_collect_deferred_lights(RenderDataRD *p_render_data) {
	deferred_light_count = 0;
	deferred_unsupported_light_count = 0;
	deferred_shadowed_light_count = 0;
	light_records_updated = 0;
	light_records_recycled = 0;
	deferred_visible_light_indices.clear();
	light_frame_serial++;
	for (const KeyValue<RID, uint32_t> &entry : light_record_slots) {
		light_record_present.write[entry.value] = 0;
	}
	if (!p_render_data || !p_render_data->lights) {
		return;
	}
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	ERR_FAIL_NULL(light_storage);

	const uint32_t light_total = MIN(
			p_render_data->lights->size(),
			ClusteredDeferred::MAX_LIGHT_RECORDS);
	for (uint32_t index = 0; index < light_total; index++) {
		const RID light_instance = (*p_render_data->lights)[index];
		const RID light = light_storage->light_instance_get_base_light(light_instance);
		if (light.is_null()) {
			continue;
		}
		const RSE::LightType type = light_storage->light_instance_get_type(light_instance);
		const Transform3D transform = light_storage->light_instance_get_base_transform(light_instance);
		const Color color = light_storage->light_get_color(light).srgb_to_linear();
		float energy = light_storage->light_get_param(
				light, RSE::LIGHT_PARAM_ENERGY);
		if (RendererSceneRenderRD::get_singleton()->is_using_physical_light_units()) {
			energy *= light_storage->light_get_param(
					light, RSE::LIGHT_PARAM_INTENSITY);
			if (type == RSE::LIGHT_OMNI) {
				energy *= 1.0f / (Math::PI * 4.0f);
			} else if (type == RSE::LIGHT_SPOT) {
				energy *= 1.0f / Math::PI;
			}
		} else {
			energy *= Math::PI;
		}
		if (p_render_data->camera_attributes.is_valid()) {
			energy *= RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(
					p_render_data->camera_attributes);
		}
		ClusteredDeferred::LightRecord record;
		record.position[0] = transform.origin.x;
		record.position[1] = transform.origin.y;
		record.position[2] = transform.origin.z;
		record.position[3] = 1.0f;
		const Vector3 direction = type == RSE::LIGHT_DIRECTIONAL
				? transform.basis.get_column(Vector3::AXIS_Z)
				: -transform.basis.get_column(Vector3::AXIS_Z);
		record.direction[0] = direction.x;
		record.direction[1] = direction.y;
		record.direction[2] = direction.z;
		record.direction[3] = light_storage->light_get_param(
				light, RSE::LIGHT_PARAM_SPECULAR);
		if (type != RSE::LIGHT_DIRECTIONAL) {
			record.direction[3] *= 2.0f;
		}
		record.color[0] = color.r;
		record.color[1] = color.g;
		record.color[2] = color.b;
		record.color[3] = energy;
		switch (type) {
			case RSE::LIGHT_DIRECTIONAL:
				record.type = ClusteredDeferred::LIGHT_TYPE_DIRECTIONAL;
				record.range = 1.0e30f;
				break;
			case RSE::LIGHT_OMNI:
				record.type = ClusteredDeferred::LIGHT_TYPE_OMNI;
				record.range = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_RANGE);
				// The shaders start from `light.attenuation` and multiply the
				// distance falloff into it, so leaving it at zero dropped every
				// punctual light before it could contribute.
				record.attenuation = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_ATTENUATION);
				break;
			case RSE::LIGHT_SPOT:
				record.type = ClusteredDeferred::LIGHT_TYPE_SPOT;
				record.range = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_RANGE);
				record.attenuation = light_storage->light_get_param(
						light, RSE::LIGHT_PARAM_ATTENUATION);
				break;
			default:
				deferred_unsupported_light_count++;
				continue;
		}
		record.attenuation = light_storage->light_get_param(
				light, RSE::LIGHT_PARAM_ATTENUATION);
		if (record.type == ClusteredDeferred::LIGHT_TYPE_SPOT) {
			const float spot_angle = light_storage->light_get_param(
					light, RSE::LIGHT_PARAM_SPOT_ANGLE);
			record.cos_outer = Math::cos(Math::deg_to_rad(spot_angle));
			record.spot_attenuation = light_storage->light_get_param(
					light, RSE::LIGHT_PARAM_SPOT_ATTENUATION);
		}
		const bool shadows_disabled =
				OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_DISABLE_SHADOWS") == "1";
		record.flags = !shadows_disabled &&
						light_storage->light_has_shadow(light)
				? ClusteredDeferred::LIGHT_FLAG_SHADOWED
				: 0;
		if ((record.flags & ClusteredDeferred::LIGHT_FLAG_SHADOWED) != 0) {
			deferred_shadowed_light_count++;
		}
		record.revision = uint32_t(light_storage->light_get_version(light));

		HashMap<RID, uint32_t>::Iterator existing =
				light_record_slots.find(light_instance);
		uint32_t slot = UINT32_MAX;
		if (existing != light_record_slots.end()) {
			slot = existing->value;
		} else if (!free_light_record_slots.is_empty()) {
			slot = free_light_record_slots[free_light_record_slots.size() - 1];
			free_light_record_slots.remove_at(free_light_record_slots.size() - 1);
			light_record_slots.insert(light_instance, slot);
			light_record_valid.write[slot] = 0;
		}
		if (slot == UINT32_MAX) {
			continue;
		}
		record.shadow_index = (record.flags &
									  ClusteredDeferred::LIGHT_FLAG_SHADOWED) != 0
				? slot * 4
				: UINT32_MAX;
		light_record_present.write[slot] = 1;
		light_record_last_used.write[slot] = light_frame_serial;
		if (light_record_valid[slot] == 0 ||
				memcmp(&light_record_cache[slot], &record,
						sizeof(ClusteredDeferred::LightRecord)) != 0) {
			light_record_cache.write[slot] = record;
			light_record_valid.write[slot] = 1;
			light_records_updated++;
			RD::get_singleton()->buffer_update(
					deferred_light_buffer,
					slot * sizeof(ClusteredDeferred::LightRecord),
					sizeof(ClusteredDeferred::LightRecord),
					&record);
		}
		deferred_visible_light_indices.push_back(slot);
	}
	deferred_light_count = deferred_visible_light_indices.size();
	if (deferred_light_count > 0) {
		RD::get_singleton()->buffer_update(
				deferred_visible_light_buffer,
				0,
				deferred_light_count * sizeof(uint32_t),
				deferred_visible_light_indices.ptr());
	}

	Vector<RID> expired;
	for (const KeyValue<RID, uint32_t> &entry : light_record_slots) {
		const uint32_t slot = entry.value;
		if (light_record_present[slot] != 0 ||
				light_frame_serial - light_record_last_used[slot] <
						GPUBatching::Budgets::FRAMES_IN_FLIGHT) {
			continue;
		}
		light_record_valid.write[slot] = 0;
		free_light_record_slots.push_back(slot);
		light_records_recycled++;
		expired.push_back(entry.key);
	}
	for (const RID &light_instance : expired) {
		light_record_slots.erase(light_instance);
	}
}
