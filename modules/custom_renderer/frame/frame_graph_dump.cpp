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

String json_escape(const String &p_text) {
	String escaped = p_text;
	escaped = escaped.replace("\\", "\\\\");
	escaped = escaped.replace("\"", "\\\"");
	escaped = escaped.replace("\n", "\\n");
	escaped = escaped.replace("\t", "\\t");
	return escaped;
}

String json_string(const String &p_text) {
	return "\"" + json_escape(p_text) + "\"";
}

} // namespace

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

String FrameGraph::get_dump_text() const {
	String out;
	out += vformat("frame %dx%d target %dx%d views %d\n",
			frame_size.internal_size.x, frame_size.internal_size.y,
			frame_size.target_size.x, frame_size.target_size.y,
			int(frame_size.view_count));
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
		out += vformat("resource %-24s %-12s %-9s %s%s%s%s\n", record.name,
				resource_kind_name(record.kind), lifetime_name(record.lifetime),
				detail, slot, use, record.exported ? " exported" : "");
	}

	for (const ScheduleEntry &entry : schedule) {
		const PassRecord &pass = passes[entry.pass.index];
		out += vformat("schedule %2d %-20s %-8s %-18s reads %d writes %d%s\n",
				int(entry.order), pass.name, get_pass_kind_name(pass.kind),
				get_stage_anchor_name(pass.anchor), int(pass.reads.size()),
				int(pass.writes.size()), pass.kept ? " kept" : "");
	}

	for (const RemovedPass &removed : removed_passes) {
		const PassRecord *pass = get_pass(removed.pass);
		out += vformat("removed %s: %s\n",
				pass ? pass->name : String("(skipped)"), removed.reason);
	}

	for (const ValidationReport &report : reports) {
		out += vformat("report %s\n", report.message);
	}

	out += vformat("statistics transient %d bytes, compile %d usec\n",
			int(statistics.transient_texture_bytes), int(statistics.compile_usec));

	const Vector<String> reasons = _collect_black_frame_reasons();
	for (const String &reason : reasons) {
		out += vformat("black %s\n", reason);
	}
	return out;
}

String FrameGraph::get_dump_json() const {
	String out = "{\n";
	out += vformat("\"internal_size\": [%d, %d],\n", frame_size.internal_size.x,
			frame_size.internal_size.y);
	out += vformat("\"target_size\": [%d, %d],\n", frame_size.target_size.x,
			frame_size.target_size.y);
	out += vformat("\"views\": %d,\n", int(frame_size.view_count));
	out += vformat("\"scheduled\": %d,\n", int(schedule.size()));
	out += vformat("\"removed\": %d,\n", int(removed_passes.size()));
	out += vformat("\"executed\": %d,\n", int(statistics.executed_passes));
	out += vformat("\"compile_usec\": %d,\n", int(statistics.compile_usec));
	out += vformat("\"transient_bytes\": %d,\n", int(statistics.transient_texture_bytes));

	out += "\"resources\": [\n";
	for (uint32_t index = 0; index < resources.size(); index++) {
		const ResourceRecord &record = resources[index];
		const Vector3i size = record.kind == RESOURCE_TEXTURE &&
						record.lifetime != LIFETIME_EXTERNAL
				? record.texture.resolve_size(frame_size)
				: Vector3i(-1, -1, -1);
		out += vformat("\t{\"name\": %s, \"kind\": %s, \"lifetime\": %s, "
					   "\"size\": [%d, %d, %d], \"first_use\": %d, \"last_use\": %d, "
					   "\"pool\": %d, \"generation\": %d, \"exported\": %s}",
				json_string(record.name), json_string(resource_kind_name(record.kind)),
				json_string(lifetime_name(record.lifetime)), size.x, size.y, size.z,
				record.first_use == UINT32_MAX ? -1 : int(record.first_use),
				record.last_use == UINT32_MAX ? -1 : int(record.last_use),
				record.pool_index == UINT32_MAX ? -1 : int(record.pool_index),
				int(record.generation), record.exported ? "true" : "false");
		out += int(index) + 1 == resources.size() ? "\n" : ",\n";
	}
	out += "],\n";

	out += "\"schedule\": [\n";
	for (uint32_t index = 0; index < schedule.size(); index++) {
		const PassRecord &pass = passes[schedule[index].pass.index];
		out += vformat("\t{\"order\": %d, \"name\": %s, \"kind\": %s, \"anchor\": %s, "
					   "\"reads\": %d, \"writes\": %d, \"kept\": %s}",
				int(schedule[index].order), json_string(pass.name),
				json_string(get_pass_kind_name(pass.kind)),
				json_string(get_stage_anchor_name(pass.anchor)),
				int(pass.reads.size()), int(pass.writes.size()),
				pass.kept ? "true" : "false");
		out += int(index) + 1 == schedule.size() ? "\n" : ",\n";
	}
	out += "],\n";

	out += "\"removed_passes\": [\n";
	for (uint32_t index = 0; index < removed_passes.size(); index++) {
		const RemovedPass &removed = removed_passes[index];
		const PassRecord *pass = get_pass(removed.pass);
		out += vformat("\t{\"name\": %s, \"reason\": %s}",
				json_string(pass ? pass->name : String("")),
				json_string(removed.reason));
		out += int(index) + 1 == removed_passes.size() ? "\n" : ",\n";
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
