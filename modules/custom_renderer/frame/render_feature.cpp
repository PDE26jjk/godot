/**************************************************************************/
/*  render_feature.cpp                                                        */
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


#include "frame/render_feature.h"

#include "frame/scene_context.h"
#include "core/os/os.h"

static Vector<RenderFeatureRegistry::Factory> &feature_factories() {
	static Vector<RenderFeatureRegistry::Factory> factories;
	return factories;
}

void RenderFeatureRegistry::register_factory(Factory p_factory) {
	ERR_FAIL_NULL(p_factory);
	feature_factories().push_back(p_factory);
}

void RenderFeatureRegistry::clear_factories() {
	feature_factories().clear();
}

RenderFeatureRegistry::~RenderFeatureRegistry() {
	for (RenderFeature *feature : owned) {
		memdelete(feature);
	}
}

bool RenderFeatureRegistry::add_extensions(String &r_error) {
	for (Factory factory : feature_factories()) {
		RenderFeature *feature = factory();
		if (feature) {
			if (!add(*feature, r_error)) {
				memdelete(feature);
				return false;
			}
			owned.push_back(feature);
		}
	}
	return true;
}

bool RenderFeatureRegistry::add(RenderFeature &p_feature, String &r_error) {
	const StringName name = p_feature.get_name();
	if (initialized || name.is_empty() || indices.has(name)) {
		r_error = vformat("Cannot register render feature '%s': the registry is initialized or the name is empty or already registered.", name);
		return false;
	}
	indices.insert(name, features.size());
	features.push_back(&p_feature);
	return true;
}

bool RenderFeatureRegistry::_visit(int p_index, Vector<uint8_t> &r_state,
		Vector<int> &r_path, String &r_error) {
	RenderFeature *feature = features[p_index];
	enum VisitState : uint8_t { UNVISITED, VISITING, RESOLVED };
	if (r_state[p_index] == RESOLVED) {
		return true;
	}
	if (r_state[p_index] == VISITING) {
		String cycle;
		for (int i = r_path.find(p_index); i < r_path.size(); i++) {
			cycle += String(features[r_path[i]]->get_name()) + " -> ";
		}
		r_error = "Render feature dependency cycle: " + cycle + String(feature->get_name());
		return false;
	}
	r_state.write[p_index] = VISITING;
	r_path.push_back(p_index);
	for (const StringName &required : feature->get_requirements()) {
		const int *index = indices.getptr(required);
		if (!index) {
			r_error = vformat("Render feature '%s' requires unregistered feature '%s'.", feature->get_name(), required);
			return false;
		}
		if (!_visit(*index, r_state, r_path, r_error)) {
			return false;
		}
	}
	r_path.resize(r_path.size() - 1);
	r_state.write[p_index] = RESOLVED;
	ordered.push_back(feature);
	return true;
}

uint32_t RenderFeatureRegistry::get_set_index(const StringName &p_name) const {
	const ShadingBindings::Layout *layout = bindings.layouts.getptr(p_name);
	return layout ? layout->index : 0;
}

bool RenderFeatureRegistry::initialize(String &r_error) {
	r_error = String();
	if (initialized) {
		return true;
	}
	Vector<uint8_t> state;
	state.resize(features.size());
	state.fill(0);
	Vector<int> path;
	for (int i = 0; i < features.size(); i++) {
		if (!_visit(i, state, path, r_error)) {
			ordered.clear();
			return false;
		}
	}
	bindings.entries.clear();
	bindings.layouts.clear();
	bindings.declaration_error = String();
	surface_outputs.registrations.clear();
	surface_outputs.declaration_error = String();
	for (RenderFeature *feature : ordered) {
		bindings.declaring_feature = feature->get_name();
		surface_outputs.declaring_feature = feature->get_name();
		feature->declare_bindings(bindings);
		feature->declare_surface_outputs(surface_outputs);
		if (!bindings.declaration_error.is_empty() || !surface_outputs.declaration_error.is_empty()) {
			r_error = bindings.declaration_error.is_empty() ? surface_outputs.declaration_error :
															  bindings.declaration_error;
			break;
		}
	}
	bindings.declaring_feature = StringName();
	surface_outputs.declaring_feature = StringName();
	if (!r_error.is_empty()) {
		ordered.clear();
		return false;
	}
	active.clear();
	publishers.clear();
	feature_mask = 0;
	for (RenderFeature *feature : ordered) {
		const StringName name = feature->get_name();
		active.push_back(name);
		bool shading = bindings.layouts.has(name);
		for (const auto &entry : bindings.entries) {
			if (entry.value.producer == name) {
				shading = true;
				publishers.push_back(feature);
				break;
			}
		}
		for (const auto &entry : surface_outputs.registrations) {
			shading |= entry.feature == name;
		}
		if (shading) {
			if (indices[name] >= 64) {
				r_error = vformat("Shading feature %s exceeds the 64-bit pipeline mask.", name);
				ordered.clear();
				return false;
			}
			feature_mask |= ShadingFeatureMask(1) << indices[name];
		}
	}
	initialized = true;
	return true;
}

void RenderFeatureRegistry::build(SceneContext &p_scene) {
	ERR_FAIL_COND(!initialized || !p_scene.has_graph());
	p_scene.set_surface_outputs(surface_outputs);
	FrameGraph &graph = p_scene.get_graph();
	const bool dump = graph.should_dump();
	for (RenderFeature *feature : ordered) {
		const uint64_t start = dump ? OS::get_singleton()->get_ticks_usec() : 0;
		feature->update_scene(p_scene);
		if (dump) {
			graph.set_dump_input("update_usec_" + String(feature->get_name()), OS::get_singleton()->get_ticks_usec() - start);
		}
	}
	p_scene.apply_frame_wide_inputs();
	const uint64_t start_prepare = OS::get_singleton()->get_ticks_usec();
	for (RenderFeature *feature : ordered) {
		feature->prepare_resources(p_scene);
	}
	graph.account_preparation(OS::get_singleton()->get_ticks_usec() - start_prepare);
	auto &frame_bindings = p_scene.get_shading_bindings();
	frame_bindings._begin(bindings, p_scene.get_graph());
	if (!publishers.is_empty() || graph.is_validation_enabled()) {
		for (RenderFeature *feature : (graph.is_validation_enabled() ? ordered : publishers)) {
			frame_bindings.publisher = feature->get_name();
			feature->publish_bindings(p_scene);
		}
		frame_bindings.publisher = StringName();
	}
	for (RenderFeature *feature : ordered) {
		if (dump) {
			graph.set_dump_feature(feature->get_name());
		}
		feature->add_passes(graph, p_scene);
	}
	if (dump) {
		graph.set_dump_feature(StringName());
	}
}

void CrossFrameCache::enqueue(uint64_t p_key, uint32_t p_cost) {
	if (queued.has(p_key)) {
		return;
	}
	Item item;
	item.key = p_key;
	item.cost = p_cost;
	queue.push_back(item);
	queued.insert(p_key);
}

bool CrossFrameCache::update(uint64_t p_engine_frame, uint32_t p_budget,
		Vector<Item> &r_items) {
	r_items.clear();
	if (updated_once && last_update_frame == p_engine_frame) {
		return false;
	}
	updated_once = true;
	last_update_frame = p_engine_frame;

	// A budget of zero says "this frame runs nothing", which is not the same as a
	// frame that had no work: the frame still counts as updated.
	if (p_budget == 0 || queue.is_empty()) {
		return true;
	}

	uint32_t remaining = p_budget;
	int retained = 0;
	for (const Item item : queue) {
		if (item.cost > remaining) {
			queue.write[retained++] = item;
			continue;
		}
		remaining -= item.cost;
		r_items.push_back(item);
		queued.erase(item.key);
		ready.insert(item.key);
	}
	if (retained < queue.size()) {
		queue.resize(retained);
	}
	return true;
}

bool CrossFrameCache::has_result(uint64_t p_key) const {
	return ready.has(p_key);
}

void CrossFrameCache::clear() {
	queue.clear();
	queued.clear();
	ready.clear();
	last_update_frame = UINT64_MAX;
	updated_once = false;
}

namespace {

bool check(bool p_condition, const char *p_message, String &r_error) {
	if (p_condition) {
		return true;
	}
	r_error = String(p_message);
	return false;
}

} // namespace

bool RenderFeatureRegistry::run_self_test(String &r_error) {
	class ProbeFeature : public RenderFeature {
	public:
		StringName name;
		StringName requirement;
		StageAnchor anchor;
		Vector<String> &calls;

		ProbeFeature(const char *p_name, const char *p_requirement, StageAnchor p_anchor,
				Vector<String> &p_calls) :
				name(p_name), requirement(p_requirement), anchor(p_anchor), calls(p_calls) {}

		StringName get_name() const override { return name; }
		Vector<StringName> get_requirements() const override {
			return requirement.is_empty() ? Vector<StringName>() : Vector<StringName>{ requirement };
		}
		void update_scene(SceneContext &p_scene) override {
			calls.push_back("update " + String(name));
			if (anchor == ANCHOR_POST_OPAQUE) {
				p_scene.set_internal_size(Vector2i(4, 3));
			}
		}
		void add_passes(FrameGraph &p_graph, SceneContext &p_scene) override {
			calls.push_back("add " + String(name));
			p_graph.add_pass(name, PASS_UNSAFE, anchor).record([](FrameGraph::PassContext &, void *) {}, nullptr);
		}
	};

	Vector<String> calls;
	ProbeFeature color("color", "", ANCHOR_LIGHTING, calls);
	ProbeFeature post("post", "color", ANCHOR_POST_OPAQUE, calls);
	ProbeFeature sky("sky", "", ANCHOR_SKY, calls);
	ProbeFeature cyclic("cyclic", "post", ANCHOR_OPAQUE, calls);
	RenderFeatureRegistry registry;
	String error;
	if (!check(registry.add(sky, error) && registry.add(post, error) &&
						!registry.initialize(error) && error.contains("post") && error.contains("color"),
				"initialization did not name the missing feature and its dependent", r_error) ||
			!check(registry.add(color, error) && registry.initialize(error),
					"initialization did not recover after registering the requirement", r_error)) {
		return false;
	}

	RenderFeatureRegistry cycle;
	post.requirement = cyclic.name;
	if (!check(cycle.add(post, error) && cycle.add(cyclic, error) &&
						!cycle.initialize(error) && error.contains("post -> cyclic -> post"),
				"initialization did not report the feature cycle", r_error)) {
		return false;
	}

	FrameSize size;
	size.internal_size = size.target_size = Vector2i(8, 6);
	FrameGraph graph;
	graph.set_dump_suppressed(true);
	SceneContext context;
	context.begin_inputs(graph, size, RD::DATA_FORMAT_R8G8B8A8_UNORM,
			Transform3D(), Projection(), false, 0);
	registry.build(context);
	const Vector<String> expected{ "update sky", "update color", "update post", "add sky", "add color", "add post" };
	if (!check(calls == expected && graph.get_frame_size().internal_size == Vector2i(4, 3),
				"features did not update before declaration in dependency order", r_error) ||
			!check(graph.compile(error) && graph.get_schedule().size() == 3,
					"the feature graph did not compile", r_error)) {
		return false;
	}
	const Span<FrameGraph::ScheduleEntry> schedule = graph.get_schedule();
	return check(graph.get_pass(schedule[0].pass)->anchor == ANCHOR_LIGHTING &&
						 graph.get_pass(schedule[1].pass)->anchor == ANCHOR_POST_OPAQUE &&
						 graph.get_pass(schedule[2].pass)->anchor == ANCHOR_SKY,
			"POST_OPAQUE did not run between opaque lighting and sky", r_error);
}

bool run_cross_frame_cache_self_test(String &r_error) {
	CrossFrameCache cache;
	Vector<CrossFrameCache::Item> items;

	cache.enqueue(1, 2);
	cache.enqueue(2, 2);
	cache.enqueue(3, 2);
	// The same key twice is one work item.
	cache.enqueue(1, 2);
	if (!check(cache.get_queue_size() == 3, "a key was queued twice", r_error)) {
		return false;
	}

	// A budget of four pays for two items of cost two; the third stays queued.
	if (!check(cache.update(10, 4, items), "the first frame did not update", r_error) ||
			!check(items.size() == 2, "the budget did not bound the work", r_error) ||
			!check(cache.get_queue_size() == 1, "the remainder did not stay queued", r_error)) {
		return false;
	}
	// What was processed is readable, what waits is not.
	if (!check(cache.has_result(1) && cache.has_result(2),
				"a processed key has no result", r_error) ||
			!check(!cache.has_result(3), "a queued key already has a result", r_error)) {
		return false;
	}

	// A second call in the same engine frame does nothing at all.
	Vector<CrossFrameCache::Item> second;
	if (!check(!cache.update(10, 8, second), "the same engine frame updated twice", r_error) ||
			!check(second.is_empty(), "the second call of a frame handed out work", r_error) ||
			!check(cache.get_queue_size() == 1, "the second call drained the queue", r_error)) {
		return false;
	}

	// The next engine frame picks up the remainder.
	Vector<CrossFrameCache::Item> third;
	if (!check(cache.update(11, 4, third), "the next frame did not update", r_error) ||
			!check(third.size() == 1 && third[0].key == 3, "the remainder did not run next", r_error) ||
			!check(cache.get_queue_size() == 0, "the queue did not drain", r_error)) {
		return false;
	}

	// A budget of zero runs nothing and still counts as this frame's update.
	cache.enqueue(4, 1);
	Vector<CrossFrameCache::Item> none;
	if (!check(cache.update(12, 0, none), "a zero budget skipped the frame", r_error) ||
			!check(none.is_empty(), "a zero budget handed out work", r_error) ||
			!check(cache.get_queue_size() == 1, "a zero budget dropped the work", r_error) ||
			!check(!cache.update(12, 8, none),
					"a frame updated twice after a zero budget", r_error)) {
		return false;
	}

	// An oversized item stays queued and smaller items can still use the budget.
	cache.clear();
	cache.enqueue(7, UINT32_MAX);
	cache.enqueue(8, 4);
	cache.enqueue(9, 1);
	Vector<CrossFrameCache::Item> expensive;
	if (!check(cache.update(13, 4, expensive), "the expensive frame did not update", r_error) ||
			!check(expensive.size() == 1 && expensive[0].key == 8 && cache.has_result(8),
					"an expensive item prevented affordable work", r_error) ||
			!check(cache.get_queue_size() == 2 && !cache.has_result(7) && !cache.has_result(9),
					"the update exceeded the budget or dropped deferred work", r_error) ||
			!check(cache.update(14, UINT32_MAX, expensive) && expensive.size() == 1 &&
							expensive[0].key == 7 && cache.has_result(7) &&
							cache.get_queue_size() == 1,
					"an item did not run once its full budget was available", r_error)) {
		return false;
	}
	return true;
}
