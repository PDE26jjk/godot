/**************************************************************************/
/*  temporal_stand_in_feature.cpp                                             */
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


#include "frame/features/temporal_stand_in_feature.h"

#include "frame/render_feature.h"

#ifdef DEV_ENABLED
#include "frame/history_resource.h"
#include "frame/scene_context.h"
#include "servers/rendering/rendering_device_binds.h"

namespace {

class TemporalStandIn final : public RenderFeature {
	static constexpr uint32_t CACHE_ITEMS = 16;
	static constexpr uint32_t UPDATE_BUDGET = 2;
	CrossFrameCache cache;
	RID cache_buffer;
	RID shader;
	RID pipeline;
	RID sampler;
	ResourceHandle mask;
	ResourceHandle output;
	ResourceHandle history;
	ResourceHandle coefficients;
	uint64_t frame = 0;
	bool previous_valid = false;

	bool initialize() {
		RenderingDevice *rd = RD::get_singleton();
		Ref<RDShaderFile> file;
		file.instantiate();
		const char *source = R"glsl(#[compute]
#version 450
#VERSION_DEFINES
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D mask_input;
layout(set = 0, binding = 1) uniform sampler2D previous_input;
layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D accumulated;
layout(set = 0, binding = 3, rgba16f) uniform writeonly image2D lighting;
layout(set = 0, binding = 4, std430) readonly buffer Cache { float gain[]; };
layout(push_constant, std430) uniform Params { uint has_history; };
void main() {
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(pixel, imageSize(lighting)))) {
		return;
	}
	vec3 sample_color = texelFetch(mask_input, pixel, 0).rgb * gain[(pixel.x / 32) % 16];
	vec3 value = sample_color;
	if (has_history != 0u) {
		value = mix(sample_color, texelFetch(previous_input, pixel, 0).rgb, 0.75);
	}
	imageStore(accumulated, pixel, vec4(value, 1.0));
	imageStore(lighting, pixel, vec4(value, 1.0));
}
)glsl";
		if (file->parse_versions_from_text(source) != OK) {
			file->print_errors("TemporalStandIn");
			return false;
		}
		shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "TemporalStandIn");
		if (shader.is_null()) {
			return false;
		}
		pipeline = rd->compute_pipeline_create(shader);
		sampler = rd->sampler_create(RD::SamplerState());
		const float zeros[CACHE_ITEMS] = {};
		cache_buffer = rd->storage_buffer_create(sizeof(zeros), Span(reinterpret_cast<const uint8_t *>(zeros), sizeof(zeros)));
		for (uint32_t i = 0; i < CACHE_ITEMS; ++i) {
			cache.enqueue(i);
		}
		return pipeline.is_valid() && sampler.is_valid() && cache_buffer.is_valid();
	}

	static void update_cache(FrameGraph::PassContext &p_pass, void *p_data) {
		auto &self = *static_cast<TemporalStandIn *>(p_data);
		Vector<CrossFrameCache::Item> work;
		self.cache.update(self.frame, UPDATE_BUDGET, work);
		const RID buffer = p_pass.buffer(self.coefficients);
		for (const auto &item : work) {
			const float value = 0.025f + float(item.key) * 0.002f;
			if (RD::get_singleton()->buffer_update(buffer, item.key * sizeof(float), sizeof(float), &value) != OK) {
				p_pass.error = "Temporal cache upload failed.";
				return;
			}
		}
		if (p_pass.graph->should_dump()) {
			Dictionary counters;
			counters["updated"] = work.size();
			counters["pending"] = self.cache.get_queue_size();
			p_pass.set_counters(counters);
		}
	}

	static void accumulate(FrameGraph::PassContext &p_pass, void *p_data) {
		auto &self = *static_cast<TemporalStandIn *>(p_data);
		RenderingDevice *rd = RD::get_singleton();
		const RID previous = p_pass.history(self.history, 1);
		const RID current = p_pass.history(self.history, 0);
		Vector<RD::Uniform> uniforms;
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>{ self.sampler, p_pass.texture(self.mask) }));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>{ self.sampler, previous }));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 2, current));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, p_pass.texture(self.output)));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, p_pass.buffer(self.coefficients)));
		const RID set = p_pass.uniform_set(self.shader, 0, uniforms,
				{ self.mask, self.history, self.history, self.output, self.coefficients }, { 0, 1, 0, 0, 0 });
		if (set.is_null() || previous == current) {
			p_pass.error = "Temporal bindings or history rotation failed.";
			return;
		}
		const uint32_t valid = self.previous_valid ? 1 : 0;
		rd->compute_list_bind_compute_pipeline(p_pass.compute_list, self.pipeline);
		rd->compute_list_bind_uniform_set(p_pass.compute_list, set, 0);
		rd->compute_list_set_push_constant(p_pass.compute_list, &valid, sizeof(valid));
		const Vector2i size = p_pass.frame.internal_size;
		rd->compute_list_dispatch(p_pass.compute_list, (size.x + 7) / 8, (size.y + 7) / 8, 1);
		if (p_pass.graph->should_dump()) {
			p_pass.graph->set_pass_detail(p_pass.pass, "history_valid", self.previous_valid);
		}
	}

public:
	~TemporalStandIn() override {
		RenderingDevice *rd = RD::get_singleton();
		if (rd) {
			for (RID rid : { pipeline, shader, sampler, cache_buffer }) {
				if (rid.is_valid()) {
					rd->free_rid(rid);
				}
			}
		}
	}

	StringName get_name() const override { return SNAME("temporal_stand_in"); }
	Vector<StringName> get_requirements() const override { return { SNAME("opaque_gbuffer") }; }

	void declare_surface_outputs(SurfaceOutputs &p_outputs) override {
		SurfaceOutputs::Chunk chunk;
		chunk.name = SNAME("temporal_albedo");
		chunk.expression = "vec4(albedo.rgb, 1.0)";
		p_outputs.add(chunk);
	}

	void declare_bindings(ShadingBindings &p_bindings) override {
		p_bindings.offer(SNAME("indirect_lighting"), RESOURCE_TEXTURE);
	}

	void update_scene(SceneContext &p_scene) override {
		frame = p_scene.get_frame_number();
		p_scene.set_jitter((frame & 1) ? Vector2(0.25, -0.25) : Vector2(-0.25, 0.25));
	}

	void publish_bindings(SceneContext &p_scene) override {
		FrameGraph &graph = p_scene.get_graph();
		HistoryResource *owner = p_scene.get_viewport_history();
		output = {};
		if (!owner || (shader.is_null() && !initialize()) || !cache_buffer.is_valid() || !pipeline.is_valid() || !sampler.is_valid()) {
			ERR_PRINT_ONCE("Temporal stand-in initialization failed.");
			return;
		}
		TextureDesc desc;
		desc.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		desc.usage_bits |= RD::TEXTURE_USAGE_STORAGE_BIT;
		output = graph.create_texture("Temporal indirect lighting", desc);
		previous_valid = owner->has_previous(SNAME("Temporal accumulation"), p_scene.get_internal_size()) && p_scene.get_previous_frame().valid;
		history = graph.create_history_texture("Temporal accumulation", desc, 2, owner);
		coefficients = graph.external_buffer("Temporal cache", cache_buffer, CACHE_ITEMS * sizeof(float));
		p_scene.get_shading_bindings().publish(SNAME("indirect_lighting"), output);
	}

	void add_passes(FrameGraph &p_graph, SceneContext &p_scene) override {
		if (!output.is_valid()) {
			return;
		}
		if (cache.get_queue_size() && cache.get_last_update_frame() != frame) {
			auto update = p_graph.add_pass("Update temporal cache", PASS_COPY, ANCHOR_UPDATE);
			update.write(coefficients);
			update.record(update_cache, this);
		}
		mask = p_scene.get_surface_output(SNAME("temporal_albedo"));
		if (!mask.is_valid()) {
			p_graph.skip_pass("Accumulate indirect lighting", ANCHOR_LIGHTING_INPUTS, "No surface output");
			return;
		}
		auto pass = p_graph.add_pass("Accumulate indirect lighting", PASS_COMPUTE, ANCHOR_LIGHTING_INPUTS);
		pass.read(mask);
		pass.read(coefficients);
		pass.read_history(history, 1);
		pass.write_history(history);
		pass.write(output);
		pass.record(accumulate, this);
	}
};

} // namespace
#endif

RenderFeature *create_temporal_stand_in() {
#ifdef DEV_ENABLED
	return memnew(TemporalStandIn);
#else
	return nullptr;
#endif
}
