/**************************************************************************/
/*  batching_feasibility_spike.h                                          */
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
/* The above copyright notice and this permission notice shall be        */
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

#ifndef BATCHING_FEASIBILITY_SPIKE_H
#define BATCHING_FEASIBILITY_SPIKE_H

#include <cstdint>

#include "core/templates/rid.h"
#include "core/templates/vector.h"
#include "core/variant/dictionary.h"

class BatchingFeasibilitySpike {
public:
	enum SubmissionMode {
		SUBMISSION_GROUPED_MULTI_DRAW,
		SUBMISSION_ONE_INDIRECT_PER_COMMAND,
	};

	struct Capabilities {
		bool multi_draw_indirect = false;
		bool draw_indirect_first_instance = false;

		SubmissionMode get_submission_mode() const {
			return multi_draw_indirect && draw_indirect_first_instance
					? SUBMISSION_GROUPED_MULTI_DRAW
					: SUBMISSION_ONE_INDIRECT_PER_COMMAND;
		}
	};

	struct SurfaceObservation {
		RID mesh;
		RID material;
		uint32_t surface_index = 0;
		uint64_t format = 0;
		uint32_t primitive = 0;
		uint32_t vertex_count = 0;
		uint32_t index_count = 0;
		uint32_t index_stride = 0;
		uint32_t lod_count = 0;
		bool dynamic_mesh = false;
		bool transparent = false;
	};

	static bool is_enabled();
	static Capabilities query_capabilities();
	static Dictionary run(const Vector<RID> &p_meshes, const Vector<SurfaceObservation> &p_observations);

private:
	static Dictionary _run_instance_index_test();
	static Dictionary _measure_cpu_conversion(const Vector<RID> &p_meshes);
	static Dictionary _build_surface_inventory(const Vector<SurfaceObservation> &p_observations);
	static Dictionary _measure_synthetic_compressed_conversion();
	static Error _write_json_atomic(const String &p_path, const Dictionary &p_data);
};

#endif // BATCHING_FEASIBILITY_SPIKE_H
