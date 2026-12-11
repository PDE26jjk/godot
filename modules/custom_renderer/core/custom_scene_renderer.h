/**************************************************************************/
/*  custom_scene_renderer.h                                                   */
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

#ifndef CUSTOM_SCENE_RENDERER_H
#define CUSTOM_SCENE_RENDERER_H

#include "core/custom_shading_strategy.h"
#include "frame/history_resource.h"
#include "frame/scene_context.h"

#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"

class CustomShadowRenderer;
class ForwardSceneMaterialPass;

namespace RendererSceneRenderImplementation {
class SceneShaderForwardClustered;
}

class CustomSceneRenderer : public RendererSceneRenderRD, public SceneHost {
	class RenderBufferDataCustom : public RenderBufferCustomDataRD {
		GDCLASS(RenderBufferDataCustom, RenderBufferCustomDataRD)

		RenderSceneBuffersRD *render_buffers = nullptr;

		// The histories of this viewport. They hold the internal size, so a resize
		// makes every buffer of a ring the wrong size and the whole ring is rebuilt;
		// the implementation of the effect rotates it once per call.
		HistoryResource viewport_history;
		Size2i history_size;
		// The graph of this viewport. Its pool of transient resources is what a call
		// hands to the next one instead of freeing it at the end of every frame.
		FrameGraph graph;
		// The matrices and the time of the call before this one, which a temporal
		// method reads so that motion vectors can be computed without the jitter.
		ViewportFrameHistory frame_history;

	public:
		RID get_color_only_fb();

		// The histories whose scope is this viewport. A feature reaches them through
		// the scene context of the call.
		HistoryResource &get_viewport_history() { return viewport_history; }
		FrameGraph &get_graph() { return graph; }
		ViewportFrameHistory &get_frame_history() { return frame_history; }

		virtual void configure(RenderSceneBuffersRD *p_render_buffers) override;
		virtual void free_data() override;
	};

	CustomShadingStrategy *shading_strategy = nullptr;
	CustomShadowRenderer *shadow_renderer = nullptr;
	// While the geometry pool still converts the scene, the caster set changes on
	// every frame, so the shadow views cannot reuse anything and recording them
	// dominates the frame. The warm-up throttles that update instead: the atlas
	// and the matrices of the previous frame stay in place, which is consistent
	// but a few frames behind. The throttle ends with the conversions.
	uint32_t shadow_warmup_throttle = 4;
	uint32_t shadow_warmup_frames = 240;
	uint32_t shadow_warmup_frame = 0;
	bool shadow_rendered_once = false;
	RendererSceneRenderImplementation::SceneShaderForwardClustered *forward_material_scene_shader = nullptr;
	ForwardSceneMaterialPass *forward_material_compatibility_pass = nullptr;
	HashSet<StringName> reported_unsupported;
	bool backend_reported = false;
	bool retains_surface_data = false;
	bool shadow_reset_test_done = false;
	bool shadow_recreate_test_done = false;
	bool indirect_count_test_done = false;
	bool graph_device_test_done = false;


	void _report_unsupported_once(const StringName &p_reason, const String &p_detail = String());
	void _apply_shadow_lifecycle_test_hooks();
	void _run_indirect_count_self_test(RID p_framebuffer);
	bool _check_backend();
	void render_shadow_maps(RenderDataRD *p_render_data) override;
	ShadowAtlases get_shadow_atlases(const RenderDataRD &p_render_data) const override;
	Dictionary get_shadow_statistics() const override;
	void present(RenderDataRD *p_render_data) override;

protected:
	virtual void setup_render_buffer_data(Ref<RenderSceneBuffersRD> p_render_buffers) override;
	virtual void _render_scene(RenderDataRD *p_render_data, const Color &p_default_color) override;

	virtual void _render_material(const Transform3D &p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region, float p_exposure_normalization) override;
	virtual void _render_uv2(const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region) override;
	virtual void _render_sdfgi(Ref<RenderSceneBuffersRD> p_render_buffers, const Vector3i &p_from, const Vector3i &p_size, const AABB &p_bounds, const PagedArray<RenderGeometryInstance *> &p_instances, const RID &p_albedo_texture, const RID &p_emission_texture, const RID &p_emission_aniso_texture, const RID &p_geom_facing_texture, float p_exposure_normalization) override;
	virtual void _render_particle_collider_heightfield(RID p_fb, const Transform3D &p_cam_transform, const Projection &p_cam_projection, const PagedArray<RenderGeometryInstance *> &p_instances) override;

	virtual RID _render_buffers_get_normal_texture(Ref<RenderSceneBuffersRD> p_render_buffers) override;
	virtual RID _render_buffers_get_velocity_texture(Ref<RenderSceneBuffersRD> p_render_buffers) override;
	virtual void base_uniforms_changed() override;

public:
	CustomSceneRenderer();
	virtual ~CustomSceneRenderer() override;

	virtual RenderGeometryInstance *geometry_instance_create(RID p_base) override;
	virtual void geometry_instance_free(RenderGeometryInstance *p_geometry_instance) override;
	virtual uint32_t geometry_instance_get_pair_mask() override;

	virtual uint32_t get_max_lights_total() override;
	virtual uint32_t get_max_lights_per_mesh() override;

	virtual void mesh_generate_pipelines(RID p_mesh, bool p_background_compilation) override;
	virtual uint32_t get_pipeline_compilations(RSE::PipelineSource p_source) override;

	virtual void sdfgi_update(const Ref<RenderSceneBuffers> &p_render_buffers, RID p_environment, const Vector3 &p_world_position) override;
	virtual int sdfgi_get_pending_region_count(const Ref<RenderSceneBuffers> &p_render_buffers) const override;
	virtual AABB sdfgi_get_pending_region_bounds(const Ref<RenderSceneBuffers> &p_render_buffers, int p_region) const override;
	virtual uint32_t sdfgi_get_pending_region_cascade(const Ref<RenderSceneBuffers> &p_render_buffers, int p_region) const override;

	virtual RID voxel_gi_instance_create(RID p_base) override;
	virtual void voxel_gi_instance_set_transform_to_data(RID p_probe, const Transform3D &p_xform) override;
	virtual bool voxel_gi_needs_update(RID p_probe) const override;
	virtual void voxel_gi_update(RID p_probe, bool p_update_light_instances, const Vector<RID> &p_light_instances, const PagedArray<RenderGeometryInstance *> &p_dynamic_objects) override;
	virtual void voxel_gi_set_quality(RSE::VoxelGIQuality p_quality) override;

	virtual void sdfgi_set_debug_probe_select(const Vector3 &p_position, const Vector3 &p_dir) override;

	virtual bool is_dynamic_gi_supported() const override;
	virtual bool is_volumetric_supported() const override;

	virtual void environment_set_ssr_half_size(bool p_half_size) override;
	virtual void environment_set_ssr_roughness_quality(RSE::EnvironmentSSRRoughnessQuality p_quality) override;
	virtual void environment_set_ssao_quality(RSE::EnvironmentSSAOQuality p_quality, bool p_half_size, float p_adaptive_target, int p_blur_passes, float p_fadeout_from, float p_fadeout_to) override;
	virtual void environment_set_ssil_quality(RSE::EnvironmentSSILQuality p_quality, bool p_half_size, float p_adaptive_target, int p_blur_passes, float p_fadeout_from, float p_fadeout_to) override;
	virtual void sub_surface_scattering_set_quality(RSE::SubSurfaceScatteringQuality p_quality) override;
	virtual void sub_surface_scattering_set_scale(float p_scale, float p_depth_scale) override;

	virtual void enable_features(BitField<RenderingShaderLibrary::FeatureBits> p_feature_bits) override;
	virtual String get_name() const override;
};

#endif // CUSTOM_SCENE_RENDERER_H
