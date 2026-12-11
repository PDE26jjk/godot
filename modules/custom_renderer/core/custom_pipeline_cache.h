/**************************************************************************/
/*  custom_pipeline_cache.h                                               */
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

#ifndef CUSTOM_PIPELINE_CACHE_H
#define CUSTOM_PIPELINE_CACHE_H

#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "frame/frame_graph_types.h"
#include "servers/rendering/renderer_rd/pipeline_hash_map_rd.h"
#include "servers/rendering/rendering_device.h"

class CustomPipelineCache {
public:
	struct Identity {
		uint32_t schema_version = 1;
		RID shader;
		RD::FramebufferFormatID framebuffer_format = RD::INVALID_ID;
		RD::VertexFormatID vertex_format = RD::INVALID_ID;
		uint32_t render_pass = 0;
		RD::RenderPrimitive primitive = RD::RENDER_PRIMITIVE_TRIANGLES;
		RD::PipelineRasterizationState rasterization;
		RD::PipelineMultisampleState multisample;
		RD::PipelineDepthStencilState depth_stencil;
		RD::PipelineColorBlendState color_blend;
		uint32_t dynamic_state_flags = 0;
		uint32_t view_count = 1;
		uint32_t input_mask = 0;
		uint64_t shader_semantic_hash = 0;
		ShadingFeatureMask shading_features = 0;
		RD::DataFormat color_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		RD::DataFormat depth_format = RD::DATA_FORMAT_D32_SFLOAT;
		bool vrs_enabled = false;
		Vector<RD::PipelineSpecializationConstant> specialization_constants;

		bool operator==(const Identity &p_other) const;
		static uint32_t hash(const Identity &p_identity);

		String get_stable_diagnostic_string() const;
		uint64_t get_stable_diagnostic_hash() const;
		String get_runtime_diagnostic_string() const;
	};

private:
	struct CreationKey {
		Identity identity;
		uint32_t request_token = 0;

		uint32_t hash() const {
			return request_token;
		}
	};

	typedef PipelineHashMapRD<CreationKey, CustomPipelineCache, void (CustomPipelineCache::*)(CreationKey)> PipelineCreationHelper;

	PipelineCreationHelper creation_helper;
	HashMap<Identity, RID, Identity> pipelines;
	HashSet<Identity, Identity> failed_identities;
	uint32_t max_entries = 64;
	uint32_t next_request_token = 1;
	bool direct_creation = false;
	bool force_failure = false;
	bool track_cache_snapshot = true;

	void _create_pipeline(CreationKey p_key);
	RID _create_pipeline_immediate(const Identity &p_identity);
	void _evict_all();
	void _refresh_statistics() const;

public:
	explicit CustomPipelineCache(bool p_track_cache_snapshot = true);
	~CustomPipelineCache();

	RID get_pipeline(const Identity &p_identity, RSE::PipelineSource p_source);
	void frame_begin();
	void frame_end();
	void release();

	uint32_t get_size() const;
	uint32_t get_failed_count() const;
	uint32_t get_max_entries() const;
	bool is_direct_creation() const;
	void refresh_statistics() const;

	static bool run_identity_self_test(String &r_error);
};

#endif // CUSTOM_PIPELINE_CACHE_H
