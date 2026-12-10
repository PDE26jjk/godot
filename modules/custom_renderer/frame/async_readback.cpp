/**************************************************************************/
/*  async_readback.cpp                                                    */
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

#include "frame/async_readback.h"

#include "core/object/callable_mp.h"

bool AsyncReadback::request(RID p_texture, uint32_t p_layer, Callback p_callback, void *p_userdata) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, false);
	ERR_FAIL_COND_V_MSG(pending.is_valid(), false,
			"AsyncReadback: a request is already in flight.");
	ERR_FAIL_COND_V(!p_texture.is_valid(), false);
	ERR_FAIL_NULL_V(p_callback, false);

	const Error error = rd->texture_get_data_async(
			p_texture, p_layer, callable_mp(this, &AsyncReadback::_on_complete));
	if (error != OK) {
		return false;
	}
	pending = p_texture;
	callback = p_callback;
	userdata = p_userdata;
	return true;
}

void AsyncReadback::cancel() {
	callback = nullptr;
	userdata = nullptr;
}

void AsyncReadback::_on_complete(const Variant &p_result) {
	pending = RID();
	Callback fn = callback;
	void *data = userdata;
	callback = nullptr;
	userdata = nullptr;
	if (!fn) {
		return;
	}
	const Vector<uint8_t> empty;
	const Vector<uint8_t> &pixels = p_result.get_type() == Variant::PACKED_BYTE_ARRAY
			? static_cast<const Vector<uint8_t> &>(p_result)
			: empty;
	fn(pixels, data);
}
