/**************************************************************************/
/*  direct_path_benchmark.cpp                                             */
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
/* The above copyright notice and this permission notice shall be        */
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

#include "tools/direct_path_benchmark.h"

#include "tools/direct_path_statistics.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/json.h"
#include "core/input/input.h"
#include "core/math/math_funcs.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "core/os/time.h"
#include "core/version.h"
#include "core/variant/variant_utility.h"
#include "scene/3d/camera_3d.h"
#include "scene/animation/animation_tree.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"
#include "servers/display/display_server.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_globals.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_types.h"
#include "servers/rendering/storage/utilities.h"

namespace {

const char *const CR_PREFIX = "CR: ";
const char *const EXPECTED_STAGES[] = {
	"Scene Setup",
	"Initialize Shading Strategy",
	"Collect Draw Items",
	"Prepare Surface Inputs",
	"Upload Light Records",
	"Upload Camera Data",
	"Build Light Clusters",
	"Cluster Count",
	"Cluster Prefix Sum",
	"Cluster Prefix Adjust",
	"Cluster Overflow Prepare",
	"Cluster Scatter",
	"Sort Draw Items",
	"Resolve Pipelines",
	"Build Indirect Groups",
	"Upload Batching Data",
	"Prepare Complete",
	"Record Scene Passes",
	"Upload Deferred Shadows",
	"Record Opaque Surface Pass",
	"Record Deferred Lighting",
	"Deferred Shadow Sampling",
	"Record Transparent Lighting",
	"AA Disabled",
	"Post Process + Tonemap",
	"Composite + Tonemap",
	"Scene Complete",
};

const char *const COUNTER_KEYS[] = {
	"visible_surfaces",
	"opaque_draws",
	"transparent_draws",
	"skinned_draws",
	"direct_fallback_draws",
	"pipeline_binds",
	"material_binds",
	"vertex_array_binds",
	"pipeline_cache_hits",
	"pipeline_cache_misses",
	"pipeline_creation_requests",
	"pipeline_creation_successes",
	"pipeline_creation_failures",
	"pipeline_failed_identity_reuses",
	"pipeline_cache_evictions",
	"pipeline_draw_list_violations",
	"pipeline_cache_limit",
	"pipeline_pre_draw_wait_usec",
	"active_pipeline_cache_size",
	"live_surface_variants",
	"frame_graph_declare_usec",
	"frame_graph_compile_usec",
	"batching_frame_slot",
	"batching_instance_records",
	"batching_material_records",
	"batching_instance_records_updated",
	"batching_material_records_updated",
	"batching_instance_update_ranges",
	"batching_material_update_ranges",
	"batching_invalid_indices",
	"batching_stable_instance_keys",
	"batching_stable_material_keys",
	"geometry_pool_pages",
	"geometry_pool_ranges",
	"geometry_pool_range_reuses",
	"geometry_pool_conversion_fallbacks",
	"geometry_pool_surfaces",
	"geometry_direct_fallback_surfaces",
	"geometry_skinned_surfaces",
	"geometry_blend_shape_surfaces",
	"geometry_unsupported_layout_surfaces",
	"geometry_lod0_ranges",
	"geometry_generated_lod_ranges",
	"geometry_vertex_reserved_bytes",
	"geometry_index_reserved_bytes",
	"geometry_source_bytes",
	"geometry_destination_bytes",
	"geometry_conversion_usec",
	"geometry_upload_usec",
	"geometry_pending_conversions",
	"geometry_completed_conversions",
	"geometry_failed_conversions",
	"material_page_count",
	"material_page_layers",
	"material_page_textures",
	"material_page_rejected_textures",
	"material_page_growths",
	"material_page_source_bytes",
	"material_page_page_bytes",
	"material_page_duplicate_bytes",
	"material_page_upload_usec",
	"batch_pipeline_groups",
	"batch_eligible_surfaces",
	"batch_indirect_commands",
	"batch_indirect_submissions",
	"batch_degraded_submissions",
	"batch_command_range_errors",
	"scene_registered_instances",
	"scene_registered_records",
	"scene_drawn_records",
	"scene_group_count",
	"scene_registrations",
	"scene_overflows",
	"scene_cpu_frames",
	"scene_gate_reason",
};

bool _get_environment_int(const char *p_name, int &r_value, String &r_error) {
	const String value = OS::get_singleton()->get_environment(p_name);
	if (value.is_empty()) {
		return true;
	}
	if (!value.is_valid_int()) {
		r_error = vformat("Environment variable %s must be an integer.", p_name);
		return false;
	}
	r_value = value.to_int();
	return true;
}

bool _get_environment_double(const char *p_name, double &r_value, String &r_error) {
	const String value = OS::get_singleton()->get_environment(p_name);
	if (value.is_empty()) {
		return true;
	}
	if (!value.is_valid_float()) {
		r_error = vformat("Environment variable %s must be a number.", p_name);
		return false;
	}
	r_value = value.to_float();
	return true;
}

String _globalize_output_path(const String &p_path) {
	if (p_path.begins_with("res://") || p_path.begins_with("user://")) {
		return ProjectSettings::get_singleton()->globalize_path(p_path).replace("\\", "/");
	}
	return p_path.replace("\\", "/");
}

Error _ensure_parent_directory(const String &p_path) {
	return DirAccess::make_dir_recursive_absolute(p_path.get_base_dir());
}

} // namespace

void DirectPathBenchmarkConfig::_bind_methods() {
	ClassDB::bind_method(D_METHOD("to_dictionary"), &DirectPathBenchmarkConfig::to_dictionary);

	ClassDB::bind_method(D_METHOD("set_renderer_method", "value"), &DirectPathBenchmarkConfig::_set_renderer_method);
	ClassDB::bind_method(D_METHOD("get_renderer_method"), &DirectPathBenchmarkConfig::get_renderer_method);
	ClassDB::bind_method(D_METHOD("set_rendering_driver", "value"), &DirectPathBenchmarkConfig::_set_rendering_driver);
	ClassDB::bind_method(D_METHOD("get_rendering_driver"), &DirectPathBenchmarkConfig::get_rendering_driver);
	ClassDB::bind_method(D_METHOD("set_scene_identifier", "value"), &DirectPathBenchmarkConfig::_set_scene_identifier);
	ClassDB::bind_method(D_METHOD("get_scene_identifier"), &DirectPathBenchmarkConfig::get_scene_identifier);
	ClassDB::bind_method(D_METHOD("set_main_scene_path", "value"), &DirectPathBenchmarkConfig::_set_main_scene_path);
	ClassDB::bind_method(D_METHOD("get_main_scene_path"), &DirectPathBenchmarkConfig::get_main_scene_path);
	ClassDB::bind_method(D_METHOD("set_benchmark_viewport_path", "value"), &DirectPathBenchmarkConfig::_set_benchmark_viewport_path);
	ClassDB::bind_method(D_METHOD("get_benchmark_viewport_path"), &DirectPathBenchmarkConfig::get_benchmark_viewport_path);
	ClassDB::bind_method(D_METHOD("set_camera_path", "value"), &DirectPathBenchmarkConfig::_set_camera_path);
	ClassDB::bind_method(D_METHOD("get_camera_path"), &DirectPathBenchmarkConfig::get_camera_path);
	ClassDB::bind_method(D_METHOD("set_animation_path", "value"), &DirectPathBenchmarkConfig::_set_animation_path);
	ClassDB::bind_method(D_METHOD("get_animation_path"), &DirectPathBenchmarkConfig::get_animation_path);
	ClassDB::bind_method(D_METHOD("set_viewport_width", "value"), &DirectPathBenchmarkConfig::_set_viewport_width);
	ClassDB::bind_method(D_METHOD("get_viewport_width"), &DirectPathBenchmarkConfig::get_viewport_width);
	ClassDB::bind_method(D_METHOD("set_viewport_height", "value"), &DirectPathBenchmarkConfig::_set_viewport_height);
	ClassDB::bind_method(D_METHOD("get_viewport_height"), &DirectPathBenchmarkConfig::get_viewport_height);
	ClassDB::bind_method(D_METHOD("set_msaa", "value"), &DirectPathBenchmarkConfig::_set_msaa);
	ClassDB::bind_method(D_METHOD("get_msaa"), &DirectPathBenchmarkConfig::get_msaa);
	ClassDB::bind_method(D_METHOD("set_warmup_frames", "value"), &DirectPathBenchmarkConfig::_set_warmup_frames);
	ClassDB::bind_method(D_METHOD("get_warmup_frames"), &DirectPathBenchmarkConfig::get_warmup_frames);
	ClassDB::bind_method(D_METHOD("set_measured_frames", "value"), &DirectPathBenchmarkConfig::_set_measured_frames);
	ClassDB::bind_method(D_METHOD("get_measured_frames"), &DirectPathBenchmarkConfig::get_measured_frames);
	ClassDB::bind_method(D_METHOD("set_repeat_count", "value"), &DirectPathBenchmarkConfig::_set_repeat_count);
	ClassDB::bind_method(D_METHOD("get_repeat_count"), &DirectPathBenchmarkConfig::get_repeat_count);
	ClassDB::bind_method(D_METHOD("set_unstable_threshold_percent", "value"), &DirectPathBenchmarkConfig::_set_unstable_threshold_percent);
	ClassDB::bind_method(D_METHOD("get_unstable_threshold_percent"), &DirectPathBenchmarkConfig::get_unstable_threshold_percent);
	ClassDB::bind_method(D_METHOD("set_camera_rotation_degrees_per_second", "value"), &DirectPathBenchmarkConfig::_set_camera_rotation_degrees_per_second);
	ClassDB::bind_method(D_METHOD("get_camera_rotation_degrees_per_second"), &DirectPathBenchmarkConfig::get_camera_rotation_degrees_per_second);
	ClassDB::bind_method(D_METHOD("set_camera_start_yaw_degrees", "value"), &DirectPathBenchmarkConfig::_set_camera_start_yaw_degrees);
	ClassDB::bind_method(D_METHOD("get_camera_start_yaw_degrees"), &DirectPathBenchmarkConfig::get_camera_start_yaw_degrees);
	ClassDB::bind_method(D_METHOD("set_output_json", "value"), &DirectPathBenchmarkConfig::_set_output_json);
	ClassDB::bind_method(D_METHOD("get_output_json"), &DirectPathBenchmarkConfig::get_output_json);
	ClassDB::bind_method(D_METHOD("set_output_report", "value"), &DirectPathBenchmarkConfig::_set_output_report);
	ClassDB::bind_method(D_METHOD("get_output_report"), &DirectPathBenchmarkConfig::get_output_report);
	ClassDB::bind_method(D_METHOD("set_output_image", "value"), &DirectPathBenchmarkConfig::_set_output_image);
	ClassDB::bind_method(D_METHOD("get_output_image"), &DirectPathBenchmarkConfig::get_output_image);

	ADD_PROPERTY(PropertyInfo(Variant::STRING, "renderer_method"), "set_renderer_method", "get_renderer_method");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "rendering_driver"), "set_rendering_driver", "get_rendering_driver");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "scene_identifier"), "set_scene_identifier", "get_scene_identifier");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "main_scene_path"), "set_main_scene_path", "get_main_scene_path");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "benchmark_viewport_path"), "set_benchmark_viewport_path", "get_benchmark_viewport_path");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "camera_path"), "set_camera_path", "get_camera_path");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "animation_path"), "set_animation_path", "get_animation_path");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "viewport_width"), "set_viewport_width", "get_viewport_width");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "viewport_height"), "set_viewport_height", "get_viewport_height");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "msaa"), "set_msaa", "get_msaa");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "warmup_frames"), "set_warmup_frames", "get_warmup_frames");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "measured_frames"), "set_measured_frames", "get_measured_frames");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "repeat_count"), "set_repeat_count", "get_repeat_count");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "unstable_threshold_percent"), "set_unstable_threshold_percent", "get_unstable_threshold_percent");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "camera_rotation_degrees_per_second"), "set_camera_rotation_degrees_per_second", "get_camera_rotation_degrees_per_second");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "camera_start_yaw_degrees"), "set_camera_start_yaw_degrees", "get_camera_start_yaw_degrees");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "output_json"), "set_output_json", "get_output_json");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "output_report"), "set_output_report", "get_output_report");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "output_image"), "set_output_image", "get_output_image");
}

bool DirectPathBenchmarkConfig::_parse_int(const String &p_name, int &r_value, String &r_error) {
	return _get_environment_int(p_name.utf8().get_data(), r_value, r_error);
}

bool DirectPathBenchmarkConfig::_parse_double(const String &p_name, double &r_value, String &r_error) {
	return _get_environment_double(p_name.utf8().get_data(), r_value, r_error);
}

bool DirectPathBenchmarkConfig::apply_environment_overrides(String &r_error) {
	renderer_method = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_RENDERER").is_empty()
			? renderer_method
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_RENDERER");
	rendering_driver = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_DRIVER").is_empty()
			? rendering_driver
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_DRIVER");
	scene_identifier = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_SCENE_ID").is_empty()
			? scene_identifier
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_SCENE_ID");
	main_scene_path = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_MAIN_SCENE").is_empty()
			? main_scene_path
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_MAIN_SCENE");
	benchmark_viewport_path = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_VIEWPORT").is_empty()
			? benchmark_viewport_path
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_VIEWPORT");
	camera_path = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_CAMERA").is_empty()
			? camera_path
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_CAMERA");
	animation_path = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_ANIMATION").is_empty()
			? animation_path
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_ANIMATION");
	output_json = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_OUTPUT_JSON").is_empty()
			? output_json
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_OUTPUT_JSON");
	output_report = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_OUTPUT_REPORT").is_empty()
			? output_report
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_OUTPUT_REPORT");
	output_image = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_OUTPUT_IMAGE").is_empty()
			? output_image
			: OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK_OUTPUT_IMAGE");

	return _parse_int("CUSTOM_RENDERER_BENCHMARK_WIDTH", viewport_width, r_error) &&
			_parse_int("CUSTOM_RENDERER_BENCHMARK_HEIGHT", viewport_height, r_error) &&
			_parse_int("CUSTOM_RENDERER_BENCHMARK_MSAA", msaa, r_error) &&
			_parse_int("CUSTOM_RENDERER_BENCHMARK_WARMUP", warmup_frames, r_error) &&
			_parse_int("CUSTOM_RENDERER_BENCHMARK_FRAMES", measured_frames, r_error) &&
			_parse_int("CUSTOM_RENDERER_BENCHMARK_REPEATS", repeat_count, r_error) &&
			_parse_double("CUSTOM_RENDERER_BENCHMARK_UNSTABLE_PERCENT", unstable_threshold_percent, r_error) &&
			_parse_double("CUSTOM_RENDERER_BENCHMARK_CAMERA_ROTATION_DPS", camera_rotation_degrees_per_second, r_error) &&
			_parse_double("CUSTOM_RENDERER_BENCHMARK_CAMERA_START_YAW", camera_start_yaw_degrees, r_error);
}

bool DirectPathBenchmarkConfig::validate(String &r_error) const {
	if (renderer_method.is_empty()) {
		r_error = "Renderer method must not be empty.";
		return false;
	}
	if (rendering_driver.is_empty()) {
		r_error = "Rendering driver must not be empty.";
		return false;
	}
	if (viewport_width <= 0 || viewport_height <= 0) {
		r_error = "Benchmark viewport dimensions must be positive.";
		return false;
	}
	if (msaa != 0 && msaa != 2 && msaa != 4 && msaa != 8) {
		r_error = "Benchmark MSAA must be 0, 2, 4 or 8.";
		return false;
	}
	if (warmup_frames < 0) {
		r_error = "Benchmark warmup frame count must not be negative.";
		return false;
	}
	if (measured_frames <= 0) {
		r_error = "Benchmark measured frame count must be positive.";
		return false;
	}
	if (repeat_count <= 0) {
		r_error = "Benchmark repeat count must be positive.";
		return false;
	}
	if (unstable_threshold_percent <= 0.0) {
		r_error = "Benchmark unstable threshold must be positive.";
		return false;
	}
	if (camera_rotation_degrees_per_second < 0.0) {
		r_error = "Benchmark camera rotation must not be negative.";
		return false;
	}
	if (main_scene_path.is_empty() || output_json.is_empty() || output_report.is_empty() || output_image.is_empty()) {
		r_error = "Benchmark scene and output paths must not be empty.";
		return false;
	}
	return true;
}

Dictionary DirectPathBenchmarkConfig::to_dictionary() const {
	Dictionary result;
	result["renderer_method"] = renderer_method;
	result["rendering_driver"] = rendering_driver;
	result["scene_identifier"] = scene_identifier;
	result["main_scene_path"] = main_scene_path;
	result["benchmark_viewport_path"] = benchmark_viewport_path;
	result["camera_path"] = camera_path;
	result["animation_path"] = animation_path;
	result["viewport_width"] = viewport_width;
	result["viewport_height"] = viewport_height;
	Array viewport;
	viewport.push_back(viewport_width);
	viewport.push_back(viewport_height);
	result["viewport"] = viewport;
	result["msaa"] = msaa;
	result["warmup_frames"] = warmup_frames;
	result["measured_frames"] = measured_frames;
	result["repeat_count"] = repeat_count;
	result["unstable_threshold_percent"] = unstable_threshold_percent;
	result["camera_rotation_degrees_per_second"] = camera_rotation_degrees_per_second;
	result["camera_start_yaw_degrees"] = camera_start_yaw_degrees;
	result["output_json"] = output_json;
	result["output_report"] = output_report;
	result["output_image"] = output_image;
	return result;
}

void DirectPathBenchmarkConfig::_set_renderer_method(const String &p_value) {
	renderer_method = p_value;
}

String DirectPathBenchmarkConfig::get_renderer_method() const {
	return renderer_method;
}

void DirectPathBenchmarkConfig::_set_rendering_driver(const String &p_value) {
	rendering_driver = p_value;
}

String DirectPathBenchmarkConfig::get_rendering_driver() const {
	return rendering_driver;
}

void DirectPathBenchmarkConfig::_set_scene_identifier(const String &p_value) {
	scene_identifier = p_value;
}

String DirectPathBenchmarkConfig::get_scene_identifier() const {
	return scene_identifier;
}

void DirectPathBenchmarkConfig::_set_main_scene_path(const String &p_value) {
	main_scene_path = p_value;
}

String DirectPathBenchmarkConfig::get_main_scene_path() const {
	return main_scene_path;
}

void DirectPathBenchmarkConfig::_set_benchmark_viewport_path(const String &p_value) {
	benchmark_viewport_path = p_value;
}

String DirectPathBenchmarkConfig::get_benchmark_viewport_path() const {
	return benchmark_viewport_path;
}

void DirectPathBenchmarkConfig::_set_camera_path(const String &p_value) {
	camera_path = p_value;
}

String DirectPathBenchmarkConfig::get_camera_path() const {
	return camera_path;
}

void DirectPathBenchmarkConfig::_set_animation_path(const String &p_value) {
	animation_path = p_value;
}

String DirectPathBenchmarkConfig::get_animation_path() const {
	return animation_path;
}

void DirectPathBenchmarkConfig::_set_viewport_width(int p_value) {
	viewport_width = p_value;
}

int DirectPathBenchmarkConfig::get_viewport_width() const {
	return viewport_width;
}

void DirectPathBenchmarkConfig::_set_viewport_height(int p_value) {
	viewport_height = p_value;
}

int DirectPathBenchmarkConfig::get_viewport_height() const {
	return viewport_height;
}

void DirectPathBenchmarkConfig::_set_msaa(int p_value) {
	msaa = p_value;
}

int DirectPathBenchmarkConfig::get_msaa() const {
	return msaa;
}

void DirectPathBenchmarkConfig::_set_warmup_frames(int p_value) {
	warmup_frames = p_value;
}

int DirectPathBenchmarkConfig::get_warmup_frames() const {
	return warmup_frames;
}

void DirectPathBenchmarkConfig::_set_measured_frames(int p_value) {
	measured_frames = p_value;
}

int DirectPathBenchmarkConfig::get_measured_frames() const {
	return measured_frames;
}

void DirectPathBenchmarkConfig::_set_repeat_count(int p_value) {
	repeat_count = p_value;
}

int DirectPathBenchmarkConfig::get_repeat_count() const {
	return repeat_count;
}

void DirectPathBenchmarkConfig::_set_unstable_threshold_percent(double p_value) {
	unstable_threshold_percent = p_value;
}

double DirectPathBenchmarkConfig::get_unstable_threshold_percent() const {
	return unstable_threshold_percent;
}

void DirectPathBenchmarkConfig::_set_camera_rotation_degrees_per_second(double p_value) {
	camera_rotation_degrees_per_second = p_value;
}

double DirectPathBenchmarkConfig::get_camera_rotation_degrees_per_second() const {
	return camera_rotation_degrees_per_second;
}

void DirectPathBenchmarkConfig::_set_camera_start_yaw_degrees(double p_value) {
	camera_start_yaw_degrees = p_value;
}

double DirectPathBenchmarkConfig::get_camera_start_yaw_degrees() const {
	return camera_start_yaw_degrees;
}

void DirectPathBenchmarkConfig::_set_output_json(const String &p_value) {
	output_json = p_value;
}

String DirectPathBenchmarkConfig::get_output_json() const {
	return output_json;
}

void DirectPathBenchmarkConfig::_set_output_report(const String &p_value) {
	output_report = p_value;
}

String DirectPathBenchmarkConfig::get_output_report() const {
	return output_report;
}

void DirectPathBenchmarkConfig::_set_output_image(const String &p_value) {
	output_image = p_value;
}

String DirectPathBenchmarkConfig::get_output_image() const {
	return output_image;
}

void DirectPathBenchmark::_bind_methods() {
	ClassDB::bind_method(D_METHOD("_start_benchmark"), &DirectPathBenchmark::_start_benchmark);
	ClassDB::bind_method(D_METHOD("_finish_benchmark"), &DirectPathBenchmark::_finish_benchmark);
	ClassDB::bind_method(D_METHOD("_complete_image_capture", "image_path", "error"), &DirectPathBenchmark::_complete_image_capture);
	ADD_SIGNAL(MethodInfo("image_capture_requested", PropertyInfo(Variant::STRING, "image_path")));
}

void DirectPathBenchmark::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_READY: {
			if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_BENCHMARK") != "1") {
				return;
			}
			config.instantiate();
			String error;
			if (!config->apply_environment_overrides(error) || !config->validate(error)) {
				_fail_and_quit(2, error);
				return;
			}
			call_deferred(SNAME("_start_benchmark"));
		} break;
		case NOTIFICATION_EXIT_TREE: {
			RenderingServer *rendering_server = RenderingServer::get_singleton();
			if (rendering_server && collecting) {
				rendering_server->disconnect(SNAME("frame_post_draw"), callable_mp(this, &DirectPathBenchmark::_on_frame_post_draw));
				rendering_server->set_frame_profiling_enabled(false);
			}
		} break;
		case NOTIFICATION_INTERNAL_PROCESS: {
			_rotate_camera(get_process_delta_time());
		} break;
	}
}

void DirectPathBenchmark::_rotate_camera(double p_delta) {
	if (!collecting || observed_frame_count < uint32_t(config->get_warmup_frames()) ||
			!benchmark_camera || !benchmark_camera->is_inside_tree()) {
		return;
	}

	const double rotation_degrees = config->get_camera_rotation_degrees_per_second() * p_delta;
	Transform3D transform = benchmark_camera->get_global_transform();
	transform.basis = Basis(Vector3(0.0, 1.0, 0.0), Math::deg_to_rad(rotation_degrees)) * transform.basis;
	benchmark_camera->set_global_transform(transform);
}

void DirectPathBenchmark::_set_camera_recursive(Node *p_node, Camera3D *p_target) {
	Camera3D *camera = Object::cast_to<Camera3D>(p_node);
	if (camera) {
		camera->set_current(camera == p_target);
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		_set_camera_recursive(p_node->get_child(i), p_target);
	}
}

bool DirectPathBenchmark::_validate_runtime(String &r_error) const {
	RenderingServer *rendering_server = RenderingServer::get_singleton();
	if (!rendering_server) {
		r_error = "RenderingServer is unavailable.";
		return false;
	}
	if (rendering_server->get_current_rendering_method() != config->get_renderer_method()) {
		r_error = vformat("Benchmark requested %s but the active renderer is %s.",
				config->get_renderer_method(), rendering_server->get_current_rendering_method());
		return false;
	}
	const String active_driver = rendering_server->get_current_rendering_driver_name();
	if (active_driver != config->get_rendering_driver()) {
		r_error = vformat("Benchmark requested %s but the active rendering driver is %s.",
				config->get_rendering_driver(), active_driver);
		return false;
	}
	RenderingDevice *rendering_device = RenderingDevice::get_singleton();
	if (!rendering_device || !rendering_device->get_device_api_name().begins_with("Vulkan")) {
		r_error = "Benchmark requires an active Vulkan RenderingDevice.";
		return false;
	}
	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_STRATEGY") == "noop") {
		r_error = "Benchmark requires the base-color shading strategy.";
		return false;
	}
	return true;
}

void DirectPathBenchmark::_start_benchmark() {
	String error;
	if (!_validate_runtime(error)) {
		_fail_and_quit(2, error);
		return;
	}

	Node *camera_node = get_node_or_null(NodePath(config->get_camera_path()));
	Camera3D *camera = Object::cast_to<Camera3D>(camera_node);
	if (!camera) {
		_fail_and_quit(2, "Benchmark camera node is missing.");
		return;
	}

	Window *window = get_window();
	if (!window) {
		_fail_and_quit(2, "Benchmark requires a game window.");
		return;
	}
	DisplayServer::get_singleton()->window_set_flag(DisplayServerEnums::WINDOW_FLAG_NO_FOCUS, true);
	DisplayServer::get_singleton()->window_set_flag(DisplayServerEnums::WINDOW_FLAG_MOUSE_PASSTHROUGH, true);
	Input::get_singleton()->set_mouse_mode(InputClassEnums::MOUSE_MODE_VISIBLE);
	DisplayServer::get_singleton()->window_set_size(Size2i(config->get_viewport_width(), config->get_viewport_height()));
	window->set_size(Size2i(config->get_viewport_width(), config->get_viewport_height()));
	DisplayServer::get_singleton()->window_set_position(Vector2i(-32000, -32000));

	benchmark_viewport = Object::cast_to<SubViewport>(get_node_or_null(NodePath(config->get_benchmark_viewport_path())));
	if (!benchmark_viewport) {
		_fail_and_quit(2, "Benchmark SubViewport is missing.");
		return;
	}
	SubViewport *sub_viewport = Object::cast_to<SubViewport>(benchmark_viewport);
	sub_viewport->set_size(Size2i(config->get_viewport_width(), config->get_viewport_height()));
	sub_viewport->set_update_mode(SubViewport::UPDATE_ALWAYS);
	const int msaa = config->get_msaa();
	benchmark_viewport->set_msaa_3d(msaa == 2 ? Viewport::MSAA_2X : msaa == 4 ? Viewport::MSAA_4X : msaa == 8 ? Viewport::MSAA_8X : Viewport::MSAA_DISABLED);

	_set_camera_recursive(get_tree()->get_current_scene(), camera);
	if (!Math::is_zero_approx(config->get_camera_start_yaw_degrees())) {
		Transform3D transform = camera->get_global_transform();
		transform.basis = Basis(Vector3(0.0, 1.0, 0.0),
				Math::deg_to_rad(config->get_camera_start_yaw_degrees())) * transform.basis;
		camera->set_global_transform(transform);
	}
	camera->set_current(true);
	benchmark_camera = camera;
	if (config->get_camera_rotation_degrees_per_second() > 0.0) {
		set_process_internal(true);
	}

	Node *animation_node = get_node_or_null(NodePath(config->get_animation_path()));
	AnimationTree *animation_tree = Object::cast_to<AnimationTree>(animation_node);
	if (animation_tree) {
		animation_tree->set_active(false);
	}

	scene_path = config->get_main_scene_path();
	scene_hash = FileAccess::get_md5(scene_path);
	if (scene_hash.is_empty()) {
		_fail_and_quit(2, vformat("Unable to hash benchmark scene %s.", scene_path));
		return;
	}

	RenderingServer *rendering_server = RenderingServer::get_singleton();
	rendering_server->connect(SNAME("frame_post_draw"), callable_mp(this, &DirectPathBenchmark::_on_frame_post_draw), Object::CONNECT_DEFERRED);
	rendering_server->set_frame_profiling_enabled(true);
	collecting = true;
	status = "running";

	print_line(vformat(
			"[DirectPathBenchmark] starting scene=%s warmup=%d measured=%d viewport=%dx%d msaa=%d rotation_dps=%.1f start_yaw=%.1f",
			scene_path,
			config->get_warmup_frames(),
			config->get_measured_frames(),
			config->get_viewport_width(),
			config->get_viewport_height(),
			config->get_msaa(),
			config->get_camera_rotation_degrees_per_second(),
			config->get_camera_start_yaw_degrees()));
}

bool DirectPathBenchmark::_collect_frame_sample(double p_frame_msec, String &r_error) {
	const Vector<RenderingServerTypes::FrameProfileArea> profile = RenderingServer::get_singleton()->get_frame_profile();
	if (profile.is_empty()) {
		r_error = "Frame profile is empty while benchmark profiling is enabled.";
		return false;
	}

	Vector<int> custom_indices;
	for (int i = 0; i < profile.size(); i++) {
		if (profile[i].name.begins_with(CR_PREFIX)) {
			custom_indices.push_back(i);
		}
	}

	FrameSample sample;
	sample.frame_index = measured_frame_count + 1;
	sample.frame_msec = p_frame_msec;
	sample.total_cpu_msec = profile[profile.size() - 1].cpu_msec - profile[0].cpu_msec;
	sample.total_gpu_msec = profile[profile.size() - 1].gpu_msec;

	for (int i = 0; i < custom_indices.size(); i++) {
		const int start_index = custom_indices[i];
		int end_index = -1;
		if (i + 1 < custom_indices.size()) {
			end_index = custom_indices[i + 1];
		} else {
			for (int next_index = start_index + 1; next_index < profile.size(); next_index++) {
				if (profile[next_index].name.begins_with("< Render 3D Scene") || next_index == profile.size() - 1) {
					end_index = next_index;
					break;
				}
			}
		}
		if (end_index < 0) {
			end_index = profile.size() - 1;
		}

		StageTiming timing;
		timing.name = profile[start_index].name.trim_prefix(CR_PREFIX);
		timing.cpu_msec = MAX(0.0, profile[end_index].cpu_msec - profile[start_index].cpu_msec);
		timing.gpu_msec = MAX(0.0, profile[end_index].gpu_msec - profile[start_index].gpu_msec);
		sample.stages.push_back(timing);
	}

	if (config->get_camera_rotation_degrees_per_second() == 0.0) {
		const bool validate_custom_stages =
				config->get_renderer_method() == "custom_clustered" &&
				OS::get_singleton()->get_environment(
						"CUSTOM_RENDERER_BENCHMARK_SKIP_EXPECTED_STAGES") != "1";
		for (const char *expected_stage : EXPECTED_STAGES) {
			if (!validate_custom_stages) {
				break;
			}
			bool found = false;
			for (const StageTiming &timing : sample.stages) {
				if (timing.name == expected_stage) {
					found = true;
					break;
				}
			}
			if (!found) {
				r_error = vformat("Measured frame is missing profiler stage '%s'.", expected_stage);
				return false;
			}
		}
	}

	const DirectPathFrameCounters counters = RendererStatistics::get_singleton().get_frame_snapshot();
	sample.counters = counters.to_dictionary();
	sample.structural_counters = sample.counters.duplicate();
	sample.structural_counters.erase("pipeline_cache_hits");
	sample.structural_counters.erase("pipeline_cache_misses");
	sample.structural_counters.erase("pipeline_creation_requests");
	sample.structural_counters.erase("pipeline_creation_successes");
	sample.structural_counters.erase("pipeline_creation_failures");
	sample.structural_counters.erase("pipeline_failed_identity_reuses");
	sample.structural_counters.erase("pipeline_cache_evictions");
	sample.structural_counters.erase("pipeline_pre_draw_wait_usec");
	sample.structural_counters.erase("frame_graph_declare_usec");
	sample.structural_counters.erase("frame_graph_compile_usec");
	sample.structural_counters.erase("batching_frame_slot");
	sample.structural_counters.erase("geometry_conversion_usec");
	sample.structural_counters.erase("geometry_upload_usec");
	sample.structural_counters.erase("material_page_upload_usec");
	// Timing varies with scheduling, even when every submitted command is identical.
	sample.structural_counters.erase("shadow_view_build_usec");
	sample.structural_counters.erase("shadow_primary_view_usec");
	sample.structural_counters.erase("shadow_reuse_view_usec");
	sample.structural_counters.erase("shadow_gpu_setup_usec");
	sample.structural_counters.erase("shadow_submit_usec");
	sample.structural_counters.erase("shadow_cpu_usec");
	samples.push_back(sample);
	measured_frame_count++;
	return true;
}

void DirectPathBenchmark::_on_frame_post_draw() {
	const uint64_t now_usec = OS::get_singleton()->get_ticks_usec();
	const double frame_msec = last_frame_post_draw_usec == 0
			? 0.0
			: double(now_usec - last_frame_post_draw_usec) / 1000.0;
	last_frame_post_draw_usec = now_usec;
	bool should_finish = false;
	bool request_finish = false;
	String error;
	{
		MutexLock lock(sample_mutex);
		if (!collecting) {
			if (finish_requested) {
				request_finish = true;
			} else {
				return;
			}
		}
		if (request_finish) {
			// Finish after one complete presented frame.
		} else {
			observed_frame_count++;
			if (observed_frame_count <= uint32_t(config->get_warmup_frames())) {
				return;
			}
			if (!_collect_frame_sample(frame_msec, error)) {
				failure_message = error;
				collecting = false;
				should_finish = true;
			} else if (measured_frame_count >= uint32_t(config->get_measured_frames())) {
				collecting = false;
				finish_requested = true;
			}
		}
	}
	if (request_finish) {
		call_deferred(SNAME("_finish_benchmark"));
		return;
	}
	if (should_finish) {
		call_deferred(SNAME("_finish_benchmark"));
	}
}

void DirectPathBenchmark::_finish_benchmark() {
	if (finishing) {
		return;
	}
	finishing = true;

	RenderingServer *rendering_server = RenderingServer::get_singleton();
	if (rendering_server) {
		if (rendering_server->is_connected(SNAME("frame_post_draw"), callable_mp(this, &DirectPathBenchmark::_on_frame_post_draw))) {
			rendering_server->disconnect(SNAME("frame_post_draw"), callable_mp(this, &DirectPathBenchmark::_on_frame_post_draw));
		}
		rendering_server->set_frame_profiling_enabled(false);
	}
	set_process_internal(false);

	if (!failure_message.is_empty()) {
		_fail_and_quit(2, failure_message);
		return;
	}

	const String image_path = _globalize_output_path(config->get_output_image());
	Error error = _ensure_parent_directory(image_path);
	if (error != OK) {
		_fail_and_quit(3, vformat("Unable to create image output directory: %s", VariantUtilityFunctions::error_string(error)));
		return;
	}
	emit_signal(SNAME("image_capture_requested"), image_path);
}

void DirectPathBenchmark::_complete_image_capture(const String &p_image_path, int p_error) {
	if (p_error != OK) {
		_fail_and_quit(3, vformat("Unable to save benchmark image: %s", VariantUtilityFunctions::error_string(Error(p_error))));
		return;
	}
	if (!FileAccess::exists(p_image_path)) {
		_fail_and_quit(3, "Benchmark image was not created.");
		return;
	}
	Dictionary result = _build_result_dictionary();
	Dictionary artifacts;
	Dictionary image_artifact;
	image_artifact["path"] = p_image_path;
	image_artifact["hash_md5"] = FileAccess::get_md5(p_image_path);
	image_artifact["measurement_msaa"] = config->get_msaa();
	image_artifact["capture_msaa"] = 0;
	image_artifact["note"] = "Reference image renders without MSAA because MSAA SubViewport readback is unavailable.";
	artifacts["image"] = image_artifact;
	result["artifacts"] = artifacts;
	result["post_capture_counters"] = RendererStatistics::get_singleton().get_frame_snapshot().to_dictionary();

	Error error = _write_json_atomic(config->get_output_json(), result);
	if (error != OK) {
		_fail_and_quit(4, vformat("Unable to write benchmark JSON: %s", VariantUtilityFunctions::error_string(error)));
		return;
	}
	error = _write_markdown(config->get_output_report(), result);
	if (error != OK) {
		_fail_and_quit(4, vformat("Unable to write benchmark report: %s", VariantUtilityFunctions::error_string(error)));
		return;
	}

	status = "success";
	print_line(vformat(
			"[DirectPathBenchmark] complete samples=%d image=%s json=%s",
			samples.size(),
			p_image_path,
			_globalize_output_path(config->get_output_json())));
	get_tree()->quit(0);
}

Dictionary DirectPathBenchmark::_build_summary_statistics(const Vector<double> &p_values) const {
	Dictionary result;
	if (p_values.is_empty()) {
		result["mean_msec"] = 0.0;
		result["median_msec"] = 0.0;
		result["p95_msec"] = 0.0;
		return result;
	}

	Vector<double> sorted = p_values;
	sorted.sort();
	double sum = 0.0;
	for (const double value : sorted) {
		sum += value;
	}
	const int middle = sorted.size() / 2;
	const double median = sorted.size() % 2 == 0
			? (sorted[middle - 1] + sorted[middle]) * 0.5
			: sorted[middle];
	const int p95_index = CLAMP(int(Math::ceil(sorted.size() * 0.95)) - 1, 0, sorted.size() - 1);
	result["mean_msec"] = sum / sorted.size();
	result["median_msec"] = median;
	result["p95_msec"] = sorted[p95_index];
	return result;
}

void DirectPathBenchmark::_append_stage_samples(HashMap<String, Vector<double>> &r_cpu, HashMap<String, Vector<double>> &r_gpu) const {
	for (const FrameSample &sample : samples) {
		for (const StageTiming &timing : sample.stages) {
			if (!r_cpu.has(timing.name)) {
				r_cpu[timing.name] = Vector<double>();
				r_gpu[timing.name] = Vector<double>();
			}
			r_cpu[timing.name].push_back(timing.cpu_msec);
			r_gpu[timing.name].push_back(timing.gpu_msec);
		}
	}
}

Dictionary DirectPathBenchmark::_build_counters_summary() const {
	Dictionary result;
	for (const char *key : COUNTER_KEYS) {
		uint64_t sum = 0;
		uint64_t minimum = 0;
		uint64_t maximum = 0;
		uint64_t last = 0;
		bool has_value = false;
		for (const FrameSample &sample : samples) {
			const uint64_t value = sample.counters.get(key, 0);
			sum += value;
			minimum = has_value ? MIN(minimum, value) : value;
			maximum = MAX(maximum, value);
			last = value;
			has_value = true;
		}
		Dictionary values;
		values["sum"] = sum;
		values["min"] = minimum;
		values["max"] = maximum;
		values["last"] = last;
		result[key] = values;
	}
	return result;
}

Array DirectPathBenchmark::_build_sample_array() const {
	Array result;
	for (const FrameSample &sample : samples) {
		Dictionary sample_data;
		sample_data["frame_index"] = sample.frame_index;
		sample_data["frame_msec"] = sample.frame_msec;
		sample_data["total_cpu_msec"] = sample.total_cpu_msec;
		sample_data["total_gpu_msec"] = sample.total_gpu_msec;
		Dictionary stages;
		for (const StageTiming &timing : sample.stages) {
			Dictionary timing_data;
			timing_data["cpu_msec"] = timing.cpu_msec;
			timing_data["gpu_msec"] = timing.gpu_msec;
			stages[timing.name] = timing_data;
		}
		sample_data["stages"] = stages;
		sample_data["counters"] = sample.counters;
		sample_data["structural_counters"] = sample.structural_counters;
		result.push_back(sample_data);
	}
	return result;
}

Dictionary DirectPathBenchmark::_build_summary() const {
	Dictionary result;
	Vector<double> frame_intervals;
	Vector<double> total_cpu;
	Vector<double> total_gpu;
	for (const FrameSample &sample : samples) {
		if (sample.frame_msec > 0.0) {
			frame_intervals.push_back(sample.frame_msec);
		}
		total_cpu.push_back(sample.total_cpu_msec);
		total_gpu.push_back(sample.total_gpu_msec);
	}
	result["frame_interval"] = _build_summary_statistics(frame_intervals);
	result["total_cpu"] = _build_summary_statistics(total_cpu);
	result["total_gpu"] = _build_summary_statistics(total_gpu);

	HashMap<String, Vector<double>> cpu_samples;
	HashMap<String, Vector<double>> gpu_samples;
	_append_stage_samples(cpu_samples, gpu_samples);
	Dictionary stages;
	for (const char *stage_name : EXPECTED_STAGES) {
		Dictionary stage_summary;
		stage_summary["cpu"] = _build_summary_statistics(cpu_samples.has(stage_name) ? cpu_samples[stage_name] : Vector<double>());
		stage_summary["gpu"] = _build_summary_statistics(gpu_samples.has(stage_name) ? gpu_samples[stage_name] : Vector<double>());
		stages[stage_name] = stage_summary;
	}
	result["stages"] = stages;
	result["counters"] = _build_counters_summary();
	if (!samples.is_empty()) {
		result["structural_counters"] = samples[samples.size() - 1].structural_counters;
	}
	return result;
}

Dictionary DirectPathBenchmark::_build_result_dictionary() const {
	Dictionary result;
	result["schema_version"] = 1;
	result["status"] = "success";
	result["timestamp"] = Time::get_singleton()->get_datetime_string_from_system(true, true) + "Z";

	Dictionary engine;
	engine["version"] = String(VERSION_FULL_BUILD);
	engine["hash"] = String(VERSION_HASH);
	result["engine"] = engine;

	RenderingServer *rendering_server = RenderingServer::get_singleton();
	Dictionary hardware;
	hardware["os"] = OS::get_singleton()->get_name();
	hardware["os_version"] = OS::get_singleton()->get_version();
	hardware["cpu"] = OS::get_singleton()->get_processor_name();
	hardware["cpu_count"] = OS::get_singleton()->get_processor_count();
	hardware["gpu_vendor"] = rendering_server->get_video_adapter_vendor();
	hardware["gpu"] = rendering_server->get_video_adapter_name();
	hardware["graphics_api"] = RD::get_singleton()->get_device_api_name();
	hardware["graphics_api_version"] = rendering_server->get_video_adapter_api_version();
	result["hardware"] = hardware;

	Dictionary scene;
	scene["identifier"] = config->get_scene_identifier();
	scene["path"] = scene_path;
	scene["hash_md5"] = scene_hash;
	scene["benchmark_scene"] = get_scene_file_path();
	scene["benchmark_viewport_path"] = config->get_benchmark_viewport_path();
	scene["camera_path"] = config->get_camera_path();
	scene["animation_path"] = config->get_animation_path();
	result["scene"] = scene;

	result["config"] = config->to_dictionary();
	result["samples"] = _build_sample_array();
	result["summary"] = _build_summary();

	Dictionary stability;
	stability["state"] = "pending_cross_run";
	stability["threshold_percent"] = config->get_unstable_threshold_percent();
	result["stability"] = stability;
	return result;
}

Error DirectPathBenchmark::_write_json_atomic(const String &p_path, const Dictionary &p_data) const {
	const String path = _globalize_output_path(p_path);
	Error error = _ensure_parent_directory(path);
	if (error != OK) {
		return error;
	}
	const String temporary_path = path + ".tmp";
	Ref<FileAccess> file = FileAccess::open(temporary_path, FileAccess::WRITE);
	if (file.is_null()) {
		return ERR_FILE_CANT_WRITE;
	}
	file->store_string(JSON::stringify(p_data, "\t", true, true));
	file->flush();
	file->close();

	if (FileAccess::exists(path)) {
		error = DirAccess::remove_absolute(path);
		if (error != OK) {
			DirAccess::remove_absolute(temporary_path);
			return error;
		}
	}
	error = DirAccess::rename_absolute(temporary_path, path);
	if (error != OK) {
		DirAccess::remove_absolute(temporary_path);
	}
	return error;
}

Error DirectPathBenchmark::_write_markdown(const String &p_path, const Dictionary &p_result) const {
	const String path = _globalize_output_path(p_path);
	Error error = _ensure_parent_directory(path);
	if (error != OK) {
		return error;
	}
	const Dictionary summary = p_result["summary"];
	const Dictionary frame_interval = summary["frame_interval"];
	const Dictionary total_cpu = summary["total_cpu"];
	const Dictionary total_gpu = summary["total_gpu"];
	const Dictionary stages = summary["stages"];

	String dominant_cpu = "unavailable";
	String dominant_gpu = "unavailable";
	double dominant_cpu_value = -1.0;
	double dominant_gpu_value = -1.0;
	for (const char *stage_name : EXPECTED_STAGES) {
		const Dictionary stage = stages[stage_name];
		const Dictionary cpu_stats = stage["cpu"];
		const Dictionary gpu_stats = stage["gpu"];
		const double cpu = cpu_stats["median_msec"];
		const double gpu = gpu_stats["median_msec"];
		if (cpu > dominant_cpu_value) {
			dominant_cpu_value = cpu;
			dominant_cpu = stage_name;
		}
		if (gpu > dominant_gpu_value) {
			dominant_gpu_value = gpu;
			dominant_gpu = stage_name;
		}
	}

	const String temporary_path = path + ".tmp";
	Ref<FileAccess> file = FileAccess::open(temporary_path, FileAccess::WRITE);
	if (file.is_null()) {
		return ERR_FILE_CANT_WRITE;
	}
	file->store_line("# Direct Path Performance Baseline");
	file->store_line("");
	file->store_line("- Scene: `" + config->get_scene_identifier() + "`");
	file->store_line("- Renderer: `" + config->get_renderer_method() + "`");
	file->store_line("- Driver: `" + config->get_rendering_driver() + "`");
	file->store_line(vformat("- Viewport: %dx%d, MSAA %dx", config->get_viewport_width(), config->get_viewport_height(), config->get_msaa()));
	file->store_line(vformat("- Measured frames: %d after %d warmup frames", config->get_measured_frames(), config->get_warmup_frames()));
	file->store_line(vformat("- Frame interval median: %.3f ms", double(frame_interval["median_msec"])));
	file->store_line(vformat("- Frame interval p95: %.3f ms", double(frame_interval["p95_msec"])));
	file->store_line(vformat("- Total CPU median: %.3f ms", double(total_cpu["median_msec"])));
	file->store_line(vformat("- Total GPU median: %.3f ms", double(total_gpu["median_msec"])));
	file->store_line(vformat("- Dominant CPU stage: `%s` (%.3f ms median)", dominant_cpu, dominant_cpu_value));
	file->store_line(vformat("- Dominant GPU stage: `%s` (%.3f ms median)", dominant_gpu, dominant_gpu_value));
	file->store_line("");
	file->store_line("## Stage Summary");
	file->store_line("");
	file->store_line("| Stage | CPU median | GPU median | CPU p95 | GPU p95 |");
	file->store_line("|---|---:|---:|---:|---:|");
	for (const char *stage_name : EXPECTED_STAGES) {
		const Dictionary stage = stages[stage_name];
		const Dictionary cpu = stage["cpu"];
		const Dictionary gpu = stage["gpu"];
		file->store_line(vformat("| %s | %.3f ms | %.3f ms | %.3f ms | %.3f ms |",
				stage_name,
				double(cpu["median_msec"]),
				double(gpu["median_msec"]),
				double(cpu["p95_msec"]),
				double(gpu["p95_msec"])));
	}
	file->flush();
	file->close();

	if (FileAccess::exists(path)) {
		error = DirAccess::remove_absolute(path);
		if (error != OK) {
			DirAccess::remove_absolute(temporary_path);
			return error;
		}
	}
	error = DirAccess::rename_absolute(temporary_path, path);
	if (error != OK) {
		DirAccess::remove_absolute(temporary_path);
	}
	return error;
}

void DirectPathBenchmark::_fail_and_quit(int p_exit_code, const String &p_message) {
	status = "failed";
	ERR_PRINT(vformat("[DirectPathBenchmark] %s", p_message));
	if (is_inside_tree()) {
		get_tree()->quit(p_exit_code);
	}
}

DirectPathBenchmark::DirectPathBenchmark() {
	set_process(false);
}

DirectPathBenchmark::~DirectPathBenchmark() {
}
