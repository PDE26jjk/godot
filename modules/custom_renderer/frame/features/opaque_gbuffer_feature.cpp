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

#include "frame/clustered_shading_strategy.h"

#include "frame/render_feature.h"
#include "frame/scene_context.h"
#include "gpu/clustered_deferred_contracts.h"
#include "gpu/gpu_batching_abi.h"
#include "frame/clustered_shading_strategy_internal.h"
#include "servers/rendering/rendering_device_binds.h"
#include "shaders/clustered_deferred_surface.glsl.gen.h"
#include "tools/direct_path_statistics.h"

void OpaqueGBufferFeature::Variant::apply_to_pipeline_identity(CustomPipelineCache::Identity &r_identity) const {
	r_identity.shader_semantic_hash = source_hash;
	r_identity.shading_features = features;
	r_identity.color_blend = RD::PipelineColorBlendState::create_disabled(base_color_count + outputs.size());
}

OpaqueGBufferFeature::VariantCache::Entry::~Entry() {
	pipelines.release();
	RenderingDevice *rd = RD::get_singleton();
	if (rd && shader.is_valid()) {
		rd->free_rid(shader);
	}
}

OpaqueGBufferFeature::VariantCache::~VariantCache() {
	release();
}

void OpaqueGBufferFeature::VariantCache::frame_begin(uint64_t p_engine_frame) {
	engine_frame = p_engine_frame;
	frame_open = true;
	RendererStatistics::get_singleton().set_live_surface_variants(get_live_count());
}

void OpaqueGBufferFeature::VariantCache::frame_end() {
	for (Entry *entry : entries) {
		entry->pipelines.frame_end();
	}
	frame_open = false;
}

RID OpaqueGBufferFeature::VariantCache::_compile_shader(const String &p_source, String &r_error) {
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		r_error = "A rendering device is required to build a surface variant.";
		return RID();
	}
	if (p_source.contains("#[mesh]")) {
		const int start = p_source.find("#[mesh]") + 7;
		const int split = p_source.find("#[fragment]");
		if (split <= start) {
			r_error = "A mesh surface must include its fragment stage.";
			return RID();
		}
		Vector<RD::ShaderStageSPIRVData> stages;
		// Serialize in enum order, matching shader reflection.
		for (RD::ShaderStage stage : { RD::SHADER_STAGE_FRAGMENT, RD::SHADER_STAGE_MESH }) {
			const String text = stage == RD::SHADER_STAGE_MESH ? p_source.substr(start, split - start) : p_source.substr(split + 11);
			RD::ShaderStageSPIRVData data;
			data.shader_stage = stage;
			data.spirv = rd->shader_compile_spirv_from_source(stage, text, RD::SHADER_LANGUAGE_GLSL, &r_error);
			if (data.spirv.is_empty()) {
				return RID();
			}
			stages.push_back(data);
		}
		return rd->shader_create_from_spirv(stages, "ClusteredMeshSurface");
	}
	Ref<RDShaderFile> file;
	file.instantiate();
	if (file->parse_versions_from_text(p_source) != OK) {
		r_error = "Could not compile the assembled surface shader variant.";
		return RID();
	}
	const RID shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "CustomSurfaceVariant");
	if (!shader.is_valid()) {
		r_error = "Could not create the assembled surface shader variant.";
	}
	return shader;
}

OpaqueGBufferFeature::VariantCache::Entry *OpaqueGBufferFeature::VariantCache::_acquire(
		const Variant &p_variant, String &r_error) {
	r_error = String();
	if (!frame_open || RendererStatistics::get_singleton().is_draw_list_active()) {
		r_error = "Surface variant pipelines must be requested during frame preparation.";
		return {};
	}
	Entry *entry = nullptr;
	int oldest = -1;
	for (int i = 0; i < entries.size(); i++) {
		Entry *candidate = entries[i];
		if (candidate->features == p_variant.features && candidate->source == p_variant.shader_source) {
			entry = candidate;
			break;
		}
		// A variant used by any view in this frame may still be needed by its passes.
		if (candidate->last_frame != engine_frame &&
				(oldest < 0 || candidate->last_use < entries[oldest]->last_use)) {
			oldest = i;
		}
	}
	const bool new_variant = !entry;
	const bool cache_full = uint32_t(entries.size()) >= budget;
	if (new_variant) {
		if (cache_full && oldest < 0) {
			r_error = vformat("The surface shader variant budget (%d) is exhausted for frame %d. Use a runtime binding for another feature combination.",
					budget, engine_frame);
			return {};
		}
		const RID shader = _compile_shader(p_variant.shader_source, r_error);
		if (!shader.is_valid()) {
			return {};
		}
		entry = memnew(Entry);
		entry->source = p_variant.shader_source;
		entry->features = p_variant.features;
		entry->shader = shader;
	}
	entry->last_frame = engine_frame;
	entry->last_use = ++use_count;
	if (new_variant) {
		if (cache_full) {
			memdelete(entries[oldest]);
			entries.write[oldest] = entry;
		} else {
			entries.push_back(entry);
		}
		RendererStatistics::get_singleton().set_live_surface_variants(get_live_count());
	}
	return entry;
}

RID OpaqueGBufferFeature::VariantCache::warm_shader(const Variant &p_variant, String &r_error) {
	Entry *entry = _acquire(p_variant, r_error);
	return entry ? entry->shader : RID();
}

OpaqueGBufferFeature::VariantCache::Pipeline OpaqueGBufferFeature::VariantCache::get_pipeline(
		const Variant &p_variant, const CustomPipelineCache::Identity &p_identity,
		RSE::PipelineSource p_source, String &r_error) {
	Entry *entry = _acquire(p_variant, r_error);
	if (!entry) {
		return {};
	}
	CustomPipelineCache::Identity identity = p_identity;
	identity.shader = entry->shader;
	p_variant.apply_to_pipeline_identity(identity);
	const RID pipeline = entry->pipelines.get_pipeline(identity, p_source);
	if (!pipeline.is_valid()) {
		r_error = "Could not create the render pipeline for the surface shader variant.";
		return {};
	}
	return { entry->shader, pipeline };
}

bool OpaqueGBufferFeature::VariantCache::warm_up(const Vector<WarmupRequest> &p_requests, String &r_error) {
	for (const WarmupRequest &request : p_requests) {
		if (!request.variant) {
			r_error = "A surface warm-up request has no variant.";
			return false;
		}
		if (!get_pipeline(*request.variant, request.identity, RSE::PIPELINE_SOURCE_SURFACE, r_error).pipeline.is_valid()) {
			return false;
		}
	}
	return true;
}

void OpaqueGBufferFeature::VariantCache::release() {
	for (Entry *entry : entries) {
		memdelete(entry);
	}
	entries.clear();
	frame_open = false;
	RendererStatistics::get_singleton().set_live_surface_variants(0);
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
	variant.source_hash = material_shader_semantic_hash(variant.shader_source.utf8().get_data());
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
	CustomPipelineCache::Identity base_target;
	CustomPipelineCache::Identity extended_target;
	for (const Variant &variant : { without_output, with_output }) {
		context.begin_inputs(graph, size, RD::DATA_FORMAT_R8G8B8A8_UNORM,
				Transform3D(), Projection(), false, 0);
		registry.build(context);
		const ResourceHandle color = graph.create_texture("opaque color", color_desc);
		graph.export_resource(color);
		auto pass = graph.add_pass(SNAME("Opaque surface outputs"), PASS_RASTER, ANCHOR_OPAQUE);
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
		if (extra.is_empty()) {
			base_target.framebuffer_format = identity.framebuffer_format;
		} else {
			extended_target.framebuffer_format = identity.framebuffer_format;
		}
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

	Variant third = with_output;
	third.features = 1;
	Variant fourth = with_output;
	fourth.features = 2;
	VariantCache cache(3);
	cache.frame_begin(1);
	if (!cache.warm_up({ { &without_output, base_target }, { &with_output, extended_target },
				{ &third, extended_target } },
				r_error)) {
		return false;
	}
	const auto third_pipeline = cache.get_pipeline(third, extended_target, RSE::PIPELINE_SOURCE_DRAW, r_error);
	const auto oldest = cache.get_pipeline(with_output, extended_target, RSE::PIPELINE_SOURCE_DRAW, r_error);
	const auto base_pipeline = cache.get_pipeline(without_output, base_target, RSE::PIPELINE_SOURCE_DRAW, r_error);
	// Refresh the third entry, making the extended variant the least recently used.
	cache.get_pipeline(third, extended_target, RSE::PIPELINE_SOURCE_DRAW, r_error);
	if (!third_pipeline.pipeline.is_valid() || !oldest.pipeline.is_valid() || !base_pipeline.pipeline.is_valid() ||
			cache.get_live_count() != 3 ||
			cache.get_pipeline(fourth, extended_target, RSE::PIPELINE_SOURCE_DRAW, r_error).pipeline.is_valid() ||
			!r_error.contains("budget (3)") ||
			RendererStatistics::get_singleton().get_frame_snapshot().live_surface_variants != 3) {
		r_error = "surface warm-up or per-frame variant budget did not work";
		return false;
	}
	cache.frame_end();
	cache.frame_begin(2);
	const auto replacement = cache.get_pipeline(fourth, extended_target, RSE::PIPELINE_SOURCE_DRAW, r_error);
	const bool evicted_oldest = !rd->render_pipeline_is_valid(oldest.pipeline) &&
			rd->render_pipeline_is_valid(base_pipeline.pipeline) &&
			rd->render_pipeline_is_valid(third_pipeline.pipeline);
	cache.frame_end();
	if (!replacement.pipeline.is_valid() || !evicted_oldest || cache.get_live_count() != 3) {
		r_error = "surface variant cache did not evict its least recently used entry";
		return false;
	}
	return true;
}

bool OpaqueGBufferFeature::has_work(uint32_t p_deferred_draws, bool p_has_records) {
	return p_deferred_draws != 0 || p_has_records;
}

void OpaqueGBufferFeature::add_passes(FrameGraph &p_graph, SceneContext &p_scene) {
	auto &frame = passes;
	if (!resources.deferred_active || !has_work(frame.deferred_draws, !resources.scene_store->registrations.scene_entries.is_empty())) {
		p_graph.skip_pass("Record Opaque Surface Pass", ANCHOR_OPAQUE, "No active deferred surfaces or GPU scene records");
		return;
	}
	frame.gbuffer = {
		p_graph.external_texture(SNAME("G-buffer Position"), resources.deferred_position_texture),
		p_graph.external_texture(SNAME("G-buffer Normal Roughness"), resources.deferred_normal_roughness_texture),
		p_graph.external_texture(SNAME("G-buffer Albedo"), resources.deferred_albedo_texture),
		p_graph.external_texture(SNAME("G-buffer Material"), resources.deferred_material_texture),
		p_graph.external_texture(SNAME("G-buffer Emission"), resources.deferred_emission_texture),
	};
	frame.depth = p_graph.external_texture(SNAME("Opaque Depth"), resources.deferred_depth_texture);
	auto pass = p_graph.add_pass(SNAME("Record Opaque Surface Pass"), PASS_RASTER, ANCHOR_OPAQUE);
	if (p_graph.should_dump()) {
		p_graph.set_pass_detail(pass.get_handle(), "material_pages", resources.indexed_pages ? "nonuniform_table" : "fixed_bindings");
		pass.describe(get_name(), vformat("%d deferred draw items, %d GPU scene instances",
				frame.deferred_draws, resources.scene_store->registrations.scene_entries.size()));
	}
	if (p_graph.audits_bindings()) {
		for (const auto &item : resources.draw_items) {
			if (item.deferred_eligible) {
				pass.read_binding(item.deferred_pipeline);
				pass.read_binding(item.deferred_uniform_set);
				pass.read_binding(item.vertex_array);
				pass.read_binding(item.index_array);
			}
		}
		if (frame.scene_commands.is_valid()) {
			pass.read_binding(frame.scene_surface_set);
			for (RID pipeline : resources.scene_group_pipelines) {
				pass.read_binding(pipeline);
			}
			for (uint32_t i = 0; i < resources.geometry_pool->get_page_count(); ++i) {
				pass.read_binding(resources.geometry_pool->get_page_vertex_array(i));
				pass.read_binding(resources.geometry_pool->get_page_index_array(i));
			}
		}
	}
	pass.read(passes.routed.draws);
	if (frame.scene_commands.is_valid()) {
		pass.read(frame.scene_records);
		pass.indirect_draw(frame.scene_commands, frame.scene_counts);
		if (resources.mesh_surfaces) {
			pass.read(frame.mesh_records);
			const uint32_t count = resources.geometry_pool->get_page_count();
			// Intern labels once. Handles and borrowed sets are local to this call.
			while (mesh_pages.size() < count) {
				const uint32_t index = mesh_pages.size();
				MeshPage page;
				page.vertex_name = vformat("Mesh vertices %d", index);
				page.index_name = vformat("Mesh indices %d", index);
				mesh_pages.push_back(page);
			}
			for (uint32_t i = 0; i < count; ++i) {
				MeshPage &page = mesh_pages[i];
				page.set = RID();
				page.vertices = p_graph.external_buffer(page.vertex_name, resources.geometry_pool->get_page_vertices(i));
				page.indices = p_graph.external_buffer(page.index_name, resources.geometry_pool->get_page_indices(i));
				pass.read(page.vertices);
				pass.read(page.indices);
			}
		}
		if (p_graph.should_dump()) {
			p_graph.set_pass_detail(pass.get_handle(), "geometry", resources.mesh_surfaces ? "mesh_tasks_indirect_count" : "indexed_indirect_count");
		}
	}
	for (ResourceHandle resource : frame.gbuffer) {
		pass.write(resource);
	}
	pass.write(frame.depth);
	for (int i = 0; i < resources.extra_attachments.size(); ++i) {
		const StringName name = resources.surface_variant.outputs[i].name;
		const ResourceHandle output = p_graph.external_texture(name, resources.extra_attachments[i]);
		pass.write(output);
		p_scene.publish_surface_output(name, output);
	}
	const Color zero(0.0, 0.0, 0.0, 0.0);
	if (clears.size() != resources.color_count()) {
		clears.resize(resources.color_count());
		clears.fill(zero);
		clears.write[1] = Color(0.5, 0.5, 1.0, 1.0);
	}
	pass.render_target(resources.deferred_framebuffer, RD::DRAW_CLEAR_ALL, clears, FrameConventions::get().depth_clear);
	pass.record([](FrameGraph::PassContext &p_pass, void *p_data) {
		static_cast<OpaqueGBufferFeature *>(p_data)->_record(p_pass);
	}, this);
}

void OpaqueGBufferFeature::_record(FrameGraph::PassContext &p_pass) {
	RenderingDevice *rd = RD::get_singleton();
	const RD::DrawListID surface_draw_list = p_pass.draw_list;
	const auto routed_draws = p_pass.read_list<ClusteredSurfaceResources::DrawItem>(passes.routed.draws);
	rd->draw_command_begin_label("CR: Deferred Surface");
	RendererStatistics::get_singleton().set_draw_list_active(true);
	if (passes.scene_draw_active) {
		const uint32_t scene_group_count = resources.scene_culling->get_group_count();
		for (uint32_t scene_group = 0; scene_group < scene_group_count;
				scene_group++) {
			const uint32_t scene_capacity =
					resources.scene_culling->get_group_capacity(scene_group);
			if (scene_capacity == 0) {
				continue;
			}
			const uint32_t scene_page =
					scene_group / GPUScene::CULL_CLASS_COUNT;
			const uint32_t scene_cull_class =
					scene_group % GPUScene::CULL_CLASS_COUNT;
			const RID scene_vertex_array =
					resources.geometry_pool->get_page_vertex_array(scene_page);
			const RID scene_index_array =
					resources.geometry_pool->get_page_index_array(scene_page);
			if (resources.scene_group_pipelines[scene_cull_class].is_null() ||
					scene_vertex_array.is_null() || scene_index_array.is_null()) {
				continue;
			}
			if (p_pass.graph->audits_bindings() && (!p_pass.check_binding(resources.scene_group_pipelines[scene_cull_class], "scene pipeline") ||
						!p_pass.check_binding(passes.scene_surface_set, "scene set") || !p_pass.check_binding(scene_vertex_array, "vertex array") ||
						!p_pass.check_binding(scene_index_array, "index array"))) {
				break;
			}
			rd->draw_list_bind_render_pipeline(surface_draw_list,
					resources.scene_group_pipelines[scene_cull_class]);
			rd->draw_list_bind_uniform_set(surface_draw_list,
					passes.scene_surface_set, 0);
			if (resources.mesh_surfaces) {
				MeshPage &page = mesh_pages[scene_page];
				RID &set = page.set;
				if (set.is_null()) {
					Vector<RD::Uniform> buffers;
					buffers.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_pass.buffer(page.vertices)));
					buffers.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_pass.buffer(page.indices)));
					buffers.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, p_pass.buffer(passes.mesh_records)));
					set = p_pass.uniform_set(resources.scene_surface_shader, 1, buffers, { page.vertices, page.indices, passes.mesh_records });
				}
				if (set.is_null()) {
					p_pass.error = "Mesh surface page could not be bound.";
					break;
				}
				const uint32_t first = resources.scene_culling->get_group_offset(scene_group);
				rd->draw_list_bind_uniform_set(surface_draw_list, set, 1);
				rd->draw_list_set_push_constant(surface_draw_list, &first, sizeof(first));
				rd->draw_list_draw_mesh_tasks_indirect_count(surface_draw_list, p_pass.buffer(passes.scene_commands),
						first * sizeof(GPUBatching::IndirectIndexedCommand), p_pass.buffer(passes.scene_counts),
						scene_group * sizeof(uint32_t), scene_capacity, sizeof(GPUBatching::IndirectIndexedCommand));
				continue;
			}
			rd->draw_list_bind_vertex_array(surface_draw_list,
					scene_vertex_array);
			rd->draw_list_bind_index_array(surface_draw_list,
					scene_index_array);
			rd->draw_list_draw_indirect_count(surface_draw_list, true,
					p_pass.buffer(passes.scene_commands),
					resources.scene_culling->get_group_offset(scene_group) *
							sizeof(GPUBatching::IndirectIndexedCommand),
					p_pass.buffer(passes.scene_counts),
					scene_group * sizeof(uint32_t),
					scene_capacity,
					sizeof(GPUBatching::IndirectIndexedCommand));
		}
	}
	for (const ClusteredSurfaceResources::DrawItem &item : routed_draws) {
		if (!item.deferred_eligible || item.deferred_pipeline.is_null() ||
				item.deferred_uniform_set.is_null()) {
			continue;
		}
		RendererStatistics::get_singleton().record_pipeline_bind();
		if (p_pass.graph->audits_bindings() && (!p_pass.check_binding(item.deferred_pipeline, "pipeline") ||
					!p_pass.check_binding(item.deferred_uniform_set, "surface set") || !p_pass.check_binding(item.vertex_array, "vertex array") ||
					(item.index_array.is_valid() && !p_pass.check_binding(item.index_array, "index array")))) {
			break;
		}
		rd->draw_list_bind_render_pipeline(surface_draw_list, item.deferred_pipeline);
		RendererStatistics::get_singleton().record_material_bind();
		rd->draw_list_bind_uniform_set(surface_draw_list, item.deferred_uniform_set, 0);
		RendererStatistics::get_singleton().record_vertex_array_bind();
		rd->draw_list_bind_vertex_array(surface_draw_list, item.vertex_array);
		if (item.index_array.is_valid()) {
			rd->draw_list_bind_index_array(surface_draw_list, item.index_array);
		}
		const BatchDrawIndex draw_index = { item.instance_index };
		rd->draw_list_set_push_constant(
				surface_draw_list, &draw_index, sizeof(draw_index));
		if (item.index_array.is_valid()) {
			rd->draw_list_draw(surface_draw_list, true, 1, 0);
		} else {
			rd->draw_list_draw(
					surface_draw_list, false, 1, item.vertex_count);
		}
	}
	RendererStatistics::get_singleton().set_draw_list_active(false);
	rd->draw_command_end_label();
}
