/**************************************************************************/
/*  direct_path_benchmark.h                                               */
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

#ifndef DIRECT_PATH_BENCHMARK_H
#define DIRECT_PATH_BENCHMARK_H

#include "core/object/ref_counted.h"
#include "core/os/mutex.h"
#include "core/templates/hash_map.h"
#include "core/templates/vector.h"
#include "core/variant/array.h"
#include "core/variant/dictionary.h"
#include "scene/main/node.h"

class Camera3D;

class DirectPathBenchmarkConfig : public RefCounted {
	GDCLASS(DirectPathBenchmarkConfig, RefCounted);

	String renderer_method = "custom_base_color";
	String rendering_driver = "vulkan";
	String scene_identifier = "orthographic-1/main.tscn";
	String main_scene_path = "res://main.tscn";
	String benchmark_viewport_path = "Viewport";
	String camera_path = "Viewport/Main/Camera3D";
	String animation_path = "Viewport/Main/Player/AnimationTree";
	int viewport_width = 1280;
	int viewport_height = 720;
	int msaa = 4;
	int warmup_frames = 300;
	int measured_frames = 120;
	int repeat_count = 3;
	double unstable_threshold_percent = 40.0;
	double camera_rotation_degrees_per_second = 0.0;
	double camera_start_yaw_degrees = 0.0;
	String output_json = "res://renders/benchmarks/direct_path_run.json";
	String output_report = "res://renders/benchmarks/direct_path_run.md";
	String output_image = "res://renders/benchmarks/direct_path_run.png";

	static bool _parse_int(const String &p_name, int &r_value, String &r_error);
	static bool _parse_double(const String &p_name, double &r_value, String &r_error);

	void _set_renderer_method(const String &p_value);
	void _set_rendering_driver(const String &p_value);
	void _set_scene_identifier(const String &p_value);
	void _set_main_scene_path(const String &p_value);
	void _set_benchmark_viewport_path(const String &p_value);
	void _set_camera_path(const String &p_value);
	void _set_animation_path(const String &p_value);
	void _set_viewport_width(int p_value);
	void _set_viewport_height(int p_value);
	void _set_msaa(int p_value);
	void _set_warmup_frames(int p_value);
	void _set_measured_frames(int p_value);
	void _set_repeat_count(int p_value);
	void _set_unstable_threshold_percent(double p_value);
	void _set_camera_rotation_degrees_per_second(double p_value);
	void _set_camera_start_yaw_degrees(double p_value);
	void _set_output_json(const String &p_value);
	void _set_output_report(const String &p_value);
	void _set_output_image(const String &p_value);

protected:
	static void _bind_methods();

public:
	String get_renderer_method() const;
	String get_rendering_driver() const;
	String get_scene_identifier() const;
	String get_main_scene_path() const;
	String get_benchmark_viewport_path() const;
	String get_camera_path() const;
	String get_animation_path() const;
	int get_viewport_width() const;
	int get_viewport_height() const;
	int get_msaa() const;
	int get_warmup_frames() const;
	int get_measured_frames() const;
	int get_repeat_count() const;
	double get_unstable_threshold_percent() const;
	double get_camera_rotation_degrees_per_second() const;
	double get_camera_start_yaw_degrees() const;
	String get_output_json() const;
	String get_output_report() const;
	String get_output_image() const;

	bool apply_environment_overrides(String &r_error);
	bool validate(String &r_error) const;
	Dictionary to_dictionary() const;
};

class DirectPathBenchmark : public Node {
	GDCLASS(DirectPathBenchmark, Node);

	struct StageTiming {
		String name;
		double cpu_msec = 0.0;
		double gpu_msec = 0.0;
	};

	struct FrameSample {
		uint32_t frame_index = 0;
		double frame_msec = 0.0;
		double total_cpu_msec = 0.0;
		double total_gpu_msec = 0.0;
		Vector<StageTiming> stages;
		Dictionary counters;
		Dictionary structural_counters;
	};

	Ref<DirectPathBenchmarkConfig> config;
	Mutex sample_mutex;
	Vector<FrameSample> samples;
	uint32_t observed_frame_count = 0;
	uint32_t measured_frame_count = 0;
	bool collecting = false;
	bool finish_requested = false;
	bool finishing = false;
	String scene_path;
	String scene_hash;
	String status = "initializing";
	String failure_message;
	Viewport *benchmark_viewport = nullptr;
	Camera3D *benchmark_camera = nullptr;
	uint64_t last_frame_post_draw_usec = 0;

	void _set_camera_recursive(Node *p_node, Camera3D *p_target);
	void _rotate_camera(double p_delta);
	void _start_benchmark();
	void _on_frame_post_draw();
	bool _collect_frame_sample(double p_frame_msec, String &r_error);
	void _finish_benchmark();
	void _complete_image_capture(const String &p_image_path, int p_error);
	bool _validate_runtime(String &r_error) const;
	Dictionary _build_result_dictionary() const;
	Array _build_sample_array() const;
	Dictionary _build_summary() const;
	Dictionary _build_summary_statistics(const Vector<double> &p_values) const;
	void _append_stage_samples(HashMap<String, Vector<double>> &r_cpu, HashMap<String, Vector<double>> &r_gpu) const;
	Dictionary _build_counters_summary() const;
	Error _write_json_atomic(const String &p_path, const Dictionary &p_data) const;
	Error _write_markdown(const String &p_path, const Dictionary &p_result) const;
	void _fail_and_quit(int p_exit_code, const String &p_message);

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	DirectPathBenchmark();
	~DirectPathBenchmark();
};

#endif // DIRECT_PATH_BENCHMARK_H
