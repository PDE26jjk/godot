/**************************************************************************/
/*  frame_graph_validation.cpp                                            */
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

// The scan of what the passes declared. It runs on the ordered pass list, so a
// report can name the pass and the writer by position, and it never touches the
// order itself: a report is information, not a correction.

bool FrameGraph::_pass_declared(PassHandle p_pass, ResourceHandle p_resource) const {
	if (int(p_pass.index) >= passes.size()) {
		return false;
	}
	return _pass_reads(p_pass.index, p_resource) || _pass_writes(p_pass.index, p_resource);
}

bool FrameGraph::_check_declared_access(PassHandle p_pass, ResourceHandle p_resource,
		const char *p_what) {
	const PassRecord *pass = get_pass(p_pass);
	ERR_FAIL_NULL_V(pass, false);
	if (get_resource(p_resource) && _pass_declared(p_pass, p_resource)) {
		return true;
	}
	if (validation_enabled) {
		const ResourceRecord *record = get_resource(p_resource);
		_report(ValidationReport::UNDECLARED_ACCESS, p_pass, p_resource, PassHandle(),
				vformat("%s takes the %s of %s, which it did not declare",
						pass->name, p_what,
						record ? String(record->name) : String("an unknown resource")));
	}
	return false;
}

bool FrameGraph::_validate_static() {
	// An indirect consumer that names no counter cannot know how many items it has to
	// draw or dispatch, so this is reported before the per-resource scan.
	for (uint32_t order = 0; order < pass_order.size(); order++) {
		const PassRecord &pass = passes[pass_order[order].index];
		for (const StringName &binding : pass.missing_optional_bindings) {
			_report(ValidationReport::OPTIONAL_WITHOUT_DEFAULT, pass_order[order],
					ResourceHandle(), PassHandle(),
					vformat("%s reads optional shading binding '%s' with no producer or usable default.",
							pass.name, binding));
		}
		if (pass.indirect_without_counter) {
			_report(ValidationReport::INDIRECT_WITHOUT_COUNTER, pass_order[order],
					ResourceHandle(), PassHandle(),
					vformat("%s draws or dispatches indirectly without naming a counter",
							pass.name));
		}
		// A pass that survived the removal and records nothing runs and does nothing,
		// which is never what a feature meant to declare.
		if (!pass.record && is_pass_live(pass_order[order])) {
			_report(ValidationReport::PASS_WITHOUT_RECORD, pass_order[order],
					ResourceHandle(), PassHandle(),
					vformat("%s is in the schedule but attaches no record callback", pass.name));
		}
		// A pass written against another convention writes values the passes that assume
		// the frame's cannot read, so the mismatch is reported rather than rendered.
		if (pass.assumes_conventions && !(pass.assumed_conventions == FrameConventions::get())) {
			const Vector<String> differences =
					FrameConventions::get().describe_differences(pass.assumed_conventions);
			_report(ValidationReport::CONVENTION_MISMATCH, pass_order[order],
					ResourceHandle(), PassHandle(),
					vformat("%s assumes other frame conventions: %s", pass.name,
							differences.is_empty() ? String("-") : String(", ").join(differences)));
		}
		if (pass.kind == PASS_RAYTRACE && pass.trace_structure.is_valid() &&
				pass.trace_instance_mask > 0xff && is_pass_live(pass_order[order])) {
			_report(ValidationReport::TRACE_INVALID_MASK, pass_order[order], pass.trace_structure, {},
					vformat("%s needs an explicit eight-bit instance mask", pass.name));
		}
		// A traced pass with no structure has nothing to trace.
		if (pass.kind == PASS_RAYTRACE && !pass.trace_structure.is_valid() &&
				is_pass_live(pass_order[order])) {
			_report(ValidationReport::TRACE_WITHOUT_STRUCTURE, pass_order[order],
					ResourceHandle(), PassHandle(),
					vformat("%s traces without naming a structure", pass.name));
		}
	}

	for (uint32_t resource_index = 0; resource_index < resources.size(); resource_index++) {
		const ResourceRecord &record = resources[resource_index];
		ResourceHandle handle;
		handle.index = resource_index;
		handle.kind = uint32_t(record.kind);
		handle.call = stand_in_number;

		int first_writer = -1;
		int second_writer = -1;
		for (uint32_t order = 0; order < pass_order.size(); order++) {
			if (!_pass_writes(pass_order[order].index, handle)) {
				continue;
			}
			if (first_writer < 0) {
				first_writer = int(order);
			} else if (second_writer < 0) {
				second_writer = int(order);
			}
		}

		if (second_writer >= 0 && !record.snapshotted) {
			// A resource that a pass asked to snapshot is one that is meant to be
			// overwritten: the reader took a copy of the earlier value on purpose.
			_report(ValidationReport::MULTIPLE_WRITERS, pass_order[second_writer], handle,
					pass_order[first_writer],
					vformat("%s is written by %s and by %s",
							record.name,
							passes[pass_order[first_writer].index].name,
							passes[pass_order[second_writer].index].name));
		}

		for (uint32_t order = 0; order < pass_order.size(); order++) {
			const PassRecord &reader = passes[pass_order[order].index];
			for (const PassAccess &access : reader.reads) {
				if (!(access.resource == handle)) {
					continue;
				}
				if (!access.history && record.lifetime == LIFETIME_HISTORY) {
					// A plain read of a history resource does not say which frame it
					// wants. Reporting it here is the only chance: the record-time
					// refusal of get_texture_rid() cannot be turned into a report
					// without a device.
					_report(ValidationReport::HISTORY_READ_WITHOUT_FRAME, pass_order[order], handle,
							PassHandle(),
							vformat("%s reads the history %s without naming a frame",
									reader.name, record.name));
					break;
				}
				if (access.history && access.frames_back > 0) {
					// A history read names a past frame, so it is not ordered against the
					// write this call makes. Frame zero is the frame this call writes, so
					// that read is an ordinary read and has to see its writer.
					break;
				}
				if (first_writer < 0) {
					// An external resource needs no writer in this frame, and an optional
					// read binds a neutral default when no producer exists, so neither is
					// a mistake. A plain read of a transient is.
					if (!access.optional && record.lifetime == LIFETIME_TRANSIENT) {
						_report(ValidationReport::READ_WITHOUT_WRITER, pass_order[order], handle,
								PassHandle(),
								vformat("%s reads %s, which no pass writes",
										reader.name, record.name));
					}
				} else if (first_writer > int(order)) {
					_report(ValidationReport::READ_OF_LATER_WRITER, pass_order[order], handle,
							pass_order[first_writer],
							vformat("%s reads %s before %s writes it",
									reader.name, record.name,
									passes[pass_order[first_writer].index].name));
				}
				break;
			}
		}
	}
	return reports.is_empty();
}
