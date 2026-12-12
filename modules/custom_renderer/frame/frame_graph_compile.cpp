/**************************************************************************/
/*  frame_graph_compile.cpp                                               */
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

#include "core/os/os.h"

// The compilation of one call: it puts the authored passes in order, drops the
// ones whose results reach nothing, gives every transient its lifetime and
// assigns the pooled resources. It never lets a declaration change the order.

namespace {

// Walks the unemitted passes of one anchor and returns the slots that lie on a
// dependency cycle. A pass that only waits behind the cycle is not part of it, so
// the report does not blame it.
void collect_cycle(const LocalVector<FrameGraph::PassRecord> &p_passes,
		Span<uint32_t> p_group, Span<uint8_t> p_emitted,
		Vector<int> &r_cycle) {
	int start = -1;
	for (int slot = 0; slot < int(p_group.size()); slot++) {
		if (!p_emitted[slot]) {
			start = slot;
			break;
		}
	}
	if (start < 0) {
		return;
	}

	Vector<int> path;
	Vector<int> position;
	position.resize(p_group.size());
	position.fill(-1);

	int current = start;
	while (true) {
		if (position[current] >= 0) {
			for (int index = position[current]; index < int(path.size()); index++) {
				r_cycle.push_back(path[index]);
			}
			return;
		}
		position.write[current] = int(path.size());
		path.push_back(current);

		int next = -1;
		for (const PassHandle &dependency : p_passes[p_group[current]].dependencies) {
			if (p_passes[dependency.index].anchor != p_passes[p_group[current]].anchor) {
				continue;
			}
			const int dependency_slot = p_group.find(dependency.index);
			if (dependency_slot >= 0 && !p_emitted[dependency_slot]) {
				next = dependency_slot;
				break;
			}
		}
		if (next < 0) {
			// This pass waits for nothing inside the anchor, so it is not on a cycle.
			return;
		}
		current = next;
	}
}

} // namespace

// Records the copy the compilation inserted for a snapshot read. The pass record
// carries the two handles, so the callback needs no state of its own and survives
// any relocation of the records.
static void record_snapshot_copy(FrameGraph::PassContext &p_context, void *) {
	const FrameGraph::PassRecord *pass = p_context.graph->get_pass(p_context.pass);
	ERR_FAIL_NULL(pass);
	const FrameGraph::ResourceRecord *source = p_context.graph->get_resource(pass->copy_source);
	ERR_FAIL_NULL(source);
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	if (source->kind == RESOURCE_WORK_LIST) {
		// A work list is a storage buffer, but its handle is a work list handle and the
		// buffer getter would refuse it.
		const RID from = p_context.work_list(pass->copy_source);
		const RID to = p_context.work_list(pass->copy_target);
		if (!from.is_valid() || !to.is_valid() || rd->buffer_copy(from, to, 0, 0, source->work_list.capacity * source->work_list.element_size) != OK) {
			p_context.error = "Snapshot buffer copy failed.";
		}
		return;
	}
	if (source->kind == RESOURCE_BUFFER) {
		const RID from = p_context.buffer(pass->copy_source);
		const RID to = p_context.buffer(pass->copy_target);
		if (!from.is_valid() || !to.is_valid() || rd->buffer_copy(from, to, 0, 0, p_context.graph->get_buffer_size(pass->copy_source)) != OK) {
			p_context.error = "Snapshot buffer copy failed.";
		}
		return;
	}

	const RID from = p_context.texture(pass->copy_source);
	const RID to = p_context.texture(pass->copy_target);
	if (!from.is_valid() || !to.is_valid()) {
		p_context.error = "Snapshot texture unavailable.";
		return;
	}
	const RD::TextureFormat format = rd->texture_get_format(from);
	Vector3i extent(format.width, format.height, format.depth);
	for (uint32_t mip = 0; mip < format.mipmaps; mip++) {
		for (uint32_t layer = 0; layer < format.array_layers; layer++) {
			const Error error = rd->texture_copy(from, to, Vector3(), Vector3(), extent, mip, mip, layer, layer);
			if (error != OK) {
				p_context.error = "Snapshot texture copy failed.";
				return;
			}
		}
		extent = (extent / 2).max(Vector3i(1, 1, 1));
	}
}

bool FrameGraph::_insert_snapshot_copies(String &r_error) {
	if (snapshots_expanded) {
		return true;
	}
	snapshots_expanded = true;
	const Span<PassHandle> authored_order = pass_order.span();
	for (uint32_t pos = 0; pos < authored_order.size(); pos++) {
		const uint32_t index = authored_order[pos].index;
		if (passes[index].snapshots.is_empty()) {
			continue;
		}
		const Vector<ResourceHandle> requests = passes[index].snapshots;
		passes[index].snapshots.clear();
		for (const ResourceHandle &handle : requests) {
			// A copy is needed only when a pass of a later anchor, or a later pass of
			// this anchor, writes the resource; otherwise nothing can change between
			// here and the read.
			bool overwritten = false;
			for (uint32_t later = pos + 1; later < authored_order.size(); later++) {
				if (_pass_writes(authored_order[later].index, handle)) {
					overwritten = true;
					break;
				}
			}
			if (!overwritten) {
				PassAccess access;
				access.resource = handle;
				passes[index].reads.push_back(access);
				continue;
			}

			const ResourceRecord *source = get_resource(handle);
			ERR_CONTINUE_MSG(source == nullptr, "read_snapshot: the handle does not resolve.");
			// The descriptions are copied out before anything is added: appending a
			// resource can reallocate the vector this pointer belongs to.
			const ResourceKind source_kind = source->kind;
			const String source_name = source->name;
			TextureDesc texture_desc = source->texture;
			const BufferDesc buffer_desc = source->buffer;
			if (source->lifetime == LIFETIME_EXTERNAL && source_kind == RESOURCE_TEXTURE) {
				RenderingDevice *rd = RD::get_singleton();
				if (!rd || !source->external_rid.is_valid()) {
					r_error = vformat("Snapshot %s needs a resolved external texture.", source_name);
					return false;
				}
				const RD::TextureFormat format = rd->texture_get_format(source->external_rid);
				if (format.samples != RD::TEXTURE_SAMPLES_1) {
					r_error = vformat("Resolve multisampled texture %s before taking a snapshot.", source_name);
					return false;
				}
				texture_desc.type = format.texture_type;
				texture_desc.format = format.format;
				texture_desc.size_mode = TEXTURE_SIZE_EXPLICIT;
				texture_desc.size = Vector2i(format.width, format.height);
				texture_desc.depth = format.depth;
				texture_desc.mipmaps = format.mipmaps;
				texture_desc.array_layers = format.array_layers;
				texture_desc.usage_bits = format.usage_bits;
			}
			if (source_kind == RESOURCE_BUFFER && !buffer_desc.size) {
				r_error = vformat("Snapshot %s needs an explicit byte size.", source_name);
				return false;
			}
			const WorkListDesc work_list_desc = source->work_list;

			if (source_kind == RESOURCE_TEXTURE &&
					!(texture_desc.usage_bits & RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT)) {
				// The device refuses to copy a texture that never said it could be read
				// back, so the mistake is reported where it is made.
				r_error = vformat("%s is snapshotted but is not created with CAN_COPY_FROM", source_name);
				_report(ValidationReport::SNAPSHOT_SOURCE_NOT_COPYABLE, authored_order[pos], handle, PassHandle(), r_error);
				return false;
			}

			const String copy_name = vformat("%s snapshot", source_name);
			ResourceHandle target;
			if (source_kind == RESOURCE_TEXTURE) {
				// The device wants both ends to state that a copy is allowed.
				texture_desc.usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
				target = create_texture(copy_name, texture_desc);
			} else if (source_kind == RESOURCE_WORK_LIST) {
				target = create_work_list(copy_name, work_list_desc);
			} else if (source_kind == RESOURCE_BUFFER) {
				target = create_buffer(copy_name, buffer_desc);
			} else {
				r_error = "read_snapshot: only a texture or a buffer is copied.";
				return false;
			}
			resources[handle.index].snapshotted = true;

			PassRecord copy;
			copy.name = vformat("%s snapshot", passes[index].name);
			copy.kind = PASS_COPY;
			copy.feature = passes[index].feature;
			if (should_dump()) {
				Dictionary details;
				details["snapshot_of"] = source_name;
				details["version_before"] = String(passes[index].name);
				for (uint32_t later = pos + 1; later < authored_order.size(); ++later) {
					if (_pass_writes(authored_order[later].index, handle)) {
						details["overwritten_by"] = String(passes[authored_order[later].index].name);
						break;
					}
				}
				copy.diagnostics = details;
			}
			copy.anchor = passes[index].anchor;
			copy.insertion_index = passes[index].insertion_index;
			// The copy stands where the reader stands, so it inherits the reader's
			// constraints and needs no edge of its own.
			copy.dependencies = passes[index].dependencies;
			copy.copy_source = handle;
			copy.copy_target = target;
			copy.record = record_snapshot_copy;
			// The copy has to declare what it does like any other pass, or the removal
			// takes it for a pass nobody reads.
			PassAccess copy_read;
			copy_read.resource = handle;
			copy.reads.push_back(copy_read);
			PassAccess copy_write;
			copy_write.resource = target;
			copy.writes.push_back(copy_write);

			PassHandle copy_handle;
			copy_handle.index = uint32_t(passes.size());
			passes.push_back(std::move(copy));
			passes[index].dependencies.push_back(copy_handle);
			PassAccess read_copy;
			read_copy.resource = target;
			read_copy.snapshot_source = handle;
			passes[index].reads.push_back(read_copy);
		}
	}
	return true;
}

bool FrameGraph::_pass_reads(uint32_t p_pass, ResourceHandle p_resource) const {
	if (int(p_pass) >= passes.size()) {
		return false;
	}
	for (const PassAccess &access : passes[p_pass].reads) {
		if (access.resource == p_resource) {
			return true;
		}
	}
	return false;
}

bool FrameGraph::_pass_writes(uint32_t p_pass, ResourceHandle p_resource) const {
	if (int(p_pass) >= passes.size()) {
		return false;
	}
	for (const PassAccess &access : passes[p_pass].writes) {
		if (access.resource == p_resource) {
			return true;
		}
	}
	return false;
}

void FrameGraph::_report(ValidationReport::Kind p_kind, PassHandle p_pass,
		ResourceHandle p_resource, PassHandle p_other, const String &p_message) {
	ValidationReport report;
	report.kind = p_kind;
	report.pass = p_pass;
	report.resource = p_resource;
	report.other = p_other;
	report.message = p_message;
	reports.push_back(report);
}

bool FrameGraph::_validate_edges(String &r_error) const {
	for (uint32_t index = 0; index < passes.size(); index++) {
		const PassRecord &pass = passes[index];
		for (const PassHandle &dependency : pass.dependencies) {
			if (!dependency.is_valid() || int(dependency.index) >= passes.size()) {
				r_error = vformat("pass %s names a dependency that does not exist", pass.name);
				return false;
			}
			const PassRecord &other = passes[dependency.index];
			if (int(other.anchor) > int(pass.anchor)) {
				// The anchor chain already puts the later pass after this one, so the
				// edge closes a cycle instead of reordering anything.
				r_error = vformat(
						"pass %s at %s names %s at %s as a dependency, but that anchor is later",
						pass.name, get_stage_anchor_name(pass.anchor),
						other.name, get_stage_anchor_name(other.anchor));
				return false;
			}
		}
	}
	return true;
}

bool FrameGraph::_order_passes(String &r_error) {
	for (LocalVector<uint32_t> &group : passes_by_anchor) {
		group.clear();
	}
	for (uint32_t index = 0; index < passes.size(); index++) {
		if (!passes[index].copy_source.is_valid()) {
			passes_by_anchor[passes[index].anchor].push_back(index);
		}
	}

	for (int anchor = 0; anchor < ANCHOR_COUNT; anchor++) {
		const LocalVector<uint32_t> &group = passes_by_anchor[anchor];
		if (group.is_empty()) {
			continue;
		}
		// Most anchors have one pass or already satisfy all same-anchor edges.
		bool in_order = true;
		for (uint32_t index : group) {
			for (PassHandle dependency : passes[index].dependencies) {
				if (passes[dependency.index].anchor == StageAnchor(anchor) && !passes[dependency.index].copy_source.is_valid() &&
						dependency.index >= index) {
					in_order = false;
					break;
				}
			}
		}
		if (in_order) {
			for (uint32_t index : group) {
				pass_order.push_back(PassHandle{ index });
			}
			continue;
		}
		LocalVector<uint8_t> &emitted = pass_flags;
		emitted.resize(group.size());
		for (uint8_t &flag : emitted) {
			flag = 0;
		}
		uint32_t remaining = uint32_t(group.size());

		while (remaining > 0) {
			int picked = -1;
			// The group is in insertion order, so the first pass that is ready is
			// also the one that was added first, which is the tie-break.
			for (int slot = 0; slot < int(group.size()); slot++) {
				if (emitted[slot]) {
					continue;
				}
				bool ready = true;
				for (const PassHandle &dependency : passes[group[slot]].dependencies) {
					if (passes[dependency.index].copy_source.is_valid() || passes[dependency.index].anchor != StageAnchor(anchor)) {
						// An earlier anchor is already emitted as a whole.
						continue;
					}
					const int dependency_slot = group.find(dependency.index);
					if (dependency_slot < 0 || !emitted[dependency_slot]) {
						ready = false;
						break;
					}
				}
				if (ready) {
					picked = slot;
					break;
				}
			}

			if (picked < 0) {
				Vector<int> cycle;
				collect_cycle(passes, group, emitted, cycle);
				if (cycle.is_empty()) {
					for (int slot = 0; slot < int(group.size()); slot++) {
						if (!emitted[slot]) {
							cycle.push_back(slot);
						}
					}
				}
				String names;
				for (const int slot : cycle) {
					if (!names.is_empty()) {
						names += ", ";
					}
					names += passes[group[slot]].name;
				}
				r_error = vformat("the passes %s at %s depend on each other in a cycle",
						names, get_stage_anchor_name(StageAnchor(anchor)));
				return false;
			}

			emitted[picked] = 1;
			PassHandle handle;
			handle.index = group[picked];
			pass_order.push_back(handle);
			remaining--;
		}
	}
	return true;
}

void FrameGraph::_cull_passes() {
	LocalVector<uint8_t> &live = pass_flags;
	live.resize(pass_order.size());

	// One reverse sweep is exact: the order is total and every edge points forward
	// in it, so a reader that decides the fate of a writer always comes later.
	for (int index = int(pass_order.size()) - 1; index >= 0; index--) {
		const PassRecord &pass = passes[pass_order[index].index];
		bool keep_pass = pass.kind == PASS_UNSAFE || pass.kept;
		if (!keep_pass) {
			for (const PassAccess &write : pass.writes) {
				const ResourceRecord *record = get_resource(write.resource);
				if (!record) {
					continue;
				}
				if (record->lifetime != LIFETIME_TRANSIENT || record->exported) {
					keep_pass = true;
					break;
				}
				for (int reader = index + 1; reader < int(pass_order.size()); reader++) {
					if (!live[reader]) {
						continue;
					}
					const PassRecord &consumer = passes[pass_order[reader].index];
					// A load preserves pixels not covered by the next raster draw.
					if (_pass_reads(pass_order[reader].index, write.resource) ||
							(consumer.draw_flags == RD::DRAW_DEFAULT_ALL && consumer.attachments.has(write.resource))) {
						keep_pass = true;
						break;
					}
				}
				if (keep_pass) {
					break;
				}
			}
		}
		live[index] = keep_pass ? 1 : 0;
	}

	for (uint32_t index = 0; index < pass_order.size(); index++) {
		if (live[index]) {
			ScheduleEntry entry;
			entry.pass = pass_order[index];
			entry.order = uint32_t(schedule.size());
			schedule.push_back(entry);
		} else {
			RemovedPass removed;
			removed.pass = pass_order[index];
			removed.reason = "nothing reads what it writes";
			removed_passes.push_back(removed);
		}
	}
}

void FrameGraph::_merge_color_passes() {
	// Merge only explicitly compatible passes. Never cross a hook, perform a
	// mid-group clear or turn a sampled read into a framebuffer feedback loop.
	for (const ScheduleEntry &entry : schedule) {
		PassRecord &pass = passes[entry.pass.index];
		pass.subpass = 0;
		pass.subpass_count = 1;
	}
	for (uint32_t i = 0; i < schedule.size();) {
		PassRecord &first = passes[schedule[i].pass.index];
		if (!first.merge_colors || !first.record || first.attachments.is_empty()) {
			++i;
			continue;
		}
		uint32_t end = i;
		while (end < schedule.size()) {
			const PassRecord &pass = passes[schedule[end].pass.index];
			if (!pass.merge_colors || !pass.record || pass.anchor != first.anchor ||
					pass.attachments != first.attachments || (end > i && (pass.draw_flags != RD::DRAW_DEFAULT_ALL || schedule[end].alias_barrier))) {
				break;
			}
			bool compatible = pass.writes.size() == uint32_t(first.attachments.size());
			for (ResourceHandle attachment : first.attachments) {
				const ResourceRecord *resource = get_resource(attachment);
				compatible &= resource && resource->kind == RESOURCE_TEXTURE &&
						resource->lifetime == LIFETIME_TRANSIENT && (resource->texture.usage_bits & RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT) &&
						_pass_writes(schedule[end].pass.index, attachment) && !_pass_reads(schedule[end].pass.index, attachment);
			}
			if (!compatible) {
				break;
			}
			++end;
		}
		for (uint32_t j = i; j < end; ++j) {
			PassRecord &pass = passes[schedule[j].pass.index];
			pass.subpass = j - i;
			pass.subpass_count = end - i;
		}
		i = MAX(end, i + 1);
	}
}

void FrameGraph::_assign_lifetimes() {
	for (uint32_t order = 0; order < schedule.size(); order++) {
		const PassRecord &pass = passes[schedule[order].pass.index];
		for (const PassAccess &read : pass.reads) {
			if (read.resource.index >= resources.size()) {
				continue;
			}
			ResourceRecord &record = resources[read.resource.index];
			record.first_use = MIN(record.first_use, order);
			record.last_use = record.exported ? uint32_t(schedule.size()) : MAX(record.last_use, order);
		}
		for (const PassAccess &write : pass.writes) {
			if (write.resource.index >= resources.size()) {
				continue;
			}
			ResourceRecord &record = resources[write.resource.index];
			record.first_use = MIN(record.first_use, order);
			record.last_use = record.exported ? uint32_t(schedule.size()) : MAX(record.last_use, order);
		}
	}
}

bool FrameGraph::PoolEntry::matches_static(const ResourceRecord &p_record) const {
	if (kind != p_record.kind) {
		return false;
	}
	if (kind == RESOURCE_TEXTURE) {
		return texture_type == p_record.texture.type &&
				format == p_record.texture.format &&
				usage_bits == p_record.texture.usage_bits &&
				mipmaps == p_record.texture.mipmaps &&
				array_layers == p_record.texture.array_layers &&
				depth == p_record.texture.depth;
	}
	if (kind == RESOURCE_WORK_LIST) {
		return buffer_size == p_record.work_list.element_size * p_record.work_list.capacity &&
				buffer_usage == uint32_t(RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	}
	if (kind == RESOURCE_BUFFER) {
		return buffer_size == p_record.buffer.size &&
				buffer_usage == p_record.buffer.usage;
	}
	return false;
}

void FrameGraph::_fill_pool_entry(PoolEntry &r_entry, const ResourceRecord &p_record, const Vector3i &p_size) {
	r_entry.kind = p_record.kind;
	if (p_record.kind == RESOURCE_TEXTURE) {
		r_entry.texture_type = p_record.texture.type;
		r_entry.format = p_record.texture.format;
		r_entry.usage_bits = p_record.texture.usage_bits;
		r_entry.mipmaps = p_record.texture.mipmaps;
		r_entry.array_layers = p_record.texture.array_layers;
		r_entry.depth = p_record.texture.depth;
	} else if (p_record.kind == RESOURCE_WORK_LIST) {
		r_entry.buffer_size = p_record.work_list.element_size * p_record.work_list.capacity;
		r_entry.buffer_usage = uint32_t(RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	} else {
		r_entry.buffer_size = p_record.buffer.size;
		r_entry.buffer_usage = p_record.buffer.usage;
	}
	r_entry.resolved_size = p_size;
	r_entry.owner = p_record.name;
	// A slot that is taken over serves a description no cache has seen under this
	// identity: the RID of the old one is freed and the next one is created from
	// scratch, so the generation starts at one instead of advancing.
	r_entry.generation = 1;
	r_entry.rid = RID();
	r_entry.in_use = false;
	r_entry.last_use = 0;
}

void FrameGraph::_assign_pool() {
	if (statistics.transients == 0) {
		return;
	}
	for (uint32_t order = 0; order < schedule.size(); order++) {
		for (uint32_t entry = 0; entry < pool.size(); entry++) {
			if (pool[entry].in_use && pool[entry].last_use < order) {
				pool.write[entry].in_use = false;
			}
		}

		const PassRecord &pass = passes[schedule[order].pass.index];
		for (const PassAccess &write : pass.writes) {
			if (write.resource.index >= resources.size()) {
				continue;
			}
			ResourceRecord &record = resources[write.resource.index];
			if (record.lifetime != LIFETIME_TRANSIENT || record.kind == RESOURCE_LIST || record.pool_index != UINT32_MAX) {
				continue;
			}

			// The size is resolved from the description of this call. That is the only
			// description whose callback is known to be alive, and it is the size the
			// frame really renders into.
			const Vector3i resolved = record.kind == RESOURCE_TEXTURE
					? record.texture.resolve_size(frame_size)
					: Vector3i();

			int reuse = -1;
			int stale = -1;
			for (uint32_t entry = 0; entry < pool.size(); entry++) {
				if (pool[entry].in_use || !pool[entry].matches_static(record)) {
					// A slot another resource of this call already holds cannot be taken,
					// whatever its size: its RID is in use right now.
					continue;
				}
				if (pool[entry].resolved_size != resolved) {
					// The frame moved the size of this description, so the RID of the
					// old target can never serve it again. A resize lands here.
					if (stale < 0 && !pool[entry].assigned_this_compile) {
						stale = int(entry);
					}
					continue;
				}
				reuse = int(entry);
				break;
			}

			// Use a distinct native buffer at offset zero of a larger allocation.
			// Prefer exact matches. Never place a buffer over a live or exported range.
			if (alias_storage && reuse < 0 && record.kind == RESOURCE_BUFFER &&
					record.buffer.usage.is_empty() && record.buffer.size && RD::get_singleton()) {
				for (uint32_t j = 0; j < pool.size(); ++j) {
					PoolEntry &slot = pool.write[j];
					if (slot.in_use || !slot.assigned_this_compile || slot.kind != RESOURCE_BUFFER ||
							!slot.buffer_usage.is_empty() || slot.buffer_size <= record.buffer.size ||
							(slot.placed_size && slot.placed_size != record.buffer.size)) {
						continue;
					}
					if (!slot.placed_buffer.is_valid()) {
						const RID owner = _acquire_pool_rid(slot);
						if (owner.is_null()) {
							continue;
						}
						slot.placed_buffer = RD::get_singleton()->storage_buffer_create_placed(owner, record.buffer.size);
						if (slot.placed_buffer.is_null()) {
							continue;
						}
						slot.placed_size = record.buffer.size;
						_name_resource(record.name, slot.placed_buffer);
					}
					record.placed = true;
					reuse = int(j);
					break;
				}
			}
			if (reuse < 0 && stale >= 0) {
				// The slot is taken over in place. Removing it from the vector would
				// shift every later index, and the resources this compilation already
				// assigned would point at the entry of another one: two transients of
				// one frame would end up sharing a texture.
				PoolEntry &slot = pool.write[stale];
				RenderingDevice *rd = RD::get_singleton();
				if (rd && slot.rid.is_valid()) {
					rd->free_rid(slot.rid);
				}
				slot.rid = RID();
				_fill_pool_entry(slot, record, resolved);
				reuse = stale;
			} else if (reuse < 0) {
				PoolEntry entry;
				_fill_pool_entry(entry, record, resolved);
				pool.push_back(entry);
				reuse = int(pool.size()) - 1;
			} else if (pool[reuse].owner != record.name) {
				// The slot changes hands, so a cache keyed by (RID, generation) has to
				// see a different generation. The same resource keeping the same slot
				// across a call does not advance it, which is what lets the cache hit.
				pool.write[reuse].generation++;
				pool.write[reuse].owner = record.name;
			}

			pool.write[reuse].assigned_this_compile = true;
			pool.write[reuse].in_use = true;
			pool.write[reuse].last_use = record.last_use;
			record.pool_index = uint32_t(reuse);
			record.generation = pool[reuse].generation;
		}
	}
	// The first owner also needs a handover from the last frame's alias.
	for (const ResourceRecord &record : resources) {
		if (record.pool_index != UINT32_MAX && pool[record.pool_index].placed_buffer.is_valid()) {
			schedule[record.first_use].alias_barrier = true;
		}
	}
}

RID FrameGraph::_acquire_pool_rid(PoolEntry &r_entry) {
	if (r_entry.rid.is_valid()) {
		return r_entry.rid;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());

	if (r_entry.kind == RESOURCE_TEXTURE) {
		RD::TextureFormat format_desc;
		format_desc.format = r_entry.format;
		format_desc.width = uint32_t(r_entry.resolved_size.x);
		format_desc.height = uint32_t(r_entry.resolved_size.y);
		format_desc.texture_type = r_entry.texture_type;
		format_desc.usage_bits = r_entry.usage_bits;
		format_desc.mipmaps = r_entry.mipmaps;
		format_desc.array_layers = r_entry.array_layers;
		format_desc.depth = r_entry.texture_type == RD::TEXTURE_TYPE_3D
				? uint32_t(r_entry.resolved_size.z)
				: MAX(r_entry.depth, 1u);
		r_entry.rid = rd->texture_create(format_desc, RD::TextureView());
	} else if (r_entry.kind == RESOURCE_BUFFER || r_entry.kind == RESOURCE_WORK_LIST) {
		ERR_FAIL_COND_V(r_entry.buffer_size == 0, RID());
		// A work list is the storage of its items plus the usage that lets a consumer
		// dispatch from the counter; the pool keeps both, so one branch serves the two.
		r_entry.rid = rd->storage_buffer_create(
				r_entry.buffer_size, Span<uint8_t>(), r_entry.buffer_usage);
	}
	_name_resource(r_entry.owner, r_entry.rid);
	return r_entry.rid;
}

void FrameGraph::_name_resource(const String &p_name, RID p_rid) const {
	if (!p_rid.is_valid() || !frame_graph_dump_enabled()) {
		return;
	}
	// The name carries the number the dump prints, so a RenderDoc capture of the same
	// frame can be matched line by line.
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		rd->set_resource_name(p_rid, vformat("cr %s rid %016x", p_name, p_rid.get_id()));
	}
}

void FrameGraph::_assign_queues() {
	// An explicit async request can overlap only the adjacent, independent
	// raster pass. Honor logical, external and pooled aliases before asking RD.
	for (uint32_t i = 0; i + 1 < schedule.size(); ++i) {
		ScheduleEntry &entry = schedule[i];
		const PassRecord &compute = passes[entry.pass.index];
		if (compute.kind != PASS_ASYNC_COMPUTE || !compute.record) {
			continue;
		}
		const PassRecord &raster = passes[schedule[i + 1].pass.index];
		if (schedule[i + 1].alias_barrier || raster.kind != PASS_RASTER || !raster.record || raster.subpass_count != 1 ||
				raster.anchor == ANCHOR_PRESENT || raster.dependencies.has(entry.pass)) {
			continue;
		}
		auto conflicts = [&](const LocalVector<PassAccess> &a, const LocalVector<PassAccess> &b) {
			for (const auto &left : a) {
				const auto &x = resources[left.resource.index];
				for (const auto &right : b) {
					const auto &y = resources[right.resource.index];
					if (left.resource == right.resource ||
							(x.pool_index != UINT32_MAX && x.pool_index == y.pool_index) ||
							(x.external_rid.is_valid() && x.external_rid == y.external_rid) ||
							(x.history_owner && x.history_owner == y.history_owner && x.name == y.name)) {
						return true;
					}
				}
			}
			return false;
		};
		entry.overlap_next = !conflicts(compute.writes, raster.reads) &&
				!conflicts(compute.writes, raster.writes) && !conflicts(compute.reads, raster.writes);
	}
}

bool FrameGraph::compile(String &r_error) {
	ERR_FAIL_COND_V_MSG(!frame_open, false, "compile: the call is not open.");

	const uint64_t started_usec = OS::get_singleton() ? OS::get_singleton()->get_ticks_usec() : 0;
	// The other half of the budget: what the features spent declaring the call.
	statistics.declare_usec = started_usec > declare_started_usec
			? started_usec - declare_started_usec
			: 0;
	const bool recompiling = compiled || !schedule.is_empty();
	schedule.clear();
	pass_order.clear();
	removed_passes.clear();
	reports.clear();
	compiled = false;
	// The pool is not cleared: its RIDs are the reason a warm frame allocates
	// nothing, and a cache keyed by (RID, generation) only hits because they stay.
	for (uint32_t index = 0; index < pool.size(); index++) {
		pool.write[index].in_use = false;
		pool.write[index].assigned_this_compile = false;
	}
	// Fresh records start with empty lifetimes. Only a repeated compilation
	// of the same call needs to discard assignments.
	if (recompiling) {
		for (ResourceRecord &resource : resources) {
			resource.first_use = UINT32_MAX;
			resource.last_use = 0;
			resource.pool_index = UINT32_MAX;
			resource.placed = false;
			resource.generation = 0;
		}
	}

	if (!_validate_edges(r_error)) {
		ValidationReport report;
		report.kind = ValidationReport::EDGE_TO_LATER_ANCHOR;
		report.message = r_error;
		reports.push_back(report);
		return false;
	}
	if (!_order_passes(r_error)) {
		ValidationReport report;
		report.kind = ValidationReport::DEPENDENCY_CYCLE;
		report.message = r_error;
		reports.push_back(report);
		return false;
	}

	if (!declaration_error.is_empty()) {
		r_error = declaration_error;
		return false;
	}
	if (has_snapshots && !_insert_snapshot_copies(r_error)) {
		declaration_error = r_error;
		return false;
	}
	// Expand derived copies at their reader in the already sorted schedule.
	if (pass_order.size() != passes.size()) {
		LocalVector<PassHandle> expanded;
		for (const PassHandle reader : pass_order) {
			for (const PassHandle dep : passes[reader.index].dependencies) {
				if (passes[dep.index].copy_source.is_valid()) {
					expanded.push_back(dep);
				}
			}
			expanded.push_back(reader);
		}
		pass_order = std::move(expanded);
	}
	_cull_passes();
	// The scan runs after the removal so that it can tell a pass that will run from
	// one the compilation dropped.
	if (validation_enabled) {
		_validate_static();
	}
	_assign_lifetimes();
	_assign_pool();
	if (merge_requested) {
		_merge_color_passes();
	}
	_assign_queues();

	for (const RemovedPass &skipped : skipped_passes) {
		removed_passes.push_back(skipped);
	}

	compiled = true;
	statistics.passes = uint32_t(schedule.size());
	statistics.removed_passes = uint32_t(removed_passes.size());
	statistics.compile_usec = OS::get_singleton() ? OS::get_singleton()->get_ticks_usec() - started_usec : 0;
	return true;
}

bool FrameGraph::is_pass_live(PassHandle p_handle) const {
	for (const ScheduleEntry &entry : schedule) {
		if (entry.pass == p_handle) {
			return true;
		}
	}
	return false;
}
