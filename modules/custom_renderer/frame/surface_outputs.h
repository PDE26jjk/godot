/**************************************************************************/
/*  surface_outputs.h                                                         */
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


#ifndef SURFACE_OUTPUTS_H
#define SURFACE_OUTPUTS_H

#include "frame/frame_graph_types.h"

class RenderFeatureRegistry;

class SurfaceOutputs {
public:
	struct Chunk {
		StringName name;
		TextureDesc attachment;
		String value_type = "vec4";
		String expression;
		String declarations;
	};

	// A chunk is registered under the declaring feature and the named attachment.
	void add(const Chunk &p_chunk);
	bool select(const Vector<StringName> &p_enabled_features, Vector<Chunk> &r_chunks, String &r_error) const;
	static bool assemble_shader(const String &p_source, uint32_t p_color_count,
			const Vector<Chunk> &p_chunks, String &r_source, String &r_error);

private:
	friend class RenderFeatureRegistry;

	struct Registration {
		StringName feature;
		Chunk chunk;
	};
	Vector<Registration> registrations;
	StringName declaring_feature;
	String declaration_error;
};

#endif // SURFACE_OUTPUTS_H
