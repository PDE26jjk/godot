/**************************************************************************/
/*  render_base_color.cpp                                                 */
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

#include "render_base_color.h"

#include "base_color_shading_strategy.h"
#include "custom_geometry_instance.h"
#include "custom_renderer_profiling.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/rendering_server_globals.h"

namespace {

const StringName RB_SCOPE_CUSTOM_SCENE = SNAME("custom_scene");

class NoopShadingStrategy : public CustomShadingStrategy {
public:
	virtual String get_name() const override { return "noop"; }
	virtual bool prepare(RenderDataRD *p_render_data, RID p_framebuffer) override { return true; }
	virtual void render(RenderDataRD *p_render_data, RID p_framebuffer, const Color &p_clear_color) override {
		Vector<Color> clear_colors;
		clear_colors.push_back(p_clear_color);
		const RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear_colors, 0.0f, 0);
		RD::get_singleton()->draw_list_end();
	}
	virtual void release() override {}
};

} // namespace

void RenderBaseColor::_geometry_instance_dependency_changed(Dependency::DependencyChangedNotification p_notification, DependencyTracker *p_tracker) {
	CustomGeometryInstance *instance = static_cast<CustomGeometryInstance *>(p_tracker->userdata);
	ERR_FAIL_NULL(instance);
	instance->_mark_dirty();
	instance->data->dirty_dependencies = true;
}

void RenderBaseColor::_geometry_instance_dependency_deleted(const RID &p_dependency, DependencyTracker *p_tracker) {
	CustomGeometryInstance *instance = static_cast<CustomGeometryInstance *>(p_tracker->userdata);
	ERR_FAIL_NULL(instance);
	instance->_mark_dirty();
	instance->data->dirty_dependencies = true;
}

void RenderBaseColor::_report_unsupported_once(const StringName &p_reason, const String &p_detail) {
	if (reported_unsupported.has(p_reason)) {
		return;
	}
	reported_unsupported.insert(p_reason);
	if (p_detail.is_empty()) {
		WARN_PRINT(vformat("[CustomRenderer] Unsupported: %s", p_reason));
	} else {
		WARN_PRINT(vformat("[CustomRenderer] Unsupported: %s (%s)", p_reason, p_detail));
	}
}

bool RenderBaseColor::_check_backend() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);

	const String api = rd->get_device_api_name();
	if (!backend_reported) {
		print_line(vformat("[CustomRenderer] backend=%s device=%s", api, rd->get_device_name()));
		backend_reported = true;
	}

	if (!api.begins_with("Vulkan")) {
		_report_unsupported_once(SNAME("backend"), vformat("%s is not validated; Vulkan is the foundation target", api));
		return false;
	}
	return true;
}

RID RenderBaseColor::RenderBufferDataCustom::get_color_only_fb() {
	ERR_FAIL_NULL_V(render_buffers, RID());
	const bool use_msaa = render_buffers->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED;
	RID color = use_msaa ? render_buffers->get_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA) : render_buffers->get_internal_texture();
	RID depth = use_msaa ? render_buffers->get_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA) : render_buffers->get_depth_texture();

	if (render_buffers->has_texture(RB_SCOPE_VRS, RB_TEXTURE)) {
		RID vrs_texture = render_buffers->get_texture(RB_SCOPE_VRS, RB_TEXTURE);
		return FramebufferCacheRD::get_singleton()->get_cache_multiview(render_buffers->get_view_count(), color, depth, vrs_texture);
	}
	return FramebufferCacheRD::get_singleton()->get_cache_multiview(render_buffers->get_view_count(), color, depth);
}

void RenderBaseColor::RenderBufferDataCustom::configure(RenderSceneBuffersRD *p_render_buffers) {
	if (render_buffers && render_buffers != p_render_buffers) {
		free_data();
	}
	render_buffers = p_render_buffers;
}

void RenderBaseColor::RenderBufferDataCustom::free_data() {
	render_buffers = nullptr;
}

RenderBaseColor::RenderBaseColor() {
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_STRATEGY") == "noop") {
		shading_strategy = memnew(NoopShadingStrategy);
	} else {
		shading_strategy = memnew(BaseColorShadingStrategy);
		RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
		if (mesh_storage) {
			mesh_storage->push_surface_data_retention();
			retains_surface_data = true;
		}
	}
}

RenderBaseColor::~RenderBaseColor() {
	if (shading_strategy) {
		shading_strategy->release();
		if (retains_surface_data) {
			RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
			if (mesh_storage) {
				mesh_storage->pop_surface_data_retention();
			}
			retains_surface_data = false;
		}
		memdelete(shading_strategy);
		shading_strategy = nullptr;
	}
}

void RenderBaseColor::setup_render_buffer_data(Ref<RenderSceneBuffersRD> p_render_buffers) {
	ERR_FAIL_COND(p_render_buffers.is_null());
	Ref<RenderBufferDataCustom> data;
	data.instantiate();
	p_render_buffers->set_custom_data(RB_SCOPE_CUSTOM_SCENE, data);
}

void RenderBaseColor::_render_scene(RenderDataRD *p_render_data, const Color &p_default_color) {
	CUSTOM_RENDERER_PROFILE_STAGE("Scene Setup");

	ERR_FAIL_NULL(p_render_data);
	ERR_FAIL_COND(p_render_data->render_buffers.is_null());
	ERR_FAIL_NULL(p_render_data->scene_data);

	if (p_render_data->reflection_probe.is_valid()) {
		_report_unsupported_once(SNAME("reflection_probe_rendering"));
		return;
	}
	if (!_check_backend()) {
		return;
	}
	if (!shading_strategy) {
		_report_unsupported_once(SNAME("shading_strategy"));
		return;
	}

	Ref<RenderBufferDataCustom> rb_data = p_render_data->render_buffers->get_custom_data(RB_SCOPE_CUSTOM_SCENE);
	ERR_FAIL_COND(rb_data.is_null());

	const RID framebuffer = rb_data->get_color_only_fb();
	ERR_FAIL_COND(framebuffer.is_null());

	if (!shading_strategy->prepare(p_render_data, framebuffer)) {
		_report_unsupported_once(SNAME("strategy_prepare"));
		return;
	}

	CUSTOM_RENDERER_PROFILE_STAGE("Record BaseColor Pass");
	shading_strategy->render(p_render_data, framebuffer, p_default_color);
	CUSTOM_RENDERER_PROFILE_STAGE("Post Process + Tonemap");
	const bool use_msaa = p_render_data->render_buffers->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED;
	_render_buffers_post_process_and_tonemap(p_render_data, use_msaa);
	CUSTOM_RENDERER_PROFILE_STAGE("Scene Complete");
}

void RenderBaseColor::_render_material(const Transform3D &p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region, float p_exposure_normalization) {
	_report_unsupported_once(SNAME("render_material"));
}

void RenderBaseColor::_render_uv2(const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region) {
	_report_unsupported_once(SNAME("render_uv2"));
}

void RenderBaseColor::_render_sdfgi(Ref<RenderSceneBuffersRD> p_render_buffers, const Vector3i &p_from, const Vector3i &p_size, const AABB &p_bounds, const PagedArray<RenderGeometryInstance *> &p_instances, const RID &p_albedo_texture, const RID &p_emission_texture, const RID &p_emission_aniso_texture, const RID &p_geom_facing_texture, float p_exposure_normalization) {
	_report_unsupported_once(SNAME("render_sdfgi"));
}

void RenderBaseColor::_render_particle_collider_heightfield(RID p_fb, const Transform3D &p_cam_transform, const Projection &p_cam_projection, const PagedArray<RenderGeometryInstance *> &p_instances) {
	_report_unsupported_once(SNAME("particle_collider_heightfield"));
}

RID RenderBaseColor::_render_buffers_get_normal_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	return RID();
}

RID RenderBaseColor::_render_buffers_get_velocity_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	return RID();
}

void RenderBaseColor::base_uniforms_changed() {
}

RenderGeometryInstance *RenderBaseColor::geometry_instance_create(RID p_base) {
	const RSE::InstanceType type = RSG::utilities->get_base_type(p_base);
	ERR_FAIL_COND_V_MSG(!((1 << type) & RSE::INSTANCE_GEOMETRY_MASK), nullptr, "Unsupported custom renderer geometry instance type.");

	CustomGeometryInstance *instance = memnew(CustomGeometryInstance);
	instance->data->base = p_base;
	instance->data->base_type = type;
	instance->data->dependency_tracker.userdata = instance;
	instance->data->dependency_tracker.changed_callback = _geometry_instance_dependency_changed;
	instance->data->dependency_tracker.deleted_callback = _geometry_instance_dependency_deleted;
	instance->_mark_dirty();
	return instance;
}

void RenderBaseColor::geometry_instance_free(RenderGeometryInstance *p_geometry_instance) {
	CustomGeometryInstance *instance = static_cast<CustomGeometryInstance *>(p_geometry_instance);
	if (instance) {
		memdelete(instance);
	}
}

uint32_t RenderBaseColor::geometry_instance_get_pair_mask() {
	return 0;
}

uint32_t RenderBaseColor::get_max_lights_total() {
	return 0;
}

uint32_t RenderBaseColor::get_max_lights_per_mesh() {
	return 0;
}

void RenderBaseColor::mesh_generate_pipelines(RID p_mesh, bool p_background_compilation) {
}

uint32_t RenderBaseColor::get_pipeline_compilations(RSE::PipelineSource p_source) {
	return 0;
}

void RenderBaseColor::sdfgi_update(const Ref<RenderSceneBuffers> &p_render_buffers, RID p_environment, const Vector3 &p_world_position) {
	_report_unsupported_once(SNAME("sdfgi_update"));
}

int RenderBaseColor::sdfgi_get_pending_region_count(const Ref<RenderSceneBuffers> &p_render_buffers) const {
	return 0;
}

AABB RenderBaseColor::sdfgi_get_pending_region_bounds(const Ref<RenderSceneBuffers> &p_render_buffers, int p_region) const {
	return AABB();
}

uint32_t RenderBaseColor::sdfgi_get_pending_region_cascade(const Ref<RenderSceneBuffers> &p_render_buffers, int p_region) const {
	return 0;
}

RID RenderBaseColor::voxel_gi_instance_create(RID p_base) {
	_report_unsupported_once(SNAME("voxel_gi"));
	return RID();
}

void RenderBaseColor::voxel_gi_instance_set_transform_to_data(RID p_probe, const Transform3D &p_xform) {
}

bool RenderBaseColor::voxel_gi_needs_update(RID p_probe) const {
	return false;
}

void RenderBaseColor::voxel_gi_update(RID p_probe, bool p_update_light_instances, const Vector<RID> &p_light_instances, const PagedArray<RenderGeometryInstance *> &p_dynamic_objects) {
}

void RenderBaseColor::voxel_gi_set_quality(RSE::VoxelGIQuality p_quality) {
}

void RenderBaseColor::sdfgi_set_debug_probe_select(const Vector3 &p_position, const Vector3 &p_dir) {
	_report_unsupported_once(SNAME("sdfgi_debug_probe"));
}

bool RenderBaseColor::is_dynamic_gi_supported() const {
	return false;
}

bool RenderBaseColor::is_volumetric_supported() const {
	return false;
}

void RenderBaseColor::environment_set_ssr_half_size(bool p_half_size) {
}

void RenderBaseColor::environment_set_ssr_roughness_quality(RSE::EnvironmentSSRRoughnessQuality p_quality) {
}

void RenderBaseColor::environment_set_ssao_quality(RSE::EnvironmentSSAOQuality p_quality, bool p_half_size, float p_adaptive_target, int p_blur_passes, float p_fadeout_from, float p_fadeout_to) {
}

void RenderBaseColor::environment_set_ssil_quality(RSE::EnvironmentSSILQuality p_quality, bool p_half_size, float p_adaptive_target, int p_blur_passes, float p_fadeout_from, float p_fadeout_to) {
}

void RenderBaseColor::sub_surface_scattering_set_quality(RSE::SubSurfaceScatteringQuality p_quality) {
}

void RenderBaseColor::sub_surface_scattering_set_scale(float p_scale, float p_depth_scale) {
}

void RenderBaseColor::enable_features(BitField<RenderingShaderLibrary::FeatureBits> p_feature_bits) {
}

String RenderBaseColor::get_name() const {
	return "CustomBaseColor";
}
