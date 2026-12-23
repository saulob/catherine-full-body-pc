// Shared by the colour blending suites: the blends and targets of the game as guest registers, the production pipeline
// key made from them, and the blender of the PS4 on the CPU, which gives the expected colours.
#pragma once

#include <algorithm>
#include <cmath>

#include "vertex_input_fixtures.h"

#include "video_core/amdgpu/regs_color.h"
#include "video_core/renderer_vulkan/vk_blend_state.h"

namespace BlendFixtures {

using AmdGpu::BlendControl;
using AmdGpu::DataFormat;
using AmdGpu::NumberFormat;
using Factor = BlendControl::BlendFactor;
using Func = BlendControl::BlendFunc;
using Swap = AmdGpu::ColorBuffer::SwapMode;
using Color = std::array<float, 4>;

struct Target {
    const char* name;
    DataFormat data;
    NumberFormat number;
    Swap swap;
};

inline constexpr Target kFloat16{"RGBA16F", DataFormat::Format16_16_16_16, NumberFormat::Float, Swap::Standard};
inline constexpr Target kPackedFloat{"R11G11B10F", DataFormat::Format10_11_11, NumberFormat::Float, Swap::Standard};
inline constexpr Target kRgba8{"RGBA8", DataFormat::Format8_8_8_8, NumberFormat::Unorm, Swap::Standard};
inline constexpr Target kBgra8{"BGRA8", DataFormat::Format8_8_8_8, NumberFormat::Unorm, Swap::Alternate};
inline constexpr Target kBgra8Srgb{"BGRA8 sRGB", DataFormat::Format8_8_8_8, NumberFormat::Srgb, Swap::Alternate};

inline constexpr u32 kRgb = 0x7, kRgba = 0xf, kAlphaOnly = 0x8;

constexpr BlendControl Blend(Factor src, Func func, Factor dst) {
    BlendControl control{};
    control.color_src_factor = src;
    control.color_func = func;
    control.color_dst_factor = dst;
    control.enable = 1;
    return control;
}

constexpr BlendControl Blend(Factor src, Func func, Factor dst, Factor alpha_src, Func alpha_func, Factor alpha_dst) {
    BlendControl control = Blend(src, func, dst);
    control.alpha_src_factor = alpha_src;
    control.alpha_func = alpha_func;
    control.alpha_dst_factor = alpha_dst;
    control.separate_alpha_blend = 1;
    return control;
}

struct Case {
    const char* name;
    Target target;
    BlendControl control{};
    u32 write_mask = kRgba;
    u32 shader_mask = kRgba;
    bool bypass = false;
};

/// The only scaled MIN/MAX of the game: the one Vulkan drew without its alpha factor.
inline constexpr Case kScaledMax{"MAX(src * alpha, dst)", kFloat16, Blend(Factor::SrcAlpha, Func::Max, Factor::One)};
/// What Vulkan makes of it when nobody applies the factor.
inline constexpr Case kUnscaledMax{"MAX(src, dst)", kFloat16, Blend(Factor::One, Func::Max, Factor::One)};
inline constexpr Case kAlphaOver{"alpha over, sRGB", kBgra8Srgb,
                                 Blend(Factor::SrcAlpha, Func::Add, Factor::OneMinusSrcAlpha, Factor::One, Func::Add,
                                       Factor::OneMinusSrcAlpha)};

inline const std::vector<Case> kCases{
    kScaledMax,
    kUnscaledMax,
    {"MAX scaled, R11G11B10F", kPackedFloat, Blend(Factor::SrcAlpha, Func::Max, Factor::One), kRgb},
    {"MAX scaled, BGRA8", kBgra8, Blend(Factor::SrcAlpha, Func::Max, Factor::One)},
    {"MAX scaled, sRGB", kBgra8Srgb, Blend(Factor::SrcAlpha, Func::Max, Factor::One), kRgb},
    {"MIN scaled", kFloat16, Blend(Factor::SrcAlpha, Func::Min, Factor::One)},
    {"MIN scaled, RGBA8", kRgba8, Blend(Factor::SrcAlpha, Func::Min, Factor::One)},
    {"MAX by 1 - alpha", kFloat16, Blend(Factor::OneMinusSrcAlpha, Func::Max, Factor::One)},
    {"MAX by colour", kFloat16, Blend(Factor::SrcColor, Func::Max, Factor::One)},
    {"MIN by 1 - colour", kBgra8, Blend(Factor::OneMinusSrcColor, Func::Min, Factor::One)},
    {"MIN by zero", kFloat16, Blend(Factor::Zero, Func::Min, Factor::One)},
    {"MAX by zero, RGBA8", kRgba8, Blend(Factor::Zero, Func::Max, Factor::One)},
    {"MAX of the source alone, BGRA8", kBgra8, Blend(Factor::SrcAlpha, Func::Max, Factor::Zero)},
    {"MAX of squares, RGBA8", kRgba8, Blend(Factor::SrcColor, Func::Max, Factor::DstColor)},
    {"MAX scaled, alpha kept", kFloat16,
     Blend(Factor::SrcAlpha, Func::Max, Factor::One, Factor::Zero, Func::Add, Factor::One)},
    {"MAX scaled, alpha over", kFloat16,
     Blend(Factor::SrcAlpha, Func::Max, Factor::One, Factor::One, Func::Add, Factor::OneMinusSrcAlpha)},
    {"MAX scaled, alpha not exported", kFloat16, Blend(Factor::SrcAlpha, Func::Max, Factor::One), kRgb, kRgb},
    {"MAX by 1 - alpha, alpha not exported", kFloat16, Blend(Factor::OneMinusSrcAlpha, Func::Max, Factor::One), kRgb,
     kRgb},
    {"scaled MAX bypassed", kFloat16, Blend(Factor::SrcAlpha, Func::Max, Factor::One), kRgba, kRgba, true},
    {"alpha over", kFloat16, Blend(Factor::SrcAlpha, Func::Add, Factor::OneMinusSrcAlpha)},
    {"alpha over, R11G11B10F", kPackedFloat, Blend(Factor::SrcAlpha, Func::Add, Factor::OneMinusSrcAlpha), kRgb},
    {"alpha over, BGRA8", kBgra8, Blend(Factor::SrcAlpha, Func::Add, Factor::OneMinusSrcAlpha)},
    kAlphaOver,
    {"additive", kFloat16, Blend(Factor::SrcAlpha, Func::Add, Factor::One), kRgb},
    {"additive, BGRA8", kBgra8, Blend(Factor::One, Func::Add, Factor::One)},
    {"subtractive", kFloat16, Blend(Factor::SrcAlpha, Func::ReverseSubtract, Factor::One), kRgb},
    {"by destination alpha", kFloat16, Blend(Factor::DstAlpha, Func::Add, Factor::OneMinusDstAlpha)},
    {"alpha only", kFloat16, Blend(Factor::One, Func::Add, Factor::One), kAlphaOnly},
    {"alpha over, alpha not exported", kFloat16, Blend(Factor::SrcAlpha, Func::Add, Factor::OneMinusSrcAlpha), kRgb,
     kRgb},
    {"no blend, BGRA8", kBgra8},
    {"no blend, R11G11B10F", kPackedFloat, {}, kRgb},
};

/// The renderer's key for a draw with these registers.
inline Vulkan::GraphicsPipelineKey MakeKey(const Case& c) {
    AmdGpu::ColorBuffer buffer{};
    buffer.base_address = 1;
    buffer.info.format = u32(c.target.data);
    // Colour buffers number sRGB as textures number SNORM_NZ.
    buffer.info.number_type =
        u32(c.target.number == NumberFormat::Srgb ? NumberFormat::SnormNz : c.target.number);
    buffer.info.comp_swap = c.target.swap;
    buffer.info.blend_bypass = c.bypass;

    Vulkan::GraphicsPipelineKey key{};
    key.num_color_attachments = 1;
    key.mrt_mask = 1;
    key.num_samples = 1;
    key.logic_op = AmdGpu::ColorControl::LogicOp::Copy;
    key.cb_shader_mask.SetMask(0, c.shader_mask);
    Vulkan::DescribeColorTarget(key, 0, buffer, c.control, AmdGpu::ShaderExportFormat::ABGR_32);
    Vulkan::SetBlendState(key, 0, buffer, c.control, c.write_mask);
    return key;
}

/// A pixel shader that exports the flat colour of parameter 0.
inline std::vector<u32> CompileColorFragment(const Vulkan::GraphicsPipelineKey& key, const Shader::Profile& profile) {
    using namespace Fixtures;
    return CompileFragment({kSMovVccHi, 0, InterpMovP0(2, 0, 0), InterpMovP0(3, 0, 1), InterpMovP0(4, 0, 2),
                            InterpMovP0(5, 0, 3), kExpMrt0, ExpVgprs(2, 3, 4, 5), kSEndPgm},
                           profile, true, key.color_buffers[0]);
}

constexpr u32 Vop2(u32 op, u32 vdst, u32 src0, u32 vsrc1) {
    return (op << 25) | (vdst << 17) | (vsrc1 << 9) | (256 + src0);
}

/// Parameter 0 holds NaN, infinity, 0 and 0.5. Exports max(0, 0 * inf), min(0.5, NaN), max(NaN, 0.5), min(inf, 0.5).
inline std::vector<u32> CompileNanFragment(const Vulkan::GraphicsPipelineKey& key, const Shader::Profile& profile) {
    using namespace Fixtures;
    constexpr u32 kMul = 8, kMin = 15, kMax = 16;
    return CompileFragment({kSMovVccHi, 0, InterpMovP0(2, 0, 0), InterpMovP0(3, 0, 1), InterpMovP0(4, 0, 2),
                            InterpMovP0(5, 0, 3), Vop2(kMul, 6, 4, 3), Vop2(kMax, 7, 4, 6), Vop2(kMin, 8, 5, 2),
                            Vop2(kMax, 9, 2, 5), Vop2(kMin, 10, 3, 5), kExpMrt0, ExpVgprs(7, 8, 9, 10), kSEndPgm},
                           profile, true, key.color_buffers[0]);
}
inline constexpr Color kNanExpected{0.f, 0.5f, 0.5f, 0.5f};

inline float FactorValue(Factor factor, const Color& src, const Color& dst, u32 c) {
    switch (factor) {
    case Factor::One:
        return 1.f;
    case Factor::SrcColor:
        return src[c];
    case Factor::OneMinusSrcColor:
        return 1.f - src[c];
    case Factor::SrcAlpha:
        return src[3];
    case Factor::OneMinusSrcAlpha:
        return 1.f - src[3];
    case Factor::DstAlpha:
        return dst[3];
    case Factor::OneMinusDstAlpha:
        return 1.f - dst[3];
    case Factor::DstColor:
        return dst[c];
    case Factor::OneMinusDstColor:
        return 1.f - dst[c];
    default:
        return 0.f;
    }
}

inline float Operate(Func func, float src, float dst) {
    switch (func) {
    case Func::Subtract:
        return src - dst;
    case Func::Min:
        return std::min(src, dst);
    case Func::Max:
        return std::max(src, dst);
    case Func::ReverseSubtract:
        return dst - src;
    default:
        return src + dst;
    }
}

/// The PS4's result, in linear light and guest component order: factors scale the operands of every function.
inline Color Expected(const Case& c, Color src, const Color& dst) {
    const bool normalized = c.target.number != NumberFormat::Float;
    const auto clamp = [&](float v) { return normalized ? std::clamp(v, 0.f, 1.f) : v; };
    if (!(c.shader_mask & kAlphaOnly)) {
        src[3] = 1.f;
    }
    for (float& v : src) {
        v = clamp(v);
    }
    Color out = dst;
    for (u32 i = 0; i < 4; ++i) {
        if (!(c.write_mask >> i & 1)) {
            continue;
        }
        float value = src[i];
        if (c.control.enable && !c.bypass) {
            const bool own_alpha = i == 3 && c.control.separate_alpha_blend;
            const Factor src_factor = own_alpha ? c.control.alpha_src_factor : c.control.color_src_factor;
            const Factor dst_factor = own_alpha ? c.control.alpha_dst_factor : c.control.color_dst_factor;
            const Func func = own_alpha ? c.control.alpha_func : c.control.color_func;
            value = Operate(func, src[i] * FactorValue(src_factor, src, dst, i),
                            dst[i] * FactorValue(dst_factor, src, dst, i));
        }
        value = clamp(value);
        out[i] = c.target.data == DataFormat::Format10_11_11 ? std::max(value, 0.f) : value;
    }
    return out;
}

} // namespace BlendFixtures
