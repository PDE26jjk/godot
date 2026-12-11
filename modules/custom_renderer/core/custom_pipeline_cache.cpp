/**************************************************************************/
/*  custom_pipeline_cache.cpp                                             */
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

#include "core/custom_pipeline_cache.h"

#include "tools/direct_path_statistics.h"

#include "core/os/os.h"
#include "core/templates/hashfuncs.h"

namespace {

bool rasterization_is_equal(const RD::PipelineRasterizationState &p_a, const RD::PipelineRasterizationState &p_b) {
	return p_a.enable_depth_clamp == p_b.enable_depth_clamp &&
			p_a.discard_primitives == p_b.discard_primitives &&
			p_a.wireframe == p_b.wireframe &&
			p_a.cull_mode == p_b.cull_mode &&
			p_a.front_face == p_b.front_face &&
			p_a.depth_bias_enabled == p_b.depth_bias_enabled &&
			p_a.depth_bias_constant_factor == p_b.depth_bias_constant_factor &&
			p_a.depth_bias_clamp == p_b.depth_bias_clamp &&
			p_a.depth_bias_slope_factor == p_b.depth_bias_slope_factor &&
			p_a.line_width == p_b.line_width &&
			p_a.patch_control_points == p_b.patch_control_points;
}

bool multisample_is_equal(const RD::PipelineMultisampleState &p_a, const RD::PipelineMultisampleState &p_b) {
	return p_a.sample_count == p_b.sample_count &&
			p_a.enable_sample_shading == p_b.enable_sample_shading &&
			p_a.min_sample_shading == p_b.min_sample_shading &&
			p_a.sample_mask == p_b.sample_mask &&
			p_a.enable_alpha_to_coverage == p_b.enable_alpha_to_coverage &&
			p_a.enable_alpha_to_one == p_b.enable_alpha_to_one;
}

bool stencil_state_is_equal(const RD::PipelineDepthStencilState::StencilOperationState &p_a, const RD::PipelineDepthStencilState::StencilOperationState &p_b) {
	return p_a.fail == p_b.fail &&
			p_a.pass == p_b.pass &&
			p_a.depth_fail == p_b.depth_fail &&
			p_a.compare == p_b.compare &&
			p_a.compare_mask == p_b.compare_mask &&
			p_a.write_mask == p_b.write_mask &&
			p_a.reference == p_b.reference;
}

bool depth_stencil_is_equal(const RD::PipelineDepthStencilState &p_a, const RD::PipelineDepthStencilState &p_b) {
	return p_a.enable_depth_test == p_b.enable_depth_test &&
			p_a.enable_depth_write == p_b.enable_depth_write &&
			p_a.depth_compare_operator == p_b.depth_compare_operator &&
			p_a.enable_depth_range == p_b.enable_depth_range &&
			p_a.depth_range_min == p_b.depth_range_min &&
			p_a.depth_range_max == p_b.depth_range_max &&
			p_a.enable_stencil == p_b.enable_stencil &&
			stencil_state_is_equal(p_a.front_op, p_b.front_op) &&
			stencil_state_is_equal(p_a.back_op, p_b.back_op);
}

bool blend_attachment_is_equal(const RD::PipelineColorBlendState::Attachment &p_a, const RD::PipelineColorBlendState::Attachment &p_b) {
	return p_a.enable_blend == p_b.enable_blend &&
			p_a.src_color_blend_factor == p_b.src_color_blend_factor &&
			p_a.dst_color_blend_factor == p_b.dst_color_blend_factor &&
			p_a.color_blend_op == p_b.color_blend_op &&
			p_a.src_alpha_blend_factor == p_b.src_alpha_blend_factor &&
			p_a.dst_alpha_blend_factor == p_b.dst_alpha_blend_factor &&
			p_a.alpha_blend_op == p_b.alpha_blend_op &&
			p_a.write_r == p_b.write_r &&
			p_a.write_g == p_b.write_g &&
			p_a.write_b == p_b.write_b &&
			p_a.write_a == p_b.write_a;
}

bool color_blend_is_equal(const RD::PipelineColorBlendState &p_a, const RD::PipelineColorBlendState &p_b) {
	if (p_a.enable_logic_op != p_b.enable_logic_op ||
			p_a.logic_op != p_b.logic_op ||
			p_a.attachments.size() != p_b.attachments.size()) {
		return false;
	}
	for (int i = 0; i < p_a.attachments.size(); i++) {
		if (!blend_attachment_is_equal(p_a.attachments[i], p_b.attachments[i])) {
			return false;
		}
	}
	return true;
}

uint32_t hash_rasterization(const RD::PipelineRasterizationState &p_state) {
	uint32_t hash = hash_murmur3_one_32(p_state.enable_depth_clamp);
	hash = hash_murmur3_one_32(p_state.discard_primitives, hash);
	hash = hash_murmur3_one_32(p_state.wireframe, hash);
	hash = hash_murmur3_one_32(p_state.cull_mode, hash);
	hash = hash_murmur3_one_32(p_state.front_face, hash);
	hash = hash_murmur3_one_32(p_state.depth_bias_enabled, hash);
	hash = hash_murmur3_one_float(p_state.depth_bias_constant_factor, hash);
	hash = hash_murmur3_one_float(p_state.depth_bias_clamp, hash);
	hash = hash_murmur3_one_float(p_state.depth_bias_slope_factor, hash);
	hash = hash_murmur3_one_float(p_state.line_width, hash);
	return hash_murmur3_one_32(p_state.patch_control_points, hash);
}

uint32_t hash_multisample(const RD::PipelineMultisampleState &p_state) {
	uint32_t hash = hash_murmur3_one_32(p_state.sample_count);
	hash = hash_murmur3_one_32(p_state.enable_sample_shading, hash);
	hash = hash_murmur3_one_float(p_state.min_sample_shading, hash);
	hash = hash_murmur3_one_32(p_state.sample_mask.size(), hash);
	for (const uint32_t sample : p_state.sample_mask) {
		hash = hash_murmur3_one_32(sample, hash);
	}
	hash = hash_murmur3_one_32(p_state.enable_alpha_to_coverage, hash);
	return hash_murmur3_one_32(p_state.enable_alpha_to_one, hash);
}

uint32_t hash_stencil_state(const RD::PipelineDepthStencilState::StencilOperationState &p_state, uint32_t p_hash) {
	p_hash = hash_murmur3_one_32(p_state.fail, p_hash);
	p_hash = hash_murmur3_one_32(p_state.pass, p_hash);
	p_hash = hash_murmur3_one_32(p_state.depth_fail, p_hash);
	p_hash = hash_murmur3_one_32(p_state.compare, p_hash);
	p_hash = hash_murmur3_one_32(p_state.compare_mask, p_hash);
	p_hash = hash_murmur3_one_32(p_state.write_mask, p_hash);
	return hash_murmur3_one_32(p_state.reference, p_hash);
}

uint32_t hash_depth_stencil(const RD::PipelineDepthStencilState &p_state) {
	uint32_t hash = hash_murmur3_one_32(p_state.enable_depth_test);
	hash = hash_murmur3_one_32(p_state.enable_depth_write, hash);
	hash = hash_murmur3_one_32(p_state.depth_compare_operator, hash);
	hash = hash_murmur3_one_32(p_state.enable_depth_range, hash);
	hash = hash_murmur3_one_float(p_state.depth_range_min, hash);
	hash = hash_murmur3_one_float(p_state.depth_range_max, hash);
	hash = hash_murmur3_one_32(p_state.enable_stencil, hash);
	hash = hash_stencil_state(p_state.front_op, hash);
	return hash_stencil_state(p_state.back_op, hash);
}

uint32_t hash_blend_attachment(const RD::PipelineColorBlendState::Attachment &p_attachment, uint32_t p_hash) {
	p_hash = hash_murmur3_one_32(p_attachment.enable_blend, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.src_color_blend_factor, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.dst_color_blend_factor, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.color_blend_op, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.src_alpha_blend_factor, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.dst_alpha_blend_factor, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.alpha_blend_op, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.write_r, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.write_g, p_hash);
	p_hash = hash_murmur3_one_32(p_attachment.write_b, p_hash);
	return hash_murmur3_one_32(p_attachment.write_a, p_hash);
}

uint32_t hash_color_blend(const RD::PipelineColorBlendState &p_state) {
	uint32_t hash = hash_murmur3_one_32(p_state.enable_logic_op);
	hash = hash_murmur3_one_32(p_state.logic_op, hash);
	hash = hash_murmur3_one_32(p_state.attachments.size(), hash);
	for (const RD::PipelineColorBlendState::Attachment &attachment : p_state.attachments) {
		hash = hash_blend_attachment(attachment, hash);
	}
	return hash;
}

uint64_t hash_specialization_constants(const Vector<RD::PipelineSpecializationConstant> &p_constants) {
	uint64_t hash = hash_djb2_one_64(p_constants.size());
	for (const RD::PipelineSpecializationConstant &constant : p_constants) {
		hash = hash_djb2_one_64(constant.type, hash);
		hash = hash_djb2_one_64(constant.constant_id, hash);
		hash = hash_djb2_one_64(constant.int_value, hash);
	}
	return hash;
}

String hex64(uint64_t p_value) {
	return "0x" + String::num_uint64(p_value, 16, false);
}

} // namespace

bool CustomPipelineCache::Identity::operator==(const Identity &p_other) const {
	return schema_version == p_other.schema_version &&
			shader == p_other.shader &&
			framebuffer_format == p_other.framebuffer_format &&
			vertex_format == p_other.vertex_format &&
			render_pass == p_other.render_pass &&
			primitive == p_other.primitive &&
			rasterization_is_equal(rasterization, p_other.rasterization) &&
			multisample_is_equal(multisample, p_other.multisample) &&
			depth_stencil_is_equal(depth_stencil, p_other.depth_stencil) &&
			color_blend_is_equal(color_blend, p_other.color_blend) &&
			dynamic_state_flags == p_other.dynamic_state_flags &&
			view_count == p_other.view_count &&
			input_mask == p_other.input_mask &&
			shader_semantic_hash == p_other.shader_semantic_hash &&
			shading_features == p_other.shading_features &&
			color_format == p_other.color_format &&
			depth_format == p_other.depth_format &&
			vrs_enabled == p_other.vrs_enabled &&
			specialization_constants == p_other.specialization_constants;
}

uint32_t CustomPipelineCache::Identity::hash(const Identity &p_identity) {
	uint32_t hash = hash_murmur3_one_32(p_identity.schema_version);
	hash = hash_murmur3_one_64(p_identity.shader.get_id(), hash);
	hash = hash_murmur3_one_64(p_identity.framebuffer_format, hash);
	hash = hash_murmur3_one_64(p_identity.vertex_format, hash);
	hash = hash_murmur3_one_32(p_identity.render_pass, hash);
	hash = hash_murmur3_one_32(p_identity.primitive, hash);
	hash = hash_murmur3_one_32(hash_rasterization(p_identity.rasterization), hash);
	hash = hash_murmur3_one_32(hash_multisample(p_identity.multisample), hash);
	hash = hash_murmur3_one_32(hash_depth_stencil(p_identity.depth_stencil), hash);
	hash = hash_murmur3_one_32(hash_color_blend(p_identity.color_blend), hash);
	hash = hash_murmur3_one_32(p_identity.dynamic_state_flags, hash);
	hash = hash_murmur3_one_32(p_identity.view_count, hash);
	hash = hash_murmur3_one_32(p_identity.input_mask, hash);
	hash = hash_murmur3_one_64(p_identity.shader_semantic_hash, hash);
	if (p_identity.shading_features != 0) {
		hash = hash_murmur3_one_64(p_identity.shading_features, hash);
	}
	hash = hash_murmur3_one_32(p_identity.color_format, hash);
	hash = hash_murmur3_one_32(p_identity.depth_format, hash);
	hash = hash_murmur3_one_32(p_identity.vrs_enabled, hash);
	return hash_murmur3_one_64(hash_specialization_constants(p_identity.specialization_constants), hash);
}

String CustomPipelineCache::Identity::get_stable_diagnostic_string() const {
	String result = "schema=" + itos(schema_version);
	result += "|shader=" + hex64(shader_semantic_hash);
	if (shading_features != 0) {
		result += "|shading_features=" + hex64(shading_features);
	}
	result += "|attachments=color:" + itos(color_format);
	result += ",depth:" + itos(depth_format);
	result += ",samples:" + itos(multisample.sample_count);
	result += ",views:" + itos(view_count);
	result += ",vrs:" + itos(vrs_enabled);
	result += ",pass:" + itos(render_pass);
	result += "|vertex_mask=" + itos(input_mask);
	result += "|primitive=" + itos(primitive);
	result += "|raster=" + hex64(hash_rasterization(rasterization));
	result += "|multisample=" + hex64(hash_multisample(multisample));
	result += "|depth=" + hex64(hash_depth_stencil(depth_stencil));
	result += "|blend=" + hex64(hash_color_blend(color_blend));
	result += "|dynamic=" + itos(dynamic_state_flags);
	result += "|specialization=" + hex64(hash_specialization_constants(specialization_constants));
	return result;
}

uint64_t CustomPipelineCache::Identity::get_stable_diagnostic_hash() const {
	return get_stable_diagnostic_string().hash64();
}

String CustomPipelineCache::Identity::get_runtime_diagnostic_string() const {
	String result = "runtime=shader:" + hex64(shader.get_id());
	result += ",framebuffer:" + hex64(framebuffer_format);
	result += ",vertex:" + hex64(vertex_format);
	result += "|stable:" + get_stable_diagnostic_string();
	result += "|stable_hash:" + hex64(get_stable_diagnostic_hash());
	return result;
}

CustomPipelineCache::CustomPipelineCache(bool p_track_cache_snapshot) :
		track_cache_snapshot(p_track_cache_snapshot) {
	const String direct_setting = OS::get_singleton()->get_environment("CUSTOM_RENDERER_PIPELINE_CREATION");
	direct_creation = direct_setting == "direct";
	force_failure = OS::get_singleton()->get_environment("CUSTOM_RENDERER_PIPELINE_FORCE_FAILURE") == "1";

	const String limit_setting = OS::get_singleton()->get_environment("CUSTOM_RENDERER_PIPELINE_CACHE_LIMIT");
	if (limit_setting.is_valid_int()) {
		max_entries = MAX(1, limit_setting.to_int());
	}

	creation_helper.set_creation_object_and_function(this, &CustomPipelineCache::_create_pipeline);
	_refresh_statistics();

	if (OS::get_singleton()->get_environment("CUSTOM_RENDERER_PIPELINE_IDENTITY_SELFTEST") == "1") {
		String error;
		if (!run_identity_self_test(error)) {
			ERR_PRINT(vformat("[CustomPipelineCache] Identity self-test failed: %s", error));
		} else {
			print_line("[CustomPipelineCache] identity self-test passed");
		}
	}
}

CustomPipelineCache::~CustomPipelineCache() {
	release();
}

void CustomPipelineCache::_create_pipeline(CreationKey p_key) {
	const RID pipeline = _create_pipeline_immediate(p_key.identity);
	if (pipeline.is_valid()) {
		creation_helper.add_compiled_pipeline(p_key.request_token, pipeline);
	}
}

RID CustomPipelineCache::_create_pipeline_immediate(const Identity &p_identity) {
	if (force_failure) {
		return RID();
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	return rd->render_pipeline_create(
			p_identity.shader,
			p_identity.framebuffer_format,
			p_identity.vertex_format,
			p_identity.primitive,
			p_identity.rasterization,
			p_identity.multisample,
			p_identity.depth_stencil,
			p_identity.color_blend,
			BitField<RD::PipelineDynamicStateFlags>(p_identity.dynamic_state_flags),
			p_identity.render_pass,
			p_identity.specialization_constants);
}

RID CustomPipelineCache::get_pipeline(const Identity &p_identity, RSE::PipelineSource p_source) {
	RendererStatistics &statistics = RendererStatistics::get_singleton();
	if (statistics.is_draw_list_active()) {
		statistics.record_pipeline_draw_list_violation();
		ERR_PRINT(vformat(
				"[CustomPipelineCache] pipeline lookup requested while a draw list is active: %s",
				p_identity.get_runtime_diagnostic_string()));
		return RID();
	}
	HashMap<Identity, RID, Identity>::Iterator cache_entry = pipelines.find(p_identity);
	if (cache_entry != pipelines.end()) {
		statistics.record_pipeline_cache_hit();
		return cache_entry->value;
	}

	if (failed_identities.has(p_identity)) {
		statistics.record_pipeline_failed_identity_reuse();
		return RID();
	}

	statistics.record_pipeline_cache_miss();
	statistics.record_pipeline_creation_request();
	const uint64_t start_usec = OS::get_singleton()->get_ticks_usec();
	RID pipeline;

	if (direct_creation) {
		pipeline = _create_pipeline_immediate(p_identity);
	} else {
		const uint32_t request_token = next_request_token++;
		CreationKey creation_key;
		creation_key.identity = p_identity;
		creation_key.request_token = request_token;
		pipeline = creation_helper.get_pipeline(creation_key, request_token, true, p_source);
	}

	statistics.record_pipeline_pre_draw_wait(OS::get_singleton()->get_ticks_usec() - start_usec);
	if (pipeline.is_valid()) {
		pipelines.insert(p_identity, pipeline);
		statistics.record_pipeline_creation_success();
		print_line(vformat(
				"[CustomPipelineCache] created mode=%s cache_size=%d %s",
				direct_creation ? "direct" : "background",
				int(pipelines.size()),
				p_identity.get_runtime_diagnostic_string()));
	} else {
		failed_identities.insert(p_identity);
		statistics.record_pipeline_creation_failure();
		ERR_PRINT(vformat("[CustomPipelineCache] creation failed %s", p_identity.get_runtime_diagnostic_string()));
	}
	_refresh_statistics();
	return pipeline;
}

void CustomPipelineCache::frame_begin() {
	// The cache evicts at the end of a frame, so it has nothing to prepare here; the
	// method exists so that every owner of the strategy has the same three calls.
}

void CustomPipelineCache::frame_end() {
	if (pipelines.size() + failed_identities.size() > max_entries) {
		_evict_all();
	}
}

void CustomPipelineCache::_evict_all() {
	const uint32_t evicted_count = pipelines.size() + failed_identities.size();
	if (evicted_count == 0) {
		return;
	}
	RendererStatistics::get_singleton().record_pipeline_cache_evictions(evicted_count);
	print_line(vformat(
			"[CustomPipelineCache] evicting all entries count=%d limit=%d",
			int(evicted_count),
			int(max_entries)));

	creation_helper.clear_pipelines();
	if (direct_creation) {
		RenderingDevice *rd = RD::get_singleton();
		if (rd) {
			for (const KeyValue<Identity, RID> &entry : pipelines) {
				if (entry.value.is_valid() && rd->render_pipeline_is_valid(entry.value)) {
					rd->free_rid(entry.value);
				}
			}
		}
	}
	pipelines.clear();
	failed_identities.clear();
	_refresh_statistics();
}

void CustomPipelineCache::_refresh_statistics() const {
	if (!track_cache_snapshot) {
		return;
	}
	RendererStatistics &statistics = RendererStatistics::get_singleton();
	statistics.set_pipeline_cache_limit(max_entries);
	statistics.set_active_pipeline_cache_size(pipelines.size());
	RenderingDevice *rd = RD::get_singleton();
	if (rd) {
		statistics.set_device_pipeline_cache_info(rd->is_pipeline_cache_enabled(), rd->get_device_pipeline_cache_uuid());
	}
}

void CustomPipelineCache::release() {
	creation_helper.clear_pipelines();
	if (direct_creation) {
		RenderingDevice *rd = RD::get_singleton();
		if (rd) {
			for (const KeyValue<Identity, RID> &entry : pipelines) {
				if (entry.value.is_valid() && rd->render_pipeline_is_valid(entry.value)) {
					rd->free_rid(entry.value);
				}
			}
		}
	}
	pipelines.clear();
	failed_identities.clear();
	_refresh_statistics();
}

uint32_t CustomPipelineCache::get_size() const {
	return pipelines.size();
}

uint32_t CustomPipelineCache::get_failed_count() const {
	return failed_identities.size();
}

uint32_t CustomPipelineCache::get_max_entries() const {
	return max_entries;
}

bool CustomPipelineCache::is_direct_creation() const {
	return direct_creation;
}

void CustomPipelineCache::refresh_statistics() const {
	_refresh_statistics();
}

bool CustomPipelineCache::run_identity_self_test(String &r_error) {
	Identity base;
	base.shader = RID::from_uint64(123456789);
	base.framebuffer_format = 987654321;
	base.vertex_format = 456789123;
	base.render_pass = 1;
	base.primitive = RD::RENDER_PRIMITIVE_TRIANGLES;
	base.rasterization.cull_mode = RD::POLYGON_CULL_BACK;
	base.multisample.sample_count = RD::TEXTURE_SAMPLES_4;
	base.depth_stencil.enable_depth_test = true;
	base.depth_stencil.enable_depth_write = true;
	base.depth_stencil.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	base.color_blend = RD::PipelineColorBlendState::create_blend();
	base.dynamic_state_flags = 1;
	base.view_count = 2;
	base.input_mask = 3;
	base.shader_semantic_hash = 0x12345678;
	base.color_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	base.depth_format = RD::DATA_FORMAT_D32_SFLOAT_S8_UINT;
	base.vrs_enabled = true;
	RD::PipelineSpecializationConstant constant;
	constant.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
	constant.constant_id = 3;
	constant.int_value = 7;
	base.specialization_constants.push_back(constant);

	auto expect_semantic_change = [&](const char *p_field, auto p_mutator) {
		Identity changed = base;
		p_mutator(changed);
		if (changed == base) {
			r_error = vformat("Field %s did not change pipeline identity.", p_field);
			return false;
		}
		if (changed.get_stable_diagnostic_string() == base.get_stable_diagnostic_string()) {
			r_error = vformat("Field %s did not change stable diagnostics.", p_field);
			return false;
		}
		return true;
	};

	auto expect_runtime_only_change = [&](const char *p_field, auto p_mutator) {
		Identity changed = base;
		p_mutator(changed);
		if (changed == base) {
			r_error = vformat("Runtime-only field %s did not change pipeline identity.", p_field);
			return false;
		}
		if (changed.get_stable_diagnostic_string() != base.get_stable_diagnostic_string()) {
			r_error = vformat("Runtime-only field %s leaked into stable diagnostics.", p_field);
			return false;
		}
		return true;
	};

	if (!expect_runtime_only_change("shader", [](Identity &identity) { identity.shader = RID::from_uint64(222222222); }) ||
			!expect_runtime_only_change("framebuffer_format", [](Identity &identity) { identity.framebuffer_format++; }) ||
			!expect_runtime_only_change("vertex_format", [](Identity &identity) { identity.vertex_format++; }) ||
			!expect_semantic_change("schema_version", [](Identity &identity) { identity.schema_version++; }) ||
			!expect_semantic_change("render_pass", [](Identity &identity) { identity.render_pass++; }) ||
			!expect_semantic_change("primitive", [](Identity &identity) { identity.primitive = RD::RENDER_PRIMITIVE_LINES; }) ||
			!expect_semantic_change("rasterization", [](Identity &identity) { identity.rasterization.cull_mode = RD::POLYGON_CULL_FRONT; }) ||
			!expect_semantic_change("multisample", [](Identity &identity) { identity.multisample.enable_sample_shading = true; }) ||
			!expect_semantic_change("depth", [](Identity &identity) { identity.depth_stencil.enable_depth_write = false; }) ||
			!expect_semantic_change("blend", [](Identity &identity) { identity.color_blend.attachments.write[0].enable_blend = false; }) ||
			!expect_semantic_change("dynamic_state_flags", [](Identity &identity) { identity.dynamic_state_flags++; }) ||
			!expect_semantic_change("view_count", [](Identity &identity) { identity.view_count++; }) ||
			!expect_semantic_change("input_mask", [](Identity &identity) { identity.input_mask++; }) ||
			!expect_semantic_change("shader_semantic_hash", [](Identity &identity) { identity.shader_semantic_hash++; }) ||
			!expect_semantic_change("shading_features", [](Identity &identity) { identity.shading_features = 1; }) ||
			!expect_semantic_change("color_format", [](Identity &identity) { identity.color_format = RD::DATA_FORMAT_R8G8B8A8_UNORM; }) ||
			!expect_semantic_change("depth_format", [](Identity &identity) { identity.depth_format = RD::DATA_FORMAT_D32_SFLOAT; }) ||
			!expect_semantic_change("vrs_enabled", [](Identity &identity) { identity.vrs_enabled = false; }) ||
			!expect_semantic_change("specialization", [](Identity &identity) { identity.specialization_constants.write[0].int_value = 9; })) {
		return false;
	}

	const String stable_a = base.get_stable_diagnostic_string();
	const String stable_b = base.get_stable_diagnostic_string();
	if (stable_a != stable_b || base.get_stable_diagnostic_hash() != base.get_stable_diagnostic_hash()) {
		r_error = "Stable pipeline diagnostics are not deterministic.";
		return false;
	}
	if (stable_a.contains(String::num_uint64(base.shader.get_id())) ||
			stable_a.contains(String::num_uint64(base.framebuffer_format)) ||
			stable_a.contains(String::num_uint64(base.vertex_format))) {
		r_error = "Stable pipeline diagnostics contain runtime-only identifiers.";
		return false;
	}
	return true;
}
