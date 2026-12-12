/**************************************************************************/
/*  render_feature.h                                                          */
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


#ifndef RENDER_FEATURE_H
#define RENDER_FEATURE_H

#include "core/string/string_name.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/vector.h"
#include "frame/shading_bindings.h"
#include "frame/surface_outputs.h"

class FrameGraph;
class SceneContext;

class RenderFeature {
public:
	virtual ~RenderFeature() = default;

	virtual StringName get_name() const = 0;
	virtual Vector<StringName> get_requirements() const { return {}; }
	virtual void declare_bindings(ShadingBindings &p_bindings) {}
	virtual void declare_surface_outputs(SurfaceOutputs &p_outputs) {}
	virtual void update_scene(SceneContext &p_scene) {}
	// Prepare GPU data after all features have supplied the frame inputs.
	virtual void prepare_resources(SceneContext &p_scene) {}
	// Publish resources before consumers build their passes, regardless of registration order.
	virtual void publish_bindings(SceneContext &p_scene) {}
	virtual void add_passes(FrameGraph &p_graph, SceneContext &p_scene) {}
};

// The renderer owns its features and keeps them alive while they are registered.
class RenderFeatureRegistry {
	Vector<RenderFeature *> features;
	Vector<RenderFeature *> owned;
	HashMap<StringName, int> indices;
	Vector<RenderFeature *> ordered;
	Vector<RenderFeature *> publishers;
	Vector<StringName> active;
	ShadingFeatureMask feature_mask = 0;
	ShadingBindings bindings;
	SurfaceOutputs surface_outputs;
	bool initialized = false;

	bool _visit(int p_index, Vector<uint8_t> &r_state, Vector<int> &r_path, String &r_error);

public:
	~RenderFeatureRegistry();
	RenderFeatureRegistry() = default;
	RenderFeatureRegistry(const RenderFeatureRegistry &) = delete;
	RenderFeatureRegistry &operator=(const RenderFeatureRegistry &) = delete;
	using Factory = RenderFeature *(*)();
	static void register_factory(Factory p_factory);
	static void clear_factories();
	bool add_extensions(String &r_error);
	bool add(RenderFeature &p_feature, String &r_error);
	bool initialize(String &r_error);
	const Vector<StringName> &get_active_features() const { return active; }
	ShadingFeatureMask get_shading_mask() const { return feature_mask; }
	uint32_t get_set_index(const StringName &p_name) const;
	void build(SceneContext &p_scene);
	const SurfaceOutputs &get_surface_outputs() const { return surface_outputs; }

	static bool run_self_test(String &r_error);
};

// A cache a feature keeps across frames: never complete in one frame, so its owner
// queues work and this object runs as much of it as a budget allows.
//
// Two rules make it safe to read while it is being filled. The update of an engine
// frame happens at most once — a second call in the same frame hands out nothing, so
// several viewports of one frame do not each pay for it. And what does not fit the
// budget stays queued instead of being dropped, so the cache always holds the last
// result of every key it has ever processed and a partly updated cache lags, it is
// never missing. A reader that asks for a key nobody processed gets what the feature
// keeps as its fallback, which is the feature's business, not the cache's.
//
// The cache does not process anything itself: update() hands the items to its owner,
// because only the feature knows what processing one means.
class CrossFrameCache {
public:
	struct Item {
		uint64_t key = 0;
		// What the item costs against the budget. The unit is the feature's, as long
		// as one item's cost means the same work as another's.
		uint32_t cost = 1;
	};

	// Queues an item. A key already queued is not queued twice: the work of a frame
	// is a set, not a list of requests.
	void enqueue(uint64_t p_key, uint32_t p_cost = 1);
	// Runs the update of this engine frame unless the frame already had one, and hands
	// out the items that fit p_budget, leaving larger items in the queue. Returns
	// false when the frame already updated; r_items is empty then.
	bool update(uint64_t p_engine_frame, uint32_t p_budget, Vector<Item> &r_items);

	// Whether the result of a key exists, that is, whether the item was ever handed
	// out. A processed key keeps its result even while the cache fills.
	bool has_result(uint64_t p_key) const;

	uint32_t get_queue_size() const { return queue.size(); }
	uint32_t get_ready_count() const { return ready.size(); }
	uint64_t get_last_update_frame() const { return last_update_frame; }

	void clear();

private:
	Vector<Item> queue;
	HashSet<uint64_t> queued;
	HashSet<uint64_t> ready;
	uint64_t last_update_frame = UINT64_MAX;
	bool updated_once = false;
};

// Exercises the queued set, one update per engine frame, and the strict budget.
bool run_cross_frame_cache_self_test(String &r_error);

#endif // RENDER_FEATURE_H
