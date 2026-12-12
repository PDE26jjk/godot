/**************************************************************************/
/*  shading_bindings.cpp                                                      */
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


// Filled by task 5.2 of the frame architecture change.
// See docs/frame_architecture_execution.md for the agreement it follows.

#include "frame/shading_bindings.h"

#include "frame/render_feature.h"
#include "frame/scene_context.h"
#include "core/custom_pipeline_cache.h"
#include "servers/rendering/rendering_device_binds.h"

ShadingBindings::~ShadingBindings() {
	release();
}

void ShadingBindings::declare_optional(const StringName &p_name, Fallback p_fallback, uint32_t p_binding) {
	ERR_FAIL_COND(declaring_feature.is_empty());
	if (p_name.is_empty() || p_fallback <= NO_FALLBACK || p_fallback >= FALLBACK_COUNT) {
		declaration_error = vformat("Render feature '%s' declared an invalid default for '%s'.", declaring_feature, p_name);
		return;
	}
	Binding &binding = entries[p_name];
	const ResourceKind kind = p_fallback == EMPTY_STORAGE_BUFFER ? RESOURCE_BUFFER : RESOURCE_TEXTURE;
	if ((binding.fallback != NO_FALLBACK && binding.fallback != p_fallback) ||
			(!binding.producer.is_empty() && binding.kind != kind)) {
		declaration_error = vformat("Conflicting default for shading binding '%s' in feature '%s'.", p_name, declaring_feature);
		return;
	}
	binding.kind = kind;
	binding.fallback = p_fallback;
	binding.fallback_name = "Default for " + String(p_name);

	Layout *layout = layouts.getptr(declaring_feature);
	if (!layout) {
		// RenderingDevice also caps bound sets at 16, including reserved set zero.
		const uint32_t set = layouts.size() + 1;
		RenderingDevice *rd = RD::get_singleton();
		if (set >= 16 || (rd && set >= rd->limit_get(RD::LIMIT_MAX_BOUND_UNIFORM_SETS))) {
			declaration_error = vformat("Render feature '%s' exceeds the available descriptor sets.", declaring_feature);
			return;
		}
		layout = &layouts.insert(declaring_feature, Layout())->value;
		layout->index = set;
	}
	for (const Layout::Input &input : layout->inputs) {
		if (input.binding == p_binding) {
			declaration_error = vformat("Render feature '%s' uses descriptor binding %d more than once.", declaring_feature, p_binding);
			return;
		}
	}
	layout->inputs.push_back({ p_name, p_binding });
}

void ShadingBindings::offer(const StringName &p_name, ResourceKind p_kind) {
	ERR_FAIL_COND(declaring_feature.is_empty());
	if (p_name.is_empty() || (p_kind != RESOURCE_TEXTURE && p_kind != RESOURCE_BUFFER)) {
		declaration_error = vformat("Render feature '%s' offered an invalid shading binding '%s'.", declaring_feature, p_name);
		return;
	}
	Binding &binding = entries[p_name];
	if (!binding.producer.is_empty()) {
		declaration_error = vformat("Shading binding '%s' has two enabled producers: '%s' and '%s'.",
				p_name, binding.producer, declaring_feature);
		return;
	}
	if (binding.fallback != NO_FALLBACK && binding.kind != p_kind) {
		declaration_error = vformat("Shading binding '%s' from feature '%s' does not match its default type.",
				p_name, declaring_feature);
		return;
	}
	binding.kind = p_kind;
	binding.producer = declaring_feature;
}

RID ShadingBindings::_get_fallback(Fallback p_fallback) {
	RID &rid = fallback_rids[p_fallback];
	if (rid.is_valid()) {
		return rid;
	}
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	if (p_fallback == EMPTY_STORAGE_BUFFER) {
		Vector<uint8_t> zero;
		zero.resize(16);
		zero.fill(0);
		rid = rd->storage_buffer_create(zero.size(), zero);
	} else {
		Vector<uint8_t> pixels;
		pixels.resize(4);
		pixels.fill(p_fallback == WHITE_TEXTURE ? 255 : 0);
		RD::TextureFormat format;
		format.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
		format.width = 1;
		format.height = 1;
		format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		rid = rd->texture_create(format, RD::TextureView(), { pixels });
	}
	return rid;
}

void ShadingBindings::release() {
	RenderingDevice *rd = RD::get_singleton();
	for (RID &rid : fallback_rids) {
		if (rd && rid.is_valid()) {
			rd->free_rid(rid);
		}
		rid = RID();
	}
}

void ShadingBindings::Frame::_begin(ShadingBindings &p_bindings, FrameGraph &p_graph) {
	clear();
	bindings = &p_bindings;
	graph = &p_graph;
}

void ShadingBindings::Frame::clear() {
	bindings = nullptr;
	graph = nullptr;
	publisher = StringName();
	published.clear();
	for (ResourceHandle &handle : defaults) {
		handle = ResourceHandle();
	}
}

bool ShadingBindings::Frame::publish(const StringName &p_name, ResourceHandle p_resource) {
	ERR_FAIL_COND_V(!bindings || publisher.is_empty(), false);
	const Binding *binding = bindings->entries.getptr(p_name);
	const FrameGraph::ResourceRecord *resource = graph->get_resource(p_resource);
	ERR_FAIL_COND_V_MSG(!binding || binding->producer != publisher || !resource ||
					resource->kind != binding->kind || published.has(p_name),
			false, vformat("Feature '%s' cannot publish shading binding '%s'.", publisher, p_name));
	published.insert(p_name, p_resource);
	return true;
}

ResourceHandle ShadingBindings::Frame::read_optional(FrameGraph::PassBuilder &p_pass,
		const StringName &p_name, bool p_defaults_only) {
	ERR_FAIL_NULL_V(bindings, ResourceHandle());
	ResourceHandle handle;
	if (const ResourceHandle *resource = p_defaults_only ? nullptr : published.getptr(p_name)) {
		handle = *resource;
	} else if (const Binding *binding = bindings->entries.getptr(p_name)) {
		if (binding->fallback != NO_FALLBACK) {
			ResourceHandle &fallback = defaults[binding->fallback];
			if (!fallback.is_valid()) {
				const RID rid = bindings->_get_fallback(binding->fallback);
				if (rid.is_valid()) {
					const StringName &name = binding->fallback_name;
					fallback = binding->kind == RESOURCE_BUFFER ? graph->external_buffer(name, rid) :
																 graph->external_texture(name, rid);
				}
			}
			handle = fallback;
		}
	}
	p_pass.read_optional(p_name, handle);
	if (graph->should_dump()) {
		const Binding *binding = bindings->entries.getptr(p_name);
		graph->set_pass_detail(p_pass.get_handle(), "optional_" + String(p_name),
				!p_defaults_only && published.has(p_name) && binding ? String(binding->producer) : (handle.is_valid() ? String("default") : String("missing")));
	}
	return handle;
}

ShadingBindings::DescriptorSet ShadingBindings::Frame::read_set(FrameGraph::PassBuilder &p_pass,
		const StringName &p_feature, bool p_defaults_only) {
	ERR_FAIL_NULL_V(bindings, DescriptorSet());
	const Layout *layout = bindings->layouts.getptr(p_feature);
	ERR_FAIL_NULL_V_MSG(layout, DescriptorSet(), vformat("Render feature '%s' has no descriptor layout.", p_feature));
	DescriptorSet set;
	set.index = layout->index;
	for (const Layout::Input &input : layout->inputs) {
		set.reads.push_back({ input.binding, read_optional(p_pass, input.name, p_defaults_only) });
	}
	return set;
}

ShadingFeatureMask ShadingBindings::DescriptorSet::get_mask() const {
	return index == 0 || index > 64 ? 0 : (ShadingFeatureMask(1) << (index - 1));
}

RID ShadingBindings::DescriptorSet::create(FrameGraph::PassContext &p_pass, RID p_shader, RID p_sampler) const {
	ERR_FAIL_COND_V(index == 0 || !p_shader.is_valid(), RID());
	RenderingDevice *rd = RD::get_singleton();
	ERR_FAIL_NULL_V(rd, RID());
	Vector<RD::Uniform> uniforms;
	Vector<ResourceHandle> resources;
	for (const Read &read : reads) {
		RD::Uniform uniform;
		uniform.binding = read.binding;
		RID resource;
		if (read.resource.kind == RESOURCE_BUFFER) {
			uniform.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			resource = p_pass.buffer(read.resource);
		} else {
			ERR_FAIL_COND_V(!p_sampler.is_valid(), RID());
			uniform.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
			uniform.append_id(p_sampler);
			resource = p_pass.texture(read.resource);
		}
		ERR_FAIL_COND_V(!resource.is_valid(), RID());
		uniform.append_id(resource);
		uniforms.push_back(uniform);
		resources.push_back(read.resource);
	}
	return p_pass.uniform_set(p_shader, index, uniforms, resources);
}

bool ShadingBindings::run_device_self_test(String &r_error) {
	class Producer : public RenderFeature {
	public:
		StringName name;
		RID texture;
		explicit Producer(const char *p_name) : name(p_name) {}
		StringName get_name() const override { return name; }
		void declare_bindings(ShadingBindings &p_bindings) override {
			p_bindings.offer("indirect_lighting", RESOURCE_TEXTURE);
		}
		void publish_bindings(SceneContext &p_scene) override {
			if (texture.is_valid()) {
				p_scene.get_shading_bindings().publish("indirect_lighting",
						p_scene.get_graph().external_texture("probe result", texture));
			}
		}
	};
	class Consumer : public RenderFeature {
	public:
		ResourceHandle indirect;
		ResourceHandle storage;
		RID indirect_rid;
		RID storage_rid;
		StringName get_name() const override { return "lighting"; }
		void declare_bindings(ShadingBindings &p_bindings) override {
			p_bindings.declare_optional("indirect_lighting", BLACK_TEXTURE);
			p_bindings.declare_optional("empty_data", EMPTY_STORAGE_BUFFER, 1);
		}
		void add_passes(FrameGraph &p_graph, SceneContext &p_scene) override {
			auto pass = p_graph.add_pass("Read shading bindings", PASS_UNSAFE, ANCHOR_LIGHTING);
			auto &bindings = p_scene.get_shading_bindings();
			indirect = bindings.read_optional(pass, "indirect_lighting");
			storage = bindings.read_optional(pass, "empty_data");
			bindings.read_optional(pass, "without_default");
			pass.record([](FrameGraph::PassContext &p_context, void *p_data) {
				auto &consumer = *static_cast<Consumer *>(p_data);
				consumer.indirect_rid = p_context.texture(consumer.indirect);
				consumer.storage_rid = p_context.buffer(consumer.storage);
			}, this);
		}
	};
	Producer first("probe_volume");
	Producer second("screen_space");
	Consumer consumer;
	{
		RenderFeatureRegistry conflict;
		String error;
		if (!conflict.add(first, error) || !conflict.add(second, error) ||
				conflict.initialize(error) || !error.contains("indirect_lighting") ||
				!error.contains("probe_volume") || !error.contains("screen_space")) {
			r_error = "two producers did not fail initialization with both feature names";
			return false;
		}
	}
	RenderFeatureRegistry registry;
	if (!registry.add(consumer, r_error) || !registry.add(first, r_error) || !registry.initialize(r_error)) {
		return false;
	}
	FrameSize size;
	size.internal_size = size.target_size = Vector2i(8, 6);
	FrameGraph graph;
	graph.set_dump_suppressed(true);
	graph.set_validation_enabled(true);
	SceneContext context;
	auto render = [&]() {
		context.begin_inputs(graph, size, RD::DATA_FORMAT_R8G8B8A8_UNORM,
				Transform3D(), Projection(), false, 0);
		registry.build(context);
		return graph.compile(r_error) && graph.execute(r_error);
	};
	if (!render()) {
		return false;
	}
	const auto &reports = graph.get_reports();
	if (reports.size() != 1 || reports[0].kind != FrameGraph::ValidationReport::OPTIONAL_WITHOUT_DEFAULT ||
			!reports[0].message.contains("without_default")) {
		r_error = "a missing optional default was not reported";
		return false;
	}
	if (!consumer.indirect_rid.is_valid() || !consumer.storage_rid.is_valid()) {
		r_error = "optional reads did not resolve their neutral resources";
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	const Vector<uint8_t> black = rd->texture_get_data(consumer.indirect_rid, 0);
	const Vector<uint8_t> empty = rd->buffer_get_data(consumer.storage_rid);
	if (black != Vector<uint8_t>{ 0, 0, 0, 0 } || empty.size() != 16 ||
			empty != Vector<uint8_t>{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }) {
		r_error = "optional reads did not provide neutral data";
		return false;
	}
	context.end();

	RD::TextureFormat format;
	format.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	format.width = 1;
	format.height = 1;
	format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	first.texture = rd->texture_create(format, RD::TextureView());
	const bool used_producer = first.texture.is_valid() && render() && consumer.indirect_rid == first.texture;
	context.end();
	if (first.texture.is_valid()) {
		rd->free_rid(first.texture);
	}
	if (!used_producer) {
		r_error = "the published shading binding did not replace the neutral default";
	}
	return used_producer;
}

bool ShadingBindings::run_descriptor_self_test(String &r_error) {
	class DescriptorProbe : public RenderFeature {
	public:
		StringName name;
		Fallback fallback;
		DescriptorSet reads;
		RID shader;
		RID sampler;
		RID descriptor_set;

		DescriptorProbe(const char *p_name, Fallback p_fallback) : name(p_name), fallback(p_fallback) {}
		StringName get_name() const override { return name; }
		void declare_bindings(ShadingBindings &p_bindings) override {
			p_bindings.declare_optional(name, fallback);
		}
		void add_passes(FrameGraph &p_graph, SceneContext &p_scene) override {
			auto pass = p_graph.add_pass(name, PASS_UNSAFE, ANCHOR_UPDATE);
			reads = p_scene.get_shading_bindings().read_set(pass, name);
			pass.record([](FrameGraph::PassContext &p_context, void *p_data) {
				auto &probe = *static_cast<DescriptorProbe *>(p_data);
				probe.descriptor_set = probe.reads.create(p_context, probe.shader, probe.sampler);
			}, this);
		}
	};
	DescriptorProbe illumination("illumination", WHITE_TEXTURE);
	DescriptorProbe temporal("temporal", EMPTY_STORAGE_BUFFER);
	RenderFeatureRegistry registry;
	if (!registry.add(illumination, r_error) || !registry.add(temporal, r_error) || !registry.initialize(r_error)) {
		return false;
	}

	Ref<RDShaderFile> file;
	file.instantiate();
	const char *source = R"glsl(
#[compute]
#version 450
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer Result { vec4 value; } result_data;
layout(set = 1, binding = 0) uniform sampler2D illumination_input;
layout(set = 2, binding = 0, std430) readonly buffer History { vec4 value; } history_data;
void main() {
	result_data.value = texelFetch(illumination_input, ivec2(0), 0) + history_data.value;
}
)glsl";
	if (file->parse_versions_from_text(source) != OK) {
		r_error = "unable to compile the feature descriptor test shader";
		return false;
	}
	RenderingDevice *rd = RD::get_singleton();
	const RID shader = rd->shader_create_from_spirv(file->get_spirv_stages(), "FrameGraphFeatureSets");
	const RID sampler = rd->sampler_create(RD::SamplerState());
	illumination.shader = temporal.shader = shader;
	illumination.sampler = sampler;

	FrameSize size;
	size.internal_size = size.target_size = Vector2i(4, 4);
	FrameGraph graph;
	graph.set_dump_suppressed(true);
	SceneContext context;
	context.begin_inputs(graph, size, RD::DATA_FORMAT_R8G8B8A8_UNORM,
			Transform3D(), Projection(), false, 0);
	registry.build(context);
	const bool executed = shader.is_valid() && sampler.is_valid() && graph.compile(r_error) && graph.execute(r_error);
	const bool distinct_sets = illumination.reads.index == 1 && temporal.reads.index == 2 &&
			illumination.descriptor_set.is_valid() && temporal.descriptor_set.is_valid() &&
			illumination.descriptor_set != temporal.descriptor_set;
	CustomPipelineCache::Identity base;
	base.shader = shader;
	base.shading_features = illumination.reads.get_mask();
	CustomPipelineCache::Identity expanded = base;
	expanded.shading_features |= temporal.reads.get_mask();
	const bool distinct_pipelines = !base.operator==(expanded) &&
			base.get_stable_diagnostic_hash() != expanded.get_stable_diagnostic_hash();
	context.end();
	// Alternate logical owners at the same size, then keep the second owner.
	// The physical texture must be reused, unlike bindings from an older generation.
	RID last_texture, last_set, last_fb;
	ResourceHandle previous;
	bool handover = true;
	graph.set_validation_enabled(true);
	for (int frame = 0; frame < 3 && handover; ++frame) {
		graph.begin_frame(size);
		TextureDesc desc;
		desc.usage_bits |= RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
		const ResourceHandle current = graph.create_texture(frame ? "B" : "A", desc);
		auto writer = graph.add_pass("Fill", PASS_RASTER, ANCHOR_OPAQUE);
		writer.write(current);
		writer.render_target(Vector<ResourceHandle>{ current }, RD::DRAW_CLEAR_COLOR_0, { Color() });
		writer.record([](FrameGraph::PassContext &, void *) {});
		auto reader = graph.add_pass("Sample", PASS_UNSAFE, ANCHOR_LIGHTING);
		reader.read(current);
		reader.record([](FrameGraph::PassContext &, void *) {});
		FrameGraph::PassContext pass;
		pass.graph = &graph;
		pass.pass = reader.get_handle();
		pass.name = "Sample";
		DescriptorSet binding;
		binding.index = 1;
		binding.reads.push_back({ 0, current });
		handover = graph.compile(r_error) && graph.execute(r_error) && graph.get_reports().is_empty();
		if (!handover) {
			break;
		}
		const RID texture = pass.texture(current);
		const RID fb = graph.get_pass_framebuffer(writer.get_handle());
		const RID set = binding.create(pass, shader, sampler);
		handover = texture.is_valid() && fb.is_valid() && set.is_valid();
		if (frame > 0) {
			handover = handover && last_texture == texture && (last_fb == fb) == (frame == 2) &&
					(last_set == set) == (frame == 2) && !pass.texture(previous).is_valid() &&
					graph.get_reports().size() == 1 &&
					graph.get_reports()[0].kind == FrameGraph::ValidationReport::UNDECLARED_ACCESS;
		}
		graph.end_frame();
		if (frame == 1) {
			handover = handover && !rd->framebuffer_is_valid(last_fb) && !rd->uniform_set_is_valid(last_set);
		}
		previous = current;
		last_fb = fb;
		last_set = set;
		last_texture = texture;
	}
	graph.release();
	for (const RID rid : { shader, sampler }) {
		if (rid.is_valid()) {
			rd->free_rid(rid);
		}
	}
	if (!handover) {
		r_error = "pool handover failed to invalidate old handles, sets or framebuffers";
		return false;
	}
	if (!executed || !distinct_sets || !distinct_pipelines) {
		r_error = "feature sets did not create separate uniform sets and pipeline keys for the same shader";
		return false;
	}
	return true;
}
