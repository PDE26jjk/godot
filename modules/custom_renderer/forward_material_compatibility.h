/**************************************************************************/
/*  forward_material_compatibility.h                                      */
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

#ifndef FORWARD_MATERIAL_COMPATIBILITY_H
#define FORWARD_MATERIAL_COMPATIBILITY_H

#include "servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

using SceneShaderForwardClustered = RendererSceneRenderImplementation::SceneShaderForwardClustered;

class ForwardSceneMaterialPass {
public:
	static constexpr uint32_t INSTANCE_DATA_FLAGS_FADE_SHIFT = 24;
	static constexpr uint32_t INSTANCE_DATA_FLAGS_FADE_MASK =
			0xFFU << INSTANCE_DATA_FLAGS_FADE_SHIFT;
	static constexpr uint32_t INSTANCE_DATA_FLAG_MULTIMESH_INDIRECT = 1U << 2;
	static constexpr uint32_t INSTANCE_DATA_FLAG_MULTIMESH = 1U << 12;
	static constexpr uint32_t INSTANCE_DATA_FLAG_MULTIMESH_FORMAT_2D = 1U << 13;
	static constexpr uint32_t INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR = 1U << 14;
	static constexpr uint32_t INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA =
			1U << 15;

	struct DrawItem {
		RID mesh;
		RID multimesh;
		uint32_t surface_index = 0;
		uint32_t instance_count = 1;
		RID material;
		RID mesh_instance;
		RID skeleton;
		Transform3D transform;
		uint32_t layer_mask = 0;
		uint32_t instance_flags = 0;
		int32_t shader_uniforms_offset = -1;
		bool mirror = false;
		bool non_uniform_scale = false;
		float depth = 0.0f;
		int32_t render_priority = 0;
	};

	explicit ForwardSceneMaterialPass(SceneShaderForwardClustered *p_scene_shader);
	~ForwardSceneMaterialPass();

	bool prepare(
			RenderDataRD *p_render_data,
			RID p_framebuffer,
			const LocalVector<DrawItem> &p_items);
	void render(RenderDataRD *p_render_data, RID p_framebuffer);
	void release();

	uint32_t get_last_prepared_draw_count() const { return last_prepared_draw_count; }
	uint32_t get_last_submitted_draw_count() const { return last_submitted_draw_count; }

private:
	struct PreparedItem {
		RID vertex_array;
		RID index_array;
		RID transform_uniform_set;
		RID material_uniform_set;
		RID pipeline;
		SceneShaderForwardClustered::ShaderData *shader = nullptr;
		SceneShaderForwardClustered::ShaderData::PipelineKey pipeline_key;
		uint64_t input_mask = 0;
		uint64_t source_format = 0;
		RD::VertexFormatID vertex_format = RD::INVALID_FORMAT_ID;
		uint32_t vertex_count = 0;
		uint32_t instance_count = 1;
		uint32_t instance_data_offset = 0;
		bool emulate_point_size = false;
		bool transparent = false;
		int32_t render_priority = 0;
		float depth = 0.0f;
	};

	SceneShaderForwardClustered *scene_shader = nullptr;
	LocalVector<PreparedItem> prepared_items;
	RID implementation_uniform_buffer;
	RID scene_uniform_buffer;
	RID voxel_gi_fallback_buffer;
	RID scene_base_uniform_set;
	RID lightmap_fallback_buffer;
	RID lightmap_capture_fallback_buffer;
	RID sdfgi_fallback_uniform_buffer;
	RID instance_data_buffer;
	RID render_pass_uniform_set;
	RID render_pass_framebuffer;
	uint32_t implementation_uniform_buffer_size = 0;
	uint32_t instance_data_stride = 0;
	uint32_t instance_data_capacity = 0;
	uint32_t last_prepared_draw_count = 0;
	uint32_t last_submitted_draw_count = 0;
	HashSet<uint64_t> failure_keys;
	HashSet<uint64_t> diagnostic_signatures;
	HashSet<uint64_t> submission_diagnostic_signatures;
	HashSet<uint64_t> shader_source_diagnostic_signatures;
	HashMap<RID, uint64_t> synchronized_material_versions;

	void _free_frame_resources();
	bool _prepare_item(
			const DrawItem &p_item,
			RID p_framebuffer,
			RID p_scene_uniform_buffer,
			Vector<uint8_t> &r_instance_data,
			PreparedItem &r_prepared);
	RID _create_render_pass_uniform_set(
			RenderDataRD *p_render_data,
			RID p_instance_buffer);
	RID _create_scene_base_uniform_set();
	void _report_failure_once(
			uint64_t p_key,
			const char *p_reason,
			RID p_material);
};

#endif // FORWARD_MATERIAL_COMPATIBILITY_H
