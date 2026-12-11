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
