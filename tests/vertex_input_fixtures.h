// Shared by the vertex input suites: GCN shaders for the production recompiler, V# tables in this process and the
// capability profiles of the GPUs under test.
#pragma once

#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "cfb_toggles.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/specialization.h"
#include "video_core/renderer_vulkan/vk_gpu_compat.h"
#include "video_core/renderer_vulkan/vk_vertex_input_emit.h"
#include "video_core/renderer_vulkan/vk_vertex_input_state.h"

// Normally the loader's: these suites link the video core without it.
extern "C" {
std::uint64_t runtime_disabled_optimizations = 0;
__thread sigjmp_buf* runtime_fault_recover = nullptr;
}

namespace Fixtures {

using AmdGpu::DataFormat;
using AmdGpu::NumberFormat;
using Shader::Gcn::FetchShaderData;
using Shader::Gcn::VertexAttribute;
using Vulkan::GraphicsPipelineKey;
using Vulkan::GpuCompat::Capabilities;
using Vulkan::VertexInputRoute::Mode;
using SerializedInputs = Vulkan::GraphicsPipeline::SerializationSupport;

// Bug Report CFB-BL9NM4: Intel UHD Graphics (Alder Lake, Xe-LP), Intel's Windows driver 101.4032.
inline constexpr Capabilities kReportedGpu{.vendor_id = 0x8086, .device_id = 0x46a3, .driver_id = 5};

// Sea Islands encodings.
constexpr u32 Vintrp(u32 op, u32 vdst, u32 attr, u32 chan, u32 vsrc) {
    return (0x32u << 26) | (vdst << 18) | (op << 16) | (attr << 10) | (chan << 8) | vsrc;
}
constexpr u32 InterpP1(u32 vdst, u32 attr, u32 chan, u32 i) { return Vintrp(0, vdst, attr, chan, i); }
constexpr u32 InterpP2(u32 vdst, u32 attr, u32 chan, u32 j) { return Vintrp(1, vdst, attr, chan, j); }
constexpr u32 InterpMovP0(u32 vdst, u32 attr, u32 chan) { return Vintrp(2, vdst, attr, chan, 2); }
constexpr u32 Vop1(u32 op, u32 vdst, u32 src) { return (0x3Fu << 25) | (vdst << 17) | (op << 9) | (256 + src); }
constexpr u32 CvtF32U32(u32 vdst, u32 src) { return Vop1(6, vdst, src); }
constexpr u32 CvtU32F32(u32 vdst, u32 src) { return Vop1(7, vdst, src); }
constexpr u32 ExpWord(u32 target, bool done) {
    return (0x3Eu << 26) | (done ? 1u << 11 : 0u) | (target << 4) | 0xFu;
}
constexpr u32 ExpVgprs(u32 a, u32 b, u32 c, u32 d) { return a | (b << 8) | (c << 16) | (d << 24); }
inline constexpr u32 kExpMrt0 = (0x3Eu << 26) | (1u << 12) | (1u << 11) | 0xFu;
inline constexpr u32 kSMovVccHi = 0xBEEB03FFu; // the first instruction of every PS4 shader, with a literal
inline constexpr u32 kCallFetch = 0xBE802102u; // s_swappc_b64 s[0:1], s[2:3]
inline constexpr u32 kSEndPgm = 0xBF810000u;

// R 1.5 and G 0.375 (11 bits), B 6.0 (10 bits).
inline constexpr u32 kPackedColor = 992u | 864u << 11 | 560u << 22;
inline constexpr std::array<float, 4> kPackedDecoded{1.5f, 0.375f, 6.f, 1.f};

struct Input {
    DataFormat data;
    NumberFormat number;
    u32 stride;
    u64 address = 0x10000;
    u32 records = 64;
};

/// A vertex stage whose V# table is in this process, as the guest keeps it: user data holds the table's address.
struct Stage {
    static constexpr u32 kTableSgpr = 2;

    std::array<AmdGpu::Buffer, Vulkan::MaxVertexBufferCount> table{};
    std::array<u32, 16> user_data{};
    std::unique_ptr<Shader::Info> info = std::make_unique<Shader::Info>();
    FetchShaderData fetch;

    explicit Stage(const std::vector<Input>& inputs) {
        const auto address = reinterpret_cast<u64>(table.data());
        std::memcpy(&user_data[kTableSgpr], &address, sizeof(address));
        info->user_data = user_data;
        for (u32 i = 0; i < inputs.size(); ++i) {
            Write(i, inputs[i]);
            fetch.attributes.push_back(VertexAttribute{.semantic = u8(i),
                                                       .dest_vgpr = u8(4 + i * 4),
                                                       .num_elements = 4,
                                                       .sgpr_base = u8(kTableSgpr),
                                                       .dword_offset = u8(i * 4),
                                                       .instance_data = 0,
                                                       .inst_offset = 0});
        }
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    void Write(u32 index, const Input& input) {
        auto& buffer = table[index];
        buffer = {};
        buffer.base_address = input.address;
        buffer.stride = input.stride;
        buffer.num_records = input.records;
        buffer.data_format = u32(input.data);
        buffer.num_format = u32(input.number);
        buffer.dst_sel_x = u32(AmdGpu::CompSwizzle::Red);
        buffer.dst_sel_y = u32(AmdGpu::CompSwizzle::Green);
        buffer.dst_sel_z = u32(AmdGpu::CompSwizzle::Blue);
        buffer.dst_sel_w = u32(AmdGpu::CompSwizzle::Alpha);
    }
};

inline Shader::Profile MakeProfile(const Capabilities& caps) {
    const auto route = Vulkan::GpuCompat::ChooseInterpolation(caps);
    Shader::Profile profile{};
    profile.max_viewport_width = 16384;
    profile.max_viewport_height = 16384;
    profile.max_shared_memory_size = 32768;
    profile.supported_spirv = 0x00010600;
    profile.subgroup_size = 32;
    profile.supports_amd_shader_explicit_vertex_parameter = caps.amd_explicit_vertex_parameter;
    profile.supports_fragment_shader_barycentric = caps.fragment_shader_barycentric;
    profile.needs_manual_interpolation = route.manual;
    profile.needs_integer_interpolation_fix = route.integer_fix;
    profile.unpack_packed_float_vertex_input = Vulkan::GpuCompat::UnpacksPackedVertexFloats(caps);
    return profile;
}

struct CompiledStage {
    std::vector<u32> spirv;
    boost::container::small_vector<Shader::VsAttribSpecialization, 32> vs_attribs;
};

/// Input 0 is exported as parameter 0, input 1 as the position.
inline CompiledStage CompileVertex(const Stage& stage, const Shader::Profile& profile) {
    static const std::vector<u32> code{kSMovVccHi,       0,
                                       kCallFetch,       ExpWord(32, false),
                                       ExpVgprs(4, 5, 6, 7), ExpWord(12, true),
                                       ExpVgprs(8, 9, 10, 11), kSEndPgm};
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(Shader::HwStage::Vertex, Shader::SwStage::Vertex);
    runtime.props.num_allocated_vgprs = 16;
    Shader::Info info{};
    info.hw_stage = runtime.hw_stage;
    info.sw_stage = runtime.sw_stage;
    info.pgm_hash = 0xCFB0000000000001ull;
    info.pgm_base = reinterpret_cast<VAddr>(code.data());
    Shader::Gcn::FetchShaderSnapshot snapshot{};
    snapshot.info = &info;
    snapshot.fetch = stage.fetch;
    for (const auto& attribute : stage.fetch.attributes) {
        snapshot.buffers.push_back(attribute.GetSharp(*stage.info));
    }
    const Shader::Gcn::ScopedFetchShaderSnapshot use_snapshot{snapshot};
    Shader::Pools pools;
    const auto program = Shader::TranslateProgram(std::span<const u32>{code}, pools, info, runtime, profile);
    const Shader::StageSpecialization spec{info, runtime, profile, {}};
    Shader::Backend::Bindings bindings{};
    return {Shader::Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings), spec.vs_attribs};
}

/// Reads parameter 0; v0 and v1 hold the perspective centre barycentrics.
inline std::vector<u32> CompileFragment(const std::vector<u32>& code, const Shader::Profile& profile, bool flat,
                                        const Shader::PsColorBuffer& target) {
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(Shader::HwStage::Fragment, Shader::SwStage::Fragment);
    auto& fs = runtime.hw.fs;
    fs.en_flags.persp_center_ena = 1;
    fs.addr_flags.persp_center_ena = 1;
    fs.num_inputs = 1;
    fs.inputs[0].is_flat = flat;
    fs.color_buffers[0] = target;
    runtime.props.num_input_vgprs = 2;
    runtime.props.num_allocated_vgprs = 16;
    Shader::Info info{};
    info.hw_stage = runtime.hw_stage;
    info.sw_stage = runtime.sw_stage;
    info.pgm_hash = 0xCFB0000000000002ull;
    info.pgm_base = reinterpret_cast<VAddr>(code.data());
    Shader::Pools pools;
    const auto program = Shader::TranslateProgram(std::span<const u32>{code}, pools, info, runtime, profile);
    Shader::Backend::Bindings bindings{};
    return Shader::Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings);
}

inline std::vector<u32> CompileFragment(const std::vector<u32>& code, const Shader::Profile& profile, bool flat) {
    Shader::PsColorBuffer target{};
    target.data_format = DataFormat::Format32_32_32_32;
    target.num_format = NumberFormat::Float;
    target.export_format = AmdGpu::ShaderExportFormat::ABGR_32;
    target.swizzle = AmdGpu::IdentityMapping;
    return CompileFragment(code, profile, flat, target);
}

} // namespace Fixtures
