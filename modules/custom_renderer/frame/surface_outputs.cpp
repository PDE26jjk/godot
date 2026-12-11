/**************************************************************************/
/*  surface_outputs.cpp                                                       */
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


// Filled by task 5.4 of the frame architecture change.
// See docs/frame_architecture_execution.md for the agreement it follows.

#include "frame/surface_outputs.h"

#include "core/templates/hash_map.h"

void SurfaceOutputs::add(const Chunk &p_chunk) {
	ERR_FAIL_COND(declaring_feature.is_empty());
	if (!String(p_chunk.name).is_valid_ascii_identifier() ||
			!p_chunk.value_type.is_valid_ascii_identifier() || p_chunk.expression.is_empty()) {
		declaration_error = vformat("Feature '%s' registered an invalid surface output '%s'.",
				declaring_feature, p_chunk.name);
		return;
	}
	for (const Registration &entry : registrations) {
		if (entry.feature == declaring_feature && entry.chunk.name == p_chunk.name) {
			declaration_error = vformat("Feature '%s' registered surface output '%s' twice.",
					declaring_feature, p_chunk.name);
			return;
		}
	}
	registrations.push_back({ declaring_feature, p_chunk });
}

bool SurfaceOutputs::select(const Vector<StringName> &p_enabled_features, Vector<Chunk> &r_chunks,
		String &r_error) const {
	r_chunks.clear();
	HashMap<StringName, StringName> producers;
	for (const Registration &entry : registrations) {
		if (!p_enabled_features.has(entry.feature)) {
			continue;
		}
		if (const StringName *other = producers.getptr(entry.chunk.name)) {
			r_error = vformat("Surface output '%s' is enabled from both '%s' and '%s'.",
					entry.chunk.name, *other, entry.feature);
			r_chunks.clear();
			return false;
		}
		producers.insert(entry.chunk.name, entry.feature);
		r_chunks.push_back(entry.chunk);
	}
	return true;
}

bool SurfaceOutputs::assemble_shader(const String &p_source, uint32_t p_color_count,
		const Vector<Chunk> &p_chunks, String &r_source, String &r_error) {
	const String declarations_marker = "// CUSTOM_RENDERER_SURFACE_OUTPUT_DECLARATIONS\n";
	const String writes_marker = "// CUSTOM_RENDERER_SURFACE_OUTPUT_WRITES\n";
	const int declarations_at = p_source.find(declarations_marker);
	const int writes_at = p_source.find(writes_marker);
	if (declarations_at < 0 || declarations_at >= writes_at ||
			declarations_at != p_source.rfind(declarations_marker) || writes_at != p_source.rfind(writes_marker)) {
		r_error = "The surface shader must have one declaration marker followed by one write marker.";
		return false;
	}

	String declarations;
	String writes;
	for (const Chunk &chunk : p_chunks) {
		const String output = "cr_surface_" + String(chunk.name);
		declarations += vformat("layout(location = %d) out %s %s;\n", p_color_count++, chunk.value_type, output);
		if (!chunk.declarations.is_empty()) {
			declarations += chunk.declarations + "\n";
		}
		writes += "\t" + output + " = " + chunk.expression + ";\n";
	}
	// Replace the exact spans so the default variant retains its original text.
	const int after_declarations = declarations_at + declarations_marker.length();
	r_source = p_source.substr(0, declarations_at) + declarations +
			p_source.substr(after_declarations, writes_at - after_declarations) + writes +
			p_source.substr(writes_at + writes_marker.length());
	return true;
}
