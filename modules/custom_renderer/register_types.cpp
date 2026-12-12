/**************************************************************************/
/*  register_types.cpp                                                    */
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

#include "register_types.h"

#include "core/custom_renderer_diagnostics.h"
#include "frame/frame_graph.h"
#include "frame/render_feature.h"
#include "frame/features/temporal_stand_in_feature.h"
#include "frame/scene_context.h"
#include "tools/direct_path_benchmark.h"
#include "core/custom_scene_renderer.h"
#include "core/config/engine.h"
#include "core/os/os.h"
#include "core/object/class_db.h"
#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"

static RendererSceneRenderRD *create_custom_scene_renderer() {
	return memnew(CustomSceneRenderer);
}

static CustomRendererDiagnostics *custom_renderer_diagnostics = nullptr;

void initialize_custom_renderer_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		RendererCompositorRD::set_custom_scene_render_factory(create_custom_scene_renderer);
#ifdef DEV_ENABLED
		if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_TEMPORAL_STAND_IN") == "1") {
			RenderFeatureRegistry::register_factory(create_temporal_stand_in);
		}
#endif
		// The resource model of the frame graph needs no device, so its self-test
		// runs here, before a frame exists. Task 2.7 replaces this entry point.
		if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_GRAPH_SELFTEST") == "1") {
			String error;
			const bool passed = run_frame_graph_resource_self_test(error) &&
					run_frame_graph_compile_self_test(error) &&
					run_frame_graph_dump_self_test(error) &&
					run_frame_graph_work_list_self_test(error);
			if (passed) {
				print_line("[FrameGraph] self-test passed");
			} else {
#ifdef DEV_ENABLED
				CRASH_NOW_MSG(vformat("[FrameGraph] self-test failed: %s", error));
#else
				ERR_PRINT(vformat("[FrameGraph] self-test failed: %s", error));
#endif
			}
			// The scene context and the cache of a feature are units of their own, so
			// each reports on its own line.
			String context_error;
			if (SceneContext::run_self_test(context_error)) {
				print_line("[SceneContext] self-test passed");
			} else {
#ifdef DEV_ENABLED
				CRASH_NOW_MSG(vformat("[SceneContext] self-test failed: %s", context_error));
#else
				ERR_PRINT(vformat("[SceneContext] self-test failed: %s", context_error));
#endif
			}
			String cache_error;
			if (run_cross_frame_cache_self_test(cache_error)) {
				print_line("[CrossFrameCache] self-test passed");
			} else {
#ifdef DEV_ENABLED
				CRASH_NOW_MSG(vformat("[CrossFrameCache] self-test failed: %s", cache_error));
#else
				ERR_PRINT(vformat("[CrossFrameCache] self-test failed: %s", cache_error));
#endif
			}
			String feature_error;
			if (RenderFeatureRegistry::run_self_test(feature_error)) {
				print_line("[RenderFeature] self-test passed");
			} else {
#ifdef DEV_ENABLED
				CRASH_NOW_MSG(vformat("[RenderFeature] self-test failed: %s", feature_error));
#else
				ERR_PRINT(vformat("[RenderFeature] self-test failed: %s", feature_error));
#endif
			}
		}
		return;
	}

	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		GDREGISTER_CLASS(DirectPathBenchmarkConfig);
		GDREGISTER_CLASS(DirectPathBenchmark);
		GDREGISTER_CLASS(CustomRendererDiagnostics);
		custom_renderer_diagnostics = memnew(CustomRendererDiagnostics);
		Engine::Singleton singleton;
		singleton.class_name = "CustomRendererDiagnostics";
		singleton.name = "CustomRendererDiagnostics";
		singleton.ptr = custom_renderer_diagnostics;
		singleton.user_created = true;
		Engine::get_singleton()->add_singleton(singleton);
	}
}

void uninitialize_custom_renderer_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
		RenderFeatureRegistry::clear_factories();
	}
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	if (custom_renderer_diagnostics) {
		Engine::get_singleton()->remove_singleton(
				"CustomRendererDiagnostics");
		memdelete(custom_renderer_diagnostics);
		custom_renderer_diagnostics = nullptr;
	}
}
