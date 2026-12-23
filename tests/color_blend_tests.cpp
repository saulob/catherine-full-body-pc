// Colour blending without a GPU: the production key, blend translation and recompiler with the blends of the game.
// A MIN/MAX whose source factor Vulkan would ignore is scaled in the shader; every other blend stays as it was.
#include <cstdio>
#include <optional>
#include <string>

#include <spirv/unified1/spirv.hpp11>

#include "color_blend_fixtures.h"

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

using namespace BlendFixtures;
using Scale = Shader::BlendSourceScale;
using vk::BlendFactor;
using vk::BlendOp;

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(cond)) {                                                   \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);          \
            ++g_failures;                                                \
        }                                                                \
    } while (0)

// The key is stored and hashed as bytes: the scales use bits that were spare.
static_assert(sizeof(Shader::PsColorBuffer) == 2 * sizeof(u32));

/// The extended (GLSL.std.450) instructions `op` of a module, or its core instructions.
u32 Count(const std::vector<u32>& words, spv::Op op, std::optional<u32> extended = {}) {
    u32 found = 0;
    for (size_t i = 5; i < words.size();) {
        const u32 length = words[i] >> 16;
        if (!length || length > words.size() - i) {
            CHECK(false);
            break;
        }
        found += spv::Op(words[i] & 0xffffu) == op && (!extended || (length > 4 && words[i + 4] == *extended));
        i += length;
    }
    return found;
}

void TestGameBlend() {
    const auto key = MakeKey(kScaledMax);
    const auto& target = key.color_buffers[0];
    CHECK(target.blend_color_scale == Scale::SrcAlpha && target.blend_alpha_scale == Scale::SrcAlpha);
    const auto blend = Vulkan::BuildBlendAttachment(key, 0, false);
    CHECK(blend.native.blendEnable && !blend.needs_square);
    CHECK(blend.native.colorBlendOp == BlendOp::eMax && blend.native.alphaBlendOp == BlendOp::eMax);
    CHECK(blend.native.srcColorBlendFactor == BlendFactor::eOne && blend.native.dstColorBlendFactor == BlendFactor::eOne);
    CHECK(blend.native.srcAlphaBlendFactor == BlendFactor::eOne && blend.native.dstAlphaBlendFactor == BlendFactor::eOne);

    // The shader variant and the pipeline are other ones than those of the unscaled blend.
    const auto unscaled = MakeKey(kUnscaledMax);
    CHECK(unscaled.color_buffers[0].blend_color_scale == Scale::None);
    CHECK(!(target == unscaled.color_buffers[0]) && !(key == unscaled));
}

void TestEverySourceFactor() {
    constexpr std::array kFactors{Factor::Zero,     Factor::SrcColor,         Factor::OneMinusSrcColor,
                                  Factor::SrcAlpha, Factor::OneMinusSrcAlpha};
    for (const Target& target : {kFloat16, kPackedFloat, kRgba8, kBgra8, kBgra8Srgb}) {
        for (const Func func : {Func::Min, Func::Max}) {
            for (const Factor factor : kFactors) {
                const auto key = MakeKey({"", target, Blend(factor, func, Factor::One)});
                const auto& scaled = key.color_buffers[0];
                CHECK(scaled.blend_color_scale != Scale::None && scaled.blend_alpha_scale != Scale::None);
                const auto native = Vulkan::BuildBlendAttachment(key, 0, false).native;
                CHECK(native.colorBlendOp == (func == Func::Min ? BlendOp::eMin : BlendOp::eMax));
                CHECK(native.srcColorBlendFactor == BlendFactor::eOne && native.dstColorBlendFactor == BlendFactor::eOne);
            }
            CHECK(MakeKey({"", target, Blend(Factor::One, func, Factor::One)}).color_buffers[0].blend_color_scale ==
                  Scale::None);
            // The shader cannot read the destination.
            CHECK(MakeKey({"", target, Blend(Factor::DstColor, func, Factor::One)}).color_buffers[0].blend_color_scale ==
                  Scale::None);
            CHECK(MakeKey({"", target, Blend(Factor::SrcAlpha, func, Factor::DstAlpha)})
                      .color_buffers[0]
                      .blend_color_scale == Scale::None);
        }
    }
}

void TestAlphaRules() {
    // An alpha the shader does not export blends as 1.
    CHECK(MakeKey({"", kFloat16, kScaledMax.control, kRgb, kRgb}).color_buffers[0].blend_color_scale == Scale::One);
    CHECK(MakeKey({"", kFloat16, Blend(Factor::OneMinusSrcAlpha, Func::Max, Factor::One), kRgb, kRgb})
              .color_buffers[0]
              .blend_color_scale == Scale::Zero);

    // Colour and alpha follow their own equations.
    const auto separate =
        MakeKey({"", kFloat16, Blend(Factor::SrcAlpha, Func::Max, Factor::One, Factor::One, Func::Add, Factor::One)});
    CHECK(separate.color_buffers[0].blend_color_scale == Scale::SrcAlpha);
    CHECK(separate.color_buffers[0].blend_alpha_scale == Scale::None);

    // A colour factor of the pipeline still needs the exported alpha: it is not scaled then.
    const auto shared = MakeKey({"", kFloat16,
                                 Blend(Factor::SrcAlpha, Func::Add, Factor::OneMinusSrcAlpha, Factor::SrcAlpha,
                                       Func::Max, Factor::One)});
    CHECK(shared.color_buffers[0].blend_color_scale == Scale::None);
    CHECK(shared.color_buffers[0].blend_alpha_scale == Scale::None);
}

void TestOtherBlendsUnchanged() {
    for (const Case& c : kCases) {
        const auto key = MakeKey(c);
        const auto& target = key.color_buffers[0];
        const bool min_max = c.control.color_func == Func::Min || c.control.color_func == Func::Max;
        if (!c.control.enable || c.bypass || !min_max) {
            CHECK(target.blend_color_scale == Scale::None && target.blend_alpha_scale == Scale::None);
        }
        CHECK(Vulkan::BuildBlendAttachment(key, 0, false).native.blendEnable == (c.control.enable && !c.bypass));
    }
    const auto over = Vulkan::BuildBlendAttachment(MakeKey(kAlphaOver), 0, false).native;
    CHECK(over.colorBlendOp == BlendOp::eAdd && over.srcColorBlendFactor == BlendFactor::eSrcAlpha &&
          over.dstColorBlendFactor == BlendFactor::eOneMinusSrcAlpha);
    CHECK(over.srcAlphaBlendFactor == BlendFactor::eOne && over.dstAlphaBlendFactor == BlendFactor::eOneMinusSrcAlpha);

    // Blends that were already translated on normalized targets keep their route.
    const auto exact = Vulkan::BuildBlendAttachment(
        MakeKey({"", kBgra8, Blend(Factor::SrcAlpha, Func::Max, Factor::Zero)}), 0, false);
    CHECK(exact.native.colorBlendOp == BlendOp::eAdd && exact.native.srcColorBlendFactor == BlendFactor::eSrcAlpha);
    const auto squared = Vulkan::BuildBlendAttachment(
        MakeKey({"", kRgba8, Blend(Factor::SrcColor, Func::Max, Factor::DstColor)}), 0, false);
    CHECK(squared.needs_square && squared.square.dstColorBlendFactor == BlendFactor::eDstColor);

    // The write mask follows the component order of the target.
    CHECK(MakeKey({"", kBgra8, {}, 0x1}).write_masks[0] == vk::ColorComponentFlagBits::eB);
    CHECK(MakeKey({"", kFloat16, {}, 0x1}).write_masks[0] == vk::ColorComponentFlagBits::eR);
}

void TestShaders() {
    constexpr u32 kFMin = 37, kFMax = 40, kNMin = 79, kNMax = 80; // GLSL.std.450
    const auto profile = Fixtures::MakeProfile(Fixtures::kReportedGpu);
    const auto plain = CompileColorFragment(MakeKey(kUnscaledMax), profile);
    const auto scaled = CompileColorFragment(MakeKey(kScaledMax), profile);
    CHECK(Count(scaled, spv::Op::OpFMul) == Count(plain, spv::Op::OpFMul) + 4);
    const auto over = CompileColorFragment(
        MakeKey({"", kFloat16, Blend(Factor::SrcAlpha, Func::Add, Factor::OneMinusSrcAlpha)}), profile);
    CHECK(over == plain);

    const auto nan = CompileNanFragment(MakeKey({"", kFloat16}), profile);
    CHECK(Count(nan, spv::Op::OpExtInst, kFMin) == 0 && Count(nan, spv::Op::OpExtInst, kFMax) == 0);
    CHECK(Count(nan, spv::Op::OpExtInst, kNMin) == 2 && Count(nan, spv::Op::OpExtInst, kNMax) == 2);
}

} // namespace

int main() {
    TestGameBlend();
    TestEverySourceFactor();
    TestAlphaRules();
    TestOtherBlendsUnchanged();
    TestShaders();
    std::printf("color blend tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
