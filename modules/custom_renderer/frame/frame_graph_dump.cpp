/**************************************************************************/
/*  frame_graph_dump.cpp                                                  */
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
#include "core/io/json.h"

#include "core/io/file_access.h"
#include "core/os/os.h"

namespace {

const char *resource_kind_name(ResourceKind p_kind) {
	switch (p_kind) {
		case RESOURCE_TEXTURE:
			return "texture";
		case RESOURCE_BUFFER:
			return "buffer";
		case RESOURCE_ACCELERATION_STRUCTURE:
			return "acceleration";
		case RESOURCE_LIST:
			return "list";
		case RESOURCE_WORK_LIST:
			return "work_list";
		default:
			return "unknown";
	}
}

const char *lifetime_name(ResourceLifetime p_lifetime) {
	switch (p_lifetime) {
		case LIFETIME_TRANSIENT:
			return "transient";
		case LIFETIME_EXTERNAL:
			return "external";
		case LIFETIME_HISTORY:
			return "history";
		default:
			return "unknown";
	}
}

String rid_text(const RID &p_rid) {
	// The same number a RenderDoc capture shows for the resource, so a dump and a
	// capture of one frame can be read side by side.
	return p_rid.is_valid() ? vformat("%016x", p_rid.get_id()) : String("-");
}

String json_escape(const String &p_text) {
	String escaped = p_text;
	escaped = escaped.replace("\\", "\\\\");
	escaped = escaped.replace("\"", "\\\"");
	escaped = escaped.replace("\r", "\\r");
	escaped = escaped.replace("\n", "\\n");
	escaped = escaped.replace("\t", "\\t");
	return escaped;
}

String json_string(const String &p_text) {
	return "\"" + json_escape(p_text) + "\"";
}

// The dump is off unless the environment asks for it. The settings are read once:
// a prefix, the frame numbers to write, and the calls written so far.
struct DumpSettings {
	bool enabled = false;
	String prefix;
	// The frames the request names. Without the list only the first frame is written,
	// which is what the design says.
	Vector<uint64_t> frames;
	bool reported_failure = false;
};

DumpSettings &dump_settings() {
	static DumpSettings settings;
	static bool read = false;
	if (!read) {
		read = true;
		OS *os = OS::get_singleton();
		if (os) {
			settings.prefix = os->get_environment("CUSTOM_RENDERER_GRAPH_DUMP");
			const String frames = os->get_environment("CUSTOM_RENDERER_GRAPH_DUMP_FRAMES");
			settings.enabled = !settings.prefix.is_empty();
			if (settings.enabled) {
				for (const String &token : frames.split(",")) {
					const String trimmed = token.strip_edges();
					if (trimmed.is_valid_int()) {
						settings.frames.push_back(uint64_t(trimmed.to_int()));
					}
				}
				if (settings.frames.is_empty()) {
					settings.frames.push_back(1);
				}
			}
		}
	}
	return settings;
}

} // namespace

bool frame_graph_dump_enabled() {
	return dump_settings().enabled;
}

Vector<String> FrameGraph::_collect_black_frame_reasons() const {
	Vector<String> reasons;
	if (schedule.is_empty()) {
		if (frame_open) {
			reasons.push_back("the call has no pass in its schedule");
		} else {
			reasons.push_back("no call is open");
		}
	}
	bool reaches_a_target = false;
	for (const ScheduleEntry &entry : schedule) {
		const PassRecord &pass = passes[entry.pass.index];
		if (pass.kind == PASS_UNSAFE) {
			reaches_a_target = true;
			break;
		}
		for (const PassAccess &write : pass.writes) {
			const ResourceRecord *record = get_resource(write.resource);
			if (record && record->exported) {
				reaches_a_target = true;
				break;
			}
		}
		if (reaches_a_target) {
			break;
		}
	}
	if (!reaches_a_target && !schedule.is_empty()) {
		reasons.push_back("no scheduled pass writes an exported resource");
	}
	return reasons;
}

bool FrameGraph::_dump_requested() const {
	const DumpSettings &settings = dump_settings();
	// The number the adapter named this call with, or the count of calls until it
	// does: a frame list of the request selects by that number.
	return settings.enabled && settings.frames.has(get_frame_number());
}

void FrameGraph::set_pass_detail(PassHandle p_pass, const String &p_key, const Variant &p_value) {
	PassRecord *pass = _get_pass(p_pass, "set_pass_detail");
	ERR_FAIL_NULL(pass);
	if (pass->diagnostics.get_type() != Variant::DICTIONARY) {
		pass->diagnostics = Dictionary();
	}
	Dictionary fields = pass->diagnostics;
	fields[p_key] = p_value;
}

Dictionary FrameGraph::_dump_conventions() const {
	const FrameConventions &c = FrameConventions::get();
	Dictionary result;
	result["reversed_depth"] = c.reversed_depth;
	result["depth_clear"] = c.depth_clear;
	result["luminance"] = c.luminance_unit == FrameConventions::NITS ? "nits" : "relative";
	result["exposure_ev100"] = Array{ c.exposure_min_ev, c.exposure_max_ev };
	result["half_max"] = c.half_max;
	result["tile_size"] = c.tile_size;
	Array offsets;
	for (uint32_t i = 0; i < 4; ++i) {
		const Vector2 offset = c.half_res_offset(i);
		offsets.push_back(Array{ offset.x, offset.y });
	}
	result["half_resolution_offsets"] = offsets;
	return result;
}

void FrameGraph::_write_dump_files() {
	if (nested_dump || !should_dump()) {
		return;
	}
	DumpSettings &settings = dump_settings();
	const uint64_t number = get_frame_number();
	const String index = vformat("%04d", int(number));
	const String frame_base = settings.prefix + "_" + index;
	String base = frame_base;
	for (uint32_t call = 2; FileAccess::exists(base + ".txt") || FileAccess::exists(base + ".json"); call++) {
		base = vformat("%s_call%d", frame_base, call);
	}
	const String text_path = base + ".txt";
	const String json_path = base + ".json";

	for (const String &path : { text_path, json_path }) {
		Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
		if (file.is_null()) {
			if (!settings.reported_failure) {
				settings.reported_failure = true;
				ERR_PRINT(vformat("CUSTOM_RENDERER_GRAPH_DUMP: cannot write %s", path));
			}
			return;
		}
		file->store_string(path == json_path ? get_dump_json() : get_dump_text());
	}
}

String FrameGraph::get_dump_text() const {
	// Where every pass sits in the schedule, so a dependency can be named by order
	// and not only by name.
	LocalVector<int> order_of;
	order_of.resize(passes.size());
	for (uint32_t index = 0; index < order_of.size(); index++) {
		order_of[index] = -1;
	}
	for (const ScheduleEntry &entry : schedule) {
		order_of[entry.pass.index] = int(entry.order);
	}

	String out;
	out += vformat("frame %d %dx%d target %dx%d views %d\n",
			int(get_frame_number()),
			frame_size.internal_size.x, frame_size.internal_size.y,
			frame_size.target_size.x, frame_size.target_size.y,
			int(frame_size.view_count));
	out += "inputs " + JSON::stringify(dump_inputs) + "\nconventions " + JSON::stringify(_dump_conventions()) + "\n";
	out += vformat("passes %d scheduled, %d removed, %d executed\n",
			int(schedule.size()), int(removed_passes.size()),
			int(statistics.executed_passes));
	out += vformat("resources %d texture, %d buffer, %d acceleration, %d list; "
				   "%d transient, %d external, %d history\n",
			int(statistics.textures), int(statistics.buffers),
			int(statistics.acceleration_structures), int(statistics.lists),
			int(statistics.transients), int(statistics.externals),
			int(statistics.histories));

	for (const ResourceRecord &record : resources) {
		String detail;
		if (record.lifetime == LIFETIME_EXTERNAL) {
			// The host owns it; the graph never learned its size.
			detail = "host";
		} else if (record.kind == RESOURCE_TEXTURE) {
			const Vector3i size = record.texture.resolve_size(frame_size);
			detail = vformat("%dx%dx%d", size.x, size.y, size.z);
			if (record.lifetime == LIFETIME_HISTORY) {
				detail += vformat(" frames %d", int(record.history_buffer_count));
			}
		} else if (record.kind == RESOURCE_BUFFER) {
			detail = vformat("%d bytes", int(record.buffer.size));
		} else if (record.kind == RESOURCE_WORK_LIST) {
			detail = vformat("%d items of %d bytes", int(record.work_list.capacity),
					int(record.work_list.element_size));
		} else if (record.kind == RESOURCE_LIST) {
			detail = vformat("%d of %d bytes", int(record.list.element_size),
					int(record.list.capacity));
		}
		String slot;
		if (record.pool_index != UINT32_MAX) {
			slot = vformat(" pool %d generation %d", int(record.pool_index),
					int(record.generation));
		}
		String use;
		if (record.last_use < UINT32_MAX && record.first_use != UINT32_MAX) {
			use = vformat(" use %d..%d", int(record.first_use), int(record.last_use));
		}
		// A transient has no RID until a pass first asks for it, so the dump says so
		// rather than inventing one.
		RID rid = record.resolved_rid;
		if (!rid.is_valid() && record.pool_index != UINT32_MAX &&
				record.pool_index < pool.size()) {
			rid = record.placed ? pool[record.pool_index].placed_buffer : pool[record.pool_index].rid;
		}
		out += vformat("resource %-24s %-12s %-9s %s rid %s%s%s%s\n", record.name,
				resource_kind_name(record.kind), lifetime_name(record.lifetime),
				detail, rid_text(rid), slot, use, record.exported ? " exported" : "");
	}

	// Who produces a resource and who reads it, which is what the removal rule works
	// on. A history read also names the frame it wants.
	for (uint32_t resource_index = 0; resource_index < resources.size(); resource_index++) {
		const ResourceRecord &record = resources[resource_index];
		String writers;
		String readers;
		for (const PassRecord &pass : passes) {
			for (const PassAccess &access : pass.writes) {
				if (access.resource.index != resource_index) {
					continue;
				}
				if (!writers.is_empty()) {
					writers += ", ";
				}
				writers += pass.name;
			}
			for (const PassAccess &access : pass.reads) {
				if (access.resource.index != resource_index) {
					continue;
				}
				if (!readers.is_empty()) {
					readers += ", ";
				}
				readers += pass.name;
				if (access.history) {
					readers += vformat(" (frame %d)", int(access.frames_back));
				}
			}
		}
		if (writers.is_empty() && readers.is_empty()) {
			continue;
		}
		out += vformat("flow %-24s written by %s; read by %s\n", record.name,
				writers.is_empty() ? String("-") : writers,
				readers.is_empty() ? String("-") : readers);
	}

	for (const ScheduleEntry &entry : schedule) {
		const PassRecord &pass = passes[entry.pass.index];
		String deps;
		for (const PassHandle &dependency : pass.dependencies) {
			if (!deps.is_empty()) {
				deps += ",";
			}
			const int dependency_order = dependency.index < order_of.size()
					? order_of[dependency.index]
					: -1;
			deps += dependency_order >= 0 ? itos(dependency_order) : String("out");
		}
		String trace;
		if (pass.kind == PASS_RAYTRACE) {
			// What the traversal was asked to do, so a capture can be read against it.
			trace = vformat(" trace mask 0x%02x flags 0x%02x",
					int(pass.trace_instance_mask), int(pass.trace_flags));
		}
		out += vformat("schedule %2d %-20s %-8s %-18s reads %d writes %d deps %s%s%s%s\n",
				int(entry.order), pass.name, get_pass_kind_name(pass.kind),
				get_stage_anchor_name(pass.anchor), int(pass.reads.size()),
				int(pass.writes.size()), deps.is_empty() ? String("-") : deps,
				pass.kept ? " kept" : "",
				// An unsafe pass records outside the graph, so the graph cannot see
				// what it reads or writes.
				pass.kind == PASS_UNSAFE ? " undeclared" : "", trace);
		if (!pass.feature.is_empty()) {
			out += vformat("  feature %s: %s (%s)\n", pass.feature, pass.reason,
					entry.executed ? "executed" : "not executed");
		}
		out += vformat("  record %d usec subpass %d/%d\n", entry.record_usec, pass.subpass + 1, pass.subpass_count);
		for (RID binding : pass.external_bindings) {
			out += "  binding " + rid_text(binding) + "\n";
		}
		if (pass.diagnostics.get_type() == Variant::DICTIONARY) {
			out += "  details " + JSON::stringify(pass.diagnostics) + "\n";
		}
		for (const String &effect : pass.side_effects) {
			out += "  side effect: " + effect + "\n";
		}
		if (pass.counters.get_type() == Variant::DICTIONARY) {
			out += "  counters: " + JSON::stringify(pass.counters) + "\n";
		}
	}

	for (const RemovedPass &removed : removed_passes) {
		if (!removed.pass.is_valid()) {
			out += vformat("skipped %s (%s): %s\n", removed.skipped_name, get_stage_anchor_name(removed.skipped_anchor), removed.reason);
		} else {
			out += vformat("removed %s: %s\n", get_pass(removed.pass)->name, removed.reason);
		}
	}

	for (const ValidationReport &report : reports) {
		out += vformat("report %s\n", report.message);
	}

	out += vformat("statistics transient %d bytes, declare %d usec, compile %d usec\n",
			int(statistics.transient_texture_bytes), int(statistics.declare_usec),
			int(statistics.compile_usec));

	const Vector<String> reasons = _collect_black_frame_reasons();
	for (const String &reason : reasons) {
		out += vformat("black %s\n", reason);
	}
	return out;
}

String FrameGraph::get_dump_json() const {
	LocalVector<int> order_of;
	order_of.resize(passes.size());
	for (uint32_t index = 0; index < order_of.size(); index++) {
		order_of[index] = -1;
	}
	for (const ScheduleEntry &entry : schedule) {
		order_of[entry.pass.index] = int(entry.order);
	}

	String out = "{\n";
	out += vformat("\"frame\": %d,\n", int(get_frame_number()));
	out += vformat("\"internal_size\": [%d, %d],\n", frame_size.internal_size.x,
			frame_size.internal_size.y);
	out += vformat("\"target_size\": [%d, %d],\n", frame_size.target_size.x,
			frame_size.target_size.y);
	out += vformat("\"views\": %d,\n", int(frame_size.view_count));
	out += vformat("\"scheduled\": %d,\n", int(schedule.size()));
	out += vformat("\"removed\": %d,\n", int(removed_passes.size()));
	out += vformat("\"executed\": %d,\n", int(statistics.executed_passes));
	out += vformat("\"prepare_usec\": %d,\n", int(statistics.prepare_usec));
	out += vformat("\"declare_usec\": %d,\n", int(statistics.declare_usec));
	out += vformat("\"compile_usec\": %d,\n", int(statistics.compile_usec));
	out += vformat("\"transient_bytes\": %d,\n", int(statistics.transient_texture_bytes));

	out += "\"inputs\": " + JSON::stringify(dump_inputs) + ",\n";
	out += "\"conventions\": " + JSON::stringify(_dump_conventions()) + ",\n";
	out += "\"resources\": [\n";
	for (uint32_t index = 0; index < resources.size(); index++) {
		const ResourceRecord &record = resources[index];
		Vector3i size = record.kind == RESOURCE_TEXTURE &&
						record.lifetime != LIFETIME_EXTERNAL
				? record.texture.resolve_size(frame_size)
				: Vector3i(-1, -1, -1);
		RID rid = record.resolved_rid;
		if (!rid.is_valid() && record.pool_index != UINT32_MAX &&
				record.pool_index < pool.size()) {
			rid = record.placed ? pool[record.pool_index].placed_buffer : pool[record.pool_index].rid;
		}
		int format = -1;
		if (record.kind == RESOURCE_TEXTURE) {
			if (record.lifetime != LIFETIME_EXTERNAL) {
				format = int(record.texture.format);
			} else if (rid.is_valid() && RD::get_singleton() && RD::get_singleton()->texture_is_valid(rid)) {
				const RD::TextureFormat desc = RD::get_singleton()->texture_get_format(rid);
				size = Vector3i(desc.width, desc.height, desc.texture_type == RD::TEXTURE_TYPE_3D ? desc.depth : desc.array_layers);
				format = int(desc.format);
			}
		}
		out += vformat("\t{\"name\": %s, \"kind\": %s, \"lifetime\": %s, "
					   "\"size\": [%d, %d, %d], \"rid\": %s, \"first_use\": %d, \"last_use\": %d, "
					   "\"pool\": %d, \"generation\": %d, \"exported\": %s, "
					   "\"writers\": [",
				json_string(record.name), json_string(resource_kind_name(record.kind)),
				json_string(lifetime_name(record.lifetime)), size.x, size.y, size.z,
				json_string(rid_text(rid)),
				record.first_use == UINT32_MAX ? -1 : int(record.first_use),
				record.first_use == UINT32_MAX ? -1 : int(record.last_use),
				record.pool_index == UINT32_MAX ? -1 : int(record.pool_index),
				int(record.generation), record.exported ? "true" : "false");
		bool first_writer = true;
		for (const PassRecord &pass : passes) {
			for (const PassAccess &access : pass.writes) {
				if (access.resource.index != index) {
					continue;
				}
				out += (first_writer ? "" : ", ") + json_string(pass.name);
				first_writer = false;
			}
		}
		out += "], \"readers\": [";
		bool first_reader = true;
		for (const PassRecord &pass : passes) {
			for (const PassAccess &access : pass.reads) {
				if (access.resource.index != index) {
					continue;
				}
				out += first_reader ? "" : ", ";
				// A plain read names no frame; a history read names one, and zero is a
				// frame, so the two are not the same field.
				out += access.history
						? vformat("{\"pass\": %s, \"frame\": %d}",
								  json_string(pass.name), int(access.frames_back))
						: vformat("{\"pass\": %s, \"frame\": null}", json_string(pass.name));
				first_reader = false;
			}
		}
		out += vformat("], \"placed\": %s, \"format\": %d, \"history_slot\": %d, \"reused\": %s, \"bytes\": %d}",
				record.placed ? "true" : "false",
				format,
				record.history_slot, record.generation > 1 ? "true" : "false", record.buffer.size);
		out += int(index) + 1 == resources.size() ? "\n" : ",\n";
	}
	out += "],\n";

	out += "\"schedule\": [\n";
	for (uint32_t index = 0; index < schedule.size(); index++) {
		const PassRecord &pass = passes[schedule[index].pass.index];
		String deps;
		for (const PassHandle &dependency : pass.dependencies) {
			if (!deps.is_empty()) {
				deps += ", ";
			}
			const int dependency_order = dependency.index < order_of.size()
					? order_of[dependency.index]
					: -1;
			deps += dependency_order >= 0 ? itos(dependency_order) : String("-1");
		}
		Vector<String> effects;
		for (const String &effect : pass.side_effects) {
			effects.push_back(json_string(effect));
		}
		out += vformat("\t{\"order\": %d, \"name\": %s, \"kind\": %s, \"anchor\": %s, "
					   "\"reads\": %d, \"writes\": %d, \"deps\": [%s], \"kept\": %s, "
					   "\"undeclared\": %s, \"trace\": %s, \"feature\": %s, \"reason\": %s, "
					   "\"executed\": %s, \"side_effects\": [%s], \"counters\": %s",
				int(schedule[index].order), json_string(pass.name),
				json_string(get_pass_kind_name(pass.kind)),
				json_string(get_stage_anchor_name(pass.anchor)),
				int(pass.reads.size()), int(pass.writes.size()), deps,
				pass.kept ? "true" : "false",
				pass.kind == PASS_UNSAFE ? "true" : "false",
				pass.kind == PASS_RAYTRACE
						? vformat("{\"mask\": %d, \"flags\": %d}",
								  int(pass.trace_instance_mask), int(pass.trace_flags))
						: String("null"),
				json_string(pass.feature), json_string(pass.reason),
				schedule[index].executed ? "true" : "false", String(", ").join(effects), pass.counters.get_type() == Variant::DICTIONARY ? JSON::stringify(pass.counters) : String("{}"));
		out += vformat(", \"subpass\": %d, \"subpass_count\": %d", pass.subpass, pass.subpass_count);
		out += vformat(", \"alias_barrier\": %s", schedule[index].alias_barrier ? "true" : "false");
		Vector<String> bindings_used;
		for (const RID binding : pass.external_bindings) {
			bindings_used.push_back(json_string(rid_text(binding)));
		}
		out += ", \"external_bindings\": [" + String(", ").join(bindings_used) + "]";
		out += vformat(", \"record_usec\": %d, \"details\": %s}", schedule[index].record_usec,
				pass.diagnostics.get_type() == Variant::DICTIONARY ? JSON::stringify(pass.diagnostics) : String("{}"));
		out += int(index) + 1 == schedule.size() ? "\n" : ",\n";
	}
	out += "],\n";

	out += "\"removed_passes\": [\n";
	bool first_removed = true;
	for (uint32_t index = 0; index < removed_passes.size(); index++) {
		const RemovedPass &removed = removed_passes[index];
		const bool skipped = !removed.pass.is_valid();
		const PassRecord *pass = skipped ? nullptr : get_pass(removed.pass);
		if (!first_removed) {
			out += ",\n";
		}
		first_removed = false;
		Vector<String> dependencies;
		if (pass) {
			for (const auto &dep : pass->dependencies) {
				const auto *source = get_pass(dep);
				if (source) {
					dependencies.push_back(json_string(source->name));
				}
			}
		}
		out += vformat("\t{\"deps\": [%s], \"name\": %s, \"reason\": %s, \"anchor\": %s, \"skipped\": %s, \"feature\": %s}",
				String(", ").join(dependencies),
				json_string(skipped ? removed.skipped_name : String(pass->name)), json_string(removed.reason),
				json_string(get_stage_anchor_name(skipped ? removed.skipped_anchor : pass->anchor)), skipped ? "true" : "false", json_string(skipped ? removed.feature : pass->feature));
	}
	if (!first_removed) {
		out += "\n";
	}
	out += "],\n";

	out += "\"reports\": [\n";
	for (uint32_t index = 0; index < reports.size(); index++) {
		out += vformat("\t{\"message\": %s}", json_string(reports[index].message));
		out += int(index) + 1 == reports.size() ? "\n" : ",\n";
	}
	out += "],\n";

	out += "\"black_frame\": [";
	const Vector<String> reasons = _collect_black_frame_reasons();
	for (uint32_t index = 0; index < reasons.size(); index++) {
		out += json_string(reasons[index]);
		if (int(index) + 1 < reasons.size()) {
			out += ", ";
		}
	}
	out += "]\n";
	out += "}\n";
	return out;
}
