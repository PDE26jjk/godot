/**************************************************************************/
/*  base_color_renderer.cpp                                               */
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

#include "base_color_renderer.h"

#include "core/io/image.h"
#include "core/object/class_db.h"
#include "core/object/object.h"
#include "scene/gui/texture_rect.h"
#include "scene/main/canvas_layer.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"
#include "servers/rendering/rendering_device.h"

namespace {

const char *BASE_COLOR_SHADER_SOURCE = R"GLSL(
#version 450

layout(location = 0) in vec3 vertex_position;
layout(location = 0) out vec4 vertex_color;

layout(set = 0, binding = 0) uniform CameraData {
	mat4 view_projection;
} camera_data;

layout(push_constant, std430) uniform DrawData {
	mat4 model;
	vec4 color;
} draw_data;

void main() {
	vertex_color = draw_data.color;
	gl_Position = camera_data.view_projection * draw_data.model * vec4(vertex_position, 1.0);
}
)GLSL";

const char *BASE_COLOR_FRAGMENT_SOURCE = R"GLSL(
#version 450

layout(location = 0) in vec4 vertex_color;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = vertex_color;
}
)GLSL";

struct alignas(16) CameraPushData {
	float matrix[16];
};

struct alignas(16) DrawPushData {
	float model[16];
	float color[4];
};

void store_projection(const Projection &p_projection, float *r_matrix) {
	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			r_matrix[column * 4 + row] = p_projection.columns[column][row];
		}
	}
}

} // namespace

void BaseColorRenderer::_bind_methods() {
	ClassDB::bind_method(D_METHOD("rebuild"), &BaseColorRenderer::rebuild);
	ClassDB::bind_method(D_METHOD("get_statistics"), &BaseColorRenderer::get_statistics);

	ClassDB::bind_method(D_METHOD("set_render_root_path", "path"), &BaseColorRenderer::_set_render_root_path);
	ClassDB::bind_method(D_METHOD("get_render_root_path"), &BaseColorRenderer::get_render_root_path);
	ClassDB::bind_method(D_METHOD("set_camera_path", "path"), &BaseColorRenderer::_set_camera_path);
	ClassDB::bind_method(D_METHOD("get_camera_path"), &BaseColorRenderer::get_camera_path);
	ClassDB::bind_method(D_METHOD("set_render_scale", "scale"), &BaseColorRenderer::_set_render_scale);
	ClassDB::bind_method(D_METHOD("get_render_scale"), &BaseColorRenderer::get_render_scale);
	ClassDB::bind_method(D_METHOD("set_clear_color", "color"), &BaseColorRenderer::_set_clear_color);
	ClassDB::bind_method(D_METHOD("get_clear_color"), &BaseColorRenderer::get_clear_color);
	ClassDB::bind_method(D_METHOD("set_hide_source_3d", "enabled"), &BaseColorRenderer::_set_hide_source_3d);
	ClassDB::bind_method(D_METHOD("get_hide_source_3d"), &BaseColorRenderer::get_hide_source_3d);
	ClassDB::bind_method(D_METHOD("set_show_statistics", "enabled"), &BaseColorRenderer::_set_show_statistics);
	ClassDB::bind_method(D_METHOD("get_show_statistics"), &BaseColorRenderer::get_show_statistics);

	ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "render_root_path"), "set_render_root_path", "get_render_root_path");
	ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "camera_path"), "set_camera_path", "get_camera_path");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "render_scale", PROPERTY_HINT_RANGE, "0.125,2.0,0.125"), "set_render_scale", "get_render_scale");
	ADD_PROPERTY(PropertyInfo(Variant::COLOR, "clear_color"), "set_clear_color", "get_clear_color");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "hide_source_3d"), "set_hide_source_3d", "get_hide_source_3d");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "show_statistics"), "set_show_statistics", "get_show_statistics");
}

void BaseColorRenderer::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_READY: {
			set_process(true);
			call_deferred(SNAME("rebuild"));
		} break;
		case NOTIFICATION_PROCESS: {
			if (draw_list_ready) {
				_render_frame();
			}
		} break;
		case NOTIFICATION_EXIT_TREE: {
			Camera3D *camera = ObjectDB::get_instance<Camera3D>(camera_id);
			if (camera) {
				camera->set_cull_mask(original_camera_cull_mask);
			}
		} break;
	}
}

void BaseColorRenderer::_create_output_ui() {
	if (output_layer) {
		return;
	}

	output_layer = memnew(CanvasLayer);
	output_layer->set_name("BaseColorOutput");
	output_layer->set_layer(-100);
	add_child(output_layer);

	output_rect = memnew(TextureRect);
	output_rect->set_name("BaseColorTexture");
	output_rect->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
	output_rect->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
	output_rect->set_stretch_mode(TextureRect::STRETCH_SCALE);
	output_rect->set_texture_filter(CanvasItem::TEXTURE_FILTER_LINEAR);
	output_rect->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
	output_layer->add_child(output_rect);
}

void BaseColorRenderer::_initialize_gpu() {
	if (gpu_initialized) {
		return;
	}

	RenderingDevice *rd = RenderingDevice::get_singleton();
	ERR_FAIL_NULL(rd);

	String shader_error;
	RenderingDevice::ShaderStageSPIRVData vertex_stage;
	vertex_stage.shader_stage = RenderingDevice::SHADER_STAGE_VERTEX;
	vertex_stage.spirv = rd->shader_compile_spirv_from_source(
			RenderingDevice::SHADER_STAGE_VERTEX, BASE_COLOR_SHADER_SOURCE, RenderingDevice::SHADER_LANGUAGE_GLSL, &shader_error);
	ERR_FAIL_COND_MSG(vertex_stage.spirv.is_empty(), "Custom renderer vertex shader failed: " + shader_error);

	RenderingDevice::ShaderStageSPIRVData fragment_stage;
	fragment_stage.shader_stage = RenderingDevice::SHADER_STAGE_FRAGMENT;
	fragment_stage.spirv = rd->shader_compile_spirv_from_source(
			RenderingDevice::SHADER_STAGE_FRAGMENT, BASE_COLOR_FRAGMENT_SOURCE, RenderingDevice::SHADER_LANGUAGE_GLSL, &shader_error);
	ERR_FAIL_COND_MSG(fragment_stage.spirv.is_empty(), "Custom renderer fragment shader failed: " + shader_error);

	Vector<RenderingDevice::ShaderStageSPIRVData> stages;
	stages.push_back(vertex_stage);
	stages.push_back(fragment_stage);
	shader = rd->shader_create_from_spirv(stages, "BaseColorRenderer");
	ERR_FAIL_COND(shader.is_null());

	RenderingDevice::VertexAttribute position_attribute;
	position_attribute.binding = 0;
	position_attribute.location = 0;
	position_attribute.offset = 0;
	position_attribute.format = RenderingDevice::DATA_FORMAT_R32G32B32_SFLOAT;
	position_attribute.stride = sizeof(Vector3);
	position_attribute.frequency = RenderingDevice::VERTEX_FREQUENCY_VERTEX;

	Vector<RenderingDevice::VertexAttribute> attributes;
	attributes.push_back(position_attribute);
	vertex_format = rd->vertex_format_create(attributes);

	camera_uniform_buffer = rd->uniform_buffer_create(sizeof(CameraPushData));

	RenderingDevice::Uniform camera_uniform;
	camera_uniform.uniform_type = RenderingDevice::UNIFORM_TYPE_UNIFORM_BUFFER;
	camera_uniform.binding = 0;
	camera_uniform.append_id(camera_uniform_buffer);
	Vector<RenderingDevice::Uniform> uniforms;
	uniforms.push_back(camera_uniform);
	camera_uniform_set = rd->uniform_set_create(uniforms, shader, 0);

	gpu_initialized = !camera_uniform_set.is_null();
}

void BaseColorRenderer::_recreate_render_targets() {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	ERR_FAIL_NULL(rd);

	_free_render_targets();

	RenderingDevice::TextureFormat color_format;
	color_format.width = render_size.x;
	color_format.height = render_size.y;
	color_format.depth = 1;
	color_format.array_layers = 1;
	color_format.mipmaps = 1;
	color_format.texture_type = RenderingDevice::TEXTURE_TYPE_2D;
	color_format.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM;
	color_format.usage_bits = RenderingDevice::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT |
			RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
			RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	color_texture = rd->texture_create(color_format, RenderingDevice::TextureView());

	RenderingDevice::TextureFormat depth_format;
	depth_format.width = render_size.x;
	depth_format.height = render_size.y;
	depth_format.depth = 1;
	depth_format.array_layers = 1;
	depth_format.mipmaps = 1;
	depth_format.texture_type = RenderingDevice::TEXTURE_TYPE_2D;
	depth_format.format = RenderingDevice::DATA_FORMAT_D32_SFLOAT;
	depth_format.usage_bits = RenderingDevice::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	depth_texture = rd->texture_create(depth_format, RenderingDevice::TextureView());

	Vector<RID> attachments;
	attachments.push_back(color_texture);
	attachments.push_back(depth_texture);
	framebuffer = rd->framebuffer_create(attachments);

	RenderingDevice::PipelineRasterizationState rasterization;
	rasterization.cull_mode = RenderingDevice::POLYGON_CULL_DISABLED;

	RenderingDevice::PipelineDepthStencilState depth_state;
	depth_state.enable_depth_test = true;
	depth_state.enable_depth_write = true;
	depth_state.depth_compare_operator = RenderingDevice::COMPARE_OP_GREATER_OR_EQUAL;

	pipeline = rd->render_pipeline_create(
			shader,
			rd->framebuffer_get_format(framebuffer),
			vertex_format,
			RenderingDevice::RENDER_PRIMITIVE_TRIANGLES,
			rasterization,
			RenderingDevice::PipelineMultisampleState(),
			depth_state,
			RenderingDevice::PipelineColorBlendState::create_disabled(),
			0);

	if (output_texture.is_null()) {
		output_texture = memnew(Texture2DRD);
		output_rect->set_texture(output_texture);
	}
	output_texture->set_texture_rd_rid(color_texture);
	output_attached = true;
}

void BaseColorRenderer::_collect_surfaces(Node *p_root, Camera3D *p_camera) {
	for (SurfaceDraw &surface : surfaces) {
		_free_surface(surface);
	}
	surfaces.clear();
	material_color_cache.clear();

	_collect_surface_instances(p_root, p_camera);
	draw_list_ready = !surfaces.is_empty();

	if (show_statistics) {
		print_line(vformat("[BaseColorRenderer] surfaces=%d render_size=%dx%d", surfaces.size(), render_size.x, render_size.y));
	}
}

void BaseColorRenderer::_collect_surface_instances(Node *p_node, Camera3D *p_camera) {
	MeshInstance3D *mesh_instance = Object::cast_to<MeshInstance3D>(p_node);
	if (mesh_instance && mesh_instance->is_visible_in_tree()) {
		const uint32_t cull_mask = p_camera->get_cull_mask();
		if ((mesh_instance->get_layer_mask() & cull_mask) != 0) {
			Ref<Mesh> mesh = mesh_instance->get_mesh();
			if (mesh.is_valid()) {
				for (int surface_index = 0; surface_index < mesh->get_surface_count(); surface_index++) {
					Ref<Material> active_material = mesh_instance->get_active_material(surface_index);
					Ref<BaseMaterial3D> base_material = active_material;
					_create_surface_buffers(mesh_instance, mesh, surface_index, base_material);
				}
			}
		}
	}

	for (int child_index = 0; child_index < p_node->get_child_count(); child_index++) {
		_collect_surface_instances(p_node->get_child(child_index), p_camera);
	}
}

void BaseColorRenderer::_create_surface_buffers(MeshInstance3D *p_instance, const Ref<Mesh> &p_mesh, int p_surface, const Ref<BaseMaterial3D> &p_material) {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	ERR_FAIL_NULL(rd);

	Array arrays = p_mesh->surface_get_arrays(p_surface);
	if (arrays.is_empty()) {
		return;
	}

	PackedVector3Array vertices = arrays[Mesh::ARRAY_VERTEX];
	if (vertices.is_empty()) {
		return;
	}

	SurfaceDraw surface;
	surface.mesh_instance_id = p_instance->get_instance_id();
	surface.material = p_material;
	const Ref<Material> active_material = p_instance->get_active_material(p_surface);
	surface.fallback_color = _get_material_color(active_material);
	surface.vertex_count = vertices.size();
	surface.vertex_buffer = rd->vertex_buffer_create(
			vertices.size() * sizeof(Vector3), vertices.span().reinterpret<uint8_t>());

	Vector<RID> vertex_buffers;
	vertex_buffers.push_back(surface.vertex_buffer);
	surface.vertex_array = rd->vertex_array_create(surface.vertex_count, vertex_format, vertex_buffers);

	PackedInt32Array indices = arrays[Mesh::ARRAY_INDEX];
	if (!indices.is_empty()) {
		surface.index_count = indices.size();
		surface.index_buffer = rd->index_buffer_create(
				surface.index_count,
				RenderingDevice::INDEX_BUFFER_FORMAT_UINT32,
				indices.span().reinterpret<uint8_t>());
		surface.index_array = rd->index_array_create(surface.index_buffer, 0, surface.index_count);
	}

	if (!surface.vertex_array.is_null()) {
		surfaces.push_back(surface);
	} else {
		_free_surface(surface);
	}
}

Color BaseColorRenderer::_get_material_color(const Ref<Material> &p_material) {
	if (p_material.is_null()) {
		return Color(0.75f, 0.75f, 0.75f);
	}

	const ObjectID material_id = p_material->get_instance_id();
	Color cached_color;
	if (material_color_cache.has(material_id)) {
		return material_color_cache[material_id];
	}

	Color color(0.75f, 0.75f, 0.75f);
	Ref<BaseMaterial3D> base_material = p_material;
	if (base_material.is_valid()) {
		color = base_material->get_albedo();
		Ref<Texture2D> albedo_texture = base_material->get_texture(BaseMaterial3D::TEXTURE_ALBEDO);
		if (albedo_texture.is_valid()) {
			Ref<Image> image = albedo_texture->get_image();
			if (image.is_valid()) {
				image = image->duplicate();
				if (image->is_compressed()) {
					image->decompress();
				}
				if (!image->is_empty()) {
					image->resize(8, 8, Image::INTERPOLATE_BILINEAR);
					Color average_color(0, 0, 0, 0);
					for (int y = 0; y < image->get_height(); y++) {
						for (int x = 0; x < image->get_width(); x++) {
							average_color += image->get_pixel(x, y);
						}
					}
					average_color /= float(image->get_width() * image->get_height());
					color.r *= average_color.r;
					color.g *= average_color.g;
					color.b *= average_color.b;
				}
			}
		}
	} else {
		const Variant albedo_color = p_material->get("albedo_color");
		if (albedo_color.get_type() == Variant::COLOR) {
			color = albedo_color;
		}
	}

	material_color_cache[material_id] = color;
	return color;
}

void BaseColorRenderer::_free_surface(SurfaceDraw &r_surface) {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd) {
		return;
	}

	if (r_surface.index_array.is_valid()) {
		rd->free_rid(r_surface.index_array);
	}
	if (r_surface.index_buffer.is_valid()) {
		rd->free_rid(r_surface.index_buffer);
	}
	if (r_surface.vertex_array.is_valid()) {
		rd->free_rid(r_surface.vertex_array);
	}
	if (r_surface.vertex_buffer.is_valid()) {
		rd->free_rid(r_surface.vertex_buffer);
	}

	r_surface.index_array = RID();
	r_surface.index_buffer = RID();
	r_surface.vertex_array = RID();
	r_surface.vertex_buffer = RID();
}

void BaseColorRenderer::_free_render_targets() {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd) {
		return;
	}

	if (pipeline.is_valid()) {
		rd->free_rid(pipeline);
		pipeline = RID();
	}
	if (framebuffer.is_valid()) {
		rd->free_rid(framebuffer);
		framebuffer = RID();
	}
	if (depth_texture.is_valid()) {
		rd->free_rid(depth_texture);
		depth_texture = RID();
	}
	if (color_texture.is_valid()) {
		rd->free_rid(color_texture);
		color_texture = RID();
	}
	output_attached = false;
}

void BaseColorRenderer::_free_gpu_resources() {
	for (SurfaceDraw &surface : surfaces) {
		_free_surface(surface);
	}
	surfaces.clear();

	_free_render_targets();

	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd) {
		return;
	}

	if (camera_uniform_set.is_valid()) {
		rd->free_rid(camera_uniform_set);
		camera_uniform_set = RID();
	}
	if (camera_uniform_buffer.is_valid()) {
		rd->free_rid(camera_uniform_buffer);
		camera_uniform_buffer = RID();
	}
	if (shader.is_valid()) {
		rd->free_rid(shader);
		shader = RID();
	}

	gpu_initialized = false;
	draw_list_ready = false;
}

void BaseColorRenderer::_render_frame() {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	Camera3D *camera = ObjectDB::get_instance<Camera3D>(camera_id);
	if (!rd || !camera || !output_attached) {
		return;
	}

	const Size2 viewport_size = get_viewport()->get_visible_rect().size;
	const Size2i target_size = Size2i(
			MAX(1, int(viewport_size.x * render_scale)),
			MAX(1, int(viewport_size.y * render_scale)));
	if (target_size != render_size) {
		render_size = target_size;
		_recreate_render_targets();
		if (output_rect) {
			output_rect->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
		}
	}

	const Projection correction = Projection::create_depth_correction(true);
	const Projection view = Projection(camera->get_global_transform_interpolated().affine_inverse());
	const Projection view_projection = correction * camera->get_camera_projection() * view;

	CameraPushData camera_data;
	store_projection(view_projection, camera_data.matrix);
	rd->buffer_update(camera_uniform_buffer, 0, sizeof(camera_data), &camera_data);

	Vector<Color> clear_colors;
	clear_colors.push_back(clear_color);
	const RenderingDevice::DrawListID draw_list = rd->draw_list_begin(
			framebuffer,
			RenderingDevice::DRAW_CLEAR_ALL,
			clear_colors,
			0.0f,
			0);
	rd->draw_list_bind_render_pipeline(draw_list, pipeline);
	rd->draw_list_bind_uniform_set(draw_list, camera_uniform_set, 0);

	for (const SurfaceDraw &surface : surfaces) {
		MeshInstance3D *mesh_instance = ObjectDB::get_instance<MeshInstance3D>(surface.mesh_instance_id);
		if (!mesh_instance || !mesh_instance->is_visible_in_tree()) {
			continue;
		}

		DrawPushData draw_data;
		store_projection(Projection(mesh_instance->get_global_transform_interpolated()), draw_data.model);
		const Color color = surface.fallback_color;
		draw_data.color[0] = color.r;
		draw_data.color[1] = color.g;
		draw_data.color[2] = color.b;
		draw_data.color[3] = 1.0f;

		rd->draw_list_bind_vertex_array(draw_list, surface.vertex_array);
		if (surface.index_array.is_valid()) {
			rd->draw_list_bind_index_array(draw_list, surface.index_array);
		}
		rd->draw_list_set_push_constant(draw_list, &draw_data, sizeof(draw_data));
		if (surface.index_array.is_valid()) {
			rd->draw_list_draw(draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(draw_list, false, 1, surface.vertex_count);
		}
	}

	rd->draw_list_end();
	rendered_frames++;
}

void BaseColorRenderer::rebuild() {
	Camera3D *camera = get_node_or_null(camera_path) ? Object::cast_to<Camera3D>(get_node_or_null(camera_path)) : nullptr;
	Node *render_root = get_node_or_null(render_root_path);
	if (!camera || !render_root) {
		ERR_PRINT("BaseColorRenderer requires valid render_root_path and camera_path.");
		return;
	}

	if (hide_source_3d) {
		original_camera_cull_mask = camera->get_cull_mask();
		camera->set_cull_mask(0);
	}

	const Size2 viewport_size = get_viewport()->get_visible_rect().size;
	render_size = Size2i(
			MAX(1, int(viewport_size.x * render_scale)),
			MAX(1, int(viewport_size.y * render_scale)));
	camera_id = camera->get_instance_id();

	_create_output_ui();
	_initialize_gpu();
	if (!gpu_initialized) {
		return;
	}
	_recreate_render_targets();

	// The custom pass must see layers that the source 3D renderer no longer sees.
	const uint32_t render_layers = original_camera_cull_mask != 0 ? original_camera_cull_mask : 0xFFFFFFFF;
	const uint32_t previous_mask = camera->get_cull_mask();
	camera->set_cull_mask(render_layers);
	_collect_surfaces(render_root, camera);
	camera->set_cull_mask(previous_mask);
}

Dictionary BaseColorRenderer::get_statistics() const {
	Dictionary statistics;
	statistics["surface_count"] = surfaces.size();
	statistics["render_size"] = render_size;
	statistics["rendered_frames"] = rendered_frames;
	statistics["output_texture_rd_rid"] = color_texture;
	statistics["gpu_initialized"] = gpu_initialized;
	return statistics;
}

void BaseColorRenderer::_set_render_root_path(const NodePath &p_path) {
	render_root_path = p_path;
}

NodePath BaseColorRenderer::get_render_root_path() const {
	return render_root_path;
}

void BaseColorRenderer::_set_camera_path(const NodePath &p_path) {
	camera_path = p_path;
}

NodePath BaseColorRenderer::get_camera_path() const {
	return camera_path;
}

void BaseColorRenderer::_set_render_scale(float p_scale) {
	render_scale = CLAMP(p_scale, 0.125f, 2.0f);
}

float BaseColorRenderer::get_render_scale() const {
	return render_scale;
}

void BaseColorRenderer::_set_clear_color(const Color &p_color) {
	clear_color = p_color;
}

Color BaseColorRenderer::get_clear_color() const {
	return clear_color;
}

void BaseColorRenderer::_set_hide_source_3d(bool p_hide) {
	hide_source_3d = p_hide;
}

bool BaseColorRenderer::get_hide_source_3d() const {
	return hide_source_3d;
}

void BaseColorRenderer::_set_show_statistics(bool p_show) {
	show_statistics = p_show;
}

bool BaseColorRenderer::get_show_statistics() const {
	return show_statistics;
}

BaseColorRenderer::BaseColorRenderer() {
}

BaseColorRenderer::~BaseColorRenderer() {
}
