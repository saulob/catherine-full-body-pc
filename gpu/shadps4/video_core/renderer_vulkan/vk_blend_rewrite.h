// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// cfb: from cuesta4/shadPS4 (eltutz), GNM scaled MIN/MAX blends.

#pragma once

#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/regs_color.h"

namespace Vulkan {

struct BlendEquation {
    AmdGpu::BlendControl::BlendFactor src_factor;
    AmdGpu::BlendControl::BlendFunc function;
    AmdGpu::BlendControl::BlendFactor dst_factor;
};

enum class BlendChannel {
    Color,
    Alpha,
};

enum class BlendRewriteResult {
    Native,
    Exact,
    /// MIN/MAX(src * src, dst * dst): the native MIN/MAX result must be squared by a second pass.
    Squared,
    /// The fragment shader scales the source: the native MIN/MAX runs on unscaled operands.
    ShaderScaled,
    Unsupported,
};

struct BlendSourceScales {
    Shader::BlendSourceScale color{Shader::BlendSourceScale::None};
    Shader::BlendSourceScale alpha{Shader::BlendSourceScale::None};
};

[[nodiscard]] constexpr bool IsUnsignedNormalizedBlendTarget(const AmdGpu::NumberFormat format) {
    using Format = AmdGpu::NumberFormat;
    return format == Format::Unorm || format == Format::Srgb;
}

/// Returns true when both operands of the equation are scaled by themselves. The alpha equation
/// reads the alpha component through color factors, so either form squares alpha.
[[nodiscard]] constexpr bool IsSelfScaledBlend(const BlendEquation& equation,
                                               const BlendChannel channel) {
    using Factor = AmdGpu::BlendControl::BlendFactor;
    if (channel == BlendChannel::Color) {
        return equation.src_factor == Factor::SrcColor && equation.dst_factor == Factor::DstColor;
    }
    return (equation.src_factor == Factor::SrcColor || equation.src_factor == Factor::SrcAlpha) &&
           (equation.dst_factor == Factor::DstColor || equation.dst_factor == Factor::DstAlpha);
}

[[nodiscard]] constexpr BlendEquation ColorEquation(const AmdGpu::BlendControl& control) {
    return {control.color_src_factor, control.color_func, control.color_dst_factor};
}

[[nodiscard]] constexpr BlendEquation AlphaEquation(const AmdGpu::BlendControl& control) {
    if (!control.separate_alpha_blend) {
        return ColorEquation(control);
    }
    return {control.alpha_src_factor, control.alpha_func, control.alpha_dst_factor};
}

/// The source factor of a MIN/MAX with an unscaled destination, when the shader can apply it. An
/// alpha the shader does not export blends as 1.
[[nodiscard]] constexpr Shader::BlendSourceScale SourceScaleOf(const BlendEquation& equation,
                                                               const BlendChannel channel,
                                                               const bool alpha_exported) {
    using Factor = AmdGpu::BlendControl::BlendFactor;
    using Function = AmdGpu::BlendControl::BlendFunc;
    using Scale = Shader::BlendSourceScale;

    const bool is_min_max =
        equation.function == Function::Min || equation.function == Function::Max;
    if (!is_min_max || equation.dst_factor != Factor::One) {
        return Scale::None;
    }
    const bool is_color = channel == BlendChannel::Color;
    switch (equation.src_factor) {
    case Factor::Zero:
        return Scale::Zero;
    case Factor::SrcColor:
        return is_color ? Scale::SrcColor : alpha_exported ? Scale::SrcAlpha : Scale::One;
    case Factor::OneMinusSrcColor:
        return is_color         ? Scale::OneMinusSrcColor
               : alpha_exported ? Scale::OneMinusSrcAlpha
                                : Scale::Zero;
    case Factor::SrcAlpha:
        return alpha_exported ? Scale::SrcAlpha : Scale::One;
    case Factor::OneMinusSrcAlpha:
        return alpha_exported ? Scale::OneMinusSrcAlpha : Scale::Zero;
    default:
        return Scale::None;
    }
}

[[nodiscard]] constexpr bool ReadsSourceAlpha(const BlendEquation& equation) {
    using Factor = AmdGpu::BlendControl::BlendFactor;
    const auto reads = [](const Factor factor) {
        return factor == Factor::SrcAlpha || factor == Factor::OneMinusSrcAlpha ||
               factor == Factor::SrcAlphaSaturate;
    };
    return reads(equation.src_factor) || reads(equation.dst_factor);
}

/// The scales the fragment shader applies to a target's output.
[[nodiscard]] constexpr BlendSourceScales GetBlendSourceScales(
    const AmdGpu::BlendControl& control, const AmdGpu::NumberFormat target_format,
    const AmdGpu::NumberConversion conversion, const bool alpha_exported) {
    using Scale = Shader::BlendSourceScale;
    if (!control.enable || conversion != AmdGpu::NumberConversion::None ||
        (target_format != AmdGpu::NumberFormat::Float &&
         !IsUnsignedNormalizedBlendTarget(target_format))) {
        return {};
    }
    const BlendEquation color = ColorEquation(control);
    BlendSourceScales scales{
        SourceScaleOf(color, BlendChannel::Color, alpha_exported),
        SourceScaleOf(AlphaEquation(control), BlendChannel::Alpha, alpha_exported)};
    // A fixed-function colour factor would read the alpha the shader already scaled.
    if (scales.color == Scale::None && ReadsSourceAlpha(color)) {
        scales.alpha = Scale::None;
    }
    return scales;
}

/**
 * Vulkan ignores blend factors for MIN/MAX, while GNM applies them before the operation. If
 * either contribution is identically zero, the GNM equation can be represented exactly with ADD
 * on an unsigned normalized target: MIN(x, 0) clamps to zero and MAX(x, 0) clamps exactly as x.
 * If both operands are scaled by themselves, the values are non-negative on such a target, so
 * MIN(s * s, d * d) = MIN(s, d)^2 and MAX(s * s, d * d) = MAX(s, d)^2: the native operation is
 * kept and the caller squares its result with a second draw.
 */
[[nodiscard]] constexpr BlendRewriteResult RewriteScaledMinMaxBlend(
    BlendEquation& equation, const AmdGpu::NumberFormat target_format, const BlendChannel channel,
    const Shader::BlendSourceScale shader_scale = Shader::BlendSourceScale::None) {
    using Factor = AmdGpu::BlendControl::BlendFactor;
    using Function = AmdGpu::BlendControl::BlendFunc;

    if (equation.function != Function::Min && equation.function != Function::Max) {
        return BlendRewriteResult::Native;
    }
    if (equation.src_factor == Factor::One && equation.dst_factor == Factor::One) {
        return BlendRewriteResult::Native;
    }
    if (shader_scale != Shader::BlendSourceScale::None) {
        equation.src_factor = Factor::One;
        equation.dst_factor = Factor::One;
        return BlendRewriteResult::ShaderScaled;
    }
    if (!IsUnsignedNormalizedBlendTarget(target_format)) {
        return BlendRewriteResult::Unsupported;
    }
    if (IsSelfScaledBlend(equation, channel)) {
        return BlendRewriteResult::Squared;
    }
    if (equation.src_factor != Factor::Zero && equation.dst_factor != Factor::Zero) {
        return BlendRewriteResult::Unsupported;
    }

    if (equation.function == Function::Min) {
        equation.src_factor = Factor::Zero;
        equation.dst_factor = Factor::Zero;
    }
    equation.function = Function::Add;
    return BlendRewriteResult::Exact;
}

} // namespace Vulkan
