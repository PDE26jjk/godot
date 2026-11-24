/**************************************************************************/
/*  base_color_renderer.h                                                 */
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

#ifndef BASE_COLOR_RENDERER_H
#define BASE_COLOR_RENDERER_H

#include "scene/3d/camera_3d.h"
#include "scene/3d/mesh_instance_3d.h"
#include "scene/resources/material.h"
#include "scene/resources/texture_rd.h"
#include "servers/rendering/rendering_device.h"

class CanvasLayer;
class TextureRect;

class BaseColorRenderer : public Node {
	GDCLASS(BaseColorRenderer, Node);

	struct SurfaceDraw {
		ObjectID mesh_instance_id;
		Ref<BaseMaterial3D> material;
		Color fallback_color = Color(0.75f, 0.75f, 0.75f);
		RID vertex_buffer;
		RID vertex_array;
		RID index_buffer;
		RID index_array;
		uint32_t vertex_count = 0;
		uint32_t index_count = 0;
	};

	NodePath render_root_path = NodePath("..");
	NodePath camera_path = NodePath("../Camera3D");
	float render_scale = 0.5f;
	Color clear_color = Color(0.035f, 0.035f, 0.035f, 1.0f);
	bool hide_source_3d = true;
	bool show_statistics = true;

	CanvasLayer *output_layer = nullptr;
	TextureRect *output_rect = nullptr;
	Ref<Texture2DRD> output_texture;

	RID shader;
	RID camera_uniform_buffer;
	RID camera_uniform_set;
	RID color_texture;
	RID depth_texture;
	RID framebuffer;
	RID pipeline;
	RenderingDevice::VertexFormatID vertex_format = RenderingDevice::INVALID_FORMAT_ID;

	Vector<SurfaceDraw> surfaces;
	HashMap<ObjectID, Color> material_color_cache;
	Size2i render_size;
	uint32_t original_camera_cull_mask = 0;
	ObjectID camera_id;
	bool gpu_initialized = false;
	bool draw_list_ready = false;
	bool output_attached = false;
	uint64_t rendered_frames = 0;

	void _create_output_ui();
	void _initialize_gpu();
	void _recreate_render_targets();
	void _collect_surfaces(Node *p_root, Camera3D *p_camera);
	void _collect_surface_instances(Node *p_node, Camera3D *p_camera);
	void _create_surface_buffers(MeshInstance3D *p_instance, const Ref<Mesh> &p_mesh, int p_surface, const Ref<BaseMaterial3D> &p_material);
	Color _get_material_color(const Ref<Material> &p_material);
	void _free_surface(SurfaceDraw &r_surface);
	void _free_render_targets();
	void _free_gpu_resources();
	void _render_frame();
	void _set_render_root_path(const NodePath &p_path);
	void _set_camera_path(const NodePath &p_path);
	void _set_render_scale(float p_scale);
	void _set_clear_color(const Color &p_color);
	void _set_hide_source_3d(bool p_hide);
	void _set_show_statistics(bool p_show);

protected:
	void _notification(int p_what);
	static void _bind_methods();

public:
	void rebuild();
	Dictionary get_statistics() const;
	NodePath get_render_root_path() const;
	NodePath get_camera_path() const;
	float get_render_scale() const;
	Color get_clear_color() const;
	bool get_hide_source_3d() const;
	bool get_show_statistics() const;

	BaseColorRenderer();
	~BaseColorRenderer();
};

#endif // BASE_COLOR_RENDERER_H
