/**************************************************************************/
/*  frame_graph.cpp                                                       */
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

#include "frame/frame_graph.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"

#include "frame/custom_renderer_profiling.h"

#include "core/os/os.h"

const char *get_pass_kind_name(PassKind p_kind) {
	switch (p_kind) {
		case PASS_RASTER:
			return "raster";
		case PASS_COMPUTE:
			return "compute";
		case PASS_ASYNC_COMPUTE:
			return "async_compute";
		case PASS_COPY:
			return "copy";
		case PASS_RAYTRACE:
			return "raytrace";
		case PASS_UNSAFE:
			return "unsafe";
		default:
			return "unknown";
	}
}

const char *get_stage_anchor_name(StageAnchor p_anchor) {
	switch (p_anchor) {
		case ANCHOR_UPDATE:
			return "UPDATE";
		case ANCHOR_SHADOWS:
			return "SHADOWS";
		case ANCHOR_PRE_OPAQUE:
			return "PRE_OPAQUE";
		case ANCHOR_DEPTH_PREPASS:
			return "DEPTH_PREPASS";
		case ANCHOR_OPAQUE:
			return "OPAQUE";
		case ANCHOR_LIGHTING_INPUTS:
			return "LIGHTING_INPUTS";
		case ANCHOR_LIGHTING:
			return "LIGHTING";
		case ANCHOR_POST_OPAQUE:
			return "POST_OPAQUE";
		case ANCHOR_SKY:
			return "SKY";
		case ANCHOR_POST_SKY:
			return "POST_SKY";
		case ANCHOR_PRE_TRANSPARENT:
			return "PRE_TRANSPARENT";
		case ANCHOR_FORWARD:
			return "FORWARD";
		case ANCHOR_TRANSPARENT_PREPASS:
			return "TRANSPARENT_PREPASS";
		case ANCHOR_TRANSPARENT_INPUTS:
			return "TRANSPARENT_INPUTS";
		case ANCHOR_TRANSPARENT:
			return "TRANSPARENT";
		case ANCHOR_POST_TRANSPARENT:
			return "POST_TRANSPARENT";
		case ANCHOR_UPSCALE:
			return "UPSCALE";
		case ANCHOR_PRESENT:
			return "PRESENT";
		default:
			return "unknown";
	}
}

Vector3i TextureDesc::resolve_size(const FrameSize &p_frame) const {
	Vector2i extent = size;
	switch (size_mode) {
		case TEXTURE_SIZE_EXPLICIT: {
			extent = size;
		} break;
		case TEXTURE_SIZE_INTERNAL: {
			extent = p_frame.internal_size;
		} break;
		case TEXTURE_SIZE_SCALED: {
			const int divisor = int(MAX(downsample, 1u));
			extent.x = (p_frame.internal_size.x + divisor - 1) / divisor;
			extent.y = (p_frame.internal_size.y + divisor - 1) / divisor;
		} break;
		case TEXTURE_SIZE_COMPUTED: {
			if (compute_size) {
				return compute_size(p_frame, compute_size_userdata);
			}
			extent = p_frame.internal_size;
		} break;
	}
	const int third = type == RD::TEXTURE_TYPE_3D ? int(depth) : int(array_layers);
	return Vector3i(MAX(extent.x, 1), MAX(extent.y, 1), MAX(third, 1));
}

namespace {

// The validation scan is a triple loop over resources, passes and accesses, so it
// does not run unless CUSTOM_RENDERER_GRAPH_VALIDATE=1 says so. The environment is
// read once: a graph is built per call.
bool validation_mode_from_environment() {
	static int cached = -1;
	if (cached < 0) {
		OS *os = OS::get_singleton();
		const String value = os ? os->get_environment("CUSTOM_RENDERER_GRAPH_VALIDATE") : String();
		cached = value == "1" ? 1 : 0;
	}
	return cached == 1;
}

} // namespace

FrameGraph::FrameGraph() {
	validation_enabled = validation_mode_from_environment();
	static const bool alias_buffers = OS::get_singleton() && OS::get_singleton()->get_environment("CUSTOM_RENDERER_ALIAS_STORAGE") == "1";
	alias_storage = alias_buffers;
}

FrameGraph::~FrameGraph() {
	release();
}

void FrameGraph::release() {
	reset();
	_prune_bindings(true);
	RenderingDevice *rd = RD::get_singleton();
	for (uint32_t index = 0; index < pool.size(); index++) {
		PoolEntry &entry = pool.write[index];
		if (rd && entry.placed_buffer.is_valid()) {
			rd->free_rid(entry.placed_buffer);
		}
		if (rd && entry.rid.is_valid()) {
			rd->free_rid(entry.rid);
		}
		entry.rid = RID();
	}
	pool.clear();
	resources.reset();
	passes.reset();
	list_storage.reset();
	pass_access_storage.reset();
	schedule.reset();
	pass_order.reset();
	for (LocalVector<uint32_t> &group : passes_by_anchor) {
		group.reset();
	}
	pass_flags.reset();
}

void FrameGraph::_prune_bindings(bool p_all) {
	RenderingDevice *rd = RD::get_singleton();
	for (int i = bindings.size() - 1; i >= 0; --i) {
		const CachedBinding &binding = bindings[i];
		if (!p_all && binding.call == stand_in_number) {
			continue;
		}
		if (rd && (binding.framebuffer ? rd->framebuffer_is_valid(binding.rid) : rd->uniform_set_is_valid(binding.rid))) {
			rd->free_rid(binding.rid);
		}
		bindings.remove_at(i);
	}
}

RID FrameGraph::_find_binding(const Vector<uint64_t> &p_key, bool p_framebuffer) {
	RenderingDevice *rd = RD::get_singleton();
	for (int i = 0; i < bindings.size(); ++i) {
		const CachedBinding &binding = bindings[i];
		if (binding.framebuffer == p_framebuffer && binding.key == p_key &&
				(p_framebuffer ? rd->framebuffer_is_valid(binding.rid) : rd->uniform_set_is_valid(binding.rid))) {
			bindings.write[i].call = stand_in_number;
			return binding.rid;
		}
	}
	return RID();
}

RID FrameGraph::PassContext::uniform_set(RID p_shader, uint32_t p_index, const Vector<RD::Uniform> &p_uniforms,
		const Vector<ResourceHandle> &p_resources, const Vector<uint32_t> &p_history_frames) {
	ERR_FAIL_COND_V(!graph || p_uniforms.size() != p_resources.size() ||
					(!p_history_frames.is_empty() && p_history_frames.size() != p_resources.size()), RID());
	Vector<uint64_t> key{ p_shader.get_id(), p_index };
	for (int i = 0; i < p_uniforms.size(); ++i) {
		const RD::Uniform &uniform = p_uniforms[i];
		const ResourceHandle handle = p_resources[i];
		const uint32_t count = uniform.get_id_count();
		const bool sampled = uniform.uniform_type == RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		if (count != (sampled ? 2u : 1u) || !graph->_check_declared_access(pass, handle, "descriptor")) {
			return RID();
		}
		RID resolved;
		if (graph->get_resource(handle)->lifetime == LIFETIME_HISTORY) {
			ERR_FAIL_COND_V(p_history_frames.is_empty(), RID());
			resolved = history(handle, p_history_frames[i]);
		} else if (handle.kind == RESOURCE_WORK_LIST) {
			resolved = work_list(handle);
		} else {
			resolved = handle.kind == RESOURCE_TEXTURE ? texture(handle) : buffer(handle);
		}
		if (!resolved.is_valid() || resolved != uniform.get_id(count - 1)) {
			if (graph->validation_enabled) {
				graph->_report(ValidationReport::UNDECLARED_ACCESS, pass, handle, PassHandle(),
						vformat("%s bound an undeclared RID at binding %d", name, uniform.binding));
			}
			return RID();
		}
		key.push_back(uniform.binding);
		key.push_back(uniform.uniform_type);
		key.push_back(uniform.immutable_sampler);
		for (uint32_t j = 0; j < count; ++j) {
			key.push_back(uniform.get_id(j).get_id());
		}
		key.push_back(generation(handle));
	}
	RID set = graph->_find_binding(key, false);
	if (set.is_null()) {
		set = RD::get_singleton()->uniform_set_create(p_uniforms, p_shader, p_index);
		if (set.is_valid()) {
			graph->bindings.push_back({ set, key, false, graph->stand_in_number });
		}
	}
	if (graph->should_dump()) {
		graph->set_pass_detail(pass, vformat("set_%d", p_index), vformat("%016x", set.get_id()));
	}
	return set;
}

void FrameGraph::set_render_target(RID p_framebuffer, RD::DrawFlags p_flags,
		const Vector<Color> &p_clear_colors) {
	render_target = p_framebuffer;
	render_flags = p_flags;
	render_clear_colors = p_clear_colors;
}

void FrameGraph::set_anchor_hook(AnchorHookFunction p_hook, void *p_userdata) {
	anchor_hook = p_hook;
	anchor_hook_userdata = p_userdata;
}

RID FrameGraph::get_pass_framebuffer(PassHandle p_handle) {
	ERR_FAIL_COND_V(!compiled, RID());
	const PassRecord *pass = get_pass(p_handle);
	ERR_FAIL_COND_V(!pass || pass->kind != PASS_RASTER, RID());
	if (!pass->has_render_target) {
		return render_target;
	}
	if (pass->attachments.is_empty()) {
		return pass->framebuffer;
	}
	Vector<RID> textures;
	Vector<uint64_t> key{ frame_size.view_count, pass->subpass_count };
	for (ResourceHandle attachment : pass->attachments) {
		if (!_check_declared_access(p_handle, attachment, "framebuffer attachment")) {
			return RID();
		}
		const RID texture = get_texture_rid(attachment);
		ERR_FAIL_COND_V(!texture.is_valid(), RID());
		textures.push_back(texture);
		key.push_back(texture.get_id());
		key.push_back(get_generation(attachment));
	}
	const RID cached = _find_binding(key, true);
	if (cached.is_valid()) {
		return cached;
	}
	RID fb;
	if (pass->subpass_count > 1) {
		RD::FramebufferPass colors;
		for (int i = 0; i < textures.size(); ++i) {
			colors.color_attachments.push_back(i);
		}
		Vector<RD::FramebufferPass> subpasses;
		subpasses.resize(pass->subpass_count);
		subpasses.fill(colors);
		fb = RD::get_singleton()->framebuffer_create_multipass(textures, subpasses, RD::INVALID_ID, frame_size.view_count);
	} else {
		fb = RD::get_singleton()->framebuffer_create(textures, RD::INVALID_ID, frame_size.view_count);
	}
	if (fb.is_valid()) {
		bindings.push_back({ fb, key, true, stand_in_number });
	}
	return fb;
}

bool FrameGraph::execute(String &r_error) {
	ERR_FAIL_COND_V_MSG(!compiled, false, "execute: the graph was not compiled.");
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);

	statistics.executed_passes = 0;
	const bool timing = should_dump();
	static const bool parallel = OS::get_singleton()->get_environment("GODOT_RD_PARALLEL_RECORDING") == "1";
	if (timing) {
		const auto stats = rd->get_previous_scheduling_stats();
		Dictionary previous;
		previous["worker_lists"] = stats.worker_lists;
		previous["worker_threads"] = stats.worker_threads;
		previous["async_submitted"] = stats.async_submitted;
		previous["compute_ns"] = stats.compute_ns;
		previous["graphics_ns"] = stats.graphics_ns;
		previous["overlap_ns"] = stats.overlap_ns;
		set_dump_input("previous_device_slot", previous);
	}
	struct OverlapScope {
		RenderingDevice *device;
		bool open = false;
		~OverlapScope() {
			if (open) {
				device->end_compute_overlap();
			}
		}
	} overlap{ rd };
	// A host step that has to happen between two anchors runs from here. The anchor
	// of the first pass is a boundary too, so the hook sees every anchor the schedule
	// enters and nothing else.
	StageAnchor current_anchor = ANCHOR_COUNT;
	for (ScheduleEntry &entry : schedule) {
		entry.executed = false;
	}
	for (ScheduleEntry &entry : schedule) {
		const PassRecord &pass = passes[entry.pass.index];
		if (pass.anchor != current_anchor) {
			current_anchor = pass.anchor;
			if (anchor_hook) {
				anchor_hook(current_anchor, anchor_hook_userdata);
			}
		}

		// A pass states where it draws when the frame has more than one target; a pass
		// that states none uses the target of the call.
		const RID target = pass.kind == PASS_RASTER && !pass.subpass ? get_pass_framebuffer(entry.pass) : RID();
		const RD::DrawFlags flags = pass.has_render_target ? pass.draw_flags : render_flags;
		const Vector<Color> &clears = pass.has_render_target ? pass.clear_colors : render_clear_colors;
		if (pass.kind == PASS_RASTER && !pass.subpass && !target.is_valid()) {
			r_error = vformat("execute: the raster pass %s has no render target.", pass.name);
			return false;
		}
		if (!pass.record) {
			// Nothing to record: the pass is live but does nothing. The validation scan
			// reports it, so this is not silent even though it is skipped here.
			continue;
		}

		if (entry.alias_barrier) {
			rd->storage_alias_barrier();
		}
		// RenderingDevice cannot emit timestamps inside an active draw list.
		if (!pass.subpass && (entry.order == 0 || !schedule[entry.order - 1].overlap_next)) {
			RENDER_TIMESTAMP("CR: " + pass.name);
		}
		if (pass.kind == PASS_ASYNC_COMPUTE) {
			if (entry.overlap_next) {
				// Timestamp commands impose global edges. Put both logical
				// markers before the fork and time the queues independently.
				RENDER_TIMESTAMP("CR: " + passes[schedule[entry.order + 1].pass.index].name);
				overlap.open = rd->begin_compute_overlap();
			}
			if (timing) {
				set_pass_detail(entry.pass, "queue", "graphics_fallback");
				set_pass_detail(entry.pass, "candidate", entry.overlap_next);
				set_pass_detail(entry.pass, "queue_available", overlap.open);
			}
		}

		PassContext context;
		context.graph = this;
		context.pass = entry.pass;
		context.name = pass.name;
		context.kind = pass.kind;
		context.anchor = pass.anchor;
		context.frame = frame_size;

		const uint64_t started = timing ? OS::get_singleton()->get_ticks_usec() : 0;
		switch (pass.kind) {
			case PASS_RASTER: {
				context.subpass = pass.subpass;
				context.draw_list = pass.subpass ? rd->draw_list_switch_to_next_pass() :
						rd->draw_list_begin(target, flags, clears, pass.clear_depth, pass.clear_stencil);
				if (context.draw_list == RD::INVALID_ID) {
					if (pass.subpass) {
						rd->draw_list_end();
					}
					r_error = vformat("execute: the raster pass %s cannot open its draw list.", pass.name);
					return false;
				}
				pass.record(context, pass.record_userdata);
				if (pass.subpass + 1 == pass.subpass_count || !context.error.is_empty()) {
					if (parallel && pass.subpass_count == 1) {
						const bool requested = rd->draw_list_end_parallel();
						if (timing) {
							set_pass_detail(entry.pass, "secondary_requested", requested);
						}
					} else {
						rd->draw_list_end();
					}
				}
				if (overlap.open) {
					overlap.open = false;
					const bool paired = rd->end_compute_overlap();
					if (timing && paired) {
						const PassHandle producer = schedule[entry.order - 1].pass;
						set_pass_detail(producer, "queue", "async_compute");
						set_pass_detail(producer, "wait", "graphics_prefix");
						set_pass_detail(producer, "overlap_with", String(pass.name));
						set_pass_detail(entry.pass, "join", "graphics_and_compute_done");
					}
				}
			} break;
			case PASS_ASYNC_COMPUTE:
			case PASS_COMPUTE: {
				context.compute_list = rd->compute_list_begin();
				if (context.compute_list == RD::INVALID_ID) {
					r_error = vformat("execute: the compute pass %s cannot open its list.", pass.name);
					return false;
				}
				pass.record(context, pass.record_userdata);
				rd->compute_list_end();
			} break;
			case PASS_COPY: {
				// No list at all: the engine forbids buffer_copy inside a draw, compute
				// or raytracing list, and a texture copy needs no list either.
				pass.record(context, pass.record_userdata);
			} break;
			case PASS_RAYTRACE: {
				context.raytracing_list = rd->raytracing_list_begin();
				if (context.raytracing_list == RD::INVALID_ID) {
					r_error = vformat("execute: the traced pass %s cannot open a raytracing list on this device.",
							pass.name);
					return false;
				}
				pass.record(context, pass.record_userdata);
				rd->raytracing_list_end();
			} break;
			case PASS_UNSAFE: {
				// No list of its own: the callback records whatever the engine call it
				// wraps needs, which is how the post process step works.
				pass.record(context, pass.record_userdata);
			} break;
			default:
				break;
		}
		if (timing) {
			entry.record_usec = OS::get_singleton()->get_ticks_usec() - started;
		}
		if (!context.error.is_empty()) {
			r_error = vformat("execute: %s: %s", pass.name, context.error);
			return false;
		}
		entry.executed = true;
		statistics.executed_passes++;
	}
	return true;
}

namespace {

// A graph is built per call, so the fallback number has to live outside one: two
// graphs of the same frame would both be the first call of their own.
uint64_t stand_in_call_number = 0;

} // namespace

void FrameGraph::begin_frame(const FrameSize &p_size) {
	reset();
	// The declaration cost of a call starts here and ends when it is compiled.
	declare_started_usec = OS::get_singleton() ? OS::get_singleton()->get_ticks_usec() : 0;
	stand_in_number = ++stand_in_call_number;
	dump_current = _dump_requested();
	frame_size = p_size;
	frame_open = true;
}

bool FrameGraph::set_frame_size(const FrameSize &p_size) {
	ERR_FAIL_COND_V_MSG(!frame_open, false, "set_frame_size: the call is not open.");
	ERR_FAIL_COND_V_MSG(!resources.is_empty() || !passes.is_empty(), false,
			"set_frame_size: a resource or a pass already resolved against the old size.");
	frame_size = p_size;
	return true;
}

void FrameGraph::end_frame() {
	_prune_bindings(false);
	// The dump of a call is written when the call ends, so it reports what the
	// executor saw and not only what was declared.
	_write_dump_files();
	// The history belongs to its owner: a viewport rotates it once per call, a world
	// history once per engine frame. The graph only drops the records.
	reset();
}

void FrameGraph::reset() {
	for (uint32_t index = 0; index < resources.size(); index++) {
		ResourceRecord &record = resources[index];
		if (record.lifetime == LIFETIME_TRANSIENT) {
			_release_resolved(record);
		}
	}
	for (uint32_t index = 0; index < pool.size(); index++) {
		pool.write[index].in_use = false;
	}
	schedule.clear();
	pass_order.clear();
	removed_passes.clear();
	skipped_passes.clear();
	reports.clear();
	resources.clear();
	if (pass_access_storage.size() < passes.size()) {
		pass_access_storage.resize(passes.size());
	}
	for (uint32_t index = 0; index < passes.size(); index++) {
		PassRecord &pass = passes[index];
		pass.reads.clear();
		pass.writes.clear();
		pass_access_storage[index].reads = std::move(pass.reads);
		pass_access_storage[index].writes = std::move(pass.writes);
	}
	passes.clear();
	list_storage.clear();
	render_target = RID();
	render_clear_colors.clear();
	anchor_hook = nullptr;
	anchor_hook_userdata = nullptr;
	frame_open = false;
	compiled = false;
	snapshots_expanded = false;
	has_snapshots = false;
	merge_requested = false;
	dump_current = false;
	declaration_error = String();
	dump_feature = StringName();
	if (!dump_inputs.is_empty()) {
		dump_inputs.clear();
	}
	statistics = Statistics();
}

FrameGraph::PassBuilder FrameGraph::add_pass(const StringName &p_name, PassKind p_kind, StageAnchor p_anchor) {
	ERR_FAIL_COND_V_MSG(!frame_open, PassBuilder(),
			vformat("add_pass(%s): the call is not open.", p_name));
	ERR_FAIL_INDEX_V(p_anchor, ANCHOR_COUNT, PassBuilder());

	const uint32_t index = passes.size();
	passes.resize(index + 1);
	PassRecord &record = passes[index];
	record.name = p_name;
	if (!dump_feature.is_empty()) {
		record.feature = dump_feature;
	}
	record.kind = p_kind;
	record.anchor = p_anchor;
	record.insertion_index = index;
	if (index < pass_access_storage.size()) {
		record.reads = std::move(pass_access_storage[index].reads);
		record.writes = std::move(pass_access_storage[index].writes);
	}
	return PassBuilder(this, index);
}

FrameGraph::PassRecord *FrameGraph::_get_pass(PassHandle p_handle, const char *p_where) {
	ERR_FAIL_COND_V_MSG(!p_handle.is_valid(), nullptr,
			vformat("%s: an invalid pass handle was used.", p_where));
	ERR_FAIL_COND_V_MSG(int(p_handle.index) >= passes.size(), nullptr,
			vformat("%s: pass %d is past the %d passes of this call.", p_where,
					int(p_handle.index), int(passes.size())));
	return &passes[p_handle.index];
}

const FrameGraph::PassRecord *FrameGraph::get_pass(PassHandle p_handle) const {
	if (!p_handle.is_valid() || int(p_handle.index) >= passes.size()) {
		return nullptr;
	}
	return &passes[p_handle.index];
}

PassHandle FrameGraph::PassBuilder::get_handle() const {
	PassHandle handle;
	if (graph) {
		handle.index = index;
	}
	return handle;
}

void FrameGraph::PassBuilder::read_binding(RID p_rid) {
	if (p_rid.is_valid() && graph && graph->audits_bindings()) {
		graph->passes[index].external_bindings.insert(p_rid);
	}
}

void FrameGraph::PassContext::publish_binding(PassHandle p_consumer, RID p_set) {
	if (graph->audits_bindings() && p_set.is_valid() && graph->get_pass(p_consumer)) {
		graph->passes[p_consumer.index].external_bindings.insert(p_set);
	}
}

bool FrameGraph::PassContext::check_binding(RID p_rid, const char *p_role) {
	if (!graph->audits_bindings()) {
		return true;
	}
	const PassRecord *record = graph->get_pass(pass);
	if (!record || !p_rid.is_valid() || !record->external_bindings.has(p_rid)) {
		error = vformat("%s used undeclared %s RID %016x", name, p_role, p_rid.get_id());
		if (graph->validation_enabled) {
			graph->_report(ValidationReport::UNDECLARED_ACCESS, pass, {}, {}, error);
		}
		return false;
	}
	return true;
}

void FrameGraph::PassBuilder::read(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "read: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "read");
	ERR_FAIL_NULL(record);
	if (!graph->get_resource(p_resource)) {
		graph->declaration_error = vformat("%s: read names a stale or invalid handle.", record->name);
		return;
	}
	PassAccess access;
	access.resource = p_resource;
	record->reads.push_back(access);
}

void FrameGraph::PassBuilder::read_many(Span<ResourceHandle> p_resources) {
	ERR_FAIL_NULL(graph);
	PassRecord *pass = graph->_get_pass(get_handle(), "read_many");
	ERR_FAIL_NULL(pass);
	for (ResourceHandle handle : p_resources) {
		if (!graph->get_resource(handle)) {
			graph->declaration_error = vformat("%s: read_many names a stale or invalid handle.", pass->name);
			return;
		}
		PassAccess access;
		access.resource = handle;
		pass->reads.push_back(access);
	}
}

void FrameGraph::PassBuilder::read_optional(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "read_optional: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "read_optional");
	ERR_FAIL_NULL(record);
	if (!graph->get_resource(p_resource)) {
		graph->declaration_error = vformat("%s: read_optional names a stale or invalid handle.", record->name);
		return;
	}
	PassAccess access;
	access.resource = p_resource;
	access.optional = true;
	record->reads.push_back(access);
}

void FrameGraph::PassBuilder::read_optional(const StringName &p_binding, ResourceHandle p_resource) {
	if (p_resource.is_valid()) {
		read_optional(p_resource);
		return;
	}
	ERR_FAIL_NULL(graph);
	PassRecord *record = graph->_get_pass(get_handle(), "read_optional");
	ERR_FAIL_NULL(record);
	record->missing_optional_bindings.push_back(p_binding);
}

void FrameGraph::PassBuilder::read_snapshot(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "read_snapshot: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "read_snapshot");
	ERR_FAIL_NULL(record);
	if (!graph->get_resource(p_resource)) {
		graph->declaration_error = vformat("%s: read_snapshot names a stale or invalid handle.", record->name);
		return;
	}
	// The copy is inserted by the compilation, so nothing is added to the reads here:
	// the pass reads the copy, and only the compilation knows whether one is needed.
	graph->has_snapshots = true;
	record->snapshots.push_back(p_resource);
}

void FrameGraph::PassBuilder::assume_conventions(const FrameConventions &p_conventions) {
	ERR_FAIL_COND_MSG(!graph, "assume_conventions: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "assume_conventions");
	ERR_FAIL_NULL(record);
	record->assumes_conventions = true;
	record->assumed_conventions = p_conventions;
}

void FrameGraph::PassBuilder::trace(ResourceHandle p_structure, uint32_t p_instance_mask,
		uint32_t p_ray_flags) {
	ERR_FAIL_COND_MSG(!graph, "trace: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "trace");
	ERR_FAIL_NULL(record);
	ResourceRecord *structure = graph->_get_record(p_structure,
			RESOURCE_ACCELERATION_STRUCTURE, "trace");
	ERR_FAIL_NULL(structure);
	ERR_FAIL_COND_MSG(record->kind != PASS_RAYTRACE,
			"trace: only a raytrace pass traces a structure.");
	record->trace_structure = p_structure;
	record->trace_instance_mask = p_instance_mask;
	record->trace_flags = p_ray_flags;
	// The structure is an input of this pass, so whoever built it stays: a read of a
	// buffer or a texture is what keeps a producer, and this is the same statement
	// for a structure.
	PassAccess access;
	access.resource = p_structure;
	record->reads.push_back(access);
}

void FrameGraph::PassBuilder::write(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "write: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "write");
	ERR_FAIL_NULL(record);
	if (!graph->get_resource(p_resource)) {
		graph->declaration_error = vformat("%s: write names a stale or invalid handle.", record->name);
		return;
	}
	PassAccess access;
	access.resource = p_resource;
	record->writes.push_back(access);
}

void FrameGraph::PassBuilder::read_history(ResourceHandle p_resource, uint32_t p_frames_back) {
	ERR_FAIL_COND_MSG(!graph, "read_history: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "read_history");
	ERR_FAIL_NULL(record);
	if (!graph->get_resource(p_resource)) {
		graph->declaration_error = vformat("%s: read_history names a stale or invalid handle.", record->name);
		return;
	}
	PassAccess access;
	access.resource = p_resource;
	access.history = true;
	access.frames_back = p_frames_back;
	record->reads.push_back(access);
}

void FrameGraph::PassBuilder::write_history(ResourceHandle p_resource) {
	ERR_FAIL_COND_MSG(!graph, "write_history: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "write_history");
	ERR_FAIL_NULL(record);
	if (!graph->get_resource(p_resource)) {
		graph->declaration_error = vformat("%s: write_history names a stale or invalid handle.", record->name);
		return;
	}
	PassAccess access;
	access.resource = p_resource;
	access.history = true;
	access.frames_back = 0;
	record->writes.push_back(access);
}

void FrameGraph::PassBuilder::indirect_draw(ResourceHandle p_list, ResourceHandle p_counter) {
	ERR_FAIL_COND_MSG(!graph, "indirect_draw: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "indirect_draw");
	ERR_FAIL_NULL(record);
	if (!graph->get_resource(p_list) || (p_counter.is_valid() && !graph->get_resource(p_counter))) {
		graph->declaration_error = vformat("%s: invalid indirect work list or counter.", record->name);
		return;
	}
	PassAccess list_access;
	list_access.resource = p_list;
	record->reads.push_back(list_access);
	if (p_counter.is_valid()) {
		// Reading the counter is what keeps the pass that writes it: the removal rule
		// only has to know that something live reads that buffer.
		PassAccess counter_access;
		counter_access.resource = p_counter;
		record->reads.push_back(counter_access);
		if (graph->should_dump()) {
			graph->set_pass_detail(get_handle(), "indirect_list", String(graph->get_resource(p_list)->name));
			graph->set_pass_detail(get_handle(), "counter", String(graph->get_resource(p_counter)->name));
		}
	} else {
		record->indirect_without_counter = true;
	}
}

void FrameGraph::PassBuilder::indirect_dispatch(ResourceHandle p_list, ResourceHandle p_counter) {
	indirect_draw(p_list, p_counter);
}

void FrameGraph::PassBuilder::depends_on(PassHandle p_pass) {
	ERR_FAIL_COND_MSG(!graph, "depends_on: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "depends_on");
	ERR_FAIL_NULL(record);
	ERR_FAIL_COND_MSG(!p_pass.is_valid(), "depends_on: the pass handle is invalid.");
	record->dependencies.push_back(p_pass);
}

void FrameGraph::PassBuilder::record(PassRecordFunction p_callback, void *p_userdata) {
	ERR_FAIL_COND_MSG(!graph, "record: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "record");
	ERR_FAIL_NULL(record);
	record->record = p_callback;
	record->record_userdata = p_userdata;
}

void FrameGraph::PassBuilder::allow_color_subpasses() {
	ERR_FAIL_NULL(graph);
	PassRecord *pass = graph->_get_pass(get_handle(), "allow_color_subpasses");
	ERR_FAIL_COND(!pass || pass->kind != PASS_RASTER);
	graph->merge_requested = true;
	pass->merge_colors = true;
}

void FrameGraph::PassBuilder::keep() {
	ERR_FAIL_COND_MSG(!graph, "keep: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "keep");
	ERR_FAIL_NULL(record);
	record->kept = true;
}

void FrameGraph::PassBuilder::describe(const String &p_feature, const String &p_reason,
		const Vector<String> &p_side_effects) {
	ERR_FAIL_NULL(graph);
	PassRecord *record = graph->_get_pass(get_handle(), "describe");
	ERR_FAIL_NULL(record);
	record->feature = p_feature;
	record->reason = p_reason;
	record->side_effects = p_side_effects;
}

void FrameGraph::PassBuilder::render_target(RID p_framebuffer, RD::DrawFlags p_flags,
		const Vector<Color> &p_clear_colors, float p_clear_depth, uint32_t p_clear_stencil) {
	ERR_FAIL_COND_MSG(!graph, "render_target: the builder is not attached to a graph.");
	PassRecord *record = graph->_get_pass(get_handle(), "render_target");
	ERR_FAIL_NULL(record);
	record->framebuffer = p_framebuffer;
	record->attachments.clear();
	record->has_render_target = true;
	record->draw_flags = p_flags;
	record->clear_colors = p_clear_colors;
	record->clear_depth = p_clear_depth;
	record->clear_stencil = p_clear_stencil;
}

void FrameGraph::PassBuilder::render_target(const Vector<ResourceHandle> &p_attachments, RD::DrawFlags p_flags,
		const Vector<Color> &p_clear_colors, float p_clear_depth, uint32_t p_clear_stencil) {
	ERR_FAIL_COND(p_attachments.is_empty());
	render_target(RID(), p_flags, p_clear_colors, p_clear_depth, p_clear_stencil);
	PassRecord *record = graph ? graph->_get_pass(get_handle(), "render_target") : nullptr;
	ERR_FAIL_NULL(record);
	record->attachments = p_attachments;
}

ResourceHandle FrameGraph::PassContext::snapshot_handle(ResourceHandle p_source) const {
	const PassRecord *record = graph ? graph->get_pass(pass) : nullptr;
	if (record && p_source.is_valid()) {
		for (const PassAccess &read : record->reads) {
			if (read.snapshot_source == p_source) {
				return read.resource;
			}
		}
	}
	return p_source;
}

RID FrameGraph::PassContext::texture(ResourceHandle p_handle) {
	ERR_FAIL_NULL_V(graph, RID());
	p_handle = snapshot_handle(p_handle);
	if (!graph->_check_declared_access(pass, p_handle, "texture")) {
		return RID();
	}
	return graph->get_texture_rid(p_handle);
}

RID FrameGraph::PassContext::history(ResourceHandle p_handle, uint32_t p_frames_back) {
	ERR_FAIL_NULL_V(graph, RID());
	if (!graph->_check_declared_access(pass, p_handle, "history")) {
		return RID();
	}
	// The frame is part of the declaration: the order the graph built assumes the
	// pass reads the frame it named, so another one is not what it asked for.
	const PassRecord *record = graph->get_pass(pass);
	ERR_FAIL_NULL_V(record, RID());
	for (const PassAccess &access : record->reads) {
		if (access.resource == p_handle && access.history && access.frames_back == p_frames_back) {
			return graph->get_history_rid(p_handle, p_frames_back);
		}
	}
	if (p_frames_back == 0) {
		for (const PassAccess &access : record->writes) {
			if (access.resource == p_handle && access.history) {
				return graph->get_history_rid(p_handle, 0);
			}
		}
	}
	if (graph->validation_enabled) {
		graph->_report(ValidationReport::HISTORY_FRAME_MISMATCH, pass, p_handle, PassHandle(),
				vformat("%s requested undeclared history frame %d", record->name, int(p_frames_back)));
	}
	return RID();
}

RID FrameGraph::PassContext::buffer(ResourceHandle p_handle) {
	ERR_FAIL_NULL_V(graph, RID());
	p_handle = snapshot_handle(p_handle);
	if (!graph->_check_declared_access(pass, p_handle, "buffer")) {
		return RID();
	}
	return graph->get_buffer_rid(p_handle);
}

RID FrameGraph::PassContext::work_list(ResourceHandle p_handle) {
	ERR_FAIL_NULL_V(graph, RID());
	p_handle = snapshot_handle(p_handle);
	if (!graph->_check_declared_access(pass, p_handle, "work list")) {
		return RID();
	}
	return graph->get_work_list_rid(p_handle);
}

RID FrameGraph::PassContext::acceleration_structure(ResourceHandle p_handle) {
	ERR_FAIL_NULL_V(graph, RID());
	if (!graph->_check_declared_access(pass, p_handle, "acceleration structure")) {
		return RID();
	}
	return graph->get_acceleration_structure_rid(p_handle);
}

void *FrameGraph::PassContext::list(ResourceHandle p_handle) {
	ERR_FAIL_NULL_V(graph, nullptr);
	if (!graph->_check_declared_access(pass, p_handle, "list")) {
		return nullptr;
	}
	return graph->get_list_data(p_handle);
}

bool FrameGraph::PassContext::publish_external_texture(ResourceHandle p_handle, RID p_texture) {
	ERR_FAIL_NULL_V(graph, false);
	if (!graph->_check_declared_access(pass, p_handle, "external texture output") ||
			!graph->_pass_writes(pass.index, p_handle)) {
		return false;
	}
	ResourceRecord &resource = graph->resources[p_handle.index];
	ERR_FAIL_COND_V(resource.kind != RESOURCE_TEXTURE || resource.lifetime != LIFETIME_EXTERNAL, false);
	resource.external_rid = p_texture;
	resource.resolved_rid = p_texture;
	return true;
}

void FrameGraph::PassContext::set_counters(const Dictionary &p_counters) {
	ERR_FAIL_NULL(graph);
	PassRecord *entry = graph->_get_pass(pass, "set_counters");
	ERR_FAIL_NULL(entry);
	entry->counters = p_counters;
}

uint32_t FrameGraph::PassContext::generation(ResourceHandle p_handle) const {
	ERR_FAIL_NULL_V(graph, 0);
	return graph->get_generation(snapshot_handle(p_handle));
}

ResourceHandle FrameGraph::_add_resource(const StringName &p_name, ResourceKind p_kind) {
	ResourceHandle handle;
	handle.index = uint32_t(resources.size());
	handle.kind = uint32_t(p_kind);
	handle.call = stand_in_number;

	resources.resize(handle.index + 1);
	ResourceRecord &record = resources[handle.index];
	record.name = p_name;
	record.kind = p_kind;
	return handle;
}

ResourceHandle FrameGraph::create_texture(const StringName &p_name, const TextureDesc &p_desc) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_TEXTURE);
	ResourceRecord &record = resources[handle.index];
	record.texture = p_desc;
	record.lifetime = LIFETIME_TRANSIENT;
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::create_buffer(const StringName &p_name, const BufferDesc &p_desc) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_BUFFER);
	ResourceRecord &record = resources[handle.index];
	record.buffer = p_desc;
	record.lifetime = LIFETIME_TRANSIENT;
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::create_work_list(const StringName &p_name, const WorkListDesc &p_desc) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_WORK_LIST);
	ResourceRecord &record = resources[handle.index];
	record.work_list = p_desc;
	record.lifetime = LIFETIME_TRANSIENT;
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::create_list(const StringName &p_name, const ListDesc &p_desc) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_LIST);
	ResourceRecord &record = resources[handle.index];
	record.list = p_desc;
	record.lifetime = LIFETIME_TRANSIENT;
	record.list_storage_index = list_storage.size();
	list_storage.resize(list_storage.size() + 1);
	list_storage[record.list_storage_index].resize(size_t(p_desc.element_size) * size_t(p_desc.capacity));
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::external_list(const StringName &p_name, const ListDesc &p_desc, const void *p_data) {
	ERR_FAIL_COND_V(p_desc.capacity > 0 && !p_data, {});
	const ResourceHandle handle = _add_resource(p_name, RESOURCE_LIST);
	ResourceRecord &record = resources[handle.index];
	record.list = p_desc;
	record.external_list_data = p_data;
	record.lifetime = LIFETIME_EXTERNAL;
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::external_texture(const StringName &p_name, RID p_texture) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_TEXTURE);
	ResourceRecord &record = resources[handle.index];
	record.lifetime = LIFETIME_EXTERNAL;
	record.external_rid = p_texture;
	record.resolved_rid = p_texture;
	if (should_dump() && p_texture.is_valid()) {
		_name_resource(p_name, p_texture);
	}
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::external_buffer(const StringName &p_name, RID p_buffer, uint32_t p_bytes) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_BUFFER);
	ResourceRecord &record = resources[handle.index];
	record.lifetime = LIFETIME_EXTERNAL;
	record.buffer.size = p_bytes;
	record.external_rid = p_buffer;
	record.resolved_rid = p_buffer;
	if (should_dump() && p_buffer.is_valid()) {
		_name_resource(p_name, p_buffer);
	}
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::external_acceleration_structure(const StringName &p_name, RID p_structure) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_ACCELERATION_STRUCTURE);
	ResourceRecord &record = resources[handle.index];
	record.lifetime = LIFETIME_EXTERNAL;
	record.external_rid = p_structure;
	record.resolved_rid = p_structure;
	_count_resource(record);
	return handle;
}

ResourceHandle FrameGraph::create_history_texture(const StringName &p_name, const TextureDesc &p_desc,
		uint32_t p_buffer_count, FrameGraphHistory *p_owner) {
	ResourceHandle handle = _add_resource(p_name, RESOURCE_TEXTURE);
	ResourceRecord &record = resources[handle.index];
	record.lifetime = LIFETIME_HISTORY;
	record.texture = p_desc;
	record.history_buffer_count = MAX(p_buffer_count, 1u);
	ERR_FAIL_NULL_V_MSG(p_owner, handle,
			vformat("create_history_texture(%s): a history needs the owner of its buffers.",
					p_name));
	record.history_owner = p_owner;
	_count_resource(record);
	return handle;
}

bool FrameGraph::_resolve_texture(ResourceRecord &r_record) {
	if (r_record.resolved_rid.is_valid()) {
		return true;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);

	const Vector3i extent = r_record.texture.resolve_size(frame_size);
	RD::TextureFormat format;
	format.format = r_record.texture.format;
	format.width = uint32_t(extent.x);
	format.height = uint32_t(extent.y);
	format.texture_type = r_record.texture.type;
	format.usage_bits = r_record.texture.usage_bits;
	format.mipmaps = r_record.texture.mipmaps;
	format.array_layers = r_record.texture.array_layers;
	format.depth = r_record.texture.type == RD::TEXTURE_TYPE_3D ? uint32_t(extent.z) : MAX(r_record.texture.depth, 1u);

	r_record.resolved_rid = rd->texture_create(format, RD::TextureView());
	_name_resource(r_record.name, r_record.resolved_rid);
	return r_record.resolved_rid.is_valid();
}

bool FrameGraph::_resolve_buffer(ResourceRecord &r_record) {
	if (r_record.resolved_rid.is_valid()) {
		return true;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	if (r_record.kind == RESOURCE_WORK_LIST) {
		// A work list is the storage of its items; the counter is a separate buffer
		// that the producer writes.
		r_record.resolved_rid = rd->storage_buffer_create(
				r_record.work_list.element_size * r_record.work_list.capacity,
				Span<uint8_t>(), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		_name_resource(r_record.name, r_record.resolved_rid);
		return r_record.resolved_rid.is_valid();
	}
	ERR_FAIL_COND_V(r_record.buffer.size == 0, false);

	r_record.resolved_rid = rd->storage_buffer_create(
			r_record.buffer.size, Span<uint8_t>(), r_record.buffer.usage);
	_name_resource(r_record.name, r_record.resolved_rid);
	return r_record.resolved_rid.is_valid();
}

void FrameGraph::_release_resolved(ResourceRecord &r_record) {
	if (r_record.lifetime != LIFETIME_TRANSIENT) {
		return;
	}
	if (r_record.resolved_rid.is_valid()) {
		RenderingDevice *rd = RD::get_singleton();
		if (rd) {
			rd->free_rid(r_record.resolved_rid);
		}
		r_record.resolved_rid = RID();
	}
}


FrameGraph::ResourceRecord *FrameGraph::_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where) {
	ERR_FAIL_COND_V_MSG(!p_handle.is_valid(), nullptr,
			vformat("%s: an invalid resource handle was used.", p_where));
	ERR_FAIL_COND_V_MSG(p_handle.call != stand_in_number, nullptr, "Resource handle belongs to another graph call.");
	ERR_FAIL_COND_V_MSG(p_handle.kind != uint32_t(p_kind), nullptr,
			vformat("%s: handle %d names kind %d, not %d.", p_where,
					int(p_handle.index), int(p_handle.kind), int(p_kind)));
	ERR_FAIL_COND_V_MSG(int(p_handle.index) >= resources.size(), nullptr,
			vformat("%s: handle %d is past the %d resources of this call.", p_where,
					int(p_handle.index), int(resources.size())));
	return &resources[p_handle.index];
}

const FrameGraph::ResourceRecord *FrameGraph::_get_record(ResourceHandle p_handle, ResourceKind p_kind, const char *p_where) const {
	if (p_handle.call != stand_in_number || !p_handle.is_valid() || p_handle.kind != uint32_t(p_kind) ||
			int(p_handle.index) >= resources.size()) {
		return nullptr;
	}
	return &resources[p_handle.index];
}

RID FrameGraph::get_texture_rid(ResourceHandle p_handle) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_TEXTURE, "get_texture_rid");
	ERR_FAIL_NULL_V(record, RID());
	if (record->lifetime == LIFETIME_HISTORY) {
		// A history has one buffer per frame it holds, and frame zero is a real frame,
		// so there is no default to fall back on. Guessing would hand the pass the
		// buffer of the wrong frame without saying so.
		ERR_FAIL_V_MSG(RID(),
				vformat("get_texture_rid(%s): the handle names a history; a pass has to say which frame it reads, with read_history() and PassContext::history().",
						record->name));
	}
	if (record->pool_index != UINT32_MAX) {
		// The compilation assigned this transient to a pooled resource, which is
		// the RID every pass of this call has to see.
		return _acquire_pool_rid(pool.write[record->pool_index]);
	}
	ERR_FAIL_COND_V_MSG(!compiled, RID(),
			"get_texture_rid: a transient has no RID before the graph is compiled.");
	if (!_resolve_texture(*record)) {
		return RID();
	}
	return record->resolved_rid;
}

RID FrameGraph::get_buffer_rid(ResourceHandle p_handle) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_BUFFER, "get_buffer_rid");
	ERR_FAIL_NULL_V(record, RID());
	if (record->placed) {
		return pool[record->pool_index].placed_buffer;
	}
	if (record->pool_index != UINT32_MAX) {
		return _acquire_pool_rid(pool.write[record->pool_index]);
	}
	ERR_FAIL_COND_V_MSG(!compiled, RID(),
			"get_buffer_rid: a transient has no RID before the graph is compiled.");
	if (!_resolve_buffer(*record)) {
		return RID();
	}
	return record->resolved_rid;
}

RID FrameGraph::get_work_list_rid(ResourceHandle p_handle) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_WORK_LIST, "get_work_list_rid");
	ERR_FAIL_NULL_V(record, RID());
	if (record->pool_index != UINT32_MAX) {
		return _acquire_pool_rid(pool.write[record->pool_index]);
	}
	ERR_FAIL_COND_V_MSG(!compiled, RID(),
			"get_work_list_rid: a work list has no RID before the graph is compiled.");
	if (!_resolve_buffer(*record)) {
		return RID();
	}
	return record->resolved_rid;
}

RID FrameGraph::get_acceleration_structure_rid(ResourceHandle p_handle) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_ACCELERATION_STRUCTURE, "get_acceleration_structure_rid");
	ERR_FAIL_NULL_V(record, RID());
	return record->resolved_rid;
}

RID FrameGraph::get_history_rid(ResourceHandle p_handle, uint32_t p_frames_back) {
	ResourceRecord *record = _get_record(p_handle, RESOURCE_TEXTURE, "get_history_rid");
	ERR_FAIL_NULL_V(record, RID());
	ERR_FAIL_COND_V_MSG(record->lifetime != LIFETIME_HISTORY, RID(),
			"get_history_rid: the handle does not name a history resource.");
	ERR_FAIL_NULL_V_MSG(record->history_owner, RID(),
			vformat("get_history_rid(%s): the history has no owner.", record->name));

	// The owner decides which buffer a frame number means; the graph only names it and
	// hands over the size it resolved for this call.
	const uint32_t frames_back = MIN(p_frames_back, record->history_buffer_count - 1);
	const Vector3i size = record->texture.resolve_size(frame_size);
	const RID result = record->history_owner->get_buffer(record->name, record->texture, size,
			record->history_buffer_count, frames_back);
	if (should_dump()) {
		record->history_slot = record->history_owner->get_slot(record->name);
		if (frames_back == 0) {
			record->resolved_rid = result;
		}
		_name_resource(vformat("%s back %d", record->name, frames_back), result);
		set_dump_input(vformat("history_%s_back_%d", record->name, frames_back), vformat("%016x", result.get_id()));
	}
	return result;
}

Vector3i FrameGraph::get_texture_size(ResourceHandle p_handle) const {
	const ResourceRecord *record = _get_record(p_handle, RESOURCE_TEXTURE, "get_texture_size");
	ERR_FAIL_NULL_V(record, Vector3i());
	return record->texture.resolve_size(frame_size);
}

uint32_t FrameGraph::get_buffer_size(ResourceHandle p_handle) const {
	const ResourceRecord *record = _get_record(p_handle, RESOURCE_BUFFER, "get_buffer_size");
	ERR_FAIL_NULL_V(record, 0);
	return record->buffer.size;
}

void *FrameGraph::get_list_data(ResourceHandle p_handle) const {
	const ResourceRecord *record = get_resource(p_handle);
	if (!record || record->kind != RESOURCE_LIST || record->list_storage_index >= list_storage.size()) {
		return nullptr;
	}
	return const_cast<uint8_t *>(list_storage[record->list_storage_index].ptr());
}

uint32_t FrameGraph::get_list_capacity(ResourceHandle p_handle) const {
	const ResourceRecord *record = _get_record(p_handle, RESOURCE_LIST, "get_list_capacity");
	ERR_FAIL_NULL_V(record, 0);
	return record->list.capacity;
}

Vector3i FrameGraph::get_pool_resolved_size(ResourceHandle p_handle) const {
	if (!get_resource(p_handle)) {
		return Vector3i();
	}
	const uint32_t pool_index = resources[p_handle.index].pool_index;
	if (pool_index == UINT32_MAX || pool_index >= pool.size()) {
		return Vector3i();
	}
	return pool[pool_index].resolved_size;
}

uint32_t FrameGraph::get_generation(ResourceHandle p_handle) const {
	if (!get_resource(p_handle)) {
		return 0;
	}
	return resources[p_handle.index].generation;
}

void FrameGraph::export_resource(ResourceHandle p_handle) {
	if (!get_resource(p_handle)) {
		ERR_FAIL_MSG("export_resource: an invalid resource handle was used.");
	}
	resources[p_handle.index].exported = true;
}

void FrameGraph::skip_pass(const String &p_name, StageAnchor p_anchor, const String &p_reason) {
	RemovedPass skipped;
	skipped.skipped_name = p_name;
	skipped.feature = dump_feature;
	skipped.skipped_anchor = p_anchor;
	skipped.reason = p_reason;
	skipped_passes.push_back(skipped);
}

void FrameGraph::_count_resource(const ResourceRecord &p_record) {
	switch (p_record.kind) {
		case RESOURCE_TEXTURE: {
			statistics.textures++;
			if (p_record.lifetime == LIFETIME_TRANSIENT) {
				const Vector3i extent = p_record.texture.resolve_size(frame_size);
				// The dump reports the exact format; this is an order of magnitude
				// for the budget, so it assumes eight bytes per texel.
				statistics.transient_texture_bytes +=
						uint64_t(extent.x) * uint64_t(extent.y) * uint64_t(extent.z) * 8;
			}
		} break;
		case RESOURCE_BUFFER: {
			statistics.buffers++;
		} break;
		case RESOURCE_ACCELERATION_STRUCTURE: {
			statistics.acceleration_structures++;
		} break;
		case RESOURCE_LIST: {
			statistics.lists++;
		} break;
		case RESOURCE_WORK_LIST: {
			statistics.work_lists++;
		} break;
		default:
			break;
	}
	if (p_record.lifetime == LIFETIME_TRANSIENT) {
		statistics.transients++;
	} else if (p_record.lifetime == LIFETIME_EXTERNAL) {
		statistics.externals++;
	} else {
		statistics.histories++;
	}
}
