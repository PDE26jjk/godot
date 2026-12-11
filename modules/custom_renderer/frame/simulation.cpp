/**************************************************************************/
/*  simulation.cpp                                                            */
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

#include "frame/simulation.h"

FrameSimulation::~FrameSimulation() {
	RenderingDevice *rd = RD::get_singleton();
	for (RID rid : state) {
		if (rd && rid.is_valid()) {
			rd->free_rid(rid);
		}
	}
}

bool FrameSimulation::initialize(double p_fixed_delta, ResourceKind p_kind, RID p_initial, RID p_scratch) {
	ERR_FAIL_COND_V(state[0].is_valid() || !Math::is_finite(p_fixed_delta) || p_fixed_delta <= 0, false);
	ERR_FAIL_COND_V(p_initial.is_null() || p_scratch.is_null() || p_initial == p_scratch, false);
	ERR_FAIL_COND_V(p_kind != RESOURCE_TEXTURE && p_kind != RESOURCE_BUFFER, false);
	state[0] = p_initial;
	state[1] = p_scratch;
	kind = p_kind;
	fixed_delta = p_fixed_delta;
	return true;
}

bool FrameSimulation::step(double p_delta) {
	ERR_FAIL_COND_V(fixed_delta <= 0 || !Math::is_finite(p_delta) || p_delta < 0, false);
	remainder += p_delta;
	while (remainder >= fixed_delta) {
		if (!advance(state[current], state[current ^ 1], fixed_delta)) {
			return false;
		}
		current ^= 1;
		remainder -= fixed_delta;
	}
	return true;
}

ResourceHandle FrameSimulation::publish(FrameGraph &p_graph, const String &p_name) const {
	ERR_FAIL_COND_V(state[current].is_null(), ResourceHandle());
	return kind == RESOURCE_TEXTURE ? p_graph.external_texture(p_name, state[current]) : p_graph.external_buffer(p_name, state[current]);
}
