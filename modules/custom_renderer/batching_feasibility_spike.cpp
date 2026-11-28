/**************************************************************************/
/*  batching_feasibility_spike.cpp                                        */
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

#include "batching_feasibility_spike.h"

#include "gpu_batching_abi.h"

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/json.h"
#include "core/os/os.h"
#include "core/os/time.h"
#include "core/templates/hash_set.h"
#include "core/variant/variant_utility.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"

namespace {

int8_t quantize_snorm(float p_value) {
	return int8_t(CLAMP(int(Math::round(CLAMP(p_value, -1.0f, 1.0f) * 127.0f)),
			-127, 127));
}

uint32_t pack_snorm4(float p_x, float p_y, float p_z, float p_w) {
	return uint32_t(uint8_t(quantize_snorm(p_x))) |
			(uint32_t(uint8_t(quantize_snorm(p_y))) << 8) |
			(uint32_t(uint8_t(quantize_snorm(p_z))) << 16) |
			(uint32_t(uint8_t(quantize_snorm(p_w))) << 24);
}

const char *INSTANCE_INDEX_VERTEX_SHADER = R"(
#version 450

layout(location = 0) in vec3 vertex_position;
layout(location = 0) flat out float instance_value;

layout(set = 0, binding = 0, std430) readonly buffer InstanceValues {
	float values[];
} instances;

void main() {
	instance_value = instances.values[gl_InstanceIndex];
	gl_Position = vec4(vertex_position, 1.0);
}
)";

const char *INSTANCE_INDEX_FRAGMENT_SHADER = R"(
#version 450

layout(location = 0) flat in float instance_value;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = vec4(vec3(instance_value), 1.0);
}
)";

String submission_mode_name(BatchingFeasibilitySpike::SubmissionMode p_mode) {
	switch (p_mode) {
		case BatchingFeasibilitySpike::SUBMISSION_GROUPED_MULTI_DRAW:
			return "grouped_multi_draw";
		case BatchingFeasibilitySpike::SUBMISSION_ONE_INDIRECT_PER_COMMAND:
			return "one_indirect_per_command";
	}
	return "unknown";
}

uint64_t surface_source_bytes(const RenderingServerTypes::SurfaceData &p_surface) {
	uint64_t bytes = p_surface.vertex_data.size();
	bytes += p_surface.attribute_data.size();
	bytes += p_surface.skin_data.size();
	bytes += p_surface.index_data.size();
	return bytes;
}

uint64_t surface_lod_index_bytes(const RenderingServerTypes::SurfaceData &p_surface) {
	uint64_t bytes = 0;
	for (const RenderingServerTypes::SurfaceData::LOD &lod : p_surface.lods) {
		bytes += lod.index_data.size();
	}
	return bytes;
}

void increment_count(HashMap<String, uint32_t> &r_counts, const String &p_key) {
	r_counts[p_key] = r_counts.has(p_key) ? r_counts[p_key] + 1 : 1;
}

Dictionary counts_to_dictionary(const HashMap<String, uint32_t> &p_counts) {
	Dictionary result;
	Vector<String> keys;
	for (const KeyValue<String, uint32_t> &entry : p_counts) {
		keys.push_back(entry.key);
	}
	keys.sort();
	for (const String &key : keys) {
		result[key] = p_counts[key];
	}
	return result;
}

Variant material_param(RID p_material, const char *p_name) {
	if (p_material.is_null()) {
		return Variant();
	}
	return RendererRD::MaterialStorage::get_singleton()->material_get_param(p_material, StringName(p_name));
}

String variant_label(const Variant &p_value) {
	if (p_value.get_type() == Variant::NIL) {
		return "missing";
	}
	if (p_value.get_type() == Variant::BOOL) {
		return bool(p_value) ? "true" : "false";
	}
	if (p_value.get_type() == Variant::INT) {
		return itos(int(p_value));
	}
	if (p_value.get_type() == Variant::RID) {
		return RID(p_value).is_valid() ? "present" : "empty";
	}
	return Variant::get_type_name(p_value.get_type());
}

} // namespace

bool BatchingFeasibilitySpike::is_enabled() {
	return OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING_SPIKE") == "1";
}

BatchingFeasibilitySpike::Capabilities BatchingFeasibilitySpike::query_capabilities() {
	Capabilities capabilities;
	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		return capabilities;
	}
	capabilities.multi_draw_indirect = rd->has_feature(RD::SUPPORTS_MULTI_DRAW_INDIRECT);
	capabilities.draw_indirect_first_instance = rd->has_feature(RD::SUPPORTS_DRAW_INDIRECT_FIRST_INSTANCE);
	return capabilities;
}

Dictionary BatchingFeasibilitySpike::run(const Vector<RID> &p_meshes, const Vector<SurfaceObservation> &p_observations) {
	Dictionary result;
	result["schema_version"] = 1;
	result["scene"] = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING_SPIKE_SCENE");
	result["timestamp"] = Time::get_singleton()->get_datetime_string_from_system(true, true) + "Z";

	RenderingDevice *rd = RD::get_singleton();
	result["graphics_api"] = rd ? rd->get_device_api_name() : String();
	result["graphics_api_version"] = rd ? rd->get_device_api_version() : String();
	result["device"] = rd ? rd->get_device_name() : String();

	Dictionary abi;
	abi["version"] = GPUBatching::ABI_VERSION;
	abi["instance_record_size"] = int(sizeof(GPUBatching::InstanceRecord));
	abi["instance_record_alignment"] = int(alignof(GPUBatching::InstanceRecord));
	abi["material_record_size"] = int(sizeof(GPUBatching::MaterialRecord));
	abi["material_record_alignment"] = int(alignof(GPUBatching::MaterialRecord));
	abi["geometry_range_size"] = int(sizeof(GPUBatching::GeometryRange));
	abi["geometry_range_alignment"] = int(alignof(GPUBatching::GeometryRange));
	abi["indirect_indexed_command_size"] = int(sizeof(GPUBatching::IndirectIndexedCommand));
	abi["frames_in_flight"] = GPUBatching::Budgets::FRAMES_IN_FLIGHT;
	result["abi"] = abi;

	const Capabilities capabilities = query_capabilities();
	Dictionary capability_data;
	capability_data["multi_draw_indirect"] = capabilities.multi_draw_indirect;
	capability_data["draw_indirect_first_instance"] = capabilities.draw_indirect_first_instance;
	capability_data["submission_mode"] = submission_mode_name(capabilities.get_submission_mode());
	capability_data["degraded_path"] = capabilities.get_submission_mode() == SUBMISSION_ONE_INDIRECT_PER_COMMAND
			? "Submit one indirect command per RenderingDevice call and report degraded capability."
			: "Not required on this device.";
	result["capabilities"] = capability_data;

	const Dictionary instance_index_test = _run_instance_index_test();
	result["instance_index_test"] = instance_index_test;
	Dictionary cpu_conversion = _measure_cpu_conversion(p_meshes);
	Dictionary inventory = _build_surface_inventory(p_observations);
	const uint64_t geometry_vertex_bytes = uint64_t(cpu_conversion.get("converted_vertices", 0)) * sizeof(float) * 5;
	const uint64_t geometry_index_bytes = uint64_t(cpu_conversion.get("converted_indices", 0)) * sizeof(uint32_t);
	inventory["geometry_vertex_bytes"] = geometry_vertex_bytes;
	inventory["geometry_index_bytes"] = geometry_index_bytes;
	inventory["geometry_vertex_budget_bytes"] = GPUBatching::Budgets::GEOMETRY_VERTEX_BYTE_BUDGET;
	inventory["geometry_index_budget_bytes"] = GPUBatching::Budgets::GEOMETRY_INDEX_BYTE_BUDGET;
	inventory["geometry_budget_fits"] =
			geometry_vertex_bytes <= GPUBatching::Budgets::GEOMETRY_VERTEX_BYTE_BUDGET &&
			geometry_index_bytes <= GPUBatching::Budgets::GEOMETRY_INDEX_BYTE_BUDGET;
	cpu_conversion["inventory"] = inventory;
	cpu_conversion["passed"] = bool(cpu_conversion["passed"]) &&
			bool(inventory["material_page_budget_fits"]) &&
			bool(inventory["geometry_budget_fits"]);
	result["cpu_conversion"] = cpu_conversion;
	const Dictionary synthetic_compressed = _measure_synthetic_compressed_conversion();
	result["synthetic_compressed_conversion"] = synthetic_compressed;

	Array errors;
	if (!bool(instance_index_test.get("passed", false))) {
		errors.push_back(instance_index_test.get("error", "Instance index test failed."));
	}
	if (!bool(cpu_conversion.get("passed", false))) {
		errors.push_back(cpu_conversion.get("error", "CPU conversion measurement failed."));
	}
	if (!bool(synthetic_compressed.get("passed", false)) ||
			int(synthetic_compressed.get("compressed_surface_count", 0)) == 0) {
		errors.push_back(synthetic_compressed.get("error", "Synthetic compressed conversion measurement failed."));
	}
	result["errors"] = errors;
	result["status"] = errors.is_empty() ? "success" : "failed";

	const String output_path = OS::get_singleton()->get_environment("CUSTOM_RENDERER_BATCHING_SPIKE_OUTPUT");
	if (!output_path.is_empty()) {
		const Error write_error = _write_json_atomic(output_path, result);
		if (write_error != OK) {
			result["status"] = "failed";
			errors.push_back(vformat("Unable to write spike output: %s", VariantUtilityFunctions::error_string(write_error)));
			result["errors"] = errors;
		}
	}

	print_line(vformat(
			"[BatchingSpike] status=%s api=%s multi_draw=%s first_instance=%s source=%d dest=%d total_usec=%d",
			String(result["status"]),
			String(result["graphics_api"]),
			capabilities.multi_draw_indirect ? "yes" : "no",
			capabilities.draw_indirect_first_instance ? "yes" : "no",
			int(cpu_conversion.get("source_bytes", 0)),
			int(cpu_conversion.get("destination_bytes", 0)),
			int(cpu_conversion.get("total_usec", 0))));
	return result;
}

Dictionary BatchingFeasibilitySpike::_run_instance_index_test() {
	Dictionary result;
	result["passed"] = false;
	result["first_instance"] = 2;
	result["expected_record"] = 224;

	RenderingDevice *rd = RD::get_singleton();
	if (!rd) {
		result["error"] = "RenderingDevice is unavailable.";
		return result;
	}
	if (!rd->get_device_api_name().begins_with("Vulkan")) {
		result["error"] = "The instance index spike requires a Vulkan backend.";
		return result;
	}
	const Capabilities capabilities = query_capabilities();
	if (!capabilities.draw_indirect_first_instance) {
		result["error"] = "Vulkan drawIndirectFirstInstance is unavailable.";
		return result;
	}

	RID shader;
	RID instance_buffer;
	RID uniform_set;
	RID vertex_buffer;
	RID vertex_array;
	RID index_buffer;
	RID index_array;
	RID indirect_buffer;
	RID color_texture;
	RID framebuffer;
	RID pipeline;
	String error;

	do {
		String shader_error;
		RenderingDevice::ShaderStageSPIRVData vertex_stage;
		vertex_stage.shader_stage = RenderingDevice::SHADER_STAGE_VERTEX;
		vertex_stage.spirv = rd->shader_compile_spirv_from_source(
				RenderingDevice::SHADER_STAGE_VERTEX, INSTANCE_INDEX_VERTEX_SHADER,
				RenderingDevice::SHADER_LANGUAGE_GLSL, &shader_error);
		if (vertex_stage.spirv.is_empty()) {
			error = "Vertex shader compilation failed: " + shader_error;
			break;
		}

		RenderingDevice::ShaderStageSPIRVData fragment_stage;
		fragment_stage.shader_stage = RenderingDevice::SHADER_STAGE_FRAGMENT;
		fragment_stage.spirv = rd->shader_compile_spirv_from_source(
				RenderingDevice::SHADER_STAGE_FRAGMENT, INSTANCE_INDEX_FRAGMENT_SHADER,
				RenderingDevice::SHADER_LANGUAGE_GLSL, &shader_error);
		if (fragment_stage.spirv.is_empty()) {
			error = "Fragment shader compilation failed: " + shader_error;
			break;
		}

		Vector<RenderingDevice::ShaderStageSPIRVData> stages;
		stages.push_back(vertex_stage);
		stages.push_back(fragment_stage);
		shader = rd->shader_create_from_spirv(stages, "BatchingFeasibilityInstanceIndex");
		if (shader.is_null()) {
			error = "Unable to create the instance index shader.";
			break;
		}

		const float values[] = {
			32.0f / 255.0f,
			128.0f / 255.0f,
			224.0f / 255.0f,
			255.0f,
		};
		instance_buffer = rd->storage_buffer_create(sizeof(values), Span<uint8_t>(
				reinterpret_cast<uint8_t *>(const_cast<float *>(values)), sizeof(values)));
		if (instance_buffer.is_null()) {
			error = "Unable to create the instance storage buffer.";
			break;
		}

		RenderingDevice::Uniform instance_uniform;
		instance_uniform.uniform_type = RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER;
		instance_uniform.binding = 0;
		instance_uniform.append_id(instance_buffer);
		Vector<RenderingDevice::Uniform> uniforms;
		uniforms.push_back(instance_uniform);
		uniform_set = rd->uniform_set_create(uniforms, shader, 0);
		if (uniform_set.is_null()) {
			error = "Unable to create the instance uniform set.";
			break;
		}

		const Vector3 vertices[] = {
			Vector3(-1.0f, -1.0f, 0.0f),
			Vector3(3.0f, -1.0f, 0.0f),
			Vector3(-1.0f, 3.0f, 0.0f),
		};
		vertex_buffer = rd->vertex_buffer_create(sizeof(vertices), Span<uint8_t>(
				reinterpret_cast<uint8_t *>(const_cast<Vector3 *>(vertices)), sizeof(vertices)));
		if (vertex_buffer.is_null()) {
			error = "Unable to create the vertex buffer.";
			break;
		}

		RenderingDevice::VertexAttribute position;
		position.binding = 0;
		position.location = 0;
		position.offset = 0;
		position.format = RenderingDevice::DATA_FORMAT_R32G32B32_SFLOAT;
		position.stride = sizeof(Vector3);
		position.frequency = RenderingDevice::VERTEX_FREQUENCY_VERTEX;
		Vector<RenderingDevice::VertexAttribute> attributes;
		attributes.push_back(position);
		const RenderingDevice::VertexFormatID vertex_format = rd->vertex_format_create(attributes);
		Vector<RID> vertex_buffers;
		vertex_buffers.push_back(vertex_buffer);
		vertex_array = rd->vertex_array_create(3, vertex_format, vertex_buffers);
		if (vertex_array.is_null()) {
			error = "Unable to create the vertex array.";
			break;
		}

		const uint32_t indices[] = { 0, 1, 2 };
		index_buffer = rd->index_buffer_create(3, RenderingDevice::INDEX_BUFFER_FORMAT_UINT32,
				Span<uint8_t>(reinterpret_cast<uint8_t *>(const_cast<uint32_t *>(indices)), sizeof(indices)));
		if (index_buffer.is_null()) {
			error = "Unable to create the index buffer.";
			break;
		}
		index_array = rd->index_array_create(index_buffer, 0, 3);
		if (index_array.is_null()) {
			error = "Unable to create the index array.";
			break;
		}

		const uint32_t command[] = {
			3,
			1,
			0,
			0,
			2,
		};
		indirect_buffer = rd->storage_buffer_create(sizeof(command),
				Span<uint8_t>(reinterpret_cast<uint8_t *>(const_cast<uint32_t *>(command)), sizeof(command)),
				RenderingDevice::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		if (indirect_buffer.is_null()) {
			error = "Unable to create the indirect command buffer.";
			break;
		}

		RenderingDevice::TextureFormat texture_format;
		texture_format.width = 1;
		texture_format.height = 1;
		texture_format.depth = 1;
		texture_format.array_layers = 1;
		texture_format.mipmaps = 1;
		texture_format.texture_type = RenderingDevice::TEXTURE_TYPE_2D;
		texture_format.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM;
		texture_format.usage_bits = RenderingDevice::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT |
				RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		color_texture = rd->texture_create(texture_format, RenderingDevice::TextureView());
		if (color_texture.is_null()) {
			error = "Unable to create the color target.";
			break;
		}
		Vector<RID> attachments;
		attachments.push_back(color_texture);
		framebuffer = rd->framebuffer_create(attachments);
		if (framebuffer.is_null()) {
			error = "Unable to create the framebuffer.";
			break;
		}

		RenderingDevice::PipelineRasterizationState rasterization;
		rasterization.cull_mode = RenderingDevice::POLYGON_CULL_DISABLED;
		pipeline = rd->render_pipeline_create(
				shader,
				rd->framebuffer_get_format(framebuffer),
				vertex_format,
				RenderingDevice::RENDER_PRIMITIVE_TRIANGLES,
				rasterization,
				RenderingDevice::PipelineMultisampleState(),
				RenderingDevice::PipelineDepthStencilState(),
				RenderingDevice::PipelineColorBlendState::create_disabled(),
				0);
		if (pipeline.is_null()) {
			error = "Unable to create the render pipeline.";
			break;
		}

		Vector<Color> clear_colors;
		clear_colors.push_back(Color(0.0f, 0.0f, 0.0f, 1.0f));
		const RenderingDevice::DrawListID draw_list = rd->draw_list_begin(
				framebuffer, RenderingDevice::DRAW_CLEAR_ALL, clear_colors, 0.0f, 0);
		rd->draw_list_bind_render_pipeline(draw_list, pipeline);
		rd->draw_list_bind_uniform_set(draw_list, uniform_set, 0);
		rd->draw_list_bind_vertex_array(draw_list, vertex_array);
		rd->draw_list_bind_index_array(draw_list, index_array);
		rd->draw_list_draw_indirect(draw_list, true, indirect_buffer, 0, 1, 0);
		rd->draw_list_end();

		const Vector<uint8_t> pixel = rd->texture_get_data(color_texture, 0);
		if (pixel.size() < 4) {
			error = "Unable to read back the instance index result.";
			break;
		}
		const int observed = pixel[0];
		result["observed_record"] = observed;
		result["passed"] = Math::abs(observed - 224) <= 1;
		if (!bool(result["passed"])) {
			error = vformat("gl_InstanceIndex resolved record %d instead of 224 for firstInstance=2.", observed);
		}
	} while (false);

	if (uniform_set.is_valid()) {
		rd->free_rid(uniform_set);
	}
	if (pipeline.is_valid()) {
		rd->free_rid(pipeline);
	}
	if (index_array.is_valid()) {
		rd->free_rid(index_array);
	}
	if (index_buffer.is_valid()) {
		rd->free_rid(index_buffer);
	}
	if (vertex_array.is_valid()) {
		rd->free_rid(vertex_array);
	}
	if (vertex_buffer.is_valid()) {
		rd->free_rid(vertex_buffer);
	}
	if (indirect_buffer.is_valid()) {
		rd->free_rid(indirect_buffer);
	}
	if (framebuffer.is_valid()) {
		rd->free_rid(framebuffer);
	}
	if (color_texture.is_valid()) {
		rd->free_rid(color_texture);
	}
	if (instance_buffer.is_valid()) {
		rd->free_rid(instance_buffer);
	}
	if (shader.is_valid()) {
		rd->free_rid(shader);
	}

	if (!error.is_empty()) {
		result["error"] = error;
	}
	return result;
}

Dictionary BatchingFeasibilitySpike::_measure_cpu_conversion(const Vector<RID> &p_meshes) {
	Dictionary result;
	result["passed"] = false;
	result["mesh_count"] = p_meshes.size();

	const RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	RenderingServer *rendering_server = RenderingServer::get_singleton();
	if (!mesh_storage || !rendering_server) {
		result["error"] = "Mesh or rendering server storage is unavailable.";
		return result;
	}

	uint64_t total_start = OS::get_singleton()->get_ticks_usec();
	uint64_t source_readback_usec = 0;
	uint64_t decode_usec = 0;
	uint64_t interleave_usec = 0;
	uint64_t source_bytes = 0;
	uint64_t lod_index_bytes = 0;
	uint64_t destination_bytes = 0;
	uint64_t converted_vertices = 0;
	uint64_t converted_indices = 0;
	uint32_t surface_count = 0;
	uint32_t supported_surface_count = 0;
	uint32_t compressed_surface_count = 0;
	Array surface_results;
	constexpr int MAX_SURFACE_DETAILS = 64;

	for (int mesh_index = 0; mesh_index < p_meshes.size(); mesh_index++) {
		const RID mesh = p_meshes[mesh_index];
		const int mesh_surface_count = mesh_storage->mesh_get_surface_count(mesh);
		for (int surface_index = 0; surface_index < mesh_surface_count; surface_index++) {
			const uint64_t readback_start = OS::get_singleton()->get_ticks_usec();
			const RenderingServerTypes::SurfaceData surface =
					mesh_storage->mesh_get_surface(mesh, surface_index);
			source_readback_usec += OS::get_singleton()->get_ticks_usec() - readback_start;
			surface_count++;

			const uint64_t source_size = surface_source_bytes(surface);
			const uint64_t surface_lod_bytes = surface_lod_index_bytes(surface);
			source_bytes += source_size;
			lod_index_bytes += surface_lod_bytes;
			const bool compressed = (surface.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) != 0;
			compressed_surface_count += compressed ? 1 : 0;

			const uint64_t decode_start = OS::get_singleton()->get_ticks_usec();
			const Array arrays = rendering_server->mesh_create_arrays_from_surface_data(surface);
			decode_usec += OS::get_singleton()->get_ticks_usec() - decode_start;

			Dictionary surface_result;
			surface_result["mesh_index"] = mesh_index;
			surface_result["surface_index"] = surface_index;
			surface_result["format"] = "0x" + String::num_uint64(surface.format, 16, false);
			surface_result["compressed_attributes"] = compressed;
			surface_result["vertex_count"] = surface.vertex_count;
			surface_result["index_count"] = surface.index_count;
			surface_result["lod_count"] = surface.lods.size();
			surface_result["source_bytes"] = source_size;
			surface_result["lod_index_bytes"] = surface_lod_bytes;
			surface_result["primitive"] = itos(surface.primitive);
			surface_result["index_format"] = surface.index_count == 0
					? "none"
					: (surface.index_data.size() / surface.index_count == sizeof(uint16_t) ? "uint16" : "uint32");

			String unsupported_reason;
			if (surface.primitive != RSE::PRIMITIVE_TRIANGLES) {
				unsupported_reason = "primitive_is_not_triangles";
			} else if (surface.vertex_count == 0 || surface.index_count == 0) {
				unsupported_reason = "missing_vertices_or_indices";
			} else if (arrays.size() <= RSE::ARRAY_TEX_UV ||
					arrays[RSE::ARRAY_VERTEX].get_type() == Variant::NIL ||
					arrays[RSE::ARRAY_TEX_UV].get_type() == Variant::NIL) {
				unsupported_reason = "missing_position_or_uv1";
			}

			if (unsupported_reason.is_empty()) {
				const Vector<Vector3> positions = arrays[RSE::ARRAY_VERTEX];
				const Vector<Vector2> uvs = arrays[RSE::ARRAY_TEX_UV];
				const Vector<Vector3> normals = arrays.size() > RSE::ARRAY_NORMAL &&
								arrays[RSE::ARRAY_NORMAL].get_type() != Variant::NIL
						? Vector<Vector3>(arrays[RSE::ARRAY_NORMAL])
						: Vector<Vector3>();
				const Vector<float> tangents = arrays.size() > RSE::ARRAY_TANGENT &&
								arrays[RSE::ARRAY_TANGENT].get_type() != Variant::NIL
						? Vector<float>(arrays[RSE::ARRAY_TANGENT])
						: Vector<float>();
				const uint64_t destination_size =
						uint64_t(surface.vertex_count) * GPUBatching::CANONICAL_VERTEX_STRIDE +
						uint64_t(surface.index_count) * sizeof(uint32_t);

				const uint64_t interleave_start = OS::get_singleton()->get_ticks_usec();
				Vector<uint8_t> canonical;
				canonical.resize(destination_size);
				uint8_t *destination = canonical.ptrw();
				for (uint32_t vertex = 0; vertex < surface.vertex_count; vertex++) {
					uint8_t *vertex_base = destination +
							uint64_t(vertex) * GPUBatching::CANONICAL_VERTEX_STRIDE;
					float *position_data = reinterpret_cast<float *>(vertex_base);
					position_data[0] = positions[vertex].x;
					position_data[1] = positions[vertex].y;
					position_data[2] = positions[vertex].z;
					const Vector3 normal = normals.size() > int(vertex)
							? normals[vertex].normalized()
							: Vector3(0.0f, 1.0f, 0.0f);
					const uint32_t normal_bits =
							pack_snorm4(normal.x, normal.y, normal.z, 0.0f);
					memcpy(vertex_base + 12, &normal_bits, sizeof(normal_bits));
					uint32_t tangent_bits = pack_snorm4(1.0f, 0.0f, 0.0f, 1.0f);
					if (tangents.size() >= int((vertex + 1) * 4)) {
						const uint32_t tangent_offset = vertex * 4;
						Vector3 tangent(tangents[tangent_offset],
								tangents[tangent_offset + 1],
								tangents[tangent_offset + 2]);
						if (!tangent.is_zero_approx()) {
							tangent.normalize();
						}
						tangent_bits = pack_snorm4(
								tangent.x, tangent.y, tangent.z,
								tangents[tangent_offset + 3]);
					}
					memcpy(vertex_base + 16, &tangent_bits, sizeof(tangent_bits));
					float *uv_data = reinterpret_cast<float *>(vertex_base + 20);
					uv_data[0] = uvs[vertex].x;
					uv_data[1] = uvs[vertex].y;
					memset(vertex_base + 28, 0, sizeof(uint32_t));
				}

				uint8_t *index_destination = destination +
						uint64_t(surface.vertex_count) * GPUBatching::CANONICAL_VERTEX_STRIDE;
				const int source_index_size = surface.index_data.size() / surface.index_count;
				for (uint32_t index = 0; index < surface.index_count; index++) {
					uint32_t value = 0;
					if (source_index_size == sizeof(uint16_t)) {
						value = reinterpret_cast<const uint16_t *>(surface.index_data.ptr())[index];
					} else {
						value = reinterpret_cast<const uint32_t *>(surface.index_data.ptr())[index];
					}
					reinterpret_cast<uint32_t *>(index_destination)[index] = value;
				}
				interleave_usec += OS::get_singleton()->get_ticks_usec() - interleave_start;

				destination_bytes += destination_size;
				converted_vertices += surface.vertex_count;
				converted_indices += surface.index_count;
				supported_surface_count++;
				surface_result["destination_bytes"] = destination_size;
				surface_result["supported"] = true;
			} else {
				surface_result["destination_bytes"] = 0;
				surface_result["supported"] = false;
				surface_result["unsupported_reason"] = unsupported_reason;
			}
			if (surface_results.size() < MAX_SURFACE_DETAILS) {
				surface_results.push_back(surface_result);
			}
		}
	}

	const uint64_t total_usec = OS::get_singleton()->get_ticks_usec() - total_start;
	result["surface_count"] = surface_count;
	result["supported_surface_count"] = supported_surface_count;
	result["compressed_surface_count"] = compressed_surface_count;
	result["converted_vertices"] = converted_vertices;
	result["converted_indices"] = converted_indices;
	result["source_bytes"] = source_bytes;
	result["lod_index_bytes"] = lod_index_bytes;
	result["destination_bytes"] = destination_bytes;
	result["expansion_ratio"] = source_bytes > 0 ? double(destination_bytes) / source_bytes : 0.0;
	result["source_readback_usec"] = source_readback_usec;
	result["decode_usec"] = decode_usec;
	result["interleave_usec"] = interleave_usec;
	result["total_usec"] = total_usec;
	result["surfaces"] = surface_results;
	result["surface_details_truncated"] = surface_count > uint32_t(surface_results.size());
	result["passed"] = supported_surface_count > 0;
	if (!bool(result["passed"])) {
		result["error"] = "No test-scene surfaces support POSITION + UV1 + 32-bit index conversion.";
	}
	return result;
}

Dictionary BatchingFeasibilitySpike::_build_surface_inventory(const Vector<SurfaceObservation> &p_observations) {
	Dictionary result;
	result["surface_count"] = p_observations.size();

	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	RenderingDevice *rd = RD::get_singleton();
	if (!material_storage || !texture_storage || !rd) {
		result["error"] = "Material, texture or rendering device storage is unavailable.";
		return result;
	}

	HashSet<RID> unique_materials;
	HashSet<RID> unique_textures;
	HashSet<RID> static_opaque_meshes;
	HashSet<String> material_page_entries;
	HashMap<String, uint32_t> primitive_counts;
	HashMap<String, uint32_t> index_format_counts;
	HashMap<String, uint32_t> vertex_format_counts;
	HashMap<String, uint32_t> lod_counts;
	HashMap<String, uint32_t> texture_format_counts;
	HashMap<String, uint32_t> texture_dimension_counts;
	HashMap<String, uint32_t> sampler_class_counts;
	HashMap<String, uint32_t> material_flag_counts;
	HashMap<String, uint64_t> material_page_groups;
	HashMap<String, uint32_t> material_page_group_entries;
	uint32_t transparent_surface_count = 0;
	uint32_t opaque_surface_count = 0;
	uint32_t dynamic_surface_count = 0;
	uint32_t compressed_surface_count = 0;
	uint32_t missing_material_count = 0;
	uint32_t static_opaque_candidate_surfaces = 0;
	uint64_t texture_source_bytes = 0;

	for (const SurfaceObservation &observation : p_observations) {
		increment_count(primitive_counts, itos(observation.primitive));
		increment_count(vertex_format_counts, "0x" + String::num_uint64(observation.format, 16, false));
		increment_count(lod_counts, observation.lod_count == 0 ? "none" : itos(observation.lod_count));
		increment_count(index_format_counts,
				observation.index_count == 0
						? "none"
						: observation.index_stride == 2 ? "uint16"
						: observation.index_stride == 4 ? "uint32"
													   : "unknown");
		compressed_surface_count += (observation.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) != 0 ? 1 : 0;
		transparent_surface_count += observation.transparent ? 1 : 0;
		opaque_surface_count += observation.transparent ? 0 : 1;
		dynamic_surface_count += observation.dynamic_mesh ? 1 : 0;
		if (observation.material.is_valid()) {
			unique_materials.insert(observation.material);
		} else {
			missing_material_count++;
		}

		const Variant transparency = material_storage->material_get_param(
				observation.material, SNAME("transparency"));
		const int transparency_mode = transparency.get_type() == Variant::INT ? int(transparency) : 0;
		Variant albedo = material_storage->material_get_param(observation.material, SNAME("albedo"));
		if (albedo.get_type() != Variant::COLOR) {
			albedo = material_storage->material_get_param(observation.material, SNAME("albedo_color"));
		}
		const Color albedo_color = albedo.get_type() == Variant::COLOR ? Color(albedo) : Color(0.75, 0.75, 0.75);
		const bool transparent = transparency_mode > 0 || albedo_color.a < 0.999f;
		increment_count(material_flag_counts, "transparency_" + itos(transparency_mode));
		increment_count(material_flag_counts, albedo_color.a < 0.999f ? "alpha_color" : "opaque_albedo");
		increment_count(material_flag_counts, "cull_mode_" + variant_label(material_param(observation.material, "cull_mode")));
		increment_count(material_flag_counts, "shading_mode_" + variant_label(material_param(observation.material, "shading_mode")));
		increment_count(material_flag_counts, "depth_draw_" + variant_label(material_param(observation.material, "depth_draw_mode")));
		increment_count(material_flag_counts, "normal_enabled_" + variant_label(material_param(observation.material, "normal_enabled")));
		increment_count(material_flag_counts, "vertex_color_albedo_" + variant_label(material_param(observation.material, "vertex_color_use_as_albedo")));

		const Variant texture_rid_value = material_storage->material_get_param(
				observation.material, SNAME("texture_albedo"));
		const RID texture_rid = texture_rid_value.get_type() == Variant::RID ? RID(texture_rid_value) : RID();
		RID rd_texture;
		if (texture_rid.is_valid()) {
			rd_texture = texture_storage->texture_get_rd_texture(texture_rid, true);
		}
		if (rd_texture.is_valid()) {
			const RD::TextureFormat texture_format = rd->texture_get_format(rd_texture);
			const uint32_t texture_bytes = rd->texture_get_allocation_size(texture_format);
			const String format_key = itos(texture_format.format);
			const String dimensions_key = vformat("type%d:%dx%dx%d:%dmips:%dlayers",
					texture_format.texture_type,
					texture_format.width,
					texture_format.height,
					texture_format.depth,
					texture_format.mipmaps,
					texture_format.array_layers);
			const String sampler_class = "custom_anisotropic_repeat";
			increment_count(texture_format_counts, format_key);
			increment_count(texture_dimension_counts, dimensions_key);
			increment_count(sampler_class_counts, sampler_class);
			if (!unique_textures.has(rd_texture)) {
				unique_textures.insert(rd_texture);
				texture_source_bytes += texture_bytes;
			}
			const String page_entry = format_key + "|" + dimensions_key + "|" + sampler_class + "|" +
					String::num_uint64(rd_texture.get_id());
			if (!material_page_entries.has(page_entry)) {
				material_page_entries.insert(page_entry);
				const String page_group = format_key + "|" + dimensions_key + "|" + sampler_class;
				material_page_groups[page_group] = material_page_groups.has(page_group)
						? material_page_groups[page_group] + texture_bytes
						: texture_bytes;
				increment_count(material_page_group_entries, page_group);
			}
			increment_count(material_flag_counts, "albedo_texture");
		} else {
			increment_count(material_flag_counts, "no_albedo_texture");
		}

		const bool geometry_supported = observation.primitive == RSE::PRIMITIVE_TRIANGLES &&
				observation.index_count > 0 &&
				(observation.index_stride == 2 || observation.index_stride == 4) &&
				(observation.format & RSE::ARRAY_FORMAT_VERTEX) != 0 &&
				(observation.format & RSE::ARRAY_FORMAT_TEX_UV) != 0;
		if (geometry_supported && !transparent && !observation.dynamic_mesh) {
			static_opaque_candidate_surfaces++;
			static_opaque_meshes.insert(observation.mesh);
		}
	}

	uint64_t projected_material_page_bytes = 0;
	for (const KeyValue<String, uint64_t> &entry : material_page_groups) {
		projected_material_page_bytes += entry.value;
	}
	Dictionary material_page_group_sizes;
	Dictionary material_page_group_entry_counts;
	Vector<String> material_page_group_keys;
	for (const KeyValue<String, uint64_t> &entry : material_page_groups) {
		material_page_group_keys.push_back(entry.key);
	}
	material_page_group_keys.sort();
	for (const String &key : material_page_group_keys) {
		material_page_group_sizes[key] = material_page_groups[key];
		material_page_group_entry_counts[key] = material_page_group_entries[key];
	}

	result["primitive_counts"] = counts_to_dictionary(primitive_counts);
	result["index_format_counts"] = counts_to_dictionary(index_format_counts);
	result["vertex_format_counts"] = counts_to_dictionary(vertex_format_counts);
	result["lod_counts"] = counts_to_dictionary(lod_counts);
	result["texture_format_counts"] = counts_to_dictionary(texture_format_counts);
	result["texture_dimension_counts"] = counts_to_dictionary(texture_dimension_counts);
	result["sampler_class_counts"] = counts_to_dictionary(sampler_class_counts);
	result["material_flag_counts"] = counts_to_dictionary(material_flag_counts);
	result["material_count"] = unique_materials.size();
	result["missing_material_count"] = missing_material_count;
	result["texture_count"] = unique_textures.size();
	result["material_page_entries"] = material_page_entries.size();
	result["material_page_groups"] = material_page_groups.size();
	result["dynamic_surface_count"] = dynamic_surface_count;
	result["transparent_surface_count"] = transparent_surface_count;
	result["opaque_surface_count"] = opaque_surface_count;
	result["compressed_surface_count"] = compressed_surface_count;
	result["static_opaque_candidate_surfaces"] = static_opaque_candidate_surfaces;
	result["static_opaque_candidate_meshes"] = static_opaque_meshes.size();
	result["texture_source_bytes"] = texture_source_bytes;
	result["projected_material_page_bytes"] = projected_material_page_bytes;
	result["duplicate_texture_residency_bytes"] = projected_material_page_bytes;
	result["source_and_page_texture_bytes"] = texture_source_bytes + projected_material_page_bytes;
	result["material_aggregate_budget_bytes"] =
			GPUBatching::Budgets::MATERIAL_AGGREGATE_BYTE_BUDGET;
	result["material_albedo_budget_bytes"] =
			GPUBatching::Budgets::MATERIAL_ALBEDO_BYTE_BUDGET;
	result["material_page_budget_fits"] =
			texture_source_bytes + projected_material_page_bytes <=
					GPUBatching::Budgets::MATERIAL_ALBEDO_BYTE_BUDGET &&
			material_page_groups.size() <= GPUBatching::Budgets::MAX_MATERIAL_PAGES;
	result["material_page_group_sizes"] = material_page_group_sizes;
	result["material_page_group_entry_counts"] = material_page_group_entry_counts;
	return result;
}

Dictionary BatchingFeasibilitySpike::_measure_synthetic_compressed_conversion() {
	RenderingServer *rendering_server = RenderingServer::get_singleton();
	if (!rendering_server) {
		Dictionary result;
		result["passed"] = false;
		result["error"] = "Rendering server storage is unavailable.";
		return result;
	}

	constexpr int GRID_SIZE = 128;
	PackedVector3Array positions;
	PackedVector2Array uvs;
	Vector<int> indices;
	positions.resize(GRID_SIZE * GRID_SIZE);
	uvs.resize(GRID_SIZE * GRID_SIZE);
	indices.resize((GRID_SIZE - 1) * (GRID_SIZE - 1) * 6);
	for (int y = 0; y < GRID_SIZE; y++) {
		for (int x = 0; x < GRID_SIZE; x++) {
			const int vertex = y * GRID_SIZE + x;
			positions.write[vertex] = Vector3(float(x), float(y), 0.0f);
			uvs.write[vertex] = Vector2(float(x) / (GRID_SIZE - 1), float(y) / (GRID_SIZE - 1));
		}
	}
	int index_offset = 0;
	for (int y = 0; y < GRID_SIZE - 1; y++) {
		for (int x = 0; x < GRID_SIZE - 1; x++) {
			const int top_left = y * GRID_SIZE + x;
			const int top_right = top_left + 1;
			const int bottom_left = top_left + GRID_SIZE;
			const int bottom_right = bottom_left + 1;
			indices.write[index_offset++] = top_left;
			indices.write[index_offset++] = bottom_left;
			indices.write[index_offset++] = top_right;
			indices.write[index_offset++] = top_right;
			indices.write[index_offset++] = bottom_left;
			indices.write[index_offset++] = bottom_right;
		}
	}

	Array arrays;
	arrays.resize(RSE::ARRAY_MAX);
	arrays[RSE::ARRAY_VERTEX] = positions;
	arrays[RSE::ARRAY_TEX_UV] = uvs;
	arrays[RSE::ARRAY_INDEX] = indices;

	const RID synthetic_mesh = rendering_server->mesh_create();
	rendering_server->mesh_add_surface_from_arrays(
			synthetic_mesh,
			RSE::PRIMITIVE_TRIANGLES,
			arrays,
			Array(),
			Dictionary(),
			RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES);

	Vector<RID> meshes;
	meshes.push_back(synthetic_mesh);
	Dictionary result = _measure_cpu_conversion(meshes);
	result["synthetic"] = true;
	result["grid_size"] = GRID_SIZE;
	if (!bool(result.get("passed", false)) || int(result.get("compressed_surface_count", 0)) == 0) {
		result["passed"] = false;
		result["error"] = "Unable to create the synthetic compressed surface.";
	}
	rendering_server->free_rid(synthetic_mesh);
	return result;
}

Error BatchingFeasibilitySpike::_write_json_atomic(const String &p_path, const Dictionary &p_data) {
	const String path = p_path.simplify_path();
	const String directory = path.get_base_dir();
	if (!directory.is_empty()) {
		const Error directory_error = DirAccess::make_dir_recursive_absolute(directory);
		if (directory_error != OK) {
			return directory_error;
		}
	}

	const String temporary_path = path + ".tmp";
	Ref<FileAccess> file = FileAccess::open(temporary_path, FileAccess::WRITE);
	if (file.is_null()) {
		return ERR_FILE_CANT_WRITE;
	}
	file->store_string(JSON::stringify(p_data, "\t", true, true));
	file->flush();
	file->close();

	if (FileAccess::exists(path)) {
		Error error = DirAccess::remove_absolute(path);
		if (error != OK) {
			DirAccess::remove_absolute(temporary_path);
			return error;
		}
	}
	const Error error = DirAccess::rename_absolute(temporary_path, path);
	if (error != OK) {
		DirAccess::remove_absolute(temporary_path);
	}
	return error;
}
