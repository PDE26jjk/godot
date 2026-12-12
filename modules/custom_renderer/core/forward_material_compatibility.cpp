/**************************************************************************/
/*  forward_material_compatibility.cpp                                    */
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

#include "core/forward_material_compatibility.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererSceneRenderImplementation;

namespace {

struct DrawItemComparator {
	bool operator()(const ForwardSceneMaterialPass::DrawItem &p_a, const ForwardSceneMaterialPass::DrawItem &p_b) const {
		if (p_a.render_priority != p_b.render_priority) {
			return p_a.render_priority < p_b.render_priority;
		}
		if (!Math::is_equal_approx(p_a.depth, p_b.depth)) {
			return p_a.depth > p_b.depth;
		}
		if (p_a.material != p_b.material) {
			return p_a.material.get_id() < p_b.material.get_id();
		}
		if (p_a.mesh != p_b.mesh) {
			return p_a.mesh.get_id() < p_b.mesh.get_id();
		}
		return p_a.surface_index < p_b.surface_index;
	}
};

} // namespace

ForwardSceneMaterialPass::ForwardSceneMaterialPass(
		SceneShaderForwardClustered *p_scene_shader) :
		scene_shader(p_scene_shader) {
	ERR_FAIL_NULL(scene_shader);
	implementation_uniform_buffer_size =
			RenderForwardClustered::get_render_pass_uniform_buffer_size();
	instance_data_stride =
			RenderForwardClustered::get_scene_instance_data_size();
	Vector<uint8_t> implementation_data;
	implementation_data.resize(implementation_uniform_buffer_size);
	memset(implementation_data.ptrw(), 0, implementation_data.size());
	implementation_uniform_buffer =
			RD::get_singleton()->uniform_buffer_create(
					implementation_uniform_buffer_size,
					implementation_data);
	Vector<uint8_t> voxel_gi_data;
	voxel_gi_data.resize(4096);
	memset(voxel_gi_data.ptrw(), 0, voxel_gi_data.size());
	voxel_gi_fallback_buffer =
			RD::get_singleton()->uniform_buffer_create(
					voxel_gi_data.size(), voxel_gi_data);
	lightmap_fallback_buffer =
			RD::get_singleton()->storage_buffer_create(
					voxel_gi_data.size(), voxel_gi_data);
	lightmap_capture_fallback_buffer =
			RD::get_singleton()->storage_buffer_create(
					voxel_gi_data.size(), voxel_gi_data);
	sdfgi_fallback_uniform_buffer =
			RD::get_singleton()->uniform_buffer_create(
					voxel_gi_data.size(), voxel_gi_data);
}

ForwardSceneMaterialPass::~ForwardSceneMaterialPass() {
	release();
}

void ForwardSceneMaterialPass::_free_frame_resources() {
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		if (render_pass_uniform_set.is_valid() &&
				rd->uniform_set_is_valid(render_pass_uniform_set)) {
			rd->free_rid(render_pass_uniform_set);
		}
		if (instance_data_buffer.is_valid()) {
			rd->free_rid(instance_data_buffer);
		}
	}
	render_pass_uniform_set = RID();
	instance_data_buffer = RID();
	render_pass_framebuffer = RID();
	instance_data_capacity = 0;
}

void ForwardSceneMaterialPass::release() {
	_free_frame_resources();
	if (RD::get_singleton() && implementation_uniform_buffer.is_valid()) {
		RD::get_singleton()->free_rid(implementation_uniform_buffer);
	}
	if (RD::get_singleton() && scene_uniform_buffer.is_valid()) {
		RD::get_singleton()->free_rid(scene_uniform_buffer);
	}
	if (RD::get_singleton() && voxel_gi_fallback_buffer.is_valid()) {
		RD::get_singleton()->free_rid(voxel_gi_fallback_buffer);
	}
	if (RD::get_singleton() && scene_base_uniform_set.is_valid()) {
		RD::get_singleton()->free_rid(scene_base_uniform_set);
	}
	if (RD::get_singleton() && lightmap_fallback_buffer.is_valid()) {
		RD::get_singleton()->free_rid(lightmap_fallback_buffer);
	}
	if (RD::get_singleton() && lightmap_capture_fallback_buffer.is_valid()) {
		RD::get_singleton()->free_rid(lightmap_capture_fallback_buffer);
	}
	if (RD::get_singleton() && sdfgi_fallback_uniform_buffer.is_valid()) {
		RD::get_singleton()->free_rid(sdfgi_fallback_uniform_buffer);
	}
	implementation_uniform_buffer = RID();
	scene_uniform_buffer = RID();
	voxel_gi_fallback_buffer = RID();
	scene_base_uniform_set = RID();
	lightmap_fallback_buffer = RID();
	lightmap_capture_fallback_buffer = RID();
	sdfgi_fallback_uniform_buffer = RID();
	prepared_items.clear();
	failure_keys.clear();
	diagnostic_signatures.clear();
	submission_diagnostic_signatures.clear();
	shader_source_diagnostic_signatures.clear();
	synchronized_material_versions.clear();
	last_prepared_draw_count = 0;
	last_submitted_draw_count = 0;
}

void ForwardSceneMaterialPass::_report_failure_once(
		uint64_t p_key,
		const char *p_reason,
		RID p_material) {
	if (failure_keys.has(p_key)) {
		return;
	}
	failure_keys.insert(p_key);
	WARN_PRINT(vformat(
			"[CustomRendererForwardMaterial] omitted material=0x%x reason=%s",
			p_material.get_id(),
			p_reason));
}

bool ForwardSceneMaterialPass::_prepare_item(
		const DrawItem &p_item,
		RID p_framebuffer,
		RID p_scene_uniform_buffer,
		Vector<uint8_t> &r_instance_data,
		PreparedItem &r_prepared) {
	RendererRD::MaterialStorage *material_storage =
			RendererRD::MaterialStorage::get_singleton();
	RendererRD::MeshStorage *mesh_storage =
			RendererRD::MeshStorage::get_singleton();
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(material_storage, false);
	ERR_FAIL_NULL_V(mesh_storage, false);
	ERR_FAIL_NULL_V(rd, false);

	void *surface = mesh_storage->mesh_get_surface(
			p_item.mesh, p_item.surface_index);
	if (!surface) {
		_report_failure_once(
				(p_item.mesh.get_id()) ^ (uint64_t(p_item.surface_index) << 32),
				"missing_surface",
				p_item.material);
		return false;
	}

	const RID material_rid = p_item.material.is_valid()
			? p_item.material
			: scene_shader->default_material;
	const uint64_t material_version =
			material_storage->material_get_version(material_rid);
	HashMap<RID, uint64_t>::Iterator synchronized =
			synchronized_material_versions.find(material_rid);
	if (synchronized == synchronized_material_versions.end() ||
			synchronized->value != material_version) {
		material_storage->material_update_now(material_rid);
		if (synchronized == synchronized_material_versions.end()) {
			synchronized_material_versions.insert(
					material_rid, material_version);
		} else {
			synchronized->value = material_version;
		}
	}
	SceneShaderForwardClustered::MaterialData *material =
			static_cast<SceneShaderForwardClustered::MaterialData *>(
					material_storage->material_get_data(
							material_rid,
							RendererRD::MaterialStorage::SHADER_TYPE_3D));
	if (!material || !material->shader_data ||
			!material->shader_data->is_valid()) {
		_report_failure_once(
				(p_item.material.get_id()) | (1ULL << 63),
				"material_shader_unavailable",
				material_rid);
		return false;
	}
	if (material->next_pass.is_valid()) {
		_report_failure_once(
				(p_item.material.get_id()) | (2ULL << 63),
				"material_next_pass_unavailable",
				material_rid);
		return false;
	}

	SceneShaderForwardClustered::ShaderData *shader = material->shader_data;
	r_prepared.shader = shader;
	r_prepared.transparent = shader->uses_alpha_pass();
	r_prepared.render_priority = p_item.render_priority;
	r_prepared.depth = p_item.depth;
	r_prepared.emulate_point_size =
			shader->uses_point_size && scene_shader->emulate_point_size;

	uint32_t color_pass_flags = r_prepared.transparent
			? SceneShaderForwardClustered::PIPELINE_COLOR_PASS_FLAG_TRANSPARENT
			: 0;
	uint64_t input_mask = shader->get_vertex_input_mask(
			SceneShaderForwardClustered::PIPELINE_VERSION_COLOR_PASS,
			color_pass_flags,
			false);
	if (input_mask == 0) {
		_report_failure_once(
				(uint64_t(reinterpret_cast<uintptr_t>(shader)) << 1) | 1,
				"vertex_input_mask_unavailable",
				p_item.material);
		return false;
	}

	RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
	const bool instanced_surface = p_item.multimesh.is_valid();
	if (p_item.mesh_instance.is_valid()) {
		mesh_storage->mesh_instance_surface_get_vertex_arrays_and_format(
				p_item.mesh_instance,
				p_item.surface_index,
				input_mask,
				false,
				r_prepared.emulate_point_size,
				r_prepared.vertex_array,
				vertex_format);
	} else {
		mesh_storage->mesh_surface_get_vertex_arrays_and_format(
				surface,
				input_mask,
				instanced_surface,
				r_prepared.emulate_point_size,
				r_prepared.vertex_array,
				vertex_format);
	}
	if (r_prepared.vertex_array.is_null() ||
			vertex_format == RD::INVALID_FORMAT_ID) {
		_report_failure_once(
				(p_item.mesh_instance.is_valid()
								? p_item.mesh_instance.get_id()
								: p_item.mesh.get_id()) |
						(uint64_t(input_mask) << 32),
				"active_vertex_format_unavailable",
				p_item.material);
		return false;
	}

	const RSE::PrimitiveType primitive =
			mesh_storage->mesh_surface_get_primitive(surface);
	r_prepared.input_mask = input_mask;
	r_prepared.source_format =
			mesh_storage->mesh_surface_get_format(surface);
	r_prepared.vertex_format = vertex_format;
	const RD::FramebufferFormatID framebuffer_format =
			rd->framebuffer_get_format(p_framebuffer);
	SceneShaderForwardClustered::ShaderData::CullVariant cull_variant =
			p_item.mirror
			? SceneShaderForwardClustered::ShaderData::CULL_VARIANT_REVERSED
			: SceneShaderForwardClustered::ShaderData::CULL_VARIANT_NORMAL;

	SceneShaderForwardClustered::ShaderData::PipelineKey &pipeline_key =
			r_prepared.pipeline_key;
	pipeline_key = {};
	pipeline_key.vertex_format_id = vertex_format;
	pipeline_key.framebuffer_format_id = framebuffer_format;
	pipeline_key.cull_mode = shader->get_cull_mode_from_cull_variant(cull_variant);
	pipeline_key.primitive_type = primitive;
	pipeline_key.version =
			SceneShaderForwardClustered::PIPELINE_VERSION_COLOR_PASS;
	pipeline_key.color_pass_flags = color_pass_flags;
	pipeline_key.shader_specialization = scene_shader->default_specialization;
	if (instanced_surface) {
		pipeline_key.shader_specialization.multimesh = true;
		pipeline_key.shader_specialization.multimesh_format_2d =
				mesh_storage->multimesh_get_transform_format(
						p_item.multimesh) == RSE::MULTIMESH_TRANSFORM_2D;
		pipeline_key.shader_specialization.multimesh_has_color =
				mesh_storage->multimesh_uses_colors(p_item.multimesh);
		pipeline_key.shader_specialization.multimesh_has_custom_data =
				mesh_storage->multimesh_uses_custom_data(p_item.multimesh);
	}
	pipeline_key.wireframe = false;
	pipeline_key.ubershader = false;

	r_prepared.pipeline = shader->pipeline_hash_map.get_pipeline(
			pipeline_key,
			pipeline_key.hash(),
			true,
			RSE::PIPELINE_SOURCE_DRAW);
	if (r_prepared.pipeline.is_null()) {
		_report_failure_once(
				(uint64_t(reinterpret_cast<uintptr_t>(shader)) << 1) | 2,
				"pipeline_creation_failed",
				p_item.material);
		return false;
	}

	r_prepared.material_uniform_set = material->uniform_set;
	if (r_prepared.material_uniform_set.is_null() &&
			(shader->ubo_size != 0 || !shader->texture_uniforms.is_empty())) {
		_report_failure_once(
				(uint64_t(reinterpret_cast<uintptr_t>(material)) << 1) | 1,
				"material_uniform_set_unavailable",
				p_item.material);
		return false;
	}

	if (p_item.skeleton.is_valid()) {
		r_prepared.transform_uniform_set =
				mesh_storage->skeleton_get_3d_uniform_set(
						p_item.skeleton,
						scene_shader->default_shader_rd,
						SceneShaderForwardClustered::TRANSFORMS_UNIFORM_SET);
	} else if (instanced_surface) {
		r_prepared.transform_uniform_set =
				mesh_storage->multimesh_get_3d_uniform_set(
						p_item.multimesh,
						scene_shader->default_shader_rd,
						SceneShaderForwardClustered::TRANSFORMS_UNIFORM_SET);
	} else {
		r_prepared.transform_uniform_set =
				scene_shader->default_vec4_xform_uniform_set;
	}

	r_prepared.vertex_count =
			mesh_storage->mesh_surface_get_vertex_count(surface);
	r_prepared.instance_count = p_item.instance_count;
	if (!r_prepared.emulate_point_size) {
		r_prepared.index_array =
				mesh_storage->mesh_surface_get_index_array(surface, 0);
	}

	const uint64_t surface_format =
			mesh_storage->mesh_surface_get_format(surface);
	AABB surface_aabb(Vector3(), Vector3(1.0f, 1.0f, 1.0f));
	Vector4 uv_scale;
	if (surface_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) {
		surface_aabb = mesh_storage->mesh_surface_get_aabb(surface);
		uv_scale = mesh_storage->mesh_surface_get_uv_scale(surface);
	}
	uint32_t instance_flags = p_item.instance_flags;
	if (p_item.non_uniform_scale) {
		instance_flags |=
				SceneShaderForwardClustered::INSTANCE_DATA_FLAG_NON_UNIFORM_SCALE;
	}
	if (instanced_surface) {
		instance_flags |= INSTANCE_DATA_FLAG_MULTIMESH;
		if (mesh_storage->multimesh_get_transform_format(p_item.multimesh) ==
				RSE::MULTIMESH_TRANSFORM_2D) {
			instance_flags |= INSTANCE_DATA_FLAG_MULTIMESH_FORMAT_2D;
		}
		if (mesh_storage->multimesh_uses_colors(p_item.multimesh)) {
			instance_flags |= INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR;
		}
		if (mesh_storage->multimesh_uses_custom_data(p_item.multimesh)) {
			instance_flags |= INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA;
		}
		if (mesh_storage->multimesh_uses_indirect(p_item.multimesh)) {
			instance_flags |= INSTANCE_DATA_FLAG_MULTIMESH_INDIRECT;
		}
	}

	r_prepared.instance_data_offset = r_instance_data.size();
	const uint32_t old_size = r_instance_data.size();
	r_instance_data.resize(old_size + instance_data_stride);
	RenderForwardClustered::write_scene_instance_data(
			r_instance_data.ptrw() + old_size,
			p_item.transform,
			instance_flags,
			p_item.layer_mask,
			p_item.shader_uniforms_offset,
			surface_aabb,
			uv_scale);

	(void)p_scene_uniform_buffer;
	return true;
}

RID ForwardSceneMaterialPass::_create_scene_base_uniform_set() {
	RenderingDevice *rd = RD::get_singleton();
	RendererRD::LightStorage *light_storage =
			RendererRD::LightStorage::get_singleton();
	RendererRD::MaterialStorage *material_storage =
			RendererRD::MaterialStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage =
			RendererRD::TextureStorage::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	ERR_FAIL_NULL_V(light_storage, RID());
	ERR_FAIL_NULL_V(material_storage, RID());
	ERR_FAIL_NULL_V(texture_storage, RID());

	LocalVector<RD::Uniform> uniforms;
	auto add_storage_buffer = [&](uint32_t p_binding, RID p_buffer) {
		RD::Uniform uniform;
		uniform.binding = p_binding;
		uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		uniform.append_id(p_buffer);
		uniforms.push_back(uniform);
	};
	auto add_uniform_buffer = [&](uint32_t p_binding, RID p_buffer) {
		RD::Uniform uniform;
		uniform.binding = p_binding;
		uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
		uniform.append_id(p_buffer);
		uniforms.push_back(uniform);
	};
	auto add_texture = [&](uint32_t p_binding, RID p_texture) {
		RD::Uniform uniform;
		uniform.binding = p_binding;
		uniform.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		uniform.append_id(p_texture);
		uniforms.push_back(uniform);
	};
	auto add_sampler = [&](uint32_t p_binding, RID p_sampler) {
		RD::Uniform uniform;
		uniform.binding = p_binding;
		uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
		uniform.append_id(p_sampler);
		uniforms.push_back(uniform);
	};

	add_sampler(2, scene_shader->shadow_sampler);
	add_storage_buffer(3, light_storage->get_omni_light_buffer());
	add_storage_buffer(4, light_storage->get_spot_light_buffer());
	add_storage_buffer(5, light_storage->get_area_light_buffer());
	add_storage_buffer(6, light_storage->get_reflection_probe_buffer());
	add_uniform_buffer(7, light_storage->get_directional_light_buffer());
	add_storage_buffer(8, lightmap_fallback_buffer);
	add_storage_buffer(9, lightmap_capture_fallback_buffer);
	add_texture(10, texture_storage->decal_atlas_get_texture());
	add_texture(11, texture_storage->decal_atlas_get_texture_srgb());
	add_storage_buffer(12, texture_storage->get_decal_buffer());
	add_storage_buffer(
			13,
			material_storage->global_shader_uniforms_get_storage_buffer());
	add_uniform_buffer(14, sdfgi_fallback_uniform_buffer);
	add_sampler(
			15,
			material_storage->sampler_rd_get_default(
					RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS,
					RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED));

	const RID white_2d = texture_storage->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	for (uint32_t binding = 16; binding <= 19; binding++) {
		add_texture(binding, white_2d);
	}
	RID area_light_atlas =
			texture_storage->area_light_atlas_get_texture();
	add_texture(20, area_light_atlas.is_valid() ? area_light_atlas : white_2d);

	return rd->uniform_set_create(
			uniforms,
			scene_shader->default_shader_rd,
			SceneShaderForwardClustered::SCENE_UNIFORM_SET);
}

RID ForwardSceneMaterialPass::_create_render_pass_uniform_set(
		RenderDataRD *p_render_data,
		RID p_instance_buffer) {
	RendererRD::TextureStorage *texture_storage =
			RendererRD::TextureStorage::get_singleton();
	RendererRD::MaterialStorage *material_storage =
			RendererRD::MaterialStorage::get_singleton();
	ERR_FAIL_NULL_V(texture_storage, RID());
	ERR_FAIL_NULL_V(material_storage, RID());
	ERR_FAIL_NULL_V(p_render_data, RID());
	ERR_FAIL_NULL_V(p_render_data->scene_data, RID());

	const RendererRD::MaterialStorage::Samplers &samplers =
			material_storage->samplers_rd_get_default();
	LocalVector<RD::Uniform> uniforms;

	RD::Uniform scene_uniform;
	scene_uniform.binding = 0;
	scene_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	scene_uniform.append_id(scene_uniform_buffer);
	uniforms.push_back(scene_uniform);

	RD::Uniform implementation_uniform;
	implementation_uniform.binding = 1;
	implementation_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	implementation_uniform.append_id(implementation_uniform_buffer);
	uniforms.push_back(implementation_uniform);

	RD::Uniform instance_uniform;
	instance_uniform.binding = 2;
	instance_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC;
	instance_uniform.append_id(p_instance_buffer);
	uniforms.push_back(instance_uniform);

	RD::Uniform radiance_uniform;
	radiance_uniform.binding = 3;
	radiance_uniform.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	radiance_uniform.append_id(texture_storage->texture_rd_get_default(
			RendererSceneRenderRD::get_singleton()
							->is_using_radiance_octmap_array()
					? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK
					: RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK));
	uniforms.push_back(radiance_uniform);

	RD::Uniform reflection_uniform;
	reflection_uniform.binding = 4;
	reflection_uniform.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	reflection_uniform.append_id(texture_storage->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK));
	uniforms.push_back(reflection_uniform);

	for (int binding = 5; binding <= 6; binding++) {
		RD::Uniform shadow_uniform;
		shadow_uniform.binding = binding;
		shadow_uniform.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		shadow_uniform.append_id(texture_storage->texture_rd_get_default(
				RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH));
		uniforms.push_back(shadow_uniform);
	}

	Vector<RID> lightmap_textures;
	lightmap_textures.resize(SceneShaderForwardClustered::MAX_LIGHTMAPS * 2);
	const RID white_array = texture_storage->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
	for (RID &texture : lightmap_textures) {
		texture = white_array;
	}
	uniforms.push_back(RD::Uniform(
			RD::UNIFORM_TYPE_TEXTURE, 7, lightmap_textures));

	RD::Uniform voxel_gi_textures;
	voxel_gi_textures.binding = 8;
	voxel_gi_textures.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	const RID white_3d = texture_storage->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
	for (uint32_t i = 0;
			i < SceneShaderForwardClustered::MAX_VOXEL_GI_INSTANCESS; i++) {
		voxel_gi_textures.append_id(white_3d);
	}
	uniforms.push_back(voxel_gi_textures);

	RD::Uniform cluster_uniform;
	cluster_uniform.binding = 9;
	cluster_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	cluster_uniform.append_id(scene_shader->default_vec4_xform_buffer);
	uniforms.push_back(cluster_uniform);

	for (uint32_t binding = 10; binding <= 11; binding++) {
		RD::Uniform sampler_uniform;
		sampler_uniform.binding = binding;
		sampler_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
		sampler_uniform.append_id(samplers.get_sampler(
				RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS,
				RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED));
		uniforms.push_back(sampler_uniform);
	}
	samplers.append_uniforms(uniforms, 12);

	const Ref<RenderSceneBuffersRD> render_buffers =
			p_render_data->render_buffers;
	RID back_depth_texture;
	RID back_buffer_texture;
	if (render_buffers.is_valid()) {
		if (render_buffers->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)) {
			back_depth_texture =
					render_buffers->get_texture(
							RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
		}
		back_buffer_texture =
				render_buffers->get_back_buffer_texture();
	}

	const RID black_array = texture_storage->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK);
	for (uint32_t binding = 24; binding <= 29; binding++) {
		RD::Uniform texture_uniform;
		texture_uniform.binding = binding;
		texture_uniform.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		texture_uniform.append_id(
				binding == 24
						? (back_depth_texture.is_valid()
										? back_depth_texture
										: texture_storage->texture_rd_get_default(
												  RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH))
						: binding == 25 && back_buffer_texture.is_valid()
								? back_buffer_texture
						: binding == 26
								? texture_storage->texture_rd_get_default(
										  RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_NORMAL)
								: texture_storage->texture_rd_get_default(
										  RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK));
		uniforms.push_back(texture_uniform);
	}

	RD::Uniform sdfgi_probe;
	sdfgi_probe.binding = 30;
	sdfgi_probe.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	sdfgi_probe.append_id(white_array);
	uniforms.push_back(sdfgi_probe);

	RD::Uniform sdfgi_occlusion;
	sdfgi_occlusion.binding = 31;
	sdfgi_occlusion.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	sdfgi_occlusion.append_id(white_3d);
	uniforms.push_back(sdfgi_occlusion);

	RD::Uniform voxel_gi_buffer;
	voxel_gi_buffer.binding = 32;
	voxel_gi_buffer.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	voxel_gi_buffer.append_id(voxel_gi_fallback_buffer);
	uniforms.push_back(voxel_gi_buffer);

	for (uint32_t binding = 33; binding <= 37; binding++) {
		RD::Uniform texture_uniform;
		texture_uniform.binding = binding;
		texture_uniform.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		texture_uniform.append_id(
				binding == 33
						? texture_storage->texture_rd_get_default(
								  RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE)
						: binding == 37 ? black_array
										: texture_storage->texture_rd_get_default(
												  RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK));
		uniforms.push_back(texture_uniform);
	}

#ifdef MODULE_TEXTURE_STREAMING_ENABLED
	RD::Uniform feedback_uniform;
	feedback_uniform.binding = 38;
	feedback_uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	feedback_uniform.append_id(
			scene_shader->default_material_feedback_buffer);
	uniforms.push_back(feedback_uniform);
#endif

	return UniformSetCacheRD::get_singleton()->get_cache_vec(
			scene_shader->get_default_shader_rd(false),
			SceneShaderForwardClustered::RENDER_PASS_UNIFORM_SET,
			uniforms);
}

bool ForwardSceneMaterialPass::prepare(
		RenderDataRD *p_render_data,
		RID p_framebuffer,
		const LocalVector<DrawItem> &p_items) {
	prepared_items.clear();
	last_prepared_draw_count = 0;
	last_submitted_draw_count = 0;
	if (p_items.is_empty()) {
		return true;
	}

	ERR_FAIL_NULL_V(p_render_data, false);
	ERR_FAIL_NULL_V(p_render_data->scene_data, false);
	ERR_FAIL_NULL_V(scene_shader, false);
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (scene_uniform_buffer.is_null()) {
		scene_uniform_buffer =
				p_render_data->scene_data->create_uniform_buffer();
		ERR_FAIL_COND_V(scene_uniform_buffer.is_null(), false);
	}
	const Size2i internal_size =
			p_render_data->render_buffers->get_internal_size();
	p_render_data->scene_data->update_ubo(
			scene_uniform_buffer,
			RSE::VIEWPORT_DEBUG_DRAW_DISABLED,
			p_render_data->environment,
			p_render_data->reflection_probe,
			p_render_data->camera_attributes,
			false,
			internal_size,
			Vector2(internal_size),
			Color(0.0f, 0.0f, 0.0f, 1.0f),
			1.0f,
			false,
			false);
	if (scene_base_uniform_set.is_null() ||
			!rd->uniform_set_is_valid(scene_base_uniform_set)) {
		scene_base_uniform_set = _create_scene_base_uniform_set();
		ERR_FAIL_COND_V(scene_base_uniform_set.is_null(), false);
	}

	Vector<DrawItem> sorted_items;
	sorted_items.reserve(p_items.size());
	for (const DrawItem &item : p_items) {
		sorted_items.push_back(item);
	}
	sorted_items.sort_custom<DrawItemComparator>();

	Vector<uint8_t> instance_data;
	instance_data.reserve(sorted_items.size() * instance_data_stride);
	prepared_items.reserve(sorted_items.size());
	for (const DrawItem &item : sorted_items) {
		PreparedItem prepared;
		if (_prepare_item(
					item,
					p_framebuffer,
					p_render_data->scene_data->get_uniform_buffer(),
					instance_data,
					prepared)) {
			prepared_items.push_back(prepared);
		}
	}
	if (prepared_items.is_empty()) {
		return true;
	}

	const uint32_t required_instance_bytes = instance_data.size();
	if (instance_data_buffer.is_null() ||
			instance_data_capacity < required_instance_bytes) {
		if (render_pass_uniform_set.is_valid() &&
				rd->uniform_set_is_valid(render_pass_uniform_set)) {
			rd->free_rid(render_pass_uniform_set);
		}
		render_pass_uniform_set = RID();
		if (instance_data_buffer.is_valid()) {
			rd->free_rid(instance_data_buffer);
		}
		instance_data_capacity =
				MAX(required_instance_bytes, uint32_t(4096));
		Vector<uint8_t> initial_data;
		initial_data.resize(instance_data_capacity);
		memcpy(
				initial_data.ptrw(),
				instance_data.ptr(),
				required_instance_bytes);
		instance_data_buffer = rd->storage_buffer_create(
				instance_data_capacity,
				initial_data,
				0,
				RD::BUFFER_CREATION_DYNAMIC_PERSISTENT_BIT);
		if (instance_data_buffer.is_null()) {
			prepared_items.clear();
			instance_data_capacity = 0;
			return false;
		}
	} else {
		rd->buffer_update(
				instance_data_buffer,
				0,
				required_instance_bytes,
				instance_data.ptr());
	}

	if (render_pass_uniform_set.is_null() ||
			!rd->uniform_set_is_valid(render_pass_uniform_set) ||
			render_pass_framebuffer != p_framebuffer) {
		if (render_pass_uniform_set.is_valid() &&
				rd->uniform_set_is_valid(render_pass_uniform_set)) {
			rd->free_rid(render_pass_uniform_set);
		}
		render_pass_uniform_set = _create_render_pass_uniform_set(
				p_render_data, instance_data_buffer);
		render_pass_framebuffer = p_framebuffer;
	}
	if (render_pass_uniform_set.is_null()) {
		prepared_items.clear();
		return false;
	}

	last_prepared_draw_count = prepared_items.size();
	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_EDITOR_OVERLAY_DIAGNOSTICS") == "1") {
		uint32_t layer_mask = 0;
		for (const DrawItem &item : sorted_items) {
			layer_mask |= item.layer_mask;
		}
		const uint64_t signature =
				uint64_t(sorted_items.size()) << 32 | layer_mask;
		if (!diagnostic_signatures.has(signature)) {
			diagnostic_signatures.insert(signature);
			print_line(vformat(
					"[CustomRendererForwardMaterial] input=%d prepared=%d layers=0x%08x",
					int(sorted_items.size()),
					int(prepared_items.size()),
					layer_mask));
			for (uint32_t index = 0;
					index < MIN(prepared_items.size(), 16U);
					index++) {
				const DrawItem &item = sorted_items[index];
				const PreparedItem &prepared = prepared_items[index];
				const Variant albedo =
						RendererRD::MaterialStorage::get_singleton()
								->material_get_param(
										item.material, SNAME("albedo"));
				float gpu_albedo[4] = {};
				if (prepared.shader) {
					HashMap<StringName, ShaderLanguage::ShaderNode::Uniform>::ConstIterator uniform =
							prepared.shader->uniforms.find(SNAME("albedo"));
					if (uniform != prepared.shader->uniforms.end()) {
						const uint32_t offset =
								prepared.shader->ubo_offsets[uniform->value.order];
						const Vector<uint8_t> buffer =
								RendererRD::MaterialStorage::get_singleton()
										->material_get_uniform_buffer_data(
												item.material, true);
						if (size_t(offset) + sizeof(gpu_albedo) <= size_t(buffer.size())) {
							memcpy(
									gpu_albedo,
									buffer.ptr() + offset,
									sizeof(gpu_albedo));
						}
					}
				}
				print_line(vformat(
						"[CustomRendererForwardMaterial] draw=%d layer=0x%08x "
						"surface=%d material=0x%x source=0x%x mask=0x%x vfmt=0x%x "
						"transparent=%d "
						"point_size=%d indexed=%d uniform=%d depth=%d draw=%d "
						"cull=%d blend=%d shader=%s albedo=%s gpu_albedo=%s origin=%s",
						int(index),
						item.layer_mask,
						int(item.surface_index),
						item.material.get_id(),
						int(prepared.source_format),
						int(prepared.input_mask),
						int(prepared.vertex_format),
						prepared.transparent ? 1 : 0,
						prepared.emulate_point_size ? 1 : 0,
						prepared.index_array.is_valid() ? 1 : 0,
						RD::get_singleton()->uniform_set_is_valid(
								prepared.material_uniform_set)
								? 1
								: 0,
						prepared.shader ? int(prepared.shader->depth_test) : -1,
						prepared.shader ? int(prepared.shader->depth_draw) : -1,
						prepared.shader ? int(prepared.shader->cull_mode) : -1,
						prepared.shader ? prepared.shader->blend_mode : -1,
						prepared.shader ? prepared.shader->path : String(),
						albedo,
						Vector4(
								gpu_albedo[0],
								gpu_albedo[1],
								gpu_albedo[2],
								gpu_albedo[3]),
						item.transform.origin));
				if (prepared.shader && !prepared.shader->path.is_empty()) {
					const uint64_t shader_key =
							reinterpret_cast<uintptr_t>(prepared.shader);
					if (!shader_source_diagnostic_signatures.has(shader_key)) {
						shader_source_diagnostic_signatures.insert(shader_key);
						const RenderingServerTypes::ShaderNativeSourceCode source =
								prepared.shader->get_native_source_code();
						for (const RenderingServerTypes::ShaderNativeSourceCode::Version &version :
								source.versions) {
							for (const RenderingServerTypes::ShaderNativeSourceCode::Version::Stage &stage :
									version.stages) {
								const int material_index =
										stage.code.find("uniform MaterialUniforms");
								if (material_index >= 0) {
									const int start =
											MAX(0, material_index - 48);
									print_line(vformat(
											"[CustomRendererForwardMaterial] "
											"material_layout=%s",
											stage.code.substr(
													start,
													MIN(144, stage.code.length() - start))));
								}
							}
						}
					}
				}
			}
		}
	}
	return true;
}

void ForwardSceneMaterialPass::render(
		RenderDataRD *p_render_data,
		RID p_framebuffer) {
	(void)p_render_data;
	if (prepared_items.is_empty() || p_framebuffer.is_null()) {
		return;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);
	if (render_pass_uniform_set.is_null() ||
			!rd->uniform_set_is_valid(render_pass_uniform_set)) {
		return;
	}

	rd->draw_command_begin_label(
			"CR: Forward Material Compatibility",
			Color(0.35f, 0.7f, 1.0f));
	const RD::DrawListID draw_list = rd->draw_list_begin(p_framebuffer);
	if (draw_list == RD::INVALID_ID) {
		rd->draw_command_end_label();
		return;
	}
	rd->draw_list_bind_uniform_set(
			draw_list,
			scene_base_uniform_set,
			SceneShaderForwardClustered::SCENE_UNIFORM_SET);
	rd->draw_list_bind_uniform_set(
			draw_list,
			render_pass_uniform_set,
			SceneShaderForwardClustered::RENDER_PASS_UNIFORM_SET);

	for (const PreparedItem &item : prepared_items) {
		rd->draw_list_bind_render_pipeline(draw_list, item.pipeline);
		if (item.material_uniform_set.is_valid()) {
			rd->draw_list_bind_uniform_set(
					draw_list,
					item.material_uniform_set,
					SceneShaderForwardClustered::MATERIAL_UNIFORM_SET);
		}
		if (item.transform_uniform_set.is_valid()) {
			rd->draw_list_bind_uniform_set(
					draw_list,
					item.transform_uniform_set,
					SceneShaderForwardClustered::TRANSFORMS_UNIFORM_SET);
		}
		rd->draw_list_bind_vertex_array(draw_list, item.vertex_array);
		if (item.index_array.is_valid()) {
			rd->draw_list_bind_index_array(draw_list, item.index_array);
		}

		const uint32_t push_constant[4] = {
			item.instance_data_offset / instance_data_stride,
			0,
			0,
			0,
		};
		rd->draw_list_set_push_constant(
				draw_list, push_constant, sizeof(push_constant));
		if (item.emulate_point_size) {
			rd->draw_list_draw(
					draw_list,
					false,
					item.vertex_count,
					6 * item.instance_count);
		} else {
			rd->draw_list_draw(
					draw_list,
					item.index_array.is_valid(),
					item.instance_count);
		}
		last_submitted_draw_count++;
	}

	if (OS::get_singleton()->get_environment(
				"CUSTOM_RENDERER_EDITOR_OVERLAY_DIAGNOSTICS") == "1") {
		const uint64_t signature =
				uint64_t(last_prepared_draw_count) << 32 |
				last_submitted_draw_count;
		if (!submission_diagnostic_signatures.has(signature)) {
			submission_diagnostic_signatures.insert(signature);
			print_line(vformat(
					"[CustomRendererForwardMaterial] submitted=%d prepared=%d",
					int(last_submitted_draw_count),
					int(last_prepared_draw_count)));
		}
	}

	rd->draw_list_end();
	rd->draw_command_end_label();
}
