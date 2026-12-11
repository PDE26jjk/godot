/**************************************************************************/
/*  simulation.h                                                              */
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


#ifndef SIMULATION_H
#define SIMULATION_H

#include "frame/frame_graph.h"

// The effect implements one fixed update. The two device resources stay owned by
// the simulation and are only borrowed by the graphs consuming its result.
class FrameSimulation {
	RID state[2];
	ResourceKind kind = RESOURCE_BUFFER;
	double fixed_delta = 0;
	double remainder = 0;
	uint32_t current = 0;

	FrameSimulation(const FrameSimulation &) = delete;
	FrameSimulation &operator=(const FrameSimulation &) = delete;

protected:
	virtual bool advance(RID p_input, RID p_output, double p_fixed_delta) = 0;

public:
	FrameSimulation() = default;
	virtual ~FrameSimulation();
	bool initialize(double p_fixed_delta, ResourceKind p_kind, RID p_initial, RID p_scratch);
	bool step(double p_delta);
	ResourceHandle publish(FrameGraph &p_graph, const String &p_name) const;
};

#endif // SIMULATION_H
