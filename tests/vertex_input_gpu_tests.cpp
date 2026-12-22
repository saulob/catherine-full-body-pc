// Headless Vulkan rendering (no window, no surface) of the vertex input routes on this machine's GPU: the production
// key, descriptions, vertex commands and shader recompiler draw the same scene with dynamic and static vertex input,
// with and without the packed float decode of the simulated Bug Report CFB-BL9NM4 profile, and the pixels must match.
// Validation errors fail the test when the layer is installed. Without a usable device it exits with 78, skipped.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <unordered_map>

#include <xxhash.h>

#include "vertex_input_fixtures.h"

#include "shader_recompiler/resource.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

using namespace Fixtures;
using namespace Vulkan;
using namespace Vulkan::VertexInputRoute;

int g_checks = 0;
int g_failures = 0;
int g_validation_errors = 0;

void Check(bool ok, const std::string& name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", name.c_str());
    }
}

void Expect(vk::Result result, const char* what) {
    if (result != vk::Result::eSuccess) {
        std::printf("FAIL %s: %s\n", what, vk::to_string(result).c_str());
        std::exit(1);
    }
}

template <typename T>
T Expect(vk::ResultValue<T> result, const char* what) {
    Expect(result.result, what);
    return std::move(result.value);
}

VKAPI_ATTR vk::Bool32 VKAPI_CALL OnValidation(vk::DebugUtilsMessageSeverityFlagBitsEXT,
                                              vk::DebugUtilsMessageTypeFlagsEXT,
                                              const vk::DebugUtilsMessengerCallbackDataEXT* data, void*) {
    ++g_validation_errors;
    std::printf("VALIDATION %s\n", data->pMessage ? data->pMessage : "");
    return VK_FALSE;
}

constexpr u32 kSize = 32;
constexpr u32 kStrips = 8;
constexpr u32 kStripWidth = kSize / kStrips;
constexpr u32 kArenaSize = 64 * 1024;
constexpr u64 kGuestBase = 0x1000000;
constexpr vk::Format kTarget = vk::Format::eR32G32B32A32Sfloat;
constexpr vk::Format kPackedFormat = vk::Format::eB10G11R11UfloatPack32;
using Color = std::array<float, 4>;
constexpr Color kClear{-1.f, -2.f, -3.f, -4.f};
constexpr auto kPushStages = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;

struct Device {
    vk::PhysicalDevice physical;
    vk::Device device;
    vk::Queue queue;
    u32 family{};
    bool dynamic_input{};
    Shader::Profile profile; // of the local GPU, on the driver interpolation route
};

struct Allocation {
    vk::Buffer buffer;
    vk::DeviceMemory memory;
};

/// Records one scene for one vertex input route; pipelines are kept by the production key.
class Scene {
public:
    Scene(const Device& gpu_, Mode mode_, bool unpack_) : gpu{gpu_}, dev{gpu_.device}, mode{mode_}, unpack{unpack_} {
        profile = gpu.profile;
        profile.unpack_packed_float_vertex_input = unpack;
        arena = MakeBuffer(kArenaSize,
                           vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer |
                               vk::BufferUsageFlagBits::eTransferDst,
                           vk::MemoryPropertyFlagBits::eDeviceLocal);
        readback = MakeBuffer(kSize * kSize * sizeof(Color), vk::BufferUsageFlagBits::eTransferDst,
                              vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
        image = Expect(dev.createImage({
                           .imageType = vk::ImageType::e2D,
                           .format = kTarget,
                           .extent = {kSize, kSize, 1},
                           .mipLevels = 1,
                           .arrayLayers = 1,
                           .samples = vk::SampleCountFlagBits::e1,
                           .tiling = vk::ImageTiling::eOptimal,
                           .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc |
                                    vk::ImageUsageFlagBits::eTransferDst,
                       }),
                       "image");
        image_memory = Allocate(dev.getImageMemoryRequirements(image), vk::MemoryPropertyFlagBits::eDeviceLocal);
        Expect(dev.bindImageMemory(image, image_memory, 0), "bind image");
        view = Expect(dev.createImageView({
                          .image = image,
                          .viewType = vk::ImageViewType::e2D,
                          .format = kTarget,
                          .subresourceRange = kColorRange,
                      }),
                      "image view");
        const vk::PushConstantRange range{.stageFlags = kPushStages, .size = sizeof(Shader::PushData)};
        layout = Expect(dev.createPipelineLayout({.pushConstantRangeCount = 1, .pPushConstantRanges = &range}),
                        "pipeline layout");
        fragment = Module(CompileFragment({kSMovVccHi, 0, InterpMovP0(2, 0, 0), InterpMovP0(3, 0, 1),
                                           InterpMovP0(4, 0, 2), InterpMovP0(5, 0, 3), kExpMrt0,
                                           ExpVgprs(2, 3, 4, 5), kSEndPgm},
                                          profile, true));
        pool = Expect(dev.createCommandPool({.queueFamilyIndex = gpu.family}), "command pool");
        cmd = Expect(dev.allocateCommandBuffers({.commandPool = pool, .commandBufferCount = 1}), "command buffer")
                  .front();
        Expect(cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}), "begin");
        cmd.fillBuffer(arena.buffer, 0, kArenaSize, 0xFFFFFFFFu);
        Transition(vk::ImageLayout::eTransferDstOptimal);
        cmd.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal, vk::ClearColorValue{.float32 = kClear},
                            kColorRange);
        Transition(vk::ImageLayout::eColorAttachmentOptimal);
    }

    ~Scene() {
        dev.destroyCommandPool(pool);
        for (const auto& [key, pipeline] : pipelines) {
            dev.destroyPipeline(pipeline);
        }
        for (const auto module : modules) {
            dev.destroyShaderModule(module);
        }
        dev.destroyPipelineLayout(layout);
        dev.destroyImageView(view);
        dev.destroyImage(image);
        dev.freeMemory(image_memory);
        for (const auto& allocation : {arena, readback}) {
            dev.destroyBuffer(allocation.buffer);
            dev.freeMemory(allocation.memory);
        }
    }
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    /// A guest write reaching the arena between draws, as a morph or an upload does.
    template <typename T>
    void Upload(u64 address, const std::vector<T>& data) {
        const vk::MemoryBarrier2 before{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        };
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
        cmd.updateBuffer(arena.buffer, address - kGuestBase, data.size() * sizeof(T), data.data());
        const vk::MemoryBarrier2 after{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eVertexInput,
            .dstAccessMask = vk::AccessFlagBits2::eVertexAttributeRead | vk::AccessFlagBits2::eIndexRead,
        };
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    }

    GraphicsPipelineKey Key(const Stage& stage, bool worker = false) {
        GraphicsPipelineKey key{};
        Check(WriteKey(stage.fetch, *stage.info, mode, worker, unpack, key), "the key is written");
        const auto spirv = CompileVertex(stage, profile).spirv;
        const u64 hash = XXH3_64bits(spirv.data(), spirv.size() * sizeof(u32));
        key.stage_hashes[u32(Shader::SwStage::Vertex)] = hash;
        if (!vertex_modules.contains(hash)) {
            vertex_modules.emplace(hash, Module(spirv));
        }
        return key;
    }

    bool Matches(const Stage& stage, const GraphicsPipelineKey& key) const {
        return MatchesKey(stage.fetch, *stage.info, mode, unpack, key);
    }

    void Draw(const Stage& stage, u32 strip, std::optional<u64> indices = {}) {
        Draw(stage, Key(stage), strip, indices);
    }

    /// The renderer's draw: the pipeline comes from `key`, the streams from the V#s of now.
    void Draw(const Stage& stage, const GraphicsPipelineKey& key, u32 strip, std::optional<u64> indices = {}) {
        const vk::Pipeline pipeline = PipelineFor(stage, key);
        const vk::RenderingAttachmentInfo color{
            .imageView = view,
            .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
        };
        cmd.beginRendering({.renderArea = {{0, 0}, {kSize, kSize}},
                            .layerCount = 1,
                            .colorAttachmentCount = 1,
                            .pColorAttachments = &color});
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        cmd.setViewport(0, vk::Viewport{0.f, 0.f, float(kSize), float(kSize), 0.f, 1.f});
        cmd.setScissor(0, vk::Rect2D{{s32(strip * kStripWidth), 0}, {kStripWidth, kSize}});
        const Shader::PushData push{};
        cmd.pushConstants(layout, kPushStages, 0, sizeof(push), &push);

        VertexInputs<vk::VertexInputAttributeDescription2EXT> attributes;
        VertexInputs<vk::VertexInputBindingDescription2EXT> bindings;
        std::vector<vk::Buffer> buffers;
        std::vector<vk::DeviceSize> offsets, sizes, strides;
        for (const auto& attrib : stage.fetch.attributes) {
            const auto sharp = attrib.GetSharp(*stage.info);
            AppendInput(attrib,
                        LiverpoolToVK::VertexInputFormat(
                            LiverpoolToVK::SurfaceFormat(sharp.GetDataFmt(), sharp.GetNumberFmt()), unpack),
                        sharp.GetStride(), {}, attributes, bindings);
            buffers.push_back(arena.buffer);
            offsets.push_back(sharp.base_address - kGuestBase);
            sizes.push_back(sharp.GetSize());
            strides.push_back(sharp.GetStride());
        }
        if (mode == Mode::Dynamic) {
            SetLayout(cmd, {bindings.data(), bindings.size()}, {attributes.data(), attributes.size()});
        }
        BindStreams(cmd, mode, {buffers, offsets, sizes, strides});
        if (indices) {
            cmd.bindIndexBuffer(arena.buffer, *indices - kGuestBase, vk::IndexType::eUint16);
            cmd.drawIndexed(3, 1, 0, 0, 0);
        } else {
            cmd.draw(3, 1, 0, 0);
        }
        cmd.endRendering();
        const vk::MemoryBarrier2 next_draw{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite,
        };
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &next_draw});
    }

    std::vector<Color> Finish() {
        Transition(vk::ImageLayout::eTransferSrcOptimal);
        cmd.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, readback.buffer,
                              vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                  .imageExtent = {kSize, kSize, 1}});
        const vk::MemoryBarrier2 to_host{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eHost,
            .dstAccessMask = vk::AccessFlagBits2::eHostRead,
        };
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
        Expect(cmd.end(), "end");
        const vk::Fence fence = Expect(dev.createFence({}), "fence");
        Expect(gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd}, fence), "submit");
        Expect(dev.waitForFences(fence, true, 10'000'000'000ull), "GPU wait");
        dev.destroyFence(fence);
        std::vector<Color> pixels(kSize * kSize);
        const void* mapped = Expect(dev.mapMemory(readback.memory, 0, VK_WHOLE_SIZE), "map");
        std::memcpy(pixels.data(), mapped, pixels.size() * sizeof(Color));
        dev.unmapMemory(readback.memory);
        return pixels;
    }

    size_t PipelineCount() const {
        return pipelines.size();
    }

private:
    static constexpr vk::ImageSubresourceRange kColorRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};

    vk::DeviceMemory Allocate(const vk::MemoryRequirements& requirements, vk::MemoryPropertyFlags wanted) {
        const auto properties = gpu.physical.getMemoryProperties();
        for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
            if ((requirements.memoryTypeBits >> i & 1) &&
                (properties.memoryTypes[i].propertyFlags & wanted) == wanted) {
                return Expect(dev.allocateMemory({.allocationSize = requirements.size, .memoryTypeIndex = i}),
                              "memory");
            }
        }
        Expect(vk::Result::eErrorFeatureNotPresent, "memory type");
        return {};
    }

    Allocation MakeBuffer(vk::DeviceSize size, vk::BufferUsageFlags usage, vk::MemoryPropertyFlags wanted) {
        Allocation out;
        out.buffer = Expect(dev.createBuffer({.size = size, .usage = usage}), "buffer");
        out.memory = Allocate(dev.getBufferMemoryRequirements(out.buffer), wanted);
        Expect(dev.bindBufferMemory(out.buffer, out.memory, 0), "bind buffer");
        return out;
    }

    vk::ShaderModule Module(const std::vector<u32>& spirv) {
        modules.push_back(Expect(
            dev.createShaderModule({.codeSize = spirv.size() * sizeof(u32), .pCode = spirv.data()}), "module"));
        return modules.back();
    }

    void Transition(vk::ImageLayout to) {
        const vk::ImageMemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .oldLayout = image_layout,
            .newLayout = to,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = kColorRange,
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
        image_layout = to;
    }

    vk::Pipeline PipelineFor(const Stage& stage, const GraphicsPipelineKey& key) {
        if (const auto it = pipelines.find(key); it != pipelines.end()) {
            return it->second;
        }
        SerializedInputs sdata{};
        DescribeFixedInputs(stage.fetch, *stage.info, mode, key, {}, sdata);
        Check(StoredInputsFit(stage.fetch, mode, key, sdata), "a new pipeline agrees with its key");
        const vk::PipelineVertexInputStateCreateInfo vertex_input{
            .vertexBindingDescriptionCount = u32(sdata.vertex_bindings.size()),
            .pVertexBindingDescriptions = sdata.vertex_bindings.data(),
            .vertexAttributeDescriptionCount = u32(sdata.vertex_attributes.size()),
            .pVertexAttributeDescriptions = sdata.vertex_attributes.data(),
        };
        std::vector<vk::DynamicState> states{vk::DynamicState::eViewport, vk::DynamicState::eScissor};
        if (const auto state = PipelineDynamicState(mode, !sdata.vertex_bindings.empty())) {
            states.push_back(*state);
        }
        const std::array<vk::PipelineShaderStageCreateInfo, 2> shader_stages{{
            {.stage = vk::ShaderStageFlagBits::eVertex,
             .module = vertex_modules.at(key.stage_hashes[u32(Shader::SwStage::Vertex)]),
             .pName = "main"},
            {.stage = vk::ShaderStageFlagBits::eFragment, .module = fragment, .pName = "main"},
        }};
        const vk::PipelineInputAssemblyStateCreateInfo assembly{.topology = vk::PrimitiveTopology::eTriangleList};
        const vk::PipelineViewportStateCreateInfo viewport{.viewportCount = 1, .scissorCount = 1};
        const vk::PipelineRasterizationStateCreateInfo raster{.cullMode = vk::CullModeFlagBits::eNone,
                                                              .lineWidth = 1.f};
        const vk::PipelineMultisampleStateCreateInfo samples{.rasterizationSamples = vk::SampleCountFlagBits::e1};
        const vk::PipelineColorBlendAttachmentState attachment{
            .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                              vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA};
        const vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = 1, .pAttachments = &attachment};
        const vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = u32(states.size()),
                                                         .pDynamicStates = states.data()};
        const vk::PipelineRenderingCreateInfo rendering{.colorAttachmentCount = 1,
                                                        .pColorAttachmentFormats = &kTarget};
        const vk::GraphicsPipelineCreateInfo info{
            .pNext = &rendering,
            .stageCount = u32(shader_stages.size()),
            .pStages = shader_stages.data(),
            .pVertexInputState = mode == Mode::Dynamic ? nullptr : &vertex_input,
            .pInputAssemblyState = &assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &raster,
            .pMultisampleState = &samples,
            .pColorBlendState = &blend,
            .pDynamicState = &dynamic,
            .layout = layout,
        };
        const vk::Pipeline pipeline = Expect(dev.createGraphicsPipeline({}, info), "graphics pipeline");
        pipelines.emplace(key, pipeline);
        return pipeline;
    }

    const Device& gpu;
    vk::Device dev;
    Mode mode;
    bool unpack;
    Shader::Profile profile;
    Allocation arena, readback;
    vk::Image image;
    vk::DeviceMemory image_memory;
    vk::ImageView view;
    vk::ImageLayout image_layout{vk::ImageLayout::eUndefined};
    vk::PipelineLayout layout;
    vk::CommandPool pool;
    vk::CommandBuffer cmd;
    vk::ShaderModule fragment;
    std::vector<vk::ShaderModule> modules;
    std::unordered_map<u64, vk::ShaderModule> vertex_modules;
    std::unordered_map<GraphicsPipelineKey, vk::Pipeline> pipelines;
};

bool Near(const Color& a, const Color& b) {
    return std::ranges::equal(a, b, [](float x, float y) { return x - y < 1e-3f && y - x < 1e-3f; });
}

/// The strip's colour, or nothing when its pixels differ.
std::optional<Color> StripColor(const std::vector<Color>& pixels, u32 strip) {
    const Color first = pixels[strip * kStripWidth];
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = strip * kStripWidth; x < (strip + 1) * kStripWidth; ++x) {
            if (pixels[y * kSize + x] != first) {
                return std::nullopt;
            }
        }
    }
    return first;
}

const std::vector<float> kFullScreen{-1.f, -1.f, 0.f, 1.f, 3.f, -1.f, 0.f, 1.f, -1.f, 3.f, 0.f, 1.f};
constexpr u64 kPositions = kGuestBase + 0x1000, kMorph = kGuestBase + 0x2000, kColors = kGuestBase + 0x3000,
              kInterleaved = kGuestBase + 0x4000, kIndexed = kGuestBase + 0x5000, kIndices = kGuestBase + 0x6000;
constexpr Input kPosition{DataFormat::Format32_32_32_32, NumberFormat::Float, 16, kPositions, 3};

Input PackedAt(u64 address, u32 stride, u32 records = 3) {
    return {DataFormat::Format10_11_11, NumberFormat::Float, stride, address, records};
}

std::vector<Color> RenderScene(const Device& gpu, Mode mode, bool unpack, const std::string& name) {
    Scene scene{gpu, mode, unpack};
    const Color bright{0.25f, 0.5f, 2.f, 4.f}, unorm{1.f, 0.f, 0.2f, 0.4f};
    const u32 unorm_word = 0x663300FFu;
    std::array<Color, kStrips> expected{};

    const Stage packed{{PackedAt(kColors, 4), kPosition}};
    scene.Upload(kPositions, kFullScreen);
    scene.Upload(kColors, std::vector<u32>(3, kPackedColor));
    scene.Draw(packed, 0);
    expected[0] = kPackedDecoded;

    // Another format and stride right after, then float colours interleaved with their positions.
    const Stage bytes{{{DataFormat::Format8_8_8_8, NumberFormat::Unorm, 8, kColors + 0x100, 3}, kPosition}};
    scene.Upload(kColors + 0x100, std::vector<u32>{unorm_word, 0, unorm_word, 0, unorm_word, 0});
    scene.Draw(bytes, 1);
    expected[1] = unorm;

    const Stage interleaved{{{DataFormat::Format32_32_32_32, NumberFormat::Float, 32, kInterleaved, 3},
                             {DataFormat::Format32_32_32_32, NumberFormat::Float, 32, kInterleaved + 16, 3}}};
    std::vector<float> vertices;
    for (u32 v = 0; v < 3; ++v) {
        vertices.insert(vertices.end(), bright.begin(), bright.end());
        vertices.insert(vertices.end(), kFullScreen.begin() + v * 4, kFullScreen.begin() + v * 4 + 4);
    }
    scene.Upload(kInterleaved, vertices);
    scene.Draw(interleaved, 2);
    expected[2] = bright;

    // A morph target rewritten between two draws of the same pipeline: each sees the vertices of its own time.
    const Stage morph{{PackedAt(kColors, 4), {DataFormat::Format32_32_32_32, NumberFormat::Float, 16, kMorph, 3}}};
    scene.Upload(kMorph, std::vector<float>{0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f});
    scene.Draw(morph, 3);
    expected[3] = kClear;
    scene.Upload(kMorph, kFullScreen);
    scene.Draw(morph, 4);
    expected[4] = kPackedDecoded;

    // The memory of the packed colours reused for byte colours, after a draw that read it as packed.
    const Stage reused{{{DataFormat::Format8_8_8_8, NumberFormat::Unorm, 4, kColors, 3}, kPosition}};
    scene.Upload(kColors, std::vector<u32>(3, unorm_word));
    scene.Draw(reused, 5);
    expected[5] = unorm;

    // Indexed vertices 4 to 6; the ones before them would cover the strip in another colour.
    const Stage indexed{{PackedAt(kIndexed, 4, 7),
                         {DataFormat::Format32_32_32_32, NumberFormat::Float, 16, kIndexed + 0x100, 7}}};
    std::vector<float> indexed_positions = kFullScreen;
    indexed_positions.insert(indexed_positions.end(), {0.f, 0.f, 0.f, 1.f});
    indexed_positions.insert(indexed_positions.end(), kFullScreen.begin(), kFullScreen.end());
    scene.Upload(kIndexed, std::vector<u32>{0, 0, 0, 0, kPackedColor, kPackedColor, kPackedColor});
    scene.Upload(kIndexed + 0x100, indexed_positions);
    scene.Upload(kIndices, std::vector<u16>{4, 5, 6, 0});
    scene.Draw(indexed, 6, kIndices);
    expected[6] = kPackedDecoded;

    // The first layout again, from new memory and with a wider stride.
    const Stage wide{{PackedAt(kColors + 0x200, 12), kPosition}};
    scene.Upload(kColors + 0x200, std::vector<u32>{kPackedColor, 0, 0, kPackedColor, 0, 0, kPackedColor, 0, 0});
    scene.Draw(wide, 7);
    expected[7] = kPackedDecoded;

    const size_t pipelines = scene.PipelineCount();
    const auto pixels = scene.Finish();
    static constexpr const char* kNames[kStrips]{"packed colour", "byte colour", "interleaved floats",
                                                 "before the morph", "after the morph", "reused memory",
                                                 "indexed vertices", "first layout again"};
    for (u32 strip = 0; strip < kStrips; ++strip) {
        const auto seen = StripColor(pixels, strip);
        const Color got = seen.value_or(pixels[strip * kStripWidth]);
        char text[160];
        std::snprintf(text, sizeof(text), ": %s (%s: %g %g %g %g)", kNames[strip], seen ? "uniform" : "mixed", got[0],
                      got[1], got[2], got[3]);
        Check(seen && Near(*seen, expected[strip]), name + text);
    }
    // Strides and addresses never make another pipeline.
    Check(pipelines <= 3, name + ": draws of one layout share a pipeline");
    return pixels;
}

// A worker keys the draw from the V# of the previous frame, then the guest writes the new one: same registers, same
// shader permutation. Drawing with that pipeline fetches floats as bytes; the renderer must refuse it.
void TestStalePreparedPipeline(const Device& gpu) {
    Scene scene{gpu, Mode::DynamicStrides, false};
    const Color wanted{0.25f, 0.5f, 2.f, 4.f};
    std::vector<float> colors;
    for (u32 v = 0; v < 3; ++v) {
        colors.insert(colors.end(), wanted.begin(), wanted.end());
    }
    scene.Upload(kPositions, kFullScreen);
    scene.Upload(kColors, colors);
    Stage stage{{{DataFormat::Format8_8_8_8, NumberFormat::Unorm, 16, kColors, 3}, kPosition}};
    const auto prepared = scene.Key(stage, true);
    Check(scene.Matches(stage, prepared), "a prepared pipeline is used while its V#s stand");
    stage.Write(0, {DataFormat::Format32_32_32_32, NumberFormat::Float, 16, kColors, 3});
    const auto current = scene.Key(stage);
    constexpr u32 vertex = u32(Shader::SwStage::Vertex);
    Check(prepared.stage_hashes[vertex] == current.stage_hashes[vertex],
          "the shader permutation does not tell the two formats apart");
    Check(!scene.Matches(stage, prepared), "a prepared pipeline is refused once the V# changed");
    scene.Draw(stage, prepared, 0);
    scene.Draw(stage, current, 1);
    const auto pixels = scene.Finish();
    const auto stale = StripColor(pixels, 0), fresh = StripColor(pixels, 1);
    Check(stale && !Near(*stale, wanted), "the refused pipeline draws wrong vertex data");
    Check(fresh && Near(*fresh, wanted), "the pipeline keyed again draws the right vertex data");
}

bool HasExtension(vk::PhysicalDevice physical, const char* name) {
    const auto [result, extensions] = physical.enumerateDeviceExtensionProperties();
    return result == vk::Result::eSuccess && std::ranges::any_of(extensions, [&](const auto& extension) {
               return std::strcmp(extension.extensionName, name) == 0;
           });
}

bool HasValidationLayer(const char* name) {
    const auto [result, layers] = vk::enumerateInstanceLayerProperties();
    return result == vk::Result::eSuccess &&
           std::ranges::any_of(layers, [&](const auto& layer) { return std::strcmp(layer.layerName, name) == 0; });
}

int Skip(const char* why) {
    std::printf("vertex input GPU tests: SKIPPED (%s), nothing was rendered\n", why);
    return 78;
}

void RunOn(Device& gpu) {
    const auto properties = gpu.physical.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDriverProperties>();
    const auto& device = properties.get<vk::PhysicalDeviceProperties2>().properties;
    const u32 driver_id = u32(properties.get<vk::PhysicalDeviceDriverProperties>().driverID);
    const auto packed_features = gpu.physical.getFormatProperties(kPackedFormat).bufferFeatures;
    const bool native_packed = bool(packed_features & vk::FormatFeatureFlagBits::eVertexBuffer);
    const bool reported_family = device.vendorID == kReportedGpu.vendor_id && driver_id == kReportedGpu.driver_id;
    std::printf("device %s (vendor %#06x, device %#06x, driver id %u): %s\n", device.deviceName.data(), device.vendorID,
                device.deviceID, driver_id,
                reported_family ? "real Intel hardware on Intel's Windows driver"
                                : "the Intel profile is simulated, no Intel driver is exercised");

    // Dynamic input is only compared where the renderer would use it.
    const bool dynamic = gpu.dynamic_input && GpuCompat::ChooseVertexInput(driver_id, true, "").mode == Mode::Dynamic;
    std::map<std::string, std::vector<Color>> results;
    for (const Mode mode : {Mode::Dynamic, Mode::DynamicStrides}) {
        for (const bool unpack : {false, true}) {
            const std::string name = std::string(mode == Mode::Dynamic ? "dynamic input" : "static input") +
                                     (unpack ? ", packed decode in the shader" : ", native packed fetch");
            if ((mode == Mode::Dynamic && !dynamic) || (!unpack && !native_packed)) {
                std::printf("%s: not available on this device\n", name.c_str());
                continue;
            }
            results[name] = RenderScene(gpu, mode, unpack, name);
            std::printf("%s: rendered\n", name.c_str());
        }
    }
    for (const auto& [name, pixels] : results) {
        Check(pixels == results.begin()->second, name + " renders the pixels of " + results.begin()->first);
    }
    TestStalePreparedPipeline(gpu);
}

} // namespace

int main() {
    vk::detail::DynamicLoader loader;
    if (!loader.success()) {
        return Skip("no Vulkan loader");
    }
    auto& dispatcher = VULKAN_HPP_DEFAULT_DISPATCHER;
    dispatcher.init(loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"));
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* debug_utils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const bool validate = HasValidationLayer(layer);
    const vk::ApplicationInfo app{.pApplicationName = "cfb-vertex-input-gpu-tests", .apiVersion = VK_API_VERSION_1_3};
    const auto [instance_result, instance] = vk::createInstance({.pApplicationInfo = &app,
                                                                 .enabledLayerCount = validate ? 1u : 0u,
                                                                 .ppEnabledLayerNames = &layer,
                                                                 .enabledExtensionCount = validate ? 1u : 0u,
                                                                 .ppEnabledExtensionNames = &debug_utils});
    if (instance_result != vk::Result::eSuccess) {
        return Skip("no Vulkan 1.3 instance");
    }
    dispatcher.init(instance);
    vk::DebugUtilsMessengerEXT messenger;
    if (validate) {
        messenger = Expect(instance.createDebugUtilsMessengerEXT(
                               {.messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eError,
                                .messageType = vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation,
                                .pfnUserCallback = &OnValidation}),
                           "validation messenger");
    }

    // The first hardware device that runs the renderer's Vulkan version, else a software one.
    Device gpu;
    for (const auto physical : Expect(instance.enumeratePhysicalDevices(), "devices")) {
        const auto properties = physical.getProperties();
        const bool software = properties.deviceType == vk::PhysicalDeviceType::eCpu;
        if (properties.apiVersion >= VK_API_VERSION_1_3 && (!gpu.physical || !software)) {
            gpu.physical = physical;
            if (!software) {
                break;
            }
        }
    }
    int exit_code = 0;
    if (!gpu.physical) {
        exit_code = Skip("no Vulkan 1.3 device");
    } else {
        const auto families = gpu.physical.getQueueFamilyProperties();
        while (gpu.family < families.size() && !(families[gpu.family].queueFlags & vk::QueueFlagBits::eGraphics)) {
            ++gpu.family;
        }
        const char* input_extension = VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME;
        const bool has_input_extension = HasExtension(gpu.physical, input_extension);
        auto features =
            gpu.physical.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan11Features,
                                      vk::PhysicalDeviceVulkan12Features, vk::PhysicalDeviceVulkan13Features,
                                      vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>();
        gpu.dynamic_input =
            has_input_extension &&
            features.get<vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>().vertexInputDynamicState;
        if (!gpu.dynamic_input) {
            features.unlink<vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>();
        }
        const float priority = 1.f;
        const vk::DeviceQueueCreateInfo queue{
            .queueFamilyIndex = gpu.family, .queueCount = 1, .pQueuePriorities = &priority};
        gpu.device = Expect(gpu.physical.createDevice({.pNext = &features.get<vk::PhysicalDeviceFeatures2>(),
                                                       .queueCreateInfoCount = 1,
                                                       .pQueueCreateInfos = &queue,
                                                       .enabledExtensionCount = gpu.dynamic_input ? 1u : 0u,
                                                       .ppEnabledExtensionNames = &input_extension}),
                            "device");
        dispatcher.init(gpu.device);
        gpu.queue = gpu.device.getQueue(gpu.family, 0);
        gpu.profile = MakeProfile(kReportedGpu);
        const auto& core = features.get<vk::PhysicalDeviceFeatures2>().features;
        gpu.profile.support_int16 = core.shaderInt16;
        gpu.profile.support_int64 = core.shaderInt64;
        gpu.profile.support_float64 = core.shaderFloat64;
        RunOn(gpu);
        Expect(gpu.device.waitIdle(), "idle");
        gpu.device.destroy();
        Check(g_validation_errors == 0, "no validation error");
        std::printf("vertex input GPU tests: %d checks, %d failures, validation layer %s\n", g_checks, g_failures,
                    validate ? "on" : "not installed");
        exit_code = g_failures == 0 ? 0 : 1;
    }
    if (messenger) {
        instance.destroyDebugUtilsMessengerEXT(messenger);
    }
    instance.destroy();
    return exit_code;
}
