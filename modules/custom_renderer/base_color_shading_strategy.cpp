/**************************************************************************/
/*  base_color_shading_strategy.cpp                                       */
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

#include "base_color_shading_strategy.h"

#include "custom_geometry_instance.h"
#include "custom_renderer_profiling.h"
#include "direct_path_statistics.h"
#include "shaders/base_color.glsl.gen.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device_binds.h"

namespace {

struct alignas(16) CameraData {
	float view_projection[16];
};

void store_projection(const Projection &p_projection, float *r_matrix) {
	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			r_matrix[column * 4 + row] = p_projection.columns[column][row];
		}
	}
}

RD::RenderPrimitive get_render_primitive(RSE::PrimitiveType p_primitive) {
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

} // namespace

BaseColorShadingStrategy::BaseColorShadingStrategy() {
}

BaseColorShadingStrategy::~BaseColorShadingStrategy() {
	release();
}

void BaseColorShadingStrategy::_initialize() {
	if (initialized) {
		return;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	Ref<RDShaderFile> shader_file;
	shader_file.instantiate();
	Error err = shader_file->parse_versions_from_text(base_color_shader_glsl);
	ERR_FAIL_COND_MSG(err != OK, "Unable to parse the custom base color shader.");

	shader = rd->shader_create_from_spirv(shader_file->get_spirv_stages(), "CustomBaseColorStrategy");
	ERR_FAIL_COND(shader.is_null());
	shader_semantic_hash = String(base_color_shader_glsl).hash64();

	camera_uniform_buffer = rd->uniform_buffer_create(sizeof(CameraData));
	sampler = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(
			RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC,
			RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
	white_texture = RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(
			RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);

	initialized = shader.is_valid() && camera_uniform_buffer.is_valid() && sampler.is_valid() && white_texture.is_valid();
	if (initialized && !pipeline_cache) {
		pipeline_cache = memnew(CustomPipelineCache);
	}
}

RID BaseColorShadingStrategy::_get_texture_uniform_set(RID p_texture) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());

	const RID texture = p_texture.is_valid() ? p_texture : white_texture;
	if (texture_uniform_sets.has(texture)) {
		const RID cached = texture_uniform_sets[texture];
		if (rd->uniform_set_is_valid(cached)) {
			return cached;
		}
	}

	Vector<RD::Uniform> uniforms;
	RD::Uniform camera_uniform;
	camera_uniform.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	uniforms.push_back(camera_uniform);

	RD::Uniform albedo_uniform;
	albedo_uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	albedo_uniform.binding = 1;
	albedo_uniform.append_id(sampler);
	albedo_uniform.append_id(texture);
	uniforms.push_back(albedo_uniform);

	const RID uniform_set = rd->uniform_set_create(uniforms, shader, 0);
	if (uniform_set.is_valid()) {
		texture_uniform_sets[texture] = uniform_set;
	}
	return uniform_set;
}

CustomPipelineCache::Identity BaseColorShadingStrategy::_build_pipeline_identity(
		RD::VertexFormatID p_vertex_format,
		RD::FramebufferFormatID p_framebuffer_format,
		RD::TextureSamples p_samples,
		RSE::PrimitiveType p_primitive,
		bool p_transparent,
		uint32_t p_view_count,
		uint32_t p_input_mask,
		RD::DataFormat p_color_format,
		RD::DataFormat p_depth_format,
		bool p_vrs_enabled) const {
	CustomPipelineCache::Identity identity;
	identity.shader = shader;
	identity.framebuffer_format = p_framebuffer_format;
	identity.vertex_format = p_vertex_format;
	identity.render_pass = 0;
	identity.primitive = get_render_primitive(p_primitive);
	identity.rasterization.cull_mode = RD::POLYGON_CULL_DISABLED;
	identity.multisample.sample_count = p_samples;
	identity.depth_stencil.enable_depth_test = true;
	identity.depth_stencil.enable_depth_write = !p_transparent;
	identity.depth_stencil.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	identity.color_blend = p_transparent
			? RD::PipelineColorBlendState::create_blend()
			: RD::PipelineColorBlendState::create_disabled();
	identity.dynamic_state_flags = 0;
	identity.view_count = p_view_count;
	identity.input_mask = p_input_mask;
	identity.shader_semantic_hash = shader_semantic_hash;
	identity.color_format = p_color_format;
	identity.depth_format = p_depth_format;
	identity.vrs_enabled = p_vrs_enabled;
	return identity;
}

Color BaseColorShadingStrategy::_get_material_color(RID p_material) const {
	if (p_material.is_null()) {
		return Color(0.75f, 0.75f, 0.75f);
	}

	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	Variant value = material_storage->material_get_param(p_material, SNAME("albedo"));
	if (value.get_type() != Variant::COLOR) {
		value = material_storage->material_get_param(p_material, SNAME("albedo_color"));
	}
	if (value.get_type() == Variant::COLOR) {
		Color color = value;
		return color;
	}
	return Color(0.75f, 0.75f, 0.75f);
}

RID BaseColorShadingStrategy::_get_material_texture(RID p_material) {
	if (p_material.is_null()) {
		return RID();
	}

	const Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(p_material, SNAME("texture_albedo"));
	if (value.get_type() != Variant::RID) {
		return RID();
	}
	const RID texture = value;
	if (texture.is_null()) {
		return RID();
	}
	return RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(texture, true);
}

bool BaseColorShadingStrategy::_material_is_transparent(RID p_material) const {
	if (p_material.is_null()) {
		return false;
	}

	const Variant transparency = RendererRD::MaterialStorage::get_singleton()->material_get_param(p_material, SNAME("transparency"));
	if (transparency.get_type() == Variant::INT && int(transparency) > 0) {
		return true;
	}
	return _get_material_color(p_material).a < 0.999f;
}

bool BaseColorShadingStrategy::prepare(RenderDataRD *p_render_data, RID p_framebuffer) {
	CUSTOM_RENDERER_PROFILE_STAGE("Initialize Shading Strategy");
	DirectPathStatistics::get_singleton().begin_frame();
	if (pipeline_cache) {
		pipeline_cache->refresh_statistics();
	}

	ERR_FAIL_NULL_V(p_render_data, false);
	ERR_FAIL_COND_V(p_render_data->render_buffers.is_null(), false);
	ERR_FAIL_NULL_V(p_render_data->scene_data, false);

	_initialize();
	if (!initialized) {
		return false;
	}

	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();

	draw_items.clear();
	const RD::FramebufferFormatID framebuffer_format = rd->framebuffer_get_format(p_framebuffer);
	const RD::TextureSamples samples = p_render_data->render_buffers->get_texture_samples();
	const uint64_t input_mask = (1ULL << RSE::ARRAY_VERTEX) | (1ULL << RSE::ARRAY_TEX_UV);
	const uint32_t view_count = p_render_data->render_buffers->get_view_count();
	const RD::DataFormat color_format = p_render_data->render_buffers->get_base_data_format();
	const RD::DataFormat depth_format = RenderSceneBuffersRD::get_depth_format(false, samples != RD::TEXTURE_SAMPLES_1, false);
	const bool vrs_enabled = p_render_data->render_buffers->has_texture(RB_SCOPE_VRS, RB_TEXTURE);

	CUSTOM_RENDERER_PROFILE_STAGE("Collect Draw Items");

	uint32_t transparent_count = 0;
	uint32_t skinned_count = 0;
	for (uint32_t instance_index = 0; instance_index < p_render_data->instances->size(); instance_index++) {
		RenderGeometryInstance *base_instance = (*p_render_data->instances)[instance_index];
		CustomGeometryInstance *instance = static_cast<CustomGeometryInstance *>(base_instance);
		if (!instance || !instance->data || instance->data->base_type != RSE::INSTANCE_MESH) {
			continue;
		}

		const RID mesh = instance->data->base;
		uint32_t surface_count = 0;
		const RID *mesh_materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);

		for (uint32_t surface_index = 0; surface_index < surface_count; surface_index++) {
			void *surface = mesh_storage->mesh_get_surface(mesh, surface_index);
			if (!surface) {
				continue;
			}

			RID material = instance->data->material_override;
			if (material.is_null() && surface_index < instance->data->surface_materials.size()) {
				material = instance->data->surface_materials[surface_index];
			}
			if (material.is_null() && mesh_materials) {
				material = mesh_materials[surface_index];
			}

			RID vertex_array;
			RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
			if (instance->mesh_instance.is_valid()) {
				mesh_storage->mesh_instance_surface_get_vertex_arrays_and_format(
						instance->mesh_instance, surface_index, input_mask, false, false, vertex_array, vertex_format);
			} else {
				mesh_storage->mesh_surface_get_vertex_arrays_and_format(
						surface, input_mask, false, false, vertex_array, vertex_format);
			}
			if (vertex_array.is_null() || vertex_format == RD::INVALID_FORMAT_ID) {
				continue;
			}

			const RSE::PrimitiveType primitive = mesh_storage->mesh_surface_get_primitive(surface);
			const bool transparent = _material_is_transparent(material);

			const RID texture = _get_material_texture(material);
			const RID uniform_set = _get_texture_uniform_set(texture);
			if (uniform_set.is_null()) {
				continue;
			}

			DrawItem item;
			item.pipeline_key.vertex_format = vertex_format;
			item.pipeline_key.primitive = primitive;
			item.pipeline_key.transparent = transparent;
			item.vertex_array = vertex_array;
			item.material_uniform_set = uniform_set;
			item.vertex_count = mesh_storage->mesh_surface_get_vertex_count(surface);
			item.transparent = transparent;
			item.index_array = mesh_storage->mesh_surface_get_index_array(surface, 0);
			skinned_count += instance->mesh_instance.is_valid() ? 1 : 0;

			const Color color = _get_material_color(material);
			store_projection(Projection(instance->transform), item.draw_data.model);
			item.draw_data.modulate[0] = color.r;
			item.draw_data.modulate[1] = color.g;
			item.draw_data.modulate[2] = color.b;
			item.draw_data.modulate[3] = color.a * instance->force_alpha;

			const Vector3 camera_forward = -p_render_data->scene_data->cam_transform.basis.get_column(2);
			item.depth = (instance->transform.origin - p_render_data->scene_data->cam_transform.origin).dot(camera_forward);
			transparent_count += transparent ? 1 : 0;
			draw_items.push_back(item);
		}
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Sort Draw Items");
	draw_items.sort_custom<DrawItemComparator>();
	DirectPathStatistics::get_singleton().set_visible_surfaces(draw_items.size());
	DirectPathStatistics::get_singleton().set_skinned_draws(skinned_count);

	CUSTOM_RENDERER_PROFILE_STAGE("Resolve Pipelines");
	HashMap<PipelineBucketKey, RID, PipelineBucketKey> resolved_pipelines;
	for (const DrawItem &item : draw_items) {
		if (resolved_pipelines.has(item.pipeline_key)) {
			continue;
		}
		if (get_render_primitive(item.pipeline_key.primitive) == RD::RENDER_PRIMITIVE_MAX) {
			resolved_pipelines[item.pipeline_key] = RID();
			continue;
		}
		const CustomPipelineCache::Identity identity = _build_pipeline_identity(
				item.pipeline_key.vertex_format,
				framebuffer_format,
				samples,
				item.pipeline_key.primitive,
				item.pipeline_key.transparent,
				view_count,
				uint32_t(input_mask),
				color_format,
				depth_format,
				vrs_enabled);
		resolved_pipelines[item.pipeline_key] = pipeline_cache->get_pipeline(identity, RSE::PIPELINE_SOURCE_DRAW);
	}

	Vector<DrawItem> resolved_draw_items;
	resolved_draw_items.reserve(draw_items.size());
	for (DrawItem &item : draw_items) {
		item.pipeline = resolved_pipelines[item.pipeline_key];
		if (item.pipeline.is_valid()) {
			resolved_draw_items.push_back(item);
		}
	}
	draw_items = resolved_draw_items;
	DirectPathStatistics::get_singleton().set_active_pipeline_cache_size(pipeline_cache->get_size());

	CUSTOM_RENDERER_PROFILE_STAGE("Upload Camera Data");
	const Projection correction = Projection::create_depth_correction(true);
	const Projection view_projection = correction * p_render_data->scene_data->cam_projection * Projection(p_render_data->scene_data->cam_transform.affine_inverse());
	CameraData camera_data;
	store_projection(view_projection, camera_data.view_projection);
	rd->buffer_update(camera_uniform_buffer, 0, sizeof(CameraData), &camera_data);

	if (last_surface_count != draw_items.size() || last_transparent_count != transparent_count || last_skinned_count != skinned_count) {
		print_line(vformat("[CustomRenderer] backend=%s strategy=%s surfaces=%d transparent=%d skinned=%d pipelines=%d",
				rd->get_device_api_name(), get_name(), draw_items.size(), transparent_count, skinned_count, pipeline_cache->get_size()));
		last_surface_count = draw_items.size();
		last_transparent_count = transparent_count;
		last_skinned_count = skinned_count;
	}
	CUSTOM_RENDERER_PROFILE_STAGE("Prepare Complete");
	return true;
}

void BaseColorShadingStrategy::render(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) {
	ERR_FAIL_NULL(p_render_data);
	ERR_FAIL_COND(p_framebuffer.is_null());
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	Vector<Color> clear_colors;
	clear_colors.push_back(p_clear_color);
	const RD::DrawListID draw_list = rd->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear_colors, 0.0f, 0);
	DirectPathStatistics::get_singleton().set_draw_list_active(true);

	for (const DrawItem &item : draw_items) {
		DirectPathStatistics::get_singleton().record_pipeline_bind();
		rd->draw_list_bind_render_pipeline(draw_list, item.pipeline);
		DirectPathStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(draw_list, item.material_uniform_set, 0);
		DirectPathStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(draw_list, item.vertex_array);
		if (item.index_array.is_valid()) {
			rd->draw_list_bind_index_array(draw_list, item.index_array);
		}
		rd->draw_list_set_push_constant(draw_list, &item.draw_data, sizeof(DrawData));
		if (item.index_array.is_valid()) {
			rd->draw_list_draw(draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(draw_list, false, 1, item.vertex_count);
		}
		if (item.transparent) {
			DirectPathStatistics::get_singleton().record_transparent_draw();
		} else {
			DirectPathStatistics::get_singleton().record_opaque_draw();
		}
		DirectPathStatistics::get_singleton().record_direct_fallback_draw();
	}

	rd->draw_list_end();
	DirectPathStatistics::get_singleton().set_draw_list_active(false);
	pipeline_cache->end_frame();
}

void BaseColorShadingStrategy::release() {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		return;
	}

	if (pipeline_cache) {
		memdelete(pipeline_cache);
		pipeline_cache = nullptr;
	}
	for (const KeyValue<RID, RID> &entry : texture_uniform_sets) {
		if (entry.value.is_valid() && rd->uniform_set_is_valid(entry.value)) {
			rd->free_rid(entry.value);
		}
	}
	texture_uniform_sets.clear();

	if (camera_uniform_buffer.is_valid()) {
		rd->free_rid(camera_uniform_buffer);
		camera_uniform_buffer = RID();
	}
	if (shader.is_valid()) {
		rd->free_rid(shader);
		shader = RID();
	}

	draw_items.clear();
	initialized = false;
}
