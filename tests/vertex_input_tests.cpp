// Vertex input of the Vulkan renderer without a GPU: the production functions choose the mode, key and describe
// pipelines from V# tables in memory, check cached ones, compile the shaders of simulated GPU profiles and emit the
// Vulkan calls, which spies record. The Intel profile is simulated from Bug Report CFB-BL9NM4.
#include <algorithm>
#include <cstdio>
#include <string>
#include <unordered_map>

#include <spirv/unified1/spirv.hpp11>

#include "vertex_input_fixtures.h"

#include "common/serdes.h"
#include "video_core/buffer_cache/fault_report.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

using namespace Fixtures;
using namespace Vulkan;
using namespace Vulkan::VertexInputRoute;
using namespace Vulkan::GpuCompat;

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

constexpr std::array kModes{Mode::Dynamic, Mode::DynamicStrides};
constexpr vk::Format kPackedFormat = vk::Format::eB10G11R11UfloatPack32;

const std::vector<Input> kMesh{{DataFormat::Format32_32_32, NumberFormat::Float, 32},
                               {DataFormat::Format8_8_8_8, NumberFormat::Unorm, 32},
                               {DataFormat::Format32_32, NumberFormat::Float, 32}};
const std::vector<Input> kOverlay{{DataFormat::Format32_32_32, NumberFormat::Float, 24},
                                  {DataFormat::Format8_8_8_8, NumberFormat::Uint, 24}};
const Input kPacked{DataFormat::Format10_11_11, NumberFormat::Float, 32};
const Input kTorn{DataFormat::Format8_8_8_8, NumberFormat::Float, 32}; // no such format

struct GpuProfile {
    const char* name;
    Capabilities caps;
    bool dynamic_input;
    InterpolationRoute route;
};

const GpuProfile kGpus[] = {
    {"Intel UHD Xe-LP, Windows (CFB-BL9NM4)", kReportedGpu, false, {"driver", false, true}},
    {"Intel Arc A770, Windows",
     {.vendor_id = 0x8086, .driver_id = 5, .fragment_shader_barycentric = true, .packed_float_vertex_buffer = true},
     false,
     {"barycentric", false, true}},
    {"Intel, Mesa ANV", {.vendor_id = 0x8086, .driver_id = 6}, true, {"driver", false, true}},
    {"NVIDIA RTX 4070",
     {.vendor_id = 0x10de, .driver_id = 4, .fragment_shader_barycentric = true, .packed_float_vertex_buffer = true},
     true,
     {"barycentric", true, false}},
    {"NVIDIA GTX 1070",
     {.vendor_id = 0x10de, .driver_id = 4, .packed_float_vertex_buffer = true},
     true,
     {"driver", false, true}},
    {"AMD, RADV",
     {.vendor_id = 0x1002, .driver_id = 3, .amd_explicit_vertex_parameter = true,
      .fragment_shader_barycentric = true, .packed_float_vertex_buffer = true},
     true,
     {"amd-explicit", false, false}},
};

GraphicsPipelineKey KeyOf(const Stage& stage, Mode mode, bool unpack = false, bool worker = false) {
    GraphicsPipelineKey key{};
    CHECK(WriteKey(stage.fetch, *stage.info, mode, worker, unpack, key));
    return key;
}

SerializedInputs DescriptionsOf(const Stage& stage, Mode mode, const GraphicsPipelineKey& key,
                                const StepRates& rates = {}) {
    SerializedInputs sdata{};
    DescribeFixedInputs(stage.fetch, *stage.info, mode, key, rates, sdata);
    return sdata;
}

bool SamePipeline(const GraphicsPipelineKey& a, const GraphicsPipelineKey& b) {
    const std::hash<GraphicsPipelineKey> hash{};
    CHECK((a == b) == (hash(a) == hash(b)));
    return a == b;
}

void TestProfiles() {
    for (const GpuProfile& gpu : kGpus) {
        const u32 driver = gpu.caps.driver_id;
        CHECK((ChooseVertexInput(driver, true, "").mode == Mode::Dynamic) == gpu.dynamic_input);
        CHECK(ChooseVertexInput(driver, true, "dynamic").mode == Mode::Dynamic);
        CHECK(ChooseVertexInput(driver, true, "static").mode == Mode::DynamicStrides);
        for (const char* request : {"", "dynamic", "static", "unknown"}) {
            CHECK(ChooseVertexInput(driver, false, request).mode == Mode::DynamicStrides);
        }
        CHECK(ChooseVertexInput(driver, true, "Dynamic").mode == ChooseVertexInput(driver, true, "").mode);

        const InterpolationRoute route = ChooseInterpolation(gpu.caps);
        CHECK(std::string{route.name} == gpu.route.name);
        CHECK(route.manual == gpu.route.manual && route.integer_fix == gpu.route.integer_fix);
        // The packed decode follows the format's features, never the vendor.
        CHECK(UnpacksPackedVertexFloats(gpu.caps) == !gpu.caps.packed_float_vertex_buffer);
    }

    const std::string line =
        Describe(kReportedGpu, ChooseVertexInput(kReportedGpu.driver_id, true, ""), "101.4032");
    for (const char* part :
         {"vendor=0x8086", "device=0x46a3", "driver_id=5", "driver=101.4032", "profile=intel-windows",
          "vertex_input=static (Intel Windows driver)", "packed_vertex_decode=shader", "interpolation=driver",
          "integer_fix=on", "render_pass=dynamic_rendering"}) {
        CHECK(line.find(part) != std::string::npos);
    }
    CHECK(line.find('\n') == std::string::npos);
    const std::string other = Describe(kGpus[3].caps, ChooseVertexInput(4, true, ""), "610.0");
    CHECK(other.find("profile=default vertex_input=dynamic (default) packed_vertex_decode=native") !=
          std::string::npos);
}

void TestKey() {
    const Stage mesh{kMesh};
    const auto key = KeyOf(mesh, Mode::DynamicStrides);
    CHECK(key.vertex_buffer_formats[0] == vk::Format::eR32G32B32Sfloat);
    CHECK(key.vertex_buffer_formats[1] == vk::Format::eR8G8B8A8Unorm);
    CHECK(key.vertex_buffer_formats[2] == vk::Format::eR32G32Sfloat);
    CHECK(std::all_of(key.vertex_buffer_formats.begin() + 3, key.vertex_buffer_formats.end(),
                      [](vk::Format format) { return format == vk::Format::eUndefined; }));
    CHECK(SamePipeline(KeyOf(mesh, Mode::Dynamic), GraphicsPipelineKey{}));

    // Formats make another pipeline; where the streams are, their length and stride never do.
    Stage changed{kMesh};
    changed.Write(1, {DataFormat::Format8_8_8_8, NumberFormat::Uint, 32});
    CHECK(!SamePipeline(key, KeyOf(changed, Mode::DynamicStrides)));
    CHECK(SamePipeline(KeyOf(mesh, Mode::Dynamic), KeyOf(changed, Mode::Dynamic)));
    Stage moved{kMesh};
    moved.Write(1, {DataFormat::Format8_8_8_8, NumberFormat::Unorm, 20, 0x7654320, 9});
    for (const Mode mode : kModes) {
        CHECK(SamePipeline(KeyOf(mesh, mode), KeyOf(moved, mode)));
    }

    // A disabled attribute keeps its own place.
    Stage disabled{kMesh};
    disabled.table[0] = {};
    CHECK(KeyOf(disabled, Mode::DynamicStrides).vertex_buffer_formats[0] == vk::Format::eUndefined);
    CHECK(KeyOf(disabled, Mode::DynamicStrides).vertex_buffer_formats[1] == vk::Format::eR8G8B8A8Unorm);

    // Packed floats are fetched as raw bits only where the device cannot fetch them.
    Stage packed{kMesh};
    packed.Write(1, kPacked);
    CHECK(KeyOf(packed, Mode::DynamicStrides, false).vertex_buffer_formats[1] == kPackedFormat);
    CHECK(KeyOf(packed, Mode::DynamicStrides, true).vertex_buffer_formats[1] == vk::Format::eR32Uint);
    CHECK(SamePipeline(key, KeyOf(mesh, Mode::DynamicStrides, true)));

    const Stage full{std::vector<Input>(MaxVertexBufferCount, kMesh[0])};
    CHECK(KeyOf(full, Mode::DynamicStrides).vertex_buffer_formats[MaxVertexBufferCount - 1] ==
          vk::Format::eR32G32B32Sfloat);

    // A V# the guest is still writing leaves the draw to the GPU thread.
    Stage torn{kMesh};
    torn.Write(1, kTorn);
    GraphicsPipelineKey unused{};
    CHECK(!WriteKey(torn.fetch, *torn.info, Mode::DynamicStrides, true, false, unused));
    CHECK(WriteKey(torn.fetch, *torn.info, Mode::Dynamic, true, false, unused));
}

// A pipeline a worker prepared may only draw while the V#s still describe its formats.
void TestPreparedReuse() {
    for (const bool unpack : {false, true}) {
        for (const Mode mode : kModes) {
            const bool dynamic = mode == Mode::Dynamic;
            Stage stage{kMesh};
            const auto key = KeyOf(stage, mode, unpack, true);
            const auto matches = [&] { return MatchesKey(stage.fetch, *stage.info, mode, unpack, key); };
            CHECK(matches());
            CHECK(MatchesKey(std::nullopt, *stage.info, mode, unpack, key));
            stage.Write(1, {DataFormat::Format8_8_8_8, NumberFormat::Unorm, 20, 0x9000});
            CHECK(matches());
            stage.Write(1, kPacked);
            CHECK(matches() == dynamic);
            stage.Write(1, kTorn);
            CHECK(matches() == dynamic);
            stage.table[1] = {};
            CHECK(matches() == dynamic);
            stage.Write(1, kMesh[1]);
            CHECK(matches());
        }
    }
}

void TestDescriptions() {
    Stage stage{kMesh};
    const auto key = KeyOf(stage, Mode::DynamicStrides);
    // The guest rewrites a V# between the key and the pipeline, which stays the one the key names.
    stage.Write(1, {DataFormat::Format32_32, NumberFormat::Float, 12});
    const auto sdata = DescriptionsOf(stage, Mode::DynamicStrides, key);
    CHECK(sdata.vertex_attributes.size() == 3 && sdata.vertex_bindings.size() == 3 && sdata.divisors.empty());
    for (u32 i = 0; i < sdata.vertex_attributes.size(); ++i) {
        CHECK(sdata.vertex_attributes[i] ==
              (vk::VertexInputAttributeDescription{i, i, key.vertex_buffer_formats[i], 0}));
        CHECK(sdata.vertex_bindings[i].binding == i);
        CHECK(sdata.vertex_bindings[i].inputRate == vk::VertexInputRate::eVertex);
    }
    CHECK(StoredInputsFit(stage.fetch, Mode::DynamicStrides, key, sdata));
    const auto dynamic = DescriptionsOf(stage, Mode::Dynamic, KeyOf(stage, Mode::Dynamic));
    CHECK(dynamic.vertex_attributes.empty() && dynamic.vertex_bindings.empty());

    Stage instanced{kMesh};
    instanced.fetch.attributes[0].instance_data = VertexAttribute::OverStepRate1;
    instanced.fetch.attributes[1].instance_data = VertexAttribute::OverStepRate0;
    instanced.fetch.attributes[2].instance_data = VertexAttribute::Plain;
    const StepRates rates{.rate_0 = 4, .rate_1 = 9};
    const auto rated = DescriptionsOf(instanced, Mode::DynamicStrides, key, rates);
    constexpr std::array<u32, 3> divisors{9, 4, 1};
    CHECK(rated.divisors.size() == 3);
    VertexInputs<vk::VertexInputAttributeDescription2EXT> attributes;
    VertexInputs<vk::VertexInputBindingDescription2EXT> bindings;
    for (u32 i = 0; i < rated.divisors.size(); ++i) {
        CHECK(rated.vertex_bindings[i].inputRate == vk::VertexInputRate::eInstance);
        CHECK(rated.divisors[i].binding == i && rated.divisors[i].divisor == divisors[i]);
        AppendInput(instanced.fetch.attributes[i], key.vertex_buffer_formats[i], 32, rates, attributes, bindings);
        CHECK(bindings[i].divisor == divisors[i] && bindings[i].inputRate == vk::VertexInputRate::eInstance);
        CHECK(attributes[i].format == key.vertex_buffer_formats[i]);
    }
}

template <typename T>
bool Corrupt(T&& read) {
    try {
        read();
    } catch (const Serialization::CorruptData&) {
        return true;
    }
    return false;
}

void TestCache() {
    for (const auto& inputs : {kMesh, kOverlay, std::vector<Input>{}}) {
        for (const Mode written : kModes) {
            const Stage stage{inputs};
            const auto key = KeyOf(stage, written);
            const auto sdata = DescriptionsOf(stage, written, key);
            Serialization::Archive out;
            key.Serialize(out);
            sdata.Serialize(out);
            stage.fetch.Serialize(out);

            Serialization::Archive in{out.TakeOff()};
            GraphicsPipelineKey loaded{};
            SerializedInputs loaded_inputs{};
            std::optional<FetchShaderData> fetch{std::in_place};
            CHECK(loaded.Deserialize(in) && loaded_inputs.Deserialize(in) && fetch->Deserialize(in));
            CHECK(SamePipeline(loaded, key) && *fetch == stage.fetch);
            CHECK(std::ranges::equal(loaded_inputs.vertex_attributes, sdata.vertex_attributes));
            CHECK(std::ranges::equal(loaded_inputs.vertex_bindings, sdata.vertex_bindings));
            for (const Mode reader : kModes) {
                CHECK(StoredInputsFit(fetch, reader, loaded, loaded_inputs) == (reader == written || inputs.empty()));
            }
        }
    }

    const Stage stage{kMesh};
    const std::optional<FetchShaderData> fetch{stage.fetch};
    const auto key = KeyOf(stage, Mode::DynamicStrides);
    const auto good = DescriptionsOf(stage, Mode::DynamicStrides, key);
    const auto rejected = [&](auto&& edit) {
        SerializedInputs bad = good;
        edit(bad);
        return !StoredInputsFit(fetch, Mode::DynamicStrides, key, bad);
    };
    CHECK(!rejected([](auto&) {}));
    CHECK(rejected([](auto& s) { s.vertex_attributes[1].format = vk::Format::eR32G32Sfloat; }));
    CHECK(rejected([](auto& s) { s.vertex_attributes[1].location = 5; }));
    CHECK(rejected([](auto& s) { s.vertex_attributes[1].binding = 0; }));
    CHECK(rejected([](auto& s) { s.vertex_bindings[0].binding = 1; }));
    CHECK(rejected([](auto& s) { s.vertex_attributes.pop_back(); }));
    CHECK(rejected([](auto& s) { s.vertex_bindings.clear(); }));
    CHECK(!StoredInputsFit(std::nullopt, Mode::DynamicStrides, key, good));

    Serialization::Archive out;
    good.Serialize(out);
    std::vector<u8> bytes = out.TakeOff();
    Serialization::Archive cut{std::vector<u8>(bytes.begin(), bytes.begin() + 100)};
    SerializedInputs loaded{};
    CHECK(Corrupt([&] { loaded.Deserialize(cut); }));
    // A count past the fixed capacity is refused before anything walks the entries.
    constexpr size_t kCountAt = sizeof(vk::VertexInputAttributeDescription) * MaxVertexBufferCount;
    static_assert(sizeof(good.vertex_attributes) == kCountAt + sizeof(size_t));
    size_t count = 0;
    std::memcpy(&count, bytes.data() + kCountAt, sizeof(count));
    CHECK(count == kMesh.size());
    count = 4096;
    std::memcpy(bytes.data() + kCountAt, &count, sizeof(count));
    Serialization::Archive oversized{std::move(bytes)};
    SerializedInputs refused{};
    CHECK(Corrupt([&] { refused.Deserialize(oversized); }));
}

/// Instructions of `op` in a module, optionally only those whose last word is `last`.
u32 Count(const std::vector<u32>& words, spv::Op op, std::optional<u32> last = {}) {
    u32 found = 0;
    for (size_t i = 5; i < words.size();) {
        const u32 length = words[i] >> 16;
        if (!length || length > words.size() - i) {
            CHECK(false);
            break;
        }
        found += spv::Op(words[i] & 0xffffu) == op && (!last || words[i + length - 1] == *last);
        i += length;
    }
    return found;
}

void TestShaders() {
    Stage packed{{kPacked, {DataFormat::Format32_32_32_32, NumberFormat::Float, 16}}};
    Stage plain{{{DataFormat::Format32_32_32, NumberFormat::Float, 32},
                 {DataFormat::Format32_32_32_32, NumberFormat::Float, 16}}};
    for (const GpuProfile& gpu : kGpus) {
        const auto profile = MakeProfile(gpu.caps);
        const auto decoded = CompileVertex(packed, profile);
        const auto ordinary = CompileVertex(plain, profile);
        const bool unpack = !gpu.caps.packed_float_vertex_buffer;
        CHECK(!decoded.spirv.empty() && !ordinary.spirv.empty());
        CHECK(Count(decoded.spirv, spv::Op::OpBitFieldUExtract) == (unpack ? 3u : 0u));
        CHECK(Count(ordinary.spirv, spv::Op::OpBitFieldUExtract) == 0);
        CHECK(Count(decoded.spirv, spv::Op::OpCapability, u32(spv::Capability::Float16)) == 0);
        CHECK(decoded.vs_attribs.size() == 2 && decoded.vs_attribs[0].unpack_packed_float == unpack);
        CHECK(!decoded.vs_attribs[1].unpack_packed_float);
        CHECK((decoded.vs_attribs != ordinary.vs_attribs) == unpack);
    }
    // The other field order the hardware has for the same format.
    packed.Write(0, {DataFormat::Format11_11_10, NumberFormat::Float, 32});
    CHECK(Count(CompileVertex(packed, MakeProfile(kReportedGpu)).spirv, spv::Op::OpBitFieldUExtract) == 3);

    // The shader declares a null V#'s input with that V#'s number class: it must select the permutation too.
    Stage null_float{kMesh}, null_uint{kMesh};
    null_float.Write(0, {DataFormat::Format32, NumberFormat::Float, 0, 0, 0});
    null_uint.Write(0, {DataFormat::Format32, NumberFormat::Uint, 0, 0, 0});
    const auto profile = MakeProfile(kReportedGpu);
    CHECK(CompileVertex(null_float, profile).vs_attribs != CompileVertex(null_uint, profile).vs_attribs);

    // 1 + 2^-16 scales a truncated interpolated value where the driver interpolates; flat inputs are exact.
    constexpr u32 kIntegerScale = 0x3F800080;
    const std::vector<u32> smooth{kSMovVccHi, 0, InterpP1(2, 0, 0, 0), InterpP2(2, 0, 0, 1), CvtU32F32(2, 2),
                                  CvtF32U32(2, 2), kExpMrt0, ExpVgprs(2, 2, 2, 2), kSEndPgm};
    const std::vector<u32> flat{kSMovVccHi, 0, InterpMovP0(2, 0, 0), CvtU32F32(2, 2),
                                CvtF32U32(2, 2), kExpMrt0, ExpVgprs(2, 2, 2, 2), kSEndPgm};
    for (const GpuProfile& gpu : kGpus) {
        const auto fragment = MakeProfile(gpu.caps);
        const u32 scaled = Count(CompileFragment(smooth, fragment, false), spv::Op::OpConstant, kIntegerScale);
        CHECK((scaled != 0) == gpu.route.integer_fix);
        CHECK(Count(CompileFragment(flat, fragment, true), spv::Op::OpConstant, kIntegerScale) == 0);
    }
}

void TestFaultReport() {
    using namespace VideoCore;
    std::vector<u64> report(MaxPageFaults + 8, 0xDEAD);
    const auto read = [&](u64 requested) {
        report[0] = requested;
        std::vector<u64> seen;
        const u32 returned = ReadFaultReport(report.data(), [&](u64 address) { seen.push_back(address); });
        CHECK(returned == requested);
        return seen;
    };
    for (u32 i = 1; i < MaxPageFaults; ++i) {
        report[i] = i * 0x1000ull;
    }
    CHECK(read(0).empty());
    CHECK((read(2) == std::vector<u64>{0x1000, 0x2000}));
    for (const u64 requested : {u64{MaxReportedFaults}, u64{MaxPageFaults}, u64{500000}}) {
        const auto seen = read(requested);
        CHECK(seen.size() == MaxReportedFaults && seen.back() == MaxReportedFaults * 0x1000ull);
    }
}

struct Commands {
    u32 layouts = 0, binds = 0, binds2 = 0;
    std::vector<VkFormat> formats;
    std::vector<VkDeviceSize> layout_strides, offsets, sizes, strides;
} g_commands;

VKAPI_ATTR void VKAPI_CALL OnSetVertexInput(VkCommandBuffer, uint32_t binding_count,
                                            const VkVertexInputBindingDescription2EXT* bindings,
                                            uint32_t attribute_count,
                                            const VkVertexInputAttributeDescription2EXT* attributes) {
    ++g_commands.layouts;
    for (uint32_t i = 0; i < binding_count; ++i) {
        g_commands.layout_strides.push_back(bindings[i].stride);
    }
    for (uint32_t i = 0; i < attribute_count; ++i) {
        g_commands.formats.push_back(attributes[i].format);
    }
}

VKAPI_ATTR void VKAPI_CALL OnBindVertexBuffers(VkCommandBuffer, uint32_t first, uint32_t count, const VkBuffer*,
                                               const VkDeviceSize* offsets) {
    CHECK(first == 0);
    ++g_commands.binds;
    g_commands.offsets.assign(offsets, offsets + count);
}

VKAPI_ATTR void VKAPI_CALL OnBindVertexBuffers2(VkCommandBuffer, uint32_t first, uint32_t count, const VkBuffer*,
                                                const VkDeviceSize* offsets, const VkDeviceSize* sizes,
                                                const VkDeviceSize* strides) {
    CHECK(first == 0);
    ++g_commands.binds2;
    g_commands.offsets.assign(offsets, offsets + count);
    g_commands.sizes.assign(sizes, sizes + count);
    g_commands.strides.assign(strides, strides + count);
}

const vk::CommandBuffer kCommandBuffer{reinterpret_cast<VkCommandBuffer>(u64{0x1000})};

void TestCommands() {
    CHECK(PipelineDynamicState(Mode::Dynamic, true) == vk::DynamicState::eVertexInputEXT);
    CHECK(PipelineDynamicState(Mode::Dynamic, false) == vk::DynamicState::eVertexInputEXT);
    CHECK(PipelineDynamicState(Mode::DynamicStrides, true) == vk::DynamicState::eVertexInputBindingStride);
    CHECK(!PipelineDynamicState(Mode::DynamicStrides, false));

    const std::array<vk::Buffer, 2> buffers{};
    const std::array<vk::DeviceSize, 2> offsets{64, 76}, sizes{128, 256}, strides{32, 24};
    for (const Mode mode : kModes) {
        g_commands = {};
        BindStreams(kCommandBuffer, mode, {buffers, offsets, sizes, strides});
        const bool with_strides = mode == Mode::DynamicStrides;
        CHECK(g_commands.binds == (with_strides ? 0u : 1u) && g_commands.binds2 == (with_strides ? 1u : 0u));
        CHECK((g_commands.offsets == std::vector<VkDeviceSize>{64, 76}));
        if (with_strides) {
            CHECK((g_commands.sizes == std::vector<VkDeviceSize>{128, 256}));
            CHECK((g_commands.strides == std::vector<VkDeviceSize>{32, 24}));
        }
    }
    g_commands = {};
    SetLayout(kCommandBuffer, {}, {}); // a draw without vertex input clears the previous one
    CHECK(g_commands.layouts == 1 && g_commands.formats.empty());
}

// Frames of alternating draws through key, lookup, creation and commands: every draw must end with the formats and
// strides its own V#s describe, from a bounded set of pipelines, also when they come back from the cache.
void TestSequences() {
    std::vector<Input> narrow = kOverlay, reinterpreted = kOverlay;
    narrow[0].stride = narrow[1].stride = 20;
    reinterpreted[1] = kPacked;
    const Stage mesh{kMesh}, overlay{kOverlay}, stride{narrow}, format{reinterpreted};
    struct Draw {
        const Stage* stage;
        u64 shader;
    };
    const Draw draws[] = {{&mesh, 1}, {&overlay, 2}, {&stride, 2}, {&overlay, 2}, {&format, 2}, {&mesh, 1}};
    for (const bool unpack : {false, true}) {
        for (const Mode mode : kModes) {
            std::unordered_map<GraphicsPipelineKey, SerializedInputs> pipelines;
            u32 created = 0, wrong = 0, rejected = 0;
            for (u32 frame = 0; frame < 16; ++frame) {
                if (frame == 8) { // the process restarts and reads its pipelines back
                    std::unordered_map<GraphicsPipelineKey, SerializedInputs> reloaded;
                    for (const auto& [key, sdata] : pipelines) {
                        Serialization::Archive out;
                        key.Serialize(out);
                        sdata.Serialize(out);
                        Serialization::Archive in{out.TakeOff()};
                        GraphicsPipelineKey loaded{};
                        SerializedInputs inputs{};
                        loaded.Deserialize(in);
                        inputs.Deserialize(in);
                        const Stage& stage = loaded.stage_hashes[0] == 1 ? mesh : overlay;
                        rejected += !StoredInputsFit(stage.fetch, mode, loaded, inputs);
                        reloaded.emplace(loaded, inputs);
                    }
                    pipelines = std::move(reloaded);
                }
                for (const Draw& draw : draws) {
                    auto key = KeyOf(*draw.stage, mode, unpack);
                    key.stage_hashes[0] = draw.shader;
                    const auto [it, is_new] = pipelines.try_emplace(key);
                    if (is_new) {
                        it->second = DescriptionsOf(*draw.stage, mode, key);
                        ++created;
                    }
                    VertexInputs<vk::VertexInputAttributeDescription2EXT> attributes;
                    VertexInputs<vk::VertexInputBindingDescription2EXT> bindings;
                    std::vector<vk::Buffer> buffers;
                    std::vector<vk::DeviceSize> offsets, sizes, strides;
                    std::vector<VkFormat> formats;
                    std::vector<VkDeviceSize> wanted_strides;
                    for (const auto& attrib : draw.stage->fetch.attributes) {
                        const auto buffer = attrib.GetSharp(*draw.stage->info);
                        const auto wanted = LiverpoolToVK::VertexInputFormat(
                            LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt()), unpack);
                        AppendInput(attrib, wanted, buffer.GetStride(), {}, attributes, bindings);
                        buffers.emplace_back();
                        offsets.push_back(buffer.base_address);
                        sizes.push_back(buffer.GetSize());
                        strides.push_back(buffer.GetStride());
                        formats.push_back(VkFormat(wanted));
                        wanted_strides.push_back(buffer.GetStride());
                    }
                    g_commands = {};
                    if (mode == Mode::Dynamic) {
                        SetLayout(kCommandBuffer, {bindings.data(), bindings.size()},
                                  {attributes.data(), attributes.size()});
                    } else {
                        for (const auto& attribute : it->second.vertex_attributes) {
                            g_commands.formats.push_back(VkFormat(attribute.format));
                        }
                    }
                    BindStreams(kCommandBuffer, mode, {buffers, offsets, sizes, strides});
                    const auto& used_strides =
                        mode == Mode::Dynamic ? g_commands.layout_strides : g_commands.strides;
                    wrong += g_commands.formats != formats || used_strides != wanted_strides;
                }
            }
            const u32 distinct = mode == Mode::Dynamic ? 2 : 3;
            CHECK(wrong == 0 && rejected == 0);
            CHECK(created == distinct && pipelines.size() == distinct);
        }
    }
}

void Group(const char* name, void (*test)()) {
    const int before = g_failures;
    test();
    std::printf("%s: %s\n", name, g_failures == before ? "ok" : "FAILED");
}

} // namespace

int main() {
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdSetVertexInputEXT = &OnSetVertexInput;
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdBindVertexBuffers = &OnBindVertexBuffers;
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdBindVertexBuffers2 = &OnBindVertexBuffers2;
    Group("GPU profiles", TestProfiles);
    Group("pipeline key", TestKey);
    Group("prepared pipeline reuse", TestPreparedReuse);
    Group("descriptions", TestDescriptions);
    Group("cache entries", TestCache);
    Group("recompiled shaders", TestShaders);
    Group("fault report", TestFaultReport);
    Group("commands", TestCommands);
    Group("draw sequences", TestSequences);
    std::printf("vertex input tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
