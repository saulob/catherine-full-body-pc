// Headless Vulkan rendering (no window, no surface) of the game's colour blends on this machine's GPU. The production
// key, recompiler, blend translation and presentation pass draw grids of source over destination colours, and every
// pixel is compared with the RGBA the PS4's blender gives (color_blend_fixtures.h), at 1920x1080 and 1280x720 too.
#include <cstdio>
#include <limits>
#include <string>
#include <tuple>

#include "../launcher/prompt_texture.h"
#include "color_blend_fixtures.h"
#include "offscreen_gpu.h"

#include "shader_recompiler/resource.h"
#include "video_core/renderer_vulkan/host_passes/pp_pass.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_frame.h"

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

using namespace BlendFixtures;
using Offscreen::Allocation;
using Offscreen::Check;
using Offscreen::Device;
using Offscreen::Expect;
using Vulkan::GraphicsPipelineKey;
using Bytes = std::vector<u8>;

constexpr vk::ImageSubresourceRange kColorRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
constexpr vk::ImageSubresourceLayers kColorLayer{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
constexpr auto kPushStages = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;
constexpr vk::Extent2D kSmall{64, 32}, kNative{1920, 1080}, k720p{1280, 720};

// A nearly transparent green is what an ignored alpha factor turns into an opaque green patch.
constexpr std::array<Color, 8> kSources{{{0.125f, 1.f, 0.25f, 0.0625f},
                                         {0.125f, 1.f, 0.25f, 0.5f},
                                         {1.f, 0.25f, 0.5f, 1.f},
                                         {0.f, 0.f, 0.f, 0.f},
                                         {0.5f, 0.5f, 0.5f, 0.25f},
                                         {2.f, 4.f, 1.f, 0.125f},
                                         {0.f, 1.f, 0.f, 0.f},
                                         {1.f, 1.f, 1.f, 0.75f}}};
constexpr std::array<Color, 4> kDestinations{
    {{0.f, 0.f, 0.f, 1.f}, {0.25f, 0.25f, 0.25f, 1.f}, {0.75f, 0.5f, 0.25f, 0.5f}, {1.f, 1.f, 1.f, 0.f}}};
constexpr u32 kColumns = u32(kSources.size()), kRows = u32(kDestinations.size());

vk::Rect2D Cell(vk::Extent2D extent, u32 column, u32 row) {
    const u32 left = extent.width * column / kColumns, right = extent.width * (column + 1) / kColumns;
    const u32 top = extent.height * row / kRows, bottom = extent.height * (row + 1) / kRows;
    return {{s32(left), s32(top)}, {right - left, bottom - top}};
}

/// Commands recorded once and waited for.
class Commands {
public:
    explicit Commands(const Device& gpu_) : gpu{gpu_} {
        pool = Expect(gpu.device.createCommandPool({.queueFamilyIndex = gpu.family}), "command pool");
        cmd = Expect(gpu.device.allocateCommandBuffers({.commandPool = pool, .commandBufferCount = 1}),
                     "command buffer")
                  .front();
        Expect(cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}), "begin");
    }
    ~Commands() {
        gpu.device.destroyCommandPool(pool);
    }
    Commands(const Commands&) = delete;
    Commands& operator=(const Commands&) = delete;

    void Submit() {
        Expect(cmd.end(), "end");
        const vk::Fence fence = Expect(gpu.device.createFence({}), "fence");
        Expect(gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd}, fence), "submit");
        Expect(gpu.device.waitForFences(fence, true, 10'000'000'000ull), "GPU wait");
        gpu.device.destroyFence(fence);
    }

    vk::CommandBuffer cmd;

private:
    const Device& gpu;
    vk::CommandPool pool;
};

class Image {
public:
    Image(const Device& gpu_, vk::Format format_, vk::Extent2D extent_, vk::ImageUsageFlags usage, u32 texel_size_,
          vk::ImageCreateFlags flags = {})
        : gpu{gpu_}, format{format_}, extent{extent_}, texel_size{texel_size_} {
        image = Expect(gpu.device.createImage({
                           .flags = flags,
                           .imageType = vk::ImageType::e2D,
                           .format = format,
                           .extent = {extent.width, extent.height, 1},
                           .mipLevels = 1,
                           .arrayLayers = 1,
                           .samples = vk::SampleCountFlagBits::e1,
                           .tiling = vk::ImageTiling::eOptimal,
                           .usage = usage,
                       }),
                       "image");
        memory = Offscreen::Allocate(gpu, gpu.device.getImageMemoryRequirements(image),
                                     vk::MemoryPropertyFlagBits::eDeviceLocal);
        Expect(gpu.device.bindImageMemory(image, memory, 0), "bind image");
    }
    ~Image() {
        for (const auto view : views) {
            gpu.device.destroyImageView(view);
        }
        gpu.device.destroyImage(image);
        gpu.device.freeMemory(memory);
    }
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    vk::ImageView View(vk::Format view_format, vk::ComponentMapping components = {}) {
        views.push_back(Expect(gpu.device.createImageView({
                                   .image = image,
                                   .viewType = vk::ImageViewType::e2D,
                                   .format = view_format,
                                   .components = components,
                                   .subresourceRange = kColorRange,
                               }),
                               "image view"));
        return views.back();
    }

    void Transition(vk::CommandBuffer cmd, vk::ImageLayout to) {
        const vk::ImageMemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .oldLayout = layout,
            .newLayout = to,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = kColorRange,
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
        layout = to;
    }

    /// Copies the image out behind the recorded commands, submits them and returns the texels.
    Bytes Read(Commands& commands) {
        const size_t size = size_t(extent.width) * extent.height * texel_size;
        const Allocation readback = Offscreen::MakeBuffer(
            gpu, size, vk::BufferUsageFlagBits::eTransferDst,
            vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
        Transition(commands.cmd, vk::ImageLayout::eTransferSrcOptimal);
        commands.cmd.copyImageToBuffer(
            image, vk::ImageLayout::eTransferSrcOptimal, readback.buffer,
            vk::BufferImageCopy{.imageSubresource = kColorLayer, .imageExtent = {extent.width, extent.height, 1}});
        const vk::MemoryBarrier2 to_host{
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eHost,
            .dstAccessMask = vk::AccessFlagBits2::eHostRead,
        };
        commands.cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &to_host});
        commands.Submit();
        Bytes texels(size);
        const void* mapped = Expect(gpu.device.mapMemory(readback.memory, 0, VK_WHOLE_SIZE), "map");
        std::memcpy(texels.data(), mapped, size);
        gpu.device.unmapMemory(readback.memory);
        gpu.device.destroyBuffer(readback.buffer);
        gpu.device.freeMemory(readback.memory);
        return texels;
    }

private:
    const Device& gpu;

public:
    const vk::Format format;
    const vk::Extent2D extent;
    const u32 texel_size;
    vk::Image image;
    vk::ImageLayout layout{vk::ImageLayout::eUndefined};

private:
    vk::DeviceMemory memory;
    std::vector<vk::ImageView> views;
};

u32 TexelSize(const Target& target) {
    return target.data == DataFormat::Format16_16_16_16 ? 8 : 4;
}

vk::Format VulkanFormat(const GraphicsPipelineKey& key) {
    return Vulkan::LiverpoolToVK::SurfaceFormat(key.color_buffers[0].data_format, key.color_buffers[0].num_format);
}

/// Draws rectangles of one flat colour each, in order, with the pipelines of production keys.
class Painter {
public:
    explicit Painter(const Device& gpu_) : gpu{gpu_} {
        const Fixtures::Stage stage{{{DataFormat::Format32_32_32_32, NumberFormat::Float, 32},
                                     {DataFormat::Format32_32_32_32, NumberFormat::Float, 32}}};
        vertex = Module(Fixtures::CompileVertex(stage, gpu.profile).spirv);
        const vk::PushConstantRange range{.stageFlags = kPushStages, .size = sizeof(Shader::PushData)};
        layout = Expect(gpu.device.createPipelineLayout({.pushConstantRangeCount = 1, .pPushConstantRanges = &range}),
                        "pipeline layout");
    }
    ~Painter() {
        for (const auto pipeline : pipelines) {
            gpu.device.destroyPipeline(pipeline);
        }
        for (const auto module : modules) {
            gpu.device.destroyShaderModule(module);
        }
        gpu.device.destroyPipelineLayout(layout);
        if (vertices.buffer) {
            gpu.device.destroyBuffer(vertices.buffer);
            gpu.device.freeMemory(vertices.memory);
        }
    }
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;

    void Add(vk::Pipeline pipeline, const vk::Rect2D& rect, const Color& color) {
        draws.push_back({pipeline, rect, color});
    }

    vk::Pipeline Pipeline(const std::vector<u32>& fragment, const vk::PipelineColorBlendAttachmentState& attachment,
                          vk::Format format) {
        const std::array<vk::PipelineShaderStageCreateInfo, 2> stages{{
            {.stage = vk::ShaderStageFlagBits::eVertex, .module = vertex, .pName = "main"},
            {.stage = vk::ShaderStageFlagBits::eFragment, .module = Module(fragment), .pName = "main"},
        }};
        const vk::VertexInputBindingDescription binding{.binding = 0, .stride = 2 * sizeof(Color)};
        const std::array<vk::VertexInputAttributeDescription, 2> attributes{{
            {.location = 0, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = 0},
            {.location = 1, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = sizeof(Color)},
        }};
        const vk::PipelineVertexInputStateCreateInfo vertex_input{
            .vertexBindingDescriptionCount = 1,
            .pVertexBindingDescriptions = &binding,
            .vertexAttributeDescriptionCount = u32(attributes.size()),
            .pVertexAttributeDescriptions = attributes.data(),
        };
        const std::array states{vk::DynamicState::eViewport, vk::DynamicState::eScissor};
        const vk::PipelineInputAssemblyStateCreateInfo assembly{.topology = vk::PrimitiveTopology::eTriangleList};
        const vk::PipelineViewportStateCreateInfo viewport{.viewportCount = 1, .scissorCount = 1};
        const vk::PipelineRasterizationStateCreateInfo raster{.cullMode = vk::CullModeFlagBits::eNone,
                                                              .lineWidth = 1.f};
        const vk::PipelineMultisampleStateCreateInfo samples{.rasterizationSamples = vk::SampleCountFlagBits::e1};
        const vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = 1, .pAttachments = &attachment};
        const vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = u32(states.size()),
                                                         .pDynamicStates = states.data()};
        const vk::PipelineRenderingCreateInfo rendering{.colorAttachmentCount = 1, .pColorAttachmentFormats = &format};
        const vk::GraphicsPipelineCreateInfo info{
            .pNext = &rendering,
            .stageCount = u32(stages.size()),
            .pStages = stages.data(),
            .pVertexInputState = &vertex_input,
            .pInputAssemblyState = &assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &raster,
            .pMultisampleState = &samples,
            .pColorBlendState = &blend,
            .pDynamicState = &dynamic,
            .layout = layout,
        };
        pipelines.push_back(Expect(gpu.device.createGraphicsPipeline({}, info), "graphics pipeline"));
        return pipelines.back();
    }

    /// Clears the image and draws everything added; leaves it in the attachment layout.
    void Record(vk::CommandBuffer cmd, Image& image) {
        UploadVertices();
        image.Transition(cmd, vk::ImageLayout::eColorAttachmentOptimal);
        const vk::RenderingAttachmentInfo color{
            .imageView = image.View(image.format),
            .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore,
        };
        cmd.beginRendering({.renderArea = {{0, 0}, image.extent},
                            .layerCount = 1,
                            .colorAttachmentCount = 1,
                            .pColorAttachments = &color});
        cmd.setViewport(0, vk::Viewport{0.f, 0.f, float(image.extent.width), float(image.extent.height), 0.f, 1.f});
        const Shader::PushData push{};
        cmd.pushConstants(layout, kPushStages, 0, sizeof(push), &push);
        cmd.bindVertexBuffers(0, vertices.buffer, vk::DeviceSize{0});
        for (u32 i = 0; i < draws.size(); ++i) {
            cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, draws[i].pipeline);
            cmd.setScissor(0, draws[i].rect);
            cmd.draw(3, 1, i * 3, 0);
        }
        cmd.endRendering();
    }

private:
    struct Draw {
        vk::Pipeline pipeline;
        vk::Rect2D rect;
        Color color;
    };

    vk::ShaderModule Module(const std::vector<u32>& spirv) {
        modules.push_back(
            Expect(gpu.device.createShaderModule({.codeSize = spirv.size() * sizeof(u32), .pCode = spirv.data()}),
                   "module"));
        return modules.back();
    }

    void UploadVertices() {
        static constexpr std::array<Color, 3> kFullScreen{
            {{-1.f, -1.f, 0.f, 1.f}, {3.f, -1.f, 0.f, 1.f}, {-1.f, 3.f, 0.f, 1.f}}};
        std::vector<Color> data;
        for (const auto& draw : draws) {
            for (const auto& position : kFullScreen) {
                data.push_back(draw.color);
                data.push_back(position);
            }
        }
        const size_t size = data.size() * sizeof(Color);
        vertices = Offscreen::MakeBuffer(
            gpu, size, vk::BufferUsageFlagBits::eVertexBuffer,
            vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
        void* mapped = Expect(gpu.device.mapMemory(vertices.memory, 0, VK_WHOLE_SIZE), "map");
        std::memcpy(mapped, data.data(), size);
        gpu.device.unmapMemory(vertices.memory);
    }

    const Device& gpu;
    vk::ShaderModule vertex;
    vk::PipelineLayout layout;
    Allocation vertices;
    std::vector<Draw> draws;
    std::vector<vk::Pipeline> pipelines;
    std::vector<vk::ShaderModule> modules;
};

/// One destination colour per row, then the case's blend of one source colour per column, as the rasterizer draws it.
void AddGrid(Painter& painter, const Device& gpu, const Case& c, vk::Extent2D extent) {
    const auto plain_key = MakeKey({"", c.target});
    const auto plain = painter.Pipeline(CompileColorFragment(plain_key, gpu.profile),
                                        Vulkan::BuildBlendAttachment(plain_key, 0, false).native,
                                        VulkanFormat(plain_key));
    for (u32 row = 0; row < kRows; ++row) {
        const auto first = Cell(extent, 0, row);
        painter.Add(plain, {first.offset, {extent.width, first.extent.height}}, kDestinations[row]);
    }
    const auto key = MakeKey(c);
    const auto fragment = CompileColorFragment(key, gpu.profile);
    const auto blend = Vulkan::BuildBlendAttachment(key, 0, false);
    const auto native = painter.Pipeline(fragment, blend.native, VulkanFormat(key));
    const auto square =
        blend.needs_square ? painter.Pipeline(fragment, blend.square, VulkanFormat(key)) : vk::Pipeline{};
    for (u32 column = 0; column < kColumns; ++column) {
        const auto first = Cell(extent, column, 0);
        const vk::Rect2D rect{first.offset, {first.extent.width, extent.height}};
        painter.Add(native, rect, kSources[column]);
        if (square) {
            painter.Add(square, rect, kSources[column]);
        }
    }
}

/// An unsigned or signed small float: five exponent bits above `mantissa_bits`.
float SmallFloat(u32 bits, u32 mantissa_bits) {
    const u32 exponent = bits >> mantissa_bits & 31, mantissa = bits & ((1u << mantissa_bits) - 1);
    if (exponent == 31) {
        return mantissa ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    }
    if (exponent == 0) {
        return std::ldexp(float(mantissa), -14 - int(mantissa_bits));
    }
    return std::ldexp(float(mantissa | 1u << mantissa_bits), int(exponent) - 15 - int(mantissa_bits));
}

float ToLinear(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float ToSrgb(float v) {
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
}

/// A stored texel as linear RGBA in guest component order.
Color Decode(const Target& target, const AmdGpu::CompMapping& swizzle, const u8* texel) {
    Color stored{0.f, 0.f, 0.f, 1.f};
    if (target.data == DataFormat::Format16_16_16_16) {
        u16 half[4];
        std::memcpy(half, texel, sizeof(half));
        for (u32 i = 0; i < 4; ++i) {
            const float magnitude = SmallFloat(half[i] & 0x7fffu, 10);
            stored[i] = half[i] >> 15 ? -magnitude : magnitude;
        }
    } else if (target.data == DataFormat::Format10_11_11) {
        u32 packed;
        std::memcpy(&packed, texel, sizeof(packed));
        stored = {SmallFloat(packed & 0x7ff, 6), SmallFloat(packed >> 11 & 0x7ff, 6), SmallFloat(packed >> 22, 5), 1.f};
    } else {
        for (u32 i = 0; i < 4; ++i) {
            stored[i] = float(texel[i]) / 255.f;
            if (target.number == NumberFormat::Srgb && i < 3) {
                stored[i] = ToLinear(stored[i]);
            }
        }
    }
    Color guest{};
    for (u32 i = 0; i < 4; ++i) {
        guest[swizzle.Map(i)] = stored[i];
    }
    return guest;
}

/// The error two roundings to the target's precision may leave.
float Tolerance(const Target& target, float expected) {
    const float magnitude = std::max(1.f, std::abs(expected));
    if (target.number == NumberFormat::Srgb) {
        return 0.02f;
    }
    if (target.number == NumberFormat::Unorm) {
        return 2.f / 255.f;
    }
    return (target.data == DataFormat::Format10_11_11 ? 0.04f : 0.002f) * magnitude;
}

bool Near(const Target& target, const Color& got, const Color& expected) {
    for (u32 i = 0; i < 4; ++i) {
        // A NaN fails this comparison.
        if (!(std::abs(got[i] - expected[i]) <= Tolerance(target, expected[i]))) {
            return false;
        }
    }
    return true;
}

std::string Text(const Color& color) {
    char text[96];
    std::snprintf(text, sizeof(text), "(%.4g %.4g %.4g %.4g)", color[0], color[1], color[2], color[3]);
    return text;
}

/// The texel all of a rectangle has, or nothing when its pixels differ.
const u8* UniformTexel(const Bytes& texels, vk::Extent2D extent, u32 texel_size, const vk::Rect2D& rect) {
    const auto at = [&](u32 x, u32 y) { return texels.data() + (size_t(y) * extent.width + x) * texel_size; };
    const u8* first = at(u32(rect.offset.x), u32(rect.offset.y));
    for (u32 y = 0; y < rect.extent.height; ++y) {
        for (u32 x = 0; x < rect.extent.width; ++x) {
            if (std::memcmp(at(u32(rect.offset.x) + x, u32(rect.offset.y) + y), first, texel_size) != 0) {
                return nullptr;
            }
        }
    }
    return first;
}

std::vector<Color> RenderGrid(const Device& gpu, const Case& c, vk::Extent2D extent) {
    const std::string name = std::string(c.name) + " on " + c.target.name + " at " + std::to_string(extent.width) +
                             "x" + std::to_string(extent.height);
    const auto key = MakeKey(c);
    Image image{gpu, VulkanFormat(key), extent,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc, TexelSize(c.target)};
    Painter painter{gpu};
    AddGrid(painter, gpu, c, extent);
    Commands commands{gpu};
    painter.Record(commands.cmd, image);
    const Bytes texels = image.Read(commands);

    std::vector<Color> cells;
    for (u32 row = 0; row < kRows; ++row) {
        for (u32 column = 0; column < kColumns; ++column) {
            const auto rect = Cell(extent, column, row);
            const u8* texel = UniformTexel(texels, extent, image.texel_size, rect);
            Check(texel != nullptr, name + ": every pixel of a cell is equal");
            Color destination = kDestinations[row];
            if (c.target.data == DataFormat::Format10_11_11) {
                destination[3] = 1.f;
            }
            const Color expected = Expected(c, kSources[column], destination);
            const Color got = texel ? Decode(c.target, key.color_buffers[0].swizzle, texel) : Color{};
            Check(texel && Near(c.target, got, expected),
                  name + ": source " + Text(kSources[column]) + " over " + Text(destination) + " expected " +
                      Text(expected) + " got " + Text(got));
            cells.push_back(got);
        }
    }
    return cells;
}

void TestBlends(const Device& gpu) {
    for (const Case& c : kCases) {
        RenderGrid(gpu, c, kSmall);
    }
    for (const vk::Extent2D extent : {kNative, k720p}) {
        const auto fixed = RenderGrid(gpu, kScaledMax, extent);
        // Without the factor the nearly transparent green covers the black row: the two must not look alike.
        const auto unscaled = RenderGrid(gpu, kUnscaledMax, extent);
        Check(fixed[0][1] < 0.1f && unscaled[0][1] > 0.9f, "the alpha factor keeps a transparent green quad invisible");
    }
}

void TestNan(const Device& gpu) {
    const auto properties =
        gpu.physical.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceVulkan12Properties>();
    if (!properties.get<vk::PhysicalDeviceVulkan12Properties>().shaderSignedZeroInfNanPreserveFloat32) {
        std::printf("NaN operands: not available on this device\n");
        return;
    }
    auto profile = gpu.profile;
    profile.support_fp32_signed_zero_inf_nan_preserve = true;
    const auto key = MakeKey({"", kFloat16});
    Image image{gpu, VulkanFormat(key), kSmall,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc, TexelSize(kFloat16)};
    Painter painter{gpu};
    const auto pipeline = painter.Pipeline(CompileNanFragment(key, profile),
                                           Vulkan::BuildBlendAttachment(key, 0, false).native, VulkanFormat(key));
    painter.Add(pipeline, {{0, 0}, kSmall},
                {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 0.f, 0.5f});
    Commands commands{gpu};
    painter.Record(commands.cmd, image);
    const Bytes texels = image.Read(commands);
    const u8* texel = UniformTexel(texels, kSmall, image.texel_size, {{0, 0}, kSmall});
    const Color got = texel ? Decode(kFloat16, key.color_buffers[0].swizzle, texel) : Color{};
    Check(texel && Near(kFloat16, got, kNanExpected),
          "min and max return the operand that is not NaN: expected " + Text(kNanExpected) + " got " + Text(got));
}

/// The guest's BGRA8 sRGB frame through the production presentation pass into a 1920x1080 window image.
void TestPresentation(const Device& gpu, vk::Extent2D render) {
    const std::string name = "presented from " + std::to_string(render.width) + "x" + std::to_string(render.height);
    if (!gpu.push_descriptor) {
        std::printf("%s: not available on this device\n", name.c_str());
        return;
    }
    const auto key = MakeKey(kAlphaOver);
    Image guest{gpu, VulkanFormat(key), render,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled, TexelSize(kBgra8Srgb),
                vk::ImageCreateFlagBits::eMutableFormat};
    Image window{gpu, vk::Format::eR8G8B8A8Unorm, kNative,
                 vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc, 4};
    Painter painter{gpu};
    AddGrid(painter, gpu, kAlphaOver, render);
    Vulkan::HostPasses::PostProcessingPass pass;
    pass.Create(gpu.device, window.format);
    Commands commands{gpu};
    painter.Record(commands.cmd, guest);
    guest.Transition(commands.cmd, vk::ImageLayout::eShaderReadOnlyOptimal);
    window.Transition(commands.cmd, vk::ImageLayout::eColorAttachmentOptimal);
    Vulkan::Frame frame{};
    frame.width = kNative.width;
    frame.height = kNative.height;
    frame.image = window.image;
    frame.image_view = window.View(window.format);
    pass.Render(commands.cmd, guest.View(vk::Format::eB8G8R8A8Srgb, {.a = vk::ComponentSwizzle::eOne}), render, frame,
                {});
    window.layout = vk::ImageLayout::eGeneral;
    const Bytes texels = window.Read(commands);

    constexpr u32 kFilterBorder = 3;
    for (u32 row = 0; row < kRows; ++row) {
        for (u32 column = 0; column < kColumns; ++column) {
            const Color linear = Expected(kAlphaOver, kSources[column], kDestinations[row]);
            const auto rect = Cell(kNative, column, row);
            const u32 right = u32(rect.offset.x) + rect.extent.width - kFilterBorder;
            const u32 bottom = u32(rect.offset.y) + rect.extent.height - kFilterBorder;
            int worst = 0;
            for (u32 y = u32(rect.offset.y) + kFilterBorder; y < bottom; ++y) {
                for (u32 x = u32(rect.offset.x) + kFilterBorder; x < right; ++x) {
                    const u8* texel = texels.data() + (size_t(y) * kNative.width + x) * 4;
                    for (u32 i = 0; i < 4; ++i) {
                        const int wanted = i == 3 ? 255 : int(std::lround(ToSrgb(linear[i]) * 255.f));
                        worst = std::max(worst, std::abs(int(texel[i]) - wanted));
                    }
                }
            }
            Check(worst <= 3, name + ": cell " + std::to_string(column) + "," + std::to_string(row) + " of linear " +
                                  Text(linear) + " is off by " + std::to_string(worst) + "/255");
        }
    }
}

constexpr vk::Extent2D kTexture{64, 64};

/// What the GPU decodes from BC3 blocks.
Bytes DecodeOnGpu(const Device& gpu, const Bytes& blocks) {
    const Allocation staging = Offscreen::MakeBuffer(
        gpu, blocks.size(), vk::BufferUsageFlagBits::eTransferSrc,
        vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
    void* mapped = Expect(gpu.device.mapMemory(staging.memory, 0, VK_WHOLE_SIZE), "map");
    std::memcpy(mapped, blocks.data(), blocks.size());
    gpu.device.unmapMemory(staging.memory);
    Image texture{gpu, vk::Format::eBc3UnormBlock, kTexture,
                  vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc, 1};
    Image decoded{gpu, vk::Format::eR8G8B8A8Unorm, kTexture,
                  vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc, 4};
    Commands commands{gpu};
    texture.Transition(commands.cmd, vk::ImageLayout::eTransferDstOptimal);
    commands.cmd.copyBufferToImage(
        staging.buffer, texture.image, vk::ImageLayout::eTransferDstOptimal,
        vk::BufferImageCopy{.imageSubresource = kColorLayer, .imageExtent = {kTexture.width, kTexture.height, 1}});
    texture.Transition(commands.cmd, vk::ImageLayout::eTransferSrcOptimal);
    decoded.Transition(commands.cmd, vk::ImageLayout::eTransferDstOptimal);
    const std::array<vk::Offset3D, 2> corners{{{0, 0, 0}, {s32(kTexture.width), s32(kTexture.height), 1}}};
    commands.cmd.blitImage(texture.image, vk::ImageLayout::eTransferSrcOptimal, decoded.image,
                           vk::ImageLayout::eTransferDstOptimal,
                           vk::ImageBlit{.srcSubresource = kColorLayer,
                                         .srcOffsets = corners,
                                         .dstSubresource = kColorLayer,
                                         .dstOffsets = corners},
                           vk::Filter::eNearest);
    Bytes texels = decoded.Read(commands);
    gpu.device.destroyBuffer(staging.buffer);
    gpu.device.freeMemory(staging.memory);
    return texels;
}

/// Grey lettering with soft edges over transparent black, moved by `shift`: any green in it is an encoding fault.
Bytes Lettering(u32 width, u32 height, u32 shift) {
    Bytes rgba(size_t(width) * height * 4);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u32 bar = (x + shift + y / 8) % 12;
            u8* pixel = rgba.data() + (size_t(y) * width + x) * 4;
            pixel[0] = pixel[1] = pixel[2] = u8(bar < 6 ? 255 - y * 2 : 0);
            pixel[3] = u8(bar < 4 ? 255 : bar < 6 ? 96 : 0);
        }
    }
    return rgba;
}

/// Artwork as the game has it and as the translation repaints it, both decoded by the GPU.
void TestTranslatedArtwork(const Device& gpu) {
    const auto features = gpu.physical.getFormatProperties(vk::Format::eBc3UnormBlock).optimalTilingFeatures;
    constexpr auto kNeeded = vk::FormatFeatureFlagBits::eBlitSrc | vk::FormatFeatureFlagBits::eTransferDst;
    if ((features & kNeeded) != kNeeded) {
        std::printf("translated artwork: BC3 is not available on this device\n");
        return;
    }
    constexpr u32 kSize = kTexture.width, kLeft = 8, kTop = 12, kWide = 40, kHigh = 20;
    Bytes original(size_t(kSize) * kSize);
    Check(cfb::prompts::ReplaceBc3Region(original, kSize, kSize, 0, 0, kSize, kSize, Lettering(kSize, kSize, 0)),
          "the artwork is encoded");
    Bytes translated = original;
    Check(cfb::prompts::ReplaceBc3Region(translated, kSize, kSize, kLeft, kTop, kWide, kHigh,
                                         Lettering(kWide, kHigh, 5)),
          "the translation is encoded");
    const Bytes off = DecodeOnGpu(gpu, original), on = DecodeOnGpu(gpu, translated);

    for (const auto& [name, blocks, texels] :
         {std::tuple{"translation off", &original, &off}, std::tuple{"translation on", &translated, &on}}) {
        const auto wanted = cfb::prompts::DecodeBc3Region(*blocks, kSize, kSize, 0, 0, kSize, kSize);
        int worst = 0, green = 0;
        for (size_t i = 0; i < wanted.size(); ++i) {
            worst = std::max(worst, std::abs(int((*texels)[i]) - int(wanted[i])));
        }
        for (size_t i = 0; i < texels->size(); i += 4) {
            const u8* pixel = texels->data() + i;
            if (pixel[3]) {
                green = std::max(green, pixel[1] - (pixel[0] + pixel[2]) / 2);
            }
        }
        Check(worst <= 4, std::string(name) + ": the GPU decodes what was encoded, off by " + std::to_string(worst));
        Check(green <= 10, std::string(name) + ": grey lettering stays grey, green excess " + std::to_string(green));
    }
    bool outside_kept = true, inside_changed = false;
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = 0; x < kSize; ++x) {
            const size_t at = (size_t(y) * kSize + x) * 4;
            const bool same = std::memcmp(off.data() + at, on.data() + at, 4) == 0;
            const bool inside = x >= kLeft && x < kLeft + kWide && y >= kTop && y < kTop + kHigh;
            outside_kept &= inside || same;
            inside_changed |= inside && !same;
        }
    }
    Check(outside_kept, "the translation changes nothing outside its region");
    Check(inside_changed, "the translation is visible in its region");
}

void RunOn(Device& gpu) {
    const auto properties = gpu.physical.getProperties();
    std::printf("device %s (vendor %#06x, device %#06x)\n", properties.deviceName.data(), properties.vendorID,
                properties.deviceID);
    TestBlends(gpu);
    TestNan(gpu);
    TestPresentation(gpu, kNative);
    TestPresentation(gpu, k720p);
    TestTranslatedArtwork(gpu);
}

} // namespace

int main() {
    return Offscreen::Run("color blend GPU tests", "cfb-color-blend-gpu-tests", RunOn);
}
