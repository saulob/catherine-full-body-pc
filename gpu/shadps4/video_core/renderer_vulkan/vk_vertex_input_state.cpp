// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>

#include "common/assert.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_vertex_input_state.h"

namespace Vulkan::VertexInputRoute {

bool WriteKey(const Shader::Gcn::FetchShaderData& fetch, const Shader::Info& vs, Mode mode,
              bool worker, bool unpack_packed_float, GraphicsPipelineKey& key) {
    if (mode == Mode::Dynamic) {
        return true;
    }
    ASSERT_MSG(fetch.attributes.size() <= MaxVertexBufferCount,
               "Vertex attribute binding count exceeded limit: {} > {}", fetch.attributes.size(),
               MaxVertexBufferCount);
    for (size_t i = 0; i < fetch.attributes.size(); ++i) {
        const auto buffer = fetch.attributes[i].GetSharp(vs);
        // A worker may read a V# the guest is still writing: the GPU thread resolves that draw.
        if (worker && buffer.GetDataFmt() != AmdGpu::DataFormat::FormatInvalid &&
            LiverpoolToVK::TrySurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt()) ==
                vk::Format::eUndefined) {
            return false;
        }
        key.vertex_buffer_formats[i] = LiverpoolToVK::VertexInputFormat(
            LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt()),
            unpack_packed_float);
    }
    return true;
}

bool MatchesKey(const std::optional<const Shader::Gcn::FetchShaderData>& fetch,
                const Shader::Info& vs, Mode mode, bool unpack_packed_float,
                const GraphicsPipelineKey& key) {
    if (mode == Mode::Dynamic || !fetch) {
        return true;
    }
    for (size_t i = 0; i < fetch->attributes.size(); ++i) {
        const auto buffer = fetch->attributes[i].GetSharp(vs);
        if (key.vertex_buffer_formats[i] !=
            LiverpoolToVK::VertexInputFormat(
                LiverpoolToVK::TrySurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt()),
                unpack_packed_float)) {
            return false;
        }
    }
    return true;
}

void DescribeFixedInputs(const std::optional<const Shader::Gcn::FetchShaderData>& fetch,
                         const Shader::Info& vs, Mode mode, const GraphicsPipelineKey& key,
                         const StepRates& rates, GraphicsPipeline::SerializationSupport& sdata) {
    if (mode == Mode::Dynamic || !fetch) {
        return;
    }
    for (size_t i = 0; i < fetch->attributes.size(); ++i) {
        const auto& attrib = fetch->attributes[i];
        // The stride is not keyed: each draw sets its own.
        AppendInput(attrib, key.vertex_buffer_formats[i], attrib.GetSharp(vs).GetStride(), rates,
                    sdata.vertex_attributes, sdata.vertex_bindings, &sdata.divisors);
    }
}

bool StoredInputsFit(const std::optional<Shader::Gcn::FetchShaderData>& fetch, Mode mode,
                     const GraphicsPipelineKey& key,
                     const GraphicsPipeline::SerializationSupport& sdata) {
    const size_t inputs = mode == Mode::Dynamic || !fetch ? 0 : fetch->attributes.size();
    if (inputs > MaxVertexBufferCount || sdata.vertex_attributes.size() != inputs ||
        sdata.vertex_bindings.size() != inputs) {
        return false;
    }
    for (size_t i = 0; i < inputs; ++i) {
        const u32 semantic = fetch->attributes[i].semantic;
        const auto& attribute = sdata.vertex_attributes[i];
        if (attribute.location != semantic || attribute.binding != semantic ||
            sdata.vertex_bindings[i].binding != semantic ||
            attribute.format != key.vertex_buffer_formats[i]) {
            return false;
        }
    }
    return std::all_of(key.vertex_buffer_formats.begin() + inputs, key.vertex_buffer_formats.end(),
                       [](vk::Format format) { return format == vk::Format::eUndefined; });
}

} // namespace Vulkan::VertexInputRoute
