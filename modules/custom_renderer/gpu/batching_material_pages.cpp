/**************************************************************************/
/*  batching_material_pages.cpp                                           */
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

#include "gpu/batching_material_pages.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device.h"

namespace {

uint32_t read_page_limit() {
	const String value = OS::get_singleton()->get_environment("CUSTOM_RENDERER_MATERIAL_PAGE_LIMIT");
	if (value.is_empty() || !value.is_valid_int()) {
		return GPUBatching::Budgets::MAX_MATERIAL_PAGES;
	}
	return CLAMP(value.to_int(), 1, int(GPUBatching::Budgets::MAX_MATERIAL_PAGES));
}

uint64_t read_budget_mib(const char *p_environment, uint64_t p_default,
		uint64_t p_maximum = 0) {
	constexpr uint64_t mib = 1024ULL * 1024ULL;
	const String value = OS::get_singleton()->get_environment(p_environment);
	if (value.is_empty() || !value.is_valid_int()) {
		return p_default;
	}
	const uint64_t default_mib = p_default / mib;
	const uint64_t maximum_mib = p_maximum == 0 ? default_mib : p_maximum / mib;
	const int64_t parsed = value.to_int();
	const uint64_t limit_mib = parsed <= 0
			? 1
			: MIN(uint64_t(parsed), maximum_mib);
	return limit_mib * mib;
}

uint64_t read_aggregate_byte_budget() {
	constexpr uint64_t default_budget = GPUBatching::Budgets::MATERIAL_AGGREGATE_BYTE_BUDGET;
	const String aggregate = OS::get_singleton()->get_environment(
			"CUSTOM_RENDERER_MATERIAL_AGGREGATE_BUDGET_MIB");
	if (!aggregate.is_empty()) {
		return read_budget_mib(
				"CUSTOM_RENDERER_MATERIAL_AGGREGATE_BUDGET_MIB", default_budget);
	}
	return read_budget_mib(
			"CUSTOM_RENDERER_MATERIAL_PAGE_BYTE_BUDGET_MIB", default_budget);
}

const char *budget_class_name(BatchingMaterialPagePool::BudgetClass p_budget_class) {
	switch (p_budget_class) {
		case BatchingMaterialPagePool::BUDGET_CLASS_ALBEDO:
			return "albedo";
		case BatchingMaterialPagePool::BUDGET_CLASS_NORMAL:
			return "normal";
		case BatchingMaterialPagePool::BUDGET_CLASS_PBR:
			return "pbr";
		case BatchingMaterialPagePool::BUDGET_CLASS_EMISSION:
			return "emission";
		default:
			return "invalid";
	}
}

} // namespace

BatchingMaterialPagePool::BatchingMaterialPagePool() {
	page_limit = read_page_limit();
	aggregate_byte_budget = read_aggregate_byte_budget();
	class_byte_budgets[BUDGET_CLASS_ALBEDO] = read_budget_mib(
			"CUSTOM_RENDERER_MATERIAL_ALBEDO_BUDGET_MIB",
			GPUBatching::Budgets::MATERIAL_ALBEDO_BYTE_BUDGET,
			aggregate_byte_budget);
	class_byte_budgets[BUDGET_CLASS_NORMAL] = read_budget_mib(
			"CUSTOM_RENDERER_MATERIAL_NORMAL_BUDGET_MIB",
			GPUBatching::Budgets::MATERIAL_NORMAL_BYTE_BUDGET,
			aggregate_byte_budget);
	class_byte_budgets[BUDGET_CLASS_PBR] = read_budget_mib(
			"CUSTOM_RENDERER_MATERIAL_PBR_BUDGET_MIB",
			GPUBatching::Budgets::MATERIAL_PBR_BYTE_BUDGET,
			aggregate_byte_budget);
	class_byte_budgets[BUDGET_CLASS_EMISSION] = read_budget_mib(
			"CUSTOM_RENDERER_MATERIAL_EMISSION_BUDGET_MIB",
			GPUBatching::Budgets::MATERIAL_EMISSION_BYTE_BUDGET,
			aggregate_byte_budget);
}

BatchingMaterialPagePool::~BatchingMaterialPagePool() {
	release();
}

RID BatchingMaterialPagePool::_create_fallback_page() {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());

	RenderingDevice::TextureFormat format;
	format.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM;
	format.width = 1;
	format.height = 1;
	format.depth = 1;
	format.array_layers = 1;
	format.mipmaps = 1;
	format.texture_type = RenderingDevice::TEXTURE_TYPE_2D_ARRAY;
	format.samples = RenderingDevice::TEXTURE_SAMPLES_1;
	format.usage_bits = RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
			RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	Vector<uint8_t> white;
	white.resize(4);
	white.write[0] = 255;
	white.write[1] = 255;
	white.write[2] = 255;
	white.write[3] = 255;
	Vector<Vector<uint8_t>> layers;
	layers.push_back(white);
	const RID texture = rd->texture_create(format, RenderingDevice::TextureView(), layers);
	if (texture.is_null()) {
		return RID();
	}

	Page page;
	page.texture = texture;
	page.key.format = format.format;
	page.key.width = 1;
	page.key.height = 1;
	page.key.mipmaps = 1;
	page.key.sampler_class = 5;
	page.budget_class = BUDGET_CLASS_ALBEDO;
	page.used_layers = 1;
	page.allocation_bytes = rd->texture_get_allocation_size(format);
	pages.push_back(page);
	stats.page_count = pages.size();
	stats.page_bytes += page.allocation_bytes;
	stats.class_page_bytes[BUDGET_CLASS_ALBEDO] += page.allocation_bytes;
	fallback.page = 0;
	fallback.layer = 0;
	return texture;
}

bool BatchingMaterialPagePool::initialize(String &r_error) {
	if (fallback.page != INVALID_PAGE) {
		return true;
	}
	if (_create_fallback_page().is_null()) {
		r_error = "Unable to create fallback material page.";
		return false;
	}
	return true;
}

bool BatchingMaterialPagePool::_budget_fits(
		BudgetClass p_budget_class,
		uint64_t p_source_byte_delta,
		uint64_t p_page_byte_delta,
		String &r_reason) const {
	if (p_budget_class >= BUDGET_CLASS_COUNT) {
		r_reason = "material_budget_class_invalid";
		return false;
	}
	const uint64_t class_committed =
			stats.class_source_bytes[p_budget_class] +
			stats.class_page_bytes[p_budget_class];
	if (class_committed + p_source_byte_delta + p_page_byte_delta >
			class_byte_budgets[p_budget_class]) {
		r_reason = "material_" + String(budget_class_name(p_budget_class)) +
				"_byte_budget";
		return false;
	}
	if (stats.source_bytes + stats.page_bytes +
			p_source_byte_delta + p_page_byte_delta > aggregate_byte_budget) {
		r_reason = "material_aggregate_byte_budget";
		return false;
	}
	return true;
}

uint32_t BatchingMaterialPagePool::_create_texture_page(const PageKey &p_key,
		BudgetClass p_budget_class, uint64_t p_source_byte_delta,
		String &r_reason) {
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, INVALID_PAGE);
	if (pages.size() >= page_limit) {
		r_reason = "material_page_count_budget";
		return INVALID_PAGE;
	}

	RenderingDevice::TextureFormat format;
	format.format = RenderingDevice::DataFormat(p_key.format);
	format.width = p_key.width;
	format.height = p_key.height;
	format.depth = 1;
	format.array_layers = MIN(MAX_PAGE_LAYERS, GPUBatching::Budgets::FRAMES_IN_FLIGHT * 16);
	format.mipmaps = p_key.mipmaps;
	format.texture_type = RenderingDevice::TEXTURE_TYPE_2D_ARRAY;
	format.samples = RenderingDevice::TEXTURE_SAMPLES_1;
	format.usage_bits = RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
			RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT |
			RenderingDevice::TEXTURE_USAGE_CAN_UPDATE_BIT;
	const uint64_t page_bytes = rd->texture_get_allocation_size(format);
	if (page_bytes == 0) {
		r_reason = "material_page_creation_failed";
		return INVALID_PAGE;
	}
	if (!_budget_fits(p_budget_class, p_source_byte_delta, page_bytes, r_reason)) {
		return INVALID_PAGE;
	}
	if (!rd->texture_is_format_supported_for_usage(format.format,
				RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
						RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT)) {
		r_reason = "material_page_format_unsupported";
		return INVALID_PAGE;
	}

	const RID page_texture = rd->texture_create(format, RenderingDevice::TextureView());
	if (page_texture.is_null()) {
		r_reason = "material_page_creation_failed";
		return INVALID_PAGE;
	}
	Page page;
	page.texture = page_texture;
	page.key = p_key;
	page.budget_class = p_budget_class;
	page.allocation_bytes = page_bytes;
	pages.push_back(page);
	stats.page_count = pages.size();
	stats.page_bytes += page_bytes;
	stats.class_page_bytes[p_budget_class] += page_bytes;
	stats.page_growths++;
	stats.frame_page_growths++;
	return pages.size() - 1;
}

bool BatchingMaterialPagePool::ensure_texture(
		RID p_texture,
		uint64_t p_revision,
		bool p_render_target,
		uint32_t p_sampler_class,
		BudgetClass p_budget_class,
		Placement &r_placement,
		String &r_reason) {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd || !initialize(r_reason) || p_texture.is_null() ||
			p_budget_class >= BUDGET_CLASS_COUNT) {
		stats.rejected_textures++;
		return false;
	}

	TextureKey texture_key;
	texture_key.texture_id = p_texture.get_id();
	texture_key.revision = p_revision;
	texture_key.sampler_class = p_sampler_class;
	HashMap<TextureKey, Placement, TextureKey>::Iterator existing = textures.find(texture_key);
	if (existing != textures.end()) {
		r_placement = existing->value;
		return true;
	}
	if (texture_revisions.has(texture_key.texture_id) &&
			texture_revisions[texture_key.texture_id] != p_revision) {
		r_reason = "texture_revision_changed";
		rejection_reasons[r_reason] = rejection_reasons.has(r_reason) ? rejection_reasons[r_reason] + 1 : 1;
		stats.rejected_textures++;
		return false;
	}

	const RenderingDevice::TextureFormat source = rd->texture_get_format(p_texture);
	const RenderingDevice::DataFormat sampled_format = rd->texture_get_sampled_format(p_texture);
	if (p_render_target) {
		r_reason = "render_target_texture";
		rejection_reasons[r_reason] = rejection_reasons.has(r_reason) ? rejection_reasons[r_reason] + 1 : 1;
		stats.rejected_textures++;
		return false;
	}
	if (source.texture_type != RenderingDevice::TEXTURE_TYPE_2D ||
			source.array_layers != 1 ||
			source.samples != RenderingDevice::TEXTURE_SAMPLES_1 ||
			!(source.usage_bits & RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT)) {
		r_reason = "incompatible_source_texture";
		rejection_reasons[r_reason] = rejection_reasons.has(r_reason) ? rejection_reasons[r_reason] + 1 : 1;
		stats.rejected_textures++;
		return false;
	}
	const bool adds_source_byte_count =
			!unique_source_textures.has(p_texture.get_id());
	const uint64_t source_byte_delta = adds_source_byte_count
			? rd->texture_get_allocation_size(source)
			: 0;

	PageKey page_key;
	page_key.format = sampled_format;
	page_key.width = source.width;
	page_key.height = source.height;
	page_key.mipmaps = source.mipmaps;
	page_key.sampler_class = p_sampler_class;
	int page_index = -1;
	for (int i = 0; i < pages.size(); i++) {
		const Page &page = pages[i];
		if (page.key == page_key && page.used_layers < MAX_PAGE_LAYERS) {
			page_index = i;
			break;
		}
	}
	if (page_index < 0) {
		const uint32_t new_page = _create_texture_page(
				page_key, p_budget_class, source_byte_delta, r_reason);
		if (new_page == INVALID_PAGE) {
			rejection_reasons[r_reason] = rejection_reasons.has(r_reason) ? rejection_reasons[r_reason] + 1 : 1;
			stats.rejected_textures++;
			return false;
		}
		page_index = new_page;
	} else if (!_budget_fits(
					   p_budget_class, source_byte_delta, 0, r_reason)) {
		rejection_reasons[r_reason] =
				rejection_reasons.has(r_reason) ? rejection_reasons[r_reason] + 1 : 1;
		stats.rejected_textures++;
		return false;
	}

	Page &page = pages.write[page_index];
	const uint32_t layer = page.used_layers;
	const uint64_t upload_start = OS::get_singleton()->get_ticks_usec();
	for (uint32_t mip = 0; mip < source.mipmaps; mip++) {
		const uint32_t mip_width = MAX(1u, source.width >> mip);
		const uint32_t mip_height = MAX(1u, source.height >> mip);
		const Error error = rd->texture_copy(
				p_texture,
				page.texture,
				Vector3(),
				Vector3(),
				Vector3(mip_width, mip_height, 1),
				mip,
				mip,
				0,
				layer);
		if (error != OK) {
			r_reason = "material_page_copy_failed";
			rejection_reasons[r_reason] = rejection_reasons.has(r_reason) ? rejection_reasons[r_reason] + 1 : 1;
			stats.rejected_textures++;
			return false;
		}
	}
	page.used_layers++;
	stats.upload_usec += OS::get_singleton()->get_ticks_usec() - upload_start;

	if (adds_source_byte_count) {
		unique_source_textures.insert(p_texture.get_id());
		stats.source_bytes += source_byte_delta;
		stats.class_source_bytes[p_budget_class] += source_byte_delta;
		stats.texture_count++;
	}
	Placement placement;
	placement.page = page_index;
	placement.layer = layer;
	textures.insert(texture_key, placement);
	texture_revisions[texture_key.texture_id] = p_revision;
	r_placement = placement;
	stats.material_layers++;
	stats.duplicate_bytes = stats.page_bytes;
	return true;
}

BatchingMaterialPagePool::Placement BatchingMaterialPagePool::get_fallback() const {
	return fallback;
}

RID BatchingMaterialPagePool::get_page_texture(uint32_t p_page) const {
	return p_page < uint32_t(pages.size()) ? pages[p_page].texture : RID();
}

uint32_t BatchingMaterialPagePool::get_page_sampler_class(uint32_t p_page) const {
	return p_page < uint32_t(pages.size()) ? pages[p_page].key.sampler_class : 5;
}

uint32_t BatchingMaterialPagePool::get_page_count() const {
	return pages.size();
}

BatchingMaterialPagePool::Stats BatchingMaterialPagePool::get_stats() const {
	return stats;
}

String BatchingMaterialPagePool::get_rejection_summary() const {
	String result;
	for (const KeyValue<String, uint32_t> &entry : rejection_reasons) {
		if (!result.is_empty()) {
			result += ",";
		}
		result += vformat("%s:%d", entry.key, entry.value);
	}
	return result;
}

Dictionary BatchingMaterialPagePool::get_diagnostics() const {
	Dictionary result;
	result["pages"] = stats.page_count;
	result["material_layers"] = stats.material_layers;
	result["textures"] = stats.texture_count;
	result["rejected_textures"] = stats.rejected_textures;
	result["page_growths"] = stats.page_growths;
	result["source_bytes"] = stats.source_bytes;
	result["page_bytes"] = stats.page_bytes;
	result["duplicate_bytes"] = stats.duplicate_bytes;
	result["upload_usec"] = stats.upload_usec;
	result["page_limit"] = page_limit;
	result["aggregate_bytes"] = stats.source_bytes + stats.page_bytes;
	result["aggregate_byte_budget"] = aggregate_byte_budget;
	Dictionary class_budgets;
	Dictionary class_source_bytes;
	Dictionary class_page_bytes;
	for (uint32_t budget_class = 0; budget_class < BUDGET_CLASS_COUNT; budget_class++) {
		const String name = budget_class_name(BudgetClass(budget_class));
		class_budgets[name] = class_byte_budgets[budget_class];
		class_source_bytes[name] = stats.class_source_bytes[budget_class];
		class_page_bytes[name] = stats.class_page_bytes[budget_class];
	}
	result["class_byte_budgets"] = class_budgets;
	result["class_source_bytes"] = class_source_bytes;
	result["class_page_bytes"] = class_page_bytes;
	Dictionary reasons;
	for (const KeyValue<String, uint32_t> &entry : rejection_reasons) {
		reasons[entry.key] = entry.value;
	}
	result["rejection_reasons"] = reasons;
	return result;
}

BatchingMaterialPagePool::Resolution *BatchingMaterialPagePool::find_resolution(RID p_material) {
	return resolutions.getptr(p_material);
}

BatchingMaterialPagePool::Resolution &BatchingMaterialPagePool::store_resolution(
		RID p_material, const Resolution &p_resolution) {
	return resolutions.insert(p_material, p_resolution)->value;
}

void BatchingMaterialPagePool::remove_resolution(RID p_material) {
	resolutions.erase(p_material);
}

void BatchingMaterialPagePool::prune_resolutions(uint32_t p_current_frame, uint32_t p_retention) {
	Vector<RID> expired;
	for (const KeyValue<RID, Resolution> &entry : resolutions) {
		if (p_current_frame - entry.value.last_used_frame > p_retention) {
			expired.push_back(entry.key);
		}
	}
	for (const RID &material : expired) {
		resolutions.erase(material);
	}
}

void BatchingMaterialPagePool::clear_resolutions() {
	resolutions.clear();
}

void BatchingMaterialPagePool::frame_begin() {
	// The pool keeps its pages across frames; only the growth of this frame is
	// per frame, so a budget check can read it without diffing two totals.
	stats.frame_page_growths = 0;
}

void BatchingMaterialPagePool::frame_end() {
	stats.frame_page_growths = 0;
}

void BatchingMaterialPagePool::release() {
	resolutions.clear();
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		for (Page &page : pages) {
			if (page.texture.is_valid()) {
				rd->free_rid(page.texture);
			}
		}
	}
	pages.clear();
	textures.clear();
	texture_revisions.clear();
	unique_source_textures.clear();
	rejection_reasons.clear();
	fallback = Placement();
	stats = Stats();
}

bool BatchingMaterialPagePool::run_self_test(String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		r_error = "RenderingDevice unavailable.";
		return false;
	}
	BatchingMaterialPagePool pool;
	if (!pool.initialize(r_error) || pool.get_page_count() != 1 ||
			pool.get_fallback().page != 0 || pool.get_fallback().layer != 0) {
		r_error = "Fallback material page initialization failed.";
		pool.release();
		return false;
	}

	RenderingDevice::TextureFormat format;
	format.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM;
	format.width = 4;
	format.height = 4;
	format.depth = 1;
	format.array_layers = 1;
	format.mipmaps = 1;
	format.texture_type = RenderingDevice::TEXTURE_TYPE_2D;
	format.samples = RenderingDevice::TEXTURE_SAMPLES_1;
	format.usage_bits = RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
			RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	Vector<Vector<uint8_t>> data;
	Vector<uint8_t> pixels;
	pixels.resize(4 * 4 * 4);
	for (int i = 0; i < pixels.size(); i++) {
		pixels.write[i] = 255;
	}
	data.push_back(pixels);
	RID first_texture = rd->texture_create(format, RenderingDevice::TextureView(), data);
	RID second_texture = rd->texture_create(format, RenderingDevice::TextureView(), data);
	Placement first;
	Placement second;
	if (!pool.ensure_texture(
				first_texture, 0, false, 5, BUDGET_CLASS_ALBEDO, first, r_error) ||
			!pool.ensure_texture(
					second_texture, 0, false, 5, BUDGET_CLASS_ALBEDO, second, r_error) ||
			first.page != second.page || first.layer == second.layer) {
		rd->free_rid(first_texture);
		rd->free_rid(second_texture);
		pool.release();
		return false;
	}
	const uint32_t layers_before_revision_check = pool.pages[first.page].used_layers;
	Placement changed_revision;
	if (pool.ensure_texture(
				first_texture, 1, false, 5, BUDGET_CLASS_ALBEDO,
				changed_revision, r_error) ||
			r_error != "texture_revision_changed" ||
			pool.pages[first.page].used_layers != layers_before_revision_check) {
		r_error = "Texture revision changes did not fall back without consuming a layer.";
		rd->free_rid(first_texture);
		rd->free_rid(second_texture);
		pool.release();
		return false;
	}

	Vector<RID> extra_textures;
	for (int i = 0; i < MAX_PAGE_LAYERS; i++) {
		const RID texture = rd->texture_create(format, RenderingDevice::TextureView(), data);
		extra_textures.push_back(texture);
		Placement placement;
		if (!pool.ensure_texture(
					texture, 0, false, 5, BUDGET_CLASS_ALBEDO,
					placement, r_error)) {
			for (const RID &rid : extra_textures) {
				rd->free_rid(rid);
			}
			rd->free_rid(first_texture);
			rd->free_rid(second_texture);
			pool.release();
			return false;
		}
	}
	if (pool.get_page_count() < 3) {
		r_error = "Material page growth did not create an additional page.";
		for (const RID &rid : extra_textures) {
			rd->free_rid(rid);
		}
		rd->free_rid(first_texture);
		rd->free_rid(second_texture);
		pool.release();
		return false;
	}
	Placement first_after_growth;
	if (!pool.ensure_texture(
				first_texture, 0, false, 5, BUDGET_CLASS_ALBEDO,
				first_after_growth, r_error) ||
			first_after_growth.page != first.page || first_after_growth.layer != first.layer) {
		r_error = "Existing material layer changed after page growth.";
		for (const RID &rid : extra_textures) {
			rd->free_rid(rid);
		}
		rd->free_rid(first_texture);
		rd->free_rid(second_texture);
		pool.release();
		return false;
	}

	RenderingDevice::TextureFormat incompatible = format;
	incompatible.texture_type = RenderingDevice::TEXTURE_TYPE_3D;
	incompatible.depth = 4;
	RID incompatible_texture = rd->texture_create(incompatible, RenderingDevice::TextureView());
	Placement rejected;
	if (pool.ensure_texture(
				incompatible_texture, 0, false, 5, BUDGET_CLASS_ALBEDO,
				rejected, r_error)) {
		r_error = "Incompatible texture was accepted into a material page.";
		rd->free_rid(incompatible_texture);
		for (const RID &rid : extra_textures) {
			rd->free_rid(rid);
		}
		rd->free_rid(first_texture);
		rd->free_rid(second_texture);
		pool.release();
		return false;
	}
	rd->free_rid(incompatible_texture);

	RenderingDevice::TextureFormat render_target_format = format;
	render_target_format.usage_bits =
			RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT |
			RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT |
			RenderingDevice::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
	RID render_target_texture = rd->texture_create(
			render_target_format, RenderingDevice::TextureView());
	if (pool.ensure_texture(
				render_target_texture, 0, true, 5, BUDGET_CLASS_ALBEDO,
				rejected, r_error) ||
			r_error != "render_target_texture") {
		r_error = "Render-target texture was accepted into a material page.";
		rd->free_rid(render_target_texture);
		for (const RID &rid : extra_textures) {
			rd->free_rid(rid);
		}
		rd->free_rid(first_texture);
		rd->free_rid(second_texture);
		pool.release();
		return false;
	}
	rd->free_rid(render_target_texture);

	for (const RID &rid : extra_textures) {
		rd->free_rid(rid);
	}
	rd->free_rid(first_texture);
	rd->free_rid(second_texture);
	pool.release();

	BatchingMaterialPagePool exhausted_pool;
	exhausted_pool.page_limit = 1;
	if (!exhausted_pool.initialize(r_error) || exhausted_pool.get_page_count() != 1) {
		r_error = "Exhausted material-page pool did not initialize its fallback page.";
		exhausted_pool.release();
		return false;
	}
	RID overflow_texture = rd->texture_create(format, RenderingDevice::TextureView(), data);
	Placement overflow_placement;

	BatchingMaterialPagePool class_budget_pool;
	class_budget_pool.class_byte_budgets[BUDGET_CLASS_NORMAL] = 1;
	if (!class_budget_pool.initialize(r_error)) {
		rd->free_rid(overflow_texture);
		class_budget_pool.release();
		exhausted_pool.release();
		return false;
	}
	if (class_budget_pool.ensure_texture(
				overflow_texture, 0, false, 5, BUDGET_CLASS_NORMAL,
				overflow_placement, r_error) ||
			r_error != "material_normal_byte_budget") {
		r_error = "Per-channel material budget exhaustion was not reported.";
		rd->free_rid(overflow_texture);
		class_budget_pool.release();
		exhausted_pool.release();
		return false;
	}
	class_budget_pool.release();

	BatchingMaterialPagePool aggregate_budget_pool;
	aggregate_budget_pool.aggregate_byte_budget = 1;
	if (!aggregate_budget_pool.initialize(r_error) ||
			aggregate_budget_pool.ensure_texture(
					overflow_texture, 0, false, 5, BUDGET_CLASS_EMISSION,
					overflow_placement, r_error) ||
			r_error != "material_aggregate_byte_budget") {
		r_error = "Aggregate material budget exhaustion was not reported.";
		rd->free_rid(overflow_texture);
		aggregate_budget_pool.release();
		exhausted_pool.release();
		return false;
	}
	aggregate_budget_pool.release();

	if (exhausted_pool.ensure_texture(
				overflow_texture, 0, false, 5, BUDGET_CLASS_ALBEDO,
				overflow_placement, r_error) ||
			r_error != "material_page_count_budget" ||
			exhausted_pool.get_stats().rejected_textures != 1) {
		r_error = "Material-page budget exhaustion was not reported.";
		rd->free_rid(overflow_texture);
		exhausted_pool.release();
		return false;
	}
	rd->free_rid(overflow_texture);
	exhausted_pool.release();
	return true;
}
