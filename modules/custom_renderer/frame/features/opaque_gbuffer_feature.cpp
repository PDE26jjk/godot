/**************************************************************************/
/*  opaque_gbuffer_feature.cpp                                                */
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


#include "frame/features/opaque_gbuffer_feature.h"

#include "frame/render_feature.h"
#include "frame/scene_context.h"
#include "gpu/clustered_deferred_contracts.h"
#include "gpu/gpu_batching_abi.h"
#include "frame/clustered_shading_strategy_internal.h"
#include "servers/rendering/rendering_device_binds.h"
#include "shaders/clustered_deferred_surface.glsl.gen.h"

void OpaqueGBufferFeature::Variant::apply_to_pipeline_identity(CustomPipelineCache::Identity &r_identity) const {
	r_identity.shader_semantic_hash = material_shader_semantic_hash(shader_source.utf8().get_data());
	r_identity.shading_features = features;
	r_identity.color_blend = RD::PipelineColorBlendState::create_disabled(base_color_count + outputs.size());
}

bool OpaqueGBufferFeature::build_variant(const SurfaceOutputs &p_outputs, const Vector<StringName> &p_enabled,
		const String &p_shader_source, uint32_t p_base_color_count, ShadingFeatureMask p_features,
		Variant &r_variant, String &r_error) {
	Variant variant;
	if (!p_outputs.select(p_enabled, variant.outputs, r_error)) {
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	if (rd && uint64_t(p_base_color_count) + variant.outputs.size() > rd->limit_get(RD::LIMIT_MAX_FRAMEBUFFER_COLOR_ATTACHMENTS)) {
		r_error = "The enabled surface outputs exceed the available color attachments.";
		return false;
	}
	variant.features = p_features;
	variant.base_color_count = p_base_color_count;
	if (!SurfaceOutputs::assemble_shader(p_shader_source, p_base_color_count, variant.outputs,
				variant.shader_source, r_error)) {
		return false;
	}
	r_variant = variant;
	return true;
}

Vector<ResourceHandle> OpaqueGBufferFeature::declare_targets(FrameGraph &p_graph, FrameGraph::PassBuilder &p_pass,
		const Vector<ResourceHandle> &p_base_colors, ResourceHandle p_depth, const Variant &p_variant,
		RD::DrawFlags p_flags) {
	ERR_FAIL_COND_V(p_base_colors.size() != p_variant.base_color_count, {});
	Vector<ResourceHandle> attachments = p_base_colors;
	Vector<ResourceHandle> outputs;
	for (const SurfaceOutputs::Chunk &chunk : p_variant.outputs) {
		TextureDesc texture = chunk.attachment;
		texture.usage_bits |= RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
		const ResourceHandle handle = p_graph.create_texture(chunk.name, texture);
		outputs.push_back(handle);
		attachments.push_back(handle);
	}
	Vector<Color> clears;
	clears.resize(attachments.size());
	clears.fill(Color(0.0, 0.0, 0.0, 0.0));
	if (p_depth.is_valid()) {
		attachments.push_back(p_depth);
	}
	for (ResourceHandle attachment : attachments) {
		p_pass.write(attachment);
	}
	p_pass.render_target(attachments, p_flags, clears);
	return outputs;
}

bool OpaqueGBufferFeature::run_device_self_test(String &r_error) {
	class OutputFeature : public RenderFeature {
	public:
		StringName get_name() const override { return "test_mask"; }
		void declare_surface_outputs(SurfaceOutputs &p_outputs) override {
			SurfaceOutputs::Chunk mask;
			mask.name = "material_mask";
			mask.attachment.usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
			mask.expression = "vec4(0.0, 1.0, 0.0, 1.0)";
			p_outputs.add(mask);
		}
	} output_feature;
	RenderFeatureRegistry registry;
	if (!registry.add(output_feature, r_error) || !registry.initialize(r_error)) {
		return false;
	}

	const char *shader_source = R"glsl(
#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	const vec2 corners[3] = vec2[](vec2(-1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
	gl_Position = vec4(corners[gl_VertexIndex], 0.0, 1.0);
}
#[fragment]
#version 450
#VERSION_DEFINES
layout(location = 0) out vec4 color_out;
// CUSTOM_RENDERER_SURFACE_OUTPUT_DECLARATIONS
void main() {
	color_out = vec4(1.0, 0.0, 0.0, 1.0);
// CUSTOM_RENDERER_SURFACE_OUTPUT_WRITES
}
)glsl";

	Variant without_output;
	Variant with_output;
	const SurfaceOutputs &outputs = registry.get_surface_outputs();
	const Vector<StringName> enabled{ output_feature.get_name() };
	if (!build_variant(outputs, {}, shader_source, 1, 0, without_output, r_error) ||
			!build_variant(outputs, enabled, shader_source, 1, 0, with_output, r_error)) {
		return false;
	}
	CustomPipelineCache::Identity before;
	CustomPipelineCache::Identity after;
	without_output.apply_to_pipeline_identity(before);
	with_output.apply_to_pipeline_identity(after);
	if (!without_output.outputs.is_empty() || with_output.outputs.size() != 1 ||
			!with_output.shader_source.contains("layout(location = 1) out vec4 cr_surface_material_mask;") ||
			before.shader_semantic_hash == after.shader_semantic_hash || before == after) {
		r_error = "enabling a surface output did not change its shader and pipeline identity";
		return false;
	}

	// The real scene-record variant still accepts its version define with a chunk inserted.
	Variant records;
	const String records_source = String(clustered_deferred_surface_shader_glsl).replace(
			"#VERSION_DEFINES", "#define GPU_SCENE_RECORDS");
	if (!build_variant(outputs, enabled, records_source, 5, 0, records, r_error)) {
		return false;
	}
	Ref<RDShaderFile> file;
	file.instantiate();
	if (file->parse_versions_from_text(records.shader_source) != OK ||
			!records.shader_source.contains("#define GPU_SCENE_RECORDS") ||
			!records.shader_source.contains("layout(location = 5) out vec4 cr_surface_material_mask;")) {
		r_error = "surface chunks are incompatible with the scene-record shader variant";
		return false;
	}

	RenderingDevice *rd = RD::get_singleton();
	FrameSize size;
	size.internal_size = size.target_size = Vector2i(4, 4);
	FrameGraph graph;
	graph.set_dump_suppressed(true);
	graph.set_validation_enabled(true);
	SceneContext context;
	TextureDesc color_desc;
	color_desc.usage_bits |= RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	Vector<uint8_t> base_pixels;
	RID previous_target;
	for (const Variant &variant : { without_output, with_output }) {
		context.begin_inputs(graph, size, RD::DATA_FORMAT_R8G8B8A8_UNORM,
				Transform3D(), Projection(), false, 0);
		registry.build(context);
		const ResourceHandle color = graph.create_texture("opaque color", color_desc);
		graph.export_resource(color);
		auto pass = graph.add_pass("Opaque surface outputs", PASS_RASTER, ANCHOR_OPAQUE);
		const auto extra = declare_targets(graph, pass, { color }, {}, variant, RD::DRAW_CLEAR_ALL);
		RID pipeline;
		pass.record([](FrameGraph::PassContext &p_context, void *p_data) {
			RenderingDevice *device = RD::get_singleton();
			device->draw_list_bind_render_pipeline(p_context.draw_list, *static_cast<RID *>(p_data));
			device->draw_list_draw(p_context.draw_list, false, 1, 3);
		}, &pipeline);
		Ref<RDShaderFile> variant_file;
		variant_file.instantiate();
		if (!graph.compile(r_error) || variant_file->parse_versions_from_text(variant.shader_source) != OK) {
			r_error = "the surface output graph or shader did not compile";
			return false;
		}
		const RID target = graph.get_pass_framebuffer(pass.get_handle());
		if (!target.is_valid() || target == previous_target) {
			r_error = "the surface output did not create a framebuffer for the new attachments";
			return false;
		}
		previous_target = target;
		const RID shader = rd->shader_create_from_spirv(variant_file->get_spirv_stages(), "FrameGraphSurfaceOutputs");
		if (!shader.is_valid()) {
			r_error = "the surface output shader was not created";
			return false;
		}
		CustomPipelineCache cache;
		CustomPipelineCache::Identity identity;
		identity.shader = shader;
		identity.framebuffer_format = rd->framebuffer_get_format(target);
		variant.apply_to_pipeline_identity(identity);
		pipeline = cache.get_pipeline(identity, RSE::PIPELINE_SOURCE_DRAW);
		const bool executed = pipeline.is_valid() && graph.execute(r_error) && graph.get_reports().is_empty();
		cache.release();
		rd->free_rid(shader);
		if (!executed) {
			r_error = "the surface output pass did not execute cleanly";
			return false;
		}
		const Vector<uint8_t> pixels = rd->texture_get_data(graph.get_texture_rid(color), 0);
		if (pixels.size() != 64 || pixels[0] != 255 || pixels[1] != 0) {
			r_error = "the base surface did not draw the expected color";
			return false;
		}
		if (extra.is_empty()) {
			base_pixels = pixels;
		} else {
			const Vector<uint8_t> mask = rd->texture_get_data(graph.get_texture_rid(extra[0]), 0);
			if (mask.size() != 64 || mask[0] != 0 || mask[1] != 255 || pixels != base_pixels) {
				r_error = "the additional surface output was not written or changed the base output";
				return false;
			}
		}
		context.end();
	}
	return true;
}
