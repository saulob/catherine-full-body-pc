// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>
#include <mutex>
#include <set>
#include <string>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_blend_state.h"

namespace Vulkan {

namespace {

constexpr auto ColorWriteBits = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                                vk::ColorComponentFlagBits::eB;

const char* RouteName(BlendRewriteResult result) {
    switch (result) {
    case BlendRewriteResult::Native:
        return "native";
    case BlendRewriteResult::Exact:
        return "exact";
    case BlendRewriteResult::Squared:
        return "squared";
    case BlendRewriteResult::ShaderScaled:
        return "shader";
    case BlendRewriteResult::Unsupported:
        return "unsupported";
    }
    return "unknown";
}

/// One line in the session log for every blend state first seen, for bug reports of wrong colours.
void ReportBlendState(const GraphicsPipelineKey& key, u32 index, BlendRewriteResult color_route,
                      BlendRewriteResult alpha_route) {
    static constexpr size_t MaxReported = 64;
    static std::mutex mutex;
    static std::set<std::string> reported;

    const auto& target = key.color_buffers[index];
    const BlendEquation color = ColorEquation(key.blend_controls[index]);
    const BlendEquation alpha = AlphaEquation(key.blend_controls[index]);
    auto line = fmt::format(
        "format={}/{} swizzle={}{}{}{} color={}/{}/{} ({}) alpha={}/{}/{} ({}) mask={:x}",
        u32(target.data_format), u32(target.num_format), u32(target.swizzle.r),
        u32(target.swizzle.g), u32(target.swizzle.b), u32(target.swizzle.a), u32(color.src_factor),
        u32(color.function), u32(color.dst_factor), RouteName(color_route), u32(alpha.src_factor),
        u32(alpha.function), u32(alpha.dst_factor), RouteName(alpha_route),
        static_cast<u32>(key.write_masks[index]));
    std::scoped_lock lock{mutex};
    if (reported.size() >= MaxReported) {
        return;
    }
    if (const auto [it, is_new] = reported.insert(std::move(line)); is_new) {
        std::fprintf(stderr, "GPU blend: %s\n", it->c_str());
    }
}

} // namespace

void DescribeColorTarget(GraphicsPipelineKey& key, u32 index, const AmdGpu::ColorBuffer& buffer,
                         const AmdGpu::BlendControl& control,
                         AmdGpu::ShaderExportFormat export_format) {
    auto& target = key.color_buffers[index];
    target.data_format = buffer.GetDataFmt();
    target.num_format = buffer.GetNumberFmt();
    target.num_conversion = buffer.GetNumberConversion();
    target.export_format = export_format;
    target.swizzle = buffer.Swizzle();
    if (buffer.info.blend_bypass) {
        return;
    }
    const bool alpha_exported =
        (key.cb_shader_mask.GetMask(index) & AmdGpu::ColorBufferMask::ComponentA) != 0;
    const auto scales =
        GetBlendSourceScales(control, target.num_format, target.num_conversion, alpha_exported);
    target.blend_color_scale = scales.color;
    target.blend_alpha_scale = scales.alpha;
}

void SetBlendState(GraphicsPipelineKey& key, u32 index, const AmdGpu::ColorBuffer& buffer,
                   const AmdGpu::BlendControl& control, u32 target_mask) {
    if (control.enable && !buffer.info.blend_bypass) {
        key.blend_controls[index] = control;
    }
    key.write_masks[index] =
        vk::ColorComponentFlags{key.color_buffers[index].swizzle.ApplyMask(target_mask)};
}

BlendAttachment BuildBlendAttachment(const GraphicsPipelineKey& key, u32 index,
                                     bool dynamic_write_mask) {
    const auto& control = key.blend_controls[index];
    const auto& target = key.color_buffers[index];
    const auto target_format = target.num_format;
    BlendEquation color_equation = ColorEquation(control);
    BlendEquation alpha_equation = AlphaEquation(control);
    const auto color_rewrite = RewriteScaledMinMaxBlend(
        color_equation, target_format, BlendChannel::Color, target.blend_color_scale);
    const auto alpha_rewrite = RewriteScaledMinMaxBlend(
        alpha_equation, target_format, BlendChannel::Alpha, target.blend_alpha_scale);
    const bool writes_color = bool(key.write_masks[index] & ColorWriteBits);
    const bool writes_alpha = bool(key.write_masks[index] & vk::ColorComponentFlagBits::eA);
    if (control.enable &&
        ((writes_color && color_rewrite == BlendRewriteResult::Unsupported) ||
         (writes_alpha && alpha_rewrite == BlendRewriteResult::Unsupported))) {
        LOG_WARNING(Render_Vulkan,
                    "Scaled MIN/MAX blend on attachment {} has no Vulkan equivalent "
                    "(format {}, color {}/{}/{}, alpha {}/{}/{})",
                    index, u32(target_format), u32(color_equation.src_factor),
                    u32(color_equation.function), u32(color_equation.dst_factor),
                    u32(alpha_equation.src_factor), u32(alpha_equation.function),
                    u32(alpha_equation.dst_factor));
    }
    if (control.enable) {
        ReportBlendState(key, index, color_rewrite, alpha_rewrite);
    }
    const bool square_color =
        control.enable && writes_color && color_rewrite == BlendRewriteResult::Squared;
    const bool square_alpha =
        control.enable && writes_alpha && alpha_rewrite == BlendRewriteResult::Squared;

    const auto src_color = LiverpoolToVK::BlendFactor(color_equation.src_factor);
    const auto dst_color = LiverpoolToVK::BlendFactor(color_equation.dst_factor);

    BlendAttachment out{.needs_square = square_color || square_alpha};
    out.native = vk::PipelineColorBlendAttachmentState{
        .blendEnable = control.enable,
        .srcColorBlendFactor = src_color,
        .dstColorBlendFactor = dst_color,
        .colorBlendOp = LiverpoolToVK::BlendOp(color_equation.function),
        .srcAlphaBlendFactor = LiverpoolToVK::BlendFactor(alpha_equation.src_factor),
        .dstAlphaBlendFactor = LiverpoolToVK::BlendFactor(alpha_equation.dst_factor),
        .alphaBlendOp = LiverpoolToVK::BlendOp(alpha_equation.function),
        .colorWriteMask = dynamic_write_mask ? ColorWriteBits | vk::ColorComponentFlagBits::eA
                                             : key.write_masks[index],
    };
    out.square = vk::PipelineColorBlendAttachmentState{
        .blendEnable = true,
        .srcColorBlendFactor = vk::BlendFactor::eZero,
        .dstColorBlendFactor = square_color ? vk::BlendFactor::eDstColor : vk::BlendFactor::eOne,
        .colorBlendOp = vk::BlendOp::eAdd,
        .srcAlphaBlendFactor = vk::BlendFactor::eZero,
        .dstAlphaBlendFactor = square_alpha ? vk::BlendFactor::eDstAlpha : vk::BlendFactor::eOne,
        .alphaBlendOp = vk::BlendOp::eAdd,
        .colorWriteMask = out.native.colorWriteMask,
    };

    // On GCN GPU there is an additional mask which allows to control color components exported
    // from a pixel shader. A situation possible, when the game may mask out the alpha channel,
    // while it is still need to be used in blending ops. For such cases, HW will default alpha
    // to 1 and perform the blending, while shader normally outputs 0 in the last component.
    // Unfortunatelly, Vulkan doesn't provide any control on blend inputs, so below we detecting
    // such cases and override alpha value in order to emulate HW behaviour.
    const auto has_alpha_masked_out =
        (key.cb_shader_mask.GetMask(index) & AmdGpu::ColorBufferMask::ComponentA) == 0;
    const auto has_src_alpha_in_src_blend = src_color == vk::BlendFactor::eSrcAlpha ||
                                            src_color == vk::BlendFactor::eOneMinusSrcAlpha;
    const auto has_src_alpha_in_dst_blend = dst_color == vk::BlendFactor::eSrcAlpha ||
                                            dst_color == vk::BlendFactor::eOneMinusSrcAlpha;
    if (has_alpha_masked_out && has_src_alpha_in_src_blend) {
        out.native.srcColorBlendFactor = src_color == vk::BlendFactor::eSrcAlpha
                                             ? vk::BlendFactor::eOne
                                             : vk::BlendFactor::eZero; // 1-A
    }
    if (has_alpha_masked_out && has_src_alpha_in_dst_blend) {
        out.native.dstColorBlendFactor = dst_color == vk::BlendFactor::eSrcAlpha
                                             ? vk::BlendFactor::eOne
                                             : vk::BlendFactor::eZero; // 1-A
    }
    return out;
}

} // namespace Vulkan
