/**************************************************************************/
/*  async_readback.h                                                      */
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

#ifndef ASYNC_READBACK_H
#define ASYNC_READBACK_H

#include "core/object/ref_counted.h"
#include "core/string/ustring.h"
#include "core/templates/vector.h"
#include "servers/rendering/rendering_device.h"

// One texture readback at a time, for a diagnostic that wants the pixels of a frame
// the device already drew. The caller never waits: it asks, and the answer arrives
// in the callback whenever the device is done, which is usually a frame later.
class AsyncReadback : public RefCounted {
	GDCLASS(AsyncReadback, RefCounted);

public:
	typedef void (*Callback)(const Vector<uint8_t> &p_data, void *p_userdata);

	// Returns false when a request is already in flight, or when the device refused
	// this one. The callback is not called in that case.
	bool request(RID p_texture, uint32_t p_layer, Callback p_callback, void *p_userdata);
	bool is_pending() const { return pending.is_valid(); }
	// Drops the callback of the request in flight; the device still finishes it.
	void cancel();

protected:
	static void _bind_methods() {}

private:
	RID pending;
	Callback callback = nullptr;
	void *userdata = nullptr;

	void _on_complete(const Variant &p_result);
};

#endif // ASYNC_READBACK_H
