// SPDX-License-Identifier: GPL-2.0-or-later
#include "cfb_overlay.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>
#include "cfb_accent.h"
#include "cfb_online_prompt_layout.h"
#include "cfb_online_view.h"
#include "cfb_settings.h"
#include "cfb_trophy_toast.h"
#include "imgui.h"
#include "imgui_internal.h" // RegisterUserTexture (save pictures)
#include "imgui_impl_vulkan.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/image.h"

#include <vk_mem_alloc.h>

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
#ifdef _WIN32
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global cfb_font_ttf\n"
    "cfb_font_ttf:\n"
    ".incbin \"" CFB_FONT_PATH "\"\n"
    ".global cfb_font_ttf_end\n"
    "cfb_font_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden cfb_font_ttf\n"
    ".global cfb_font_ttf\n"
    "cfb_font_ttf:\n"
    ".incbin \"" CFB_FONT_PATH "\"\n"
    ".hidden cfb_font_ttf_end\n"
    ".global cfb_font_ttf_end\n"
    "cfb_font_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char cfb_font_ttf[];
extern "C" const unsigned char cfb_font_ttf_end[];
// Weak: the video core is also linked into tests without the online runtime.
extern "C" __attribute__((weak)) int runtime_online_menu_view(CfbOnlineView* view);
extern "C" __attribute__((weak)) const CfbHudPromptArtwork* cfb_hud_prompt_artwork(void);
extern "C" __attribute__((weak)) const char* cfb_ui_text(const char* english);
extern "C" __attribute__((weak)) size_t cfb_no_clothes_scene_count(void);
extern "C" __attribute__((weak)) const char* cfb_no_clothes_scene_section(size_t index);
extern "C" __attribute__((weak)) const char* cfb_no_clothes_scene_label(size_t index);
extern "C" __attribute__((weak)) int cfb_no_clothes_scenes_enabled(void);
extern "C" __attribute__((weak)) int cfb_no_clothes_scene_request(size_t index);

namespace CfbOverlay {

int NoClothesSceneCount();

namespace {

const char* ui_text(const char* english) { return cfb_ui_text ? cfb_ui_text(english) : english; }

CfbOnlineView online_view{}; // present thread
bool online_shown = false;
ImFont* hud_prompt_font = nullptr;
ImFontAtlasRectId hud_prompt_icon = ImFontAtlasRectId_Invalid;

ImVec4 AccentColor() {
    return ImVec4(cfb::kAccentRed / 255.0f, cfb::kAccentGreen / 255.0f, cfb::kAccentBlue / 255.0f, 1.0f);
}

ImVec4 AccentHotColor() {
    return ImVec4(cfb::kAccentHotRed / 255.0f, cfb::kAccentHotGreen / 255.0f, cfb::kAccentHotBlue / 255.0f, 1.0f);
}

ImVec4 AccentPressedColor() {
    return ImVec4(cfb::kAccentPressedRed / 255.0f, cfb::kAccentPressedGreen / 255.0f,
                  cfb::kAccentPressedBlue / 255.0f, 1.0f);
}

ImVec4 AccentSubtleColor() {
    return ImVec4(cfb::kAccentSubtleRed / 255.0f, cfb::kAccentSubtleGreen / 255.0f,
                  cfb::kAccentSubtleBlue / 255.0f, 1.0f);
}

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
bool initialized = false;
std::atomic<float> display_scale{1.0f};
std::atomic<bool> loading{false};
std::atomic<u32> loading_done{0}, loading_total{0};
std::atomic<u32> background_done{0}, background_total{0};
// The game's text dialog (SetTextEntry), guarded by imgui_mutex.
bool text_entry_active = false;
std::string text_entry_prompt, text_entry_text;
// F9 scene list: opened from the window thread's input and drawn on the present thread.
std::atomic<bool> nc_scenes_open{false};
int nc_scene_index = 0;
// The game's save list (sceSaveDataDialog): a choice made with the arrows/D-pad.
std::atomic<bool> choice_active{false};
std::string choice_title;
std::vector<std::string> choice_items;
int choice_index = 0;
std::atomic<int> choice_result{-1}; // -1 open, -2 cancelled, else the chosen index
// Save pictures: decoded by BeginChoice, made textures on the present thread (null = none).
// Closed lists' textures wait in choice_retired until the backend has destroyed them.
std::vector<CfbPng::Image> choice_pictures;
std::vector<ImTextureData*> choice_textures, choice_retired;
std::atomic<bool> choice_retiring{false};
float base_scale = 1.0f;

// Trophy notices: the feeder decodes icons on its own thread; the present thread uploads the shown one and draws it.
// Neither the feeder nor a live icon is destroyed at exit: the process ends them.
CfbTrophyToast::Queue toast_queue;
std::mutex toast_feeder_mutex;
CfbTrophyToast::Feeder* toast_feeder = nullptr;
const Vulkan::Instance* vulkan_instance = nullptr;
struct ToastIcon {
    VideoCore::UniqueImage image;
    vk::UniqueImageView view;
    VkDescriptorSet set = VK_NULL_HANDLE;
};
ToastIcon* toast_icon = nullptr;
u64 toast_serial = 0;

std::chrono::steady_clock::time_point last_render{};
std::string counter_text; // guarded by imgui_mutex; empty until measured

std::atomic<u64> presented_frames{0}, repeated_frames{0}, guest_flips{0};

// Present thread, imgui_mutex held: the frame counter's rates over the last half second or more.
void UpdateCounterText(std::chrono::steady_clock::time_point now) {
    static std::chrono::steady_clock::time_point start = now;
    static CfbFrameReport::Counters from = FrameCounters();
    const double seconds = std::chrono::duration<double>(now - start).count();
    if (seconds < 0.5) {
        return;
    }
    const CfbFrameReport::Counters to = FrameCounters();
    counter_text = CfbFrameReport::CounterText(CfbFrameReport::RatesBetween(from, to, seconds));
    start = now;
    from = to;
}

struct FpsBox {
    ImVec2 p0, p1, pad;
    float size;
};

FpsBox FpsCounterBox(const char* text) {
    const auto& s = CfbSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float size = ImGui::GetFontSize() * s.overlay_scale / 100.0f;
    const ImVec2 text_size = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const ImVec2 pad(size * 0.6f, size * 0.3f);
    const ImVec2 box(text_size.x + pad.x * 2, text_size.y + pad.y * 2);
    const int corner = s.overlay_corner;
    const bool right = corner == 1 || corner == 3, bottom = corner >= 2;
    const ImVec2 p0(right ? viewport->WorkPos.x + viewport->WorkSize.x - size - box.x : viewport->WorkPos.x + size,
                    bottom ? viewport->WorkPos.y + viewport->WorkSize.y - size - box.y : viewport->WorkPos.y + size);
    return {p0, ImVec2(p0.x + box.x, p0.y + box.y), pad, size};
}

// The game's text dialog: what is typed, and how to finish (keyboard or controller).
void TextEntryBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.32f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, FLT_MAX));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::Begin("##text_entry", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(AccentHotColor(), "%s", text_entry_prompt.c_str());
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    ImGui::Text("%s_", text_entry_text.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Separator();
    ImGui::TextDisabled("%s", ui_text("Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel"));
    ImGui::TextDisabled("%s", ui_text("Controller: Cross (A) = OK, Circle (B) = cancel"));
    ImGui::End();
}

void ChoiceBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.36f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, viewport->WorkSize.y * 0.8f));
    ImGui::SetNextWindowBgAlpha(0.94f);
    ImGui::Begin("##choice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(AccentHotColor(), "%s", choice_title.c_str());
    ImGui::Separator();
    // Save pictures are 228x128; rows without one keep the text aligned when others have one.
    const bool pictures = std::any_of(choice_textures.begin(), choice_textures.end(),
                                      [](ImTextureData* tex) { return tex != nullptr; });
    const ImVec2 picture_size(228.0f * base_scale, 128.0f * base_scale);
    for (int i = 0; i < int(choice_items.size()); ++i) {
        const bool selected = i == choice_index;
        ImGui::BeginGroup();
        ImTextureData* tex = i < int(choice_textures.size()) ? choice_textures[i] : nullptr;
        if (tex) {
            ImGui::Image(tex->GetTexRef(), picture_size);
        } else if (pictures) {
            ImGui::Dummy(picture_size);
        }
        if (pictures) {
            ImGui::SameLine();
        }
        if (selected) {
            ImGui::TextColored(AccentHotColor(), "> %s", choice_items[i].c_str());
        } else {
            ImGui::Text("  %s", choice_items[i].c_str());
        }
        ImGui::EndGroup();
        if (selected) {
            if (pictures) {
                const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                const float pad = 3.0f * base_scale;
                ImGui::GetWindowDrawList()->AddRect(ImVec2(min.x - pad, min.y - pad),
                                                    ImVec2(max.x + pad, max.y + pad),
                                                    IM_COL32(cfb::kAccentRed, cfb::kAccentGreen, cfb::kAccentBlue, 255),
                                                    0.0f, 0, 2.0f * base_scale);
            }
            ImGui::SetScrollHereY();
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("%s", ui_text("Up/Down or D-pad: choose   Enter or Cross (A): OK   Esc or Circle (B): cancel"));
    ImGui::End();
}

void LoadingScreen() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x * 0.4f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.0f);
    ImGui::Begin("##loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    const u32 done = loading_done, total = loading_total;
    ImGui::SetWindowFontScale(1.6f);
    ImGui::TextUnformatted(ui_text(total ? "Loading shader cache..." : "Preparing graphics..."));
    ImGui::SetWindowFontScale(1.0f);
    if (total) {
        char count[64];
        std::snprintf(count, sizeof(count), "%u / %u (%u%%)", done, total,
                      u32(u64(done) * 100 / total));
        ImGui::ProgressBar(float(done) / float(total), ImVec2(-1.0f, 0.0f), count);
    }
    ImGui::TextDisabled("%s", ui_text("The first start after an update takes longer."));
    ImGui::End();
}

double SteadySeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Present thread. The descriptor set and the image are freed when the GPU has finished the frames that drew them.
void RetireToastIcon(Vulkan::Scheduler& scheduler) {
    if (ToastIcon* icon = std::exchange(toast_icon, nullptr)) {
        scheduler.DeferOperation([icon] {
            ImGui_ImplVulkan_RemoveTexture(icon->set);
            delete icon;
        });
    }
}

// Present thread, outside rendering: the copy is recorded into this frame's commands, so no queue is waited on.
void UploadToastIcon(vk::CommandBuffer cmdbuf, Vulkan::Scheduler& scheduler, const CfbPng::Image& picture) {
    const vk::Device device = vulkan_instance->GetDevice();
    const VmaAllocator allocator = vulkan_instance->GetAllocator();
    const vk::Extent3D extent{u32(picture.width), u32(picture.height), 1};
    auto icon = std::make_unique<ToastIcon>();
    icon->image = VideoCore::UniqueImage(device, allocator);
    icon->image.Create(vk::ImageCreateInfo{
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .extent = extent,
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    icon->view = Vulkan::Check<"create trophy icon view">(device.createImageViewUnique({
        .image = icon->image,
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .subresourceRange = range,
    }));
    VkBufferCreateInfo buffer_ci{};
    buffer_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_ci.size = picture.rgba.size();
    buffer_ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo alloc_ci{};
    alloc_ci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    alloc_ci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(allocator, &buffer_ci, &alloc_ci, &buffer, &allocation, &info) != VK_SUCCESS) {
        return; // the notice shows without its icon
    }
    std::memcpy(info.pMappedData, picture.rgba.data(), picture.rgba.size());
    vmaFlushAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
    const vk::Image image = icon->image;
    const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to, vk::AccessFlags src, vk::AccessFlags dst,
                             vk::PipelineStageFlags src_stage, vk::PipelineStageFlags dst_stage) {
        cmdbuf.pipelineBarrier(src_stage, dst_stage, {}, {}, {},
                               vk::ImageMemoryBarrier{
                                   .srcAccessMask = src,
                                   .dstAccessMask = dst,
                                   .oldLayout = from,
                                   .newLayout = to,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = image,
                                   .subresourceRange = range,
                               });
    };
    barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal, {}, vk::AccessFlagBits::eTransferWrite,
            vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eTransfer);
    cmdbuf.copyBufferToImage(buffer, image, vk::ImageLayout::eTransferDstOptimal,
                             vk::BufferImageCopy{
                                 .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                 .imageExtent = extent,
                             });
    barrier(vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
            vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eTransfer,
            vk::PipelineStageFlagBits::eFragmentShader);
    scheduler.DeferOperation([allocator, buffer, allocation] { vmaDestroyBuffer(allocator, buffer, allocation); });
    icon->set = ImGui_ImplVulkan_AddTexture(*icon->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (icon->set == VK_NULL_HANDLE) {
        scheduler.DeferOperation([dead = icon.release()] { delete dead; });
        return;
    }
    toast_icon = icon.release();
}

constexpr ImU32 Faded(int r, int g, int b, float alpha) {
    return IM_COL32(r, g, b, int(alpha * 255.0f + 0.5f));
}

void TrophyNotice(const CfbTrophyToast::Toast& toast, float opacity) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImFont* font = ImGui::GetFont();
    const float text = ImGui::GetFontSize();
    const CfbTrophyToast::Box box = CfbTrophyToast::Place(viewport->WorkPos.x, viewport->WorkPos.y,
                                                          viewport->WorkSize.x, viewport->WorkSize.y, base_scale, text,
                                                          toast_icon != nullptr);
    const ImVec2 p0(box.x, box.y), p1(box.x + box.width, box.y + box.height);
    const float rounding = 8.0f * base_scale;
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(p0, p1, Faded(0x14, 0x15, 0x1A, 0.95f * opacity), rounding);
    draw->AddRectFilled(p0, ImVec2(p0.x + 4.0f * base_scale, p1.y),
                        Faded(cfb::kAccentRed, cfb::kAccentGreen, cfb::kAccentBlue, opacity), rounding,
                        ImDrawFlags_RoundCornersLeft);
    draw->AddRect(p0, p1, Faded(0x35, 0x38, 0x44, opacity), rounding, 0, std::max(1.0f, base_scale));
    float x = p0.x + box.pad + 4.0f * base_scale;
    if (toast_icon) {
        const ImVec2 at(x, p0.y + (box.height - box.icon) * 0.5f);
        draw->AddImage(ImTextureRef(ImTextureID(toast_icon->set)), at, ImVec2(at.x + box.icon, at.y + box.icon),
                       ImVec2(0, 0), ImVec2(1, 1), Faded(0xFF, 0xFF, 0xFF, opacity));
        x += box.icon + box.pad;
    }

    const char* grade = CfbTrophyToast::GradeName(toast.grade);
    const float lines = 1.0f + (toast.name.empty() ? 0.0f : 1.0f) + (grade ? 1.0f : 0.0f);
    float y = p0.y + (box.height - lines * text * 1.15f) * 0.5f;
    draw->PushClipRect(p0, p1, true);
    draw->AddText(font, text, ImVec2(x, y), Faded(0xF5, 0x9A, 0xC6, opacity), CfbTrophyToast::Title(toast.grade));
    y += text * 1.15f;
    if (!toast.name.empty()) {
        draw->AddText(font, text, ImVec2(x, y), Faded(0xF2, 0xF3, 0xF5, opacity), toast.name.c_str());
        y += text * 1.15f;
    }
    if (grade) {
        draw->AddText(font, text * 0.9f, ImVec2(x, y), Faded(0xB9, 0xBE, 0xC8, opacity), grade);
    }
    draw->PopClipRect();
}

// The in-game Online overlay: the Invite Friend prompt beside the game's own Confirm and Return on its room screen,
// the friend pickers and the invitation prompt in the middle, and a short notice. Sizes follow the game's viewport
// height (1080 = 1), so the text keeps its proportion at any window size.
void FallbackControllerGlyph(ImDrawList* draw, ImFont* font, ImVec2 center, float radius, float font_px,
                             CfbPromptButton button) {
    if (button == CFB_PROMPT_XBOX_Y) {
        draw->AddCircleFilled(center, radius, IM_COL32(236, 191, 37, 255));
        draw->AddCircle(center, radius, IM_COL32(20, 20, 20, 180), 0, std::max(1.0f, radius * 0.1f));
        const float glyph_px = font_px * 0.85f;
        const ImVec2 size = font->CalcTextSizeA(glyph_px, FLT_MAX, 0.0f, "Y");
        draw->AddText(font, glyph_px, ImVec2(center.x - size.x * 0.5f, center.y - size.y * 0.5f),
                      IM_COL32(20, 20, 20, 255), "Y");
    } else {
        draw->AddCircleFilled(center, radius, IM_COL32(30, 30, 30, 255));
        draw->AddCircle(center, radius, IM_COL32(220, 220, 220, 160), 0, std::max(1.0f, radius * 0.1f));
        const float r = radius * 0.55f;
        draw->AddTriangle(ImVec2(center.x, center.y - r), ImVec2(center.x - r * 0.95f, center.y + r * 0.7f),
                          ImVec2(center.x + r * 0.95f, center.y + r * 0.7f), IM_COL32(64, 226, 160, 255),
                          std::max(1.2f, radius * 0.16f));
    }
}

struct GameViewportRect {
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;
    bool valid = false;
};
GameViewportRect g_game_viewport;

void DrawOnlinePromptLabel(ImDrawList* draw, ImFont* font, float font_px, ImVec2 at, float baseline, float unit,
                           const char* text) {
    const auto draw_layer = [&](ImVec2 offset, ImU32 color) {
        const int first = draw->VtxBuffer.Size;
        draw->AddText(font, font_px, at, color, text);
        for (int i = first; i < draw->VtxBuffer.Size; ++i) {
            ImVec2& p = draw->VtxBuffer[i].pos;
            p.x += OnlinePromptItalicOffset(baseline, p.y) + offset.x * unit;
            p.y += offset.y * unit;
        }
    };
    constexpr float shadow_x = 1.1f, shadow_y = 2.0f, spread = 1.2f;
    constexpr ImU32 edge = IM_COL32(0, 0, 0, 28);
    draw_layer(ImVec2(shadow_x - spread, shadow_y), edge);
    draw_layer(ImVec2(shadow_x + spread, shadow_y), edge);
    draw_layer(ImVec2(shadow_x, shadow_y - spread), edge);
    draw_layer(ImVec2(shadow_x, shadow_y + spread), edge);
    draw_layer(ImVec2(shadow_x, shadow_y), IM_COL32(0, 0, 0, 86));
    draw_layer(ImVec2(0, 0), IM_COL32(255, 255, 255, 255));
}

void OnlinePrompt(const CfbOnlineView& view) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const float vx = g_game_viewport.valid ? g_game_viewport.x : viewport->WorkPos.x;
    const float vy = g_game_viewport.valid ? g_game_viewport.y : viewport->WorkPos.y;
    const float vw = g_game_viewport.valid ? g_game_viewport.width : viewport->WorkSize.x;
    const float vh = g_game_viewport.valid ? g_game_viewport.height : viewport->WorkSize.y;
    // Scale strictly by the rendered 1920x1080 game viewport height; explicit pixel size avoids FontScaleMain doubling.
    const float game_unit = std::max(vh / 1080.0f, 0.25f);
    const bool shortcut = view.prompt_button != CFB_PROMPT_NO_BUTTON;
    const auto [right, baseline] = CfbOverlay::PlaceOnlinePrompt(vx, vy, vw, vh, shortcut);
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    ImFontAtlasRect icon;
    if (shortcut && hud_prompt_font && atlas->GetCustomRect(hud_prompt_icon, &icon)) {
        const float font_px = 28.0f * game_unit;
        const ImVec2 text = hud_prompt_font->CalcTextSizeA(font_px, FLT_MAX, 0.0f, view.prompt);
        const ImFontBaked* baked = hud_prompt_font->GetFontBaked(font_px);
        const float ascent = baked->Ascent * (font_px / baked->Size);
        const ImVec2 at(right - text.x, baseline - ascent);
        const float width = icon.w * game_unit, height = icon.h * game_unit;
        const ImVec2 left(at.x - (icon.w + 9.0f) * game_unit, baseline - ascent * 0.44f - height * 0.5f);
        atlas->GetCustomRect(hud_prompt_icon, &icon); // Measuring new glyphs can move the icon in the atlas.
        draw->AddImage(atlas->TexRef, left, ImVec2(left.x + width, left.y + height), icon.uv0, icon.uv1);
        DrawOnlinePromptLabel(draw, hud_prompt_font, font_px, at, baseline, game_unit, view.prompt);
        return;
    }

    ImFont* font = ImGui::GetFont();
    const float font_px = 22.0f * game_unit;
    const ImVec2 text = font->CalcTextSizeA(font_px, FLT_MAX, 0.0f, view.prompt);
    if (shortcut) {
        const float radius = font_px * 0.59f;
        FallbackControllerGlyph(draw, font, ImVec2(right - text.x - 8.0f * game_unit - radius,
                                                  baseline - text.y * 0.48f), radius, font_px, view.prompt_button);
    }
    const float shadow = std::max(1.0f, 1.5f * game_unit);
    const ImVec2 text_pos(right - text.x, baseline - text.y);
    draw->AddText(font, font_px, ImVec2(text_pos.x + shadow, text_pos.y + shadow), IM_COL32(0, 0, 0, 190), view.prompt);
    draw->AddText(font, font_px, text_pos, IM_COL32(255, 255, 255, 255), view.prompt);
}

void OnlineNote(const CfbOnlineView& view, float unit) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    ImGui::PushFont(nullptr, 23.0f * unit);
    const ImVec2 size = ImGui::CalcTextSize(view.note);
    const ImVec2 pad(20.0f * unit, 12.0f * unit);
    const ImVec2 p0(viewport->WorkPos.x + (viewport->WorkSize.x - size.x) * 0.5f - pad.x,
                    viewport->WorkPos.y + viewport->WorkSize.y * 0.08f);
    const ImVec2 p1(p0.x + size.x + pad.x * 2, p0.y + size.y + pad.y * 2);
    draw->AddRectFilled(p0, p1, IM_COL32(10, 10, 16, 240), 10.0f * unit);
    draw->AddRect(p0, p1, IM_COL32(255, 255, 255, 230), 10.0f * unit, 0, 2.0f * unit);
    draw->AddText(ImVec2(p0.x + pad.x, p0.y + pad.y), IM_COL32(255, 255, 255, 255), view.note);
    ImGui::PopFont();
}

void OnlineDialog(const CfbOnlineView& view, float unit) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = std::clamp(viewport->WorkSize.x * 0.45f, 560.0f * unit, viewport->WorkSize.x * 0.9f);
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, viewport->WorkSize.y * 0.8f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(12, 12, 18, 245));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(255, 255, 255, 235));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f * unit);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f * unit);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f * unit, 24.0f * unit));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f * unit, 10.0f * unit));
    ImGui::Begin("##online", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PushFont(nullptr, 28.0f * unit);
    ImGui::TextColored(AccentHotColor(), "%s", view.dialog_title);
    ImGui::PopFont();
    ImGui::Separator();
    ImGui::PushFont(nullptr, 23.0f * unit);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < view.row_count; ++i) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float row = ImGui::GetFontSize() + 16.0f * unit;
        if (view.row_selectable[i] && i == view.cursor) {
            draw->AddRectFilled(ImVec2(at.x - 8.0f * unit, at.y), ImVec2(at.x + ImGui::GetContentRegionAvail().x, at.y + row),
                                IM_COL32(cfb::kAccentRed, cfb::kAccentGreen, cfb::kAccentBlue, 90), 6.0f * unit);
            ImGui::SetScrollHereY();
        }
        ImGui::SetCursorScreenPos(ImVec2(at.x + 8.0f * unit, at.y + 8.0f * unit));
        if (view.row_selectable[i]) {
            ImGui::TextUnformatted(view.rows[i]);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(190, 190, 200, 255));
            ImGui::TextWrapped("%s", view.rows[i]);
            ImGui::PopStyleColor();
        }
        ImGui::SetCursorScreenPos(ImVec2(at.x, std::max(at.y + row, ImGui::GetCursorScreenPos().y)));
    }
    ImGui::Separator();
    const char* footer = view.invitation ? "%s  Accept       %s  Decline" : "%s  Select       %s  Back";
    ImGui::TextDisabled(ui_text(footer), view.confirm, view.back);
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
}

void OnlineOverlay(const CfbOnlineView& view) {
    const float unit = std::max(ImGui::GetMainViewport()->WorkSize.y / 1080.0f, 0.6f);
    if (view.prompt[0] && !view.dialog_open) OnlinePrompt(view);
    if (view.note[0]) OnlineNote(view, unit);
    if (view.dialog_open) OnlineDialog(view, unit);
}

void NoClothesSceneList() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float unit = std::max(viewport->WorkSize.y / 1080.0f, 0.75f);
    const int count = NoClothesSceneCount();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(720.0f * unit, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.9f, viewport->WorkSize.y * 0.85f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(12, 12, 18, 245));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(255, 255, 255, 235));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f * unit);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f * unit);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(26.0f * unit, 22.0f * unit));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * unit, 6.0f * unit));
    ImGui::Begin("##no_clothes_scenes", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PushFont(nullptr, 28.0f * unit);
    ImGui::TextColored(AccentHotColor(), "%s", ui_text("No Clothes — stages and cinematics"));
    ImGui::PopFont();
    ImGui::Separator();
    ImGui::PushFont(nullptr, 22.0f * unit);
    const char* previous_section = nullptr;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const char* section = cfb_no_clothes_scene_section ? cfb_no_clothes_scene_section(size_t(i)) : nullptr;
        if (section && (!previous_section || std::strcmp(previous_section, section) != 0)) {
            if (previous_section) ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(220, 170, 70, 255));
            ImGui::TextUnformatted(section);
            ImGui::PopStyleColor();
            previous_section = section;
        }
        const char* label = cfb_no_clothes_scene_label ? cfb_no_clothes_scene_label(size_t(i)) : nullptr;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float row = ImGui::GetFontSize() + 10.0f * unit;
        if (i == nc_scene_index) {
            draw->AddRectFilled(ImVec2(at.x - 8.0f * unit, at.y),
                                ImVec2(at.x + ImGui::GetContentRegionAvail().x, at.y + row),
                                IM_COL32(cfb::kAccentRed, cfb::kAccentGreen, cfb::kAccentBlue, 90), 6.0f * unit);
            ImGui::SetScrollHereY();
        }
        ImGui::SetCursorScreenPos(ImVec2(at.x + 8.0f * unit, at.y + 5.0f * unit));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - 8.0f * unit);
        ImGui::TextUnformatted(label ? label : "?");
        ImGui::PopTextWrapPos();
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + row));
    }
    ImGui::Separator();
    ImGui::TextDisabled("%s", ui_text("Up/Down: choose   Enter/Cross: open   Esc/Circle/F9: close"));
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
}

void FpsCounter() {
    if (counter_text.empty()) {
        return;
    }
    const std::string& label = counter_text;
    constexpr ImU32 panel_color = IM_COL32(7, 10, 22, 190);
    constexpr ImU32 border_color = IM_COL32(cfb::kAccentRed, cfb::kAccentGreen, cfb::kAccentBlue, 255);
    constexpr ImU32 text_color = IM_COL32(255, 255, 255, 255);
    const FpsBox box = FpsCounterBox(label.c_str());
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(box.p0, box.p1, panel_color, box.size * 0.5f);
    draw->AddRect(box.p0, box.p1, border_color, box.size * 0.5f, 0, 1.0f);
    draw->AddText(ImGui::GetFont(), box.size, ImVec2(box.p0.x + box.pad.x, box.p0.y + box.pad.y), text_color,
                  label.c_str());
}

void BackgroundLoading() {
    const u32 done = background_done, total = std::max(background_total.load(), 1u);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad,
                                   viewport->WorkPos.y + viewport->WorkSize.y - pad),
                            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.35f);
    ImGui::Begin("##background_loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextDisabled(ui_text("Loading shader cache %u%%"), u32(u64(done) * 100 / total));
    ImGui::End();
}

} // namespace

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    vulkan_instance = &instance;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "cfb";

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.92f;
    const ImVec4 accent = AccentColor();
    const ImVec4 accent_hot = AccentHotColor();
    style.Colors[ImGuiCol_CheckMark] = accent;
    style.Colors[ImGuiCol_SliderGrab] = accent;
    style.Colors[ImGuiCol_SliderGrabActive] = accent_hot;
    style.Colors[ImGuiCol_PlotHistogram] = accent;
    style.Colors[ImGuiCol_PlotHistogramHovered] = accent_hot;
    style.Colors[ImGuiCol_ButtonHovered] = accent;
    style.Colors[ImGuiCol_ButtonActive] = AccentPressedColor();
    style.Colors[ImGuiCol_HeaderHovered] = accent;
    style.Colors[ImGuiCol_HeaderActive] = AccentPressedColor();
    style.Colors[ImGuiCol_TabHovered] = accent;
    style.Colors[ImGuiCol_TabSelected] = accent;
    style.Colors[ImGuiCol_TabSelectedOverline] = accent_hot;
    style.Colors[ImGuiCol_FrameBgActive] = AccentSubtleColor();
    style.Colors[ImGuiCol_TextSelectedBg] = ImVec4(accent.x, accent.y, accent.z, 0.35f);
    style.Colors[ImGuiCol_NavCursor] = accent;

    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(cfb_font_ttf),
                                   int(cfb_font_ttf_end - cfb_font_ttf), 18.0f, &font_config);
    if (const auto* art = cfb_hud_prompt_artwork ? cfb_hud_prompt_artwork() : nullptr) {
        font_config.RasterizerMultiply = 1.25f;
        hud_prompt_font = io.Fonts->AddFontFromMemoryTTF(const_cast<uint8_t*>(art->font), art->font_size, 28.0f,
                                                        &font_config);
        ImFontAtlasRect rect;
        hud_prompt_icon = io.Fonts->AddCustomRect(art->width, art->height, &rect);
        if (hud_prompt_icon != ImFontAtlasRectId_Invalid) {
            io.Fonts->TexPixelsUseColors = io.Fonts->TexData->UseColors = true;
            const size_t stride = size_t(art->width) * 4;
            for (int y = 0; y < art->height; ++y) {
                std::memcpy(io.Fonts->TexData->GetPixelsAt(rect.x, rect.y + y), art->rgba + y * stride, stride);
            }
        }
    }

    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    // Font atlas plus the save list pictures (up to 33, and a closed list's until freed).
    info.DescriptorPoolSize = 128;
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Runtime UI: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
}

// imgui_mutex held. The backend frees a texture some frames after its last use.
void RetireChoiceTextures() {
    for (ImTextureData* tex : choice_textures) {
        if (tex) {
            tex->WantDestroyNextFrame = true;
            choice_retired.push_back(tex);
        }
    }
    choice_textures.clear();
    choice_pictures.clear();
    choice_retiring = !choice_retired.empty();
}

// imgui_mutex held, before NewFrame: new pictures become textures, destroyed ones are freed.
void UpdateChoiceTextures() {
    if (!choice_pictures.empty()) {
        choice_textures.assign(choice_pictures.size(), nullptr);
        for (size_t i = 0; i < choice_pictures.size(); ++i) {
            const CfbPng::Image& picture = choice_pictures[i];
            if (picture.rgba.empty()) {
                continue;
            }
            ImTextureData* tex = IM_NEW(ImTextureData)();
            tex->Create(ImTextureFormat_RGBA32, picture.width, picture.height);
            std::memcpy(tex->GetPixels(), picture.rgba.data(), picture.rgba.size());
            ImGui::RegisterUserTexture(tex);
            choice_textures[i] = tex;
        }
        choice_pictures.clear();
    }
    std::erase_if(choice_retired, [](ImTextureData* tex) {
        if (tex->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(tex);
        IM_DELETE(tex);
        return true;
    });
    choice_retiring = !choice_retired.empty();
}

// The save list takes the keys and buttons that move and confirm; the rest stays with the game
// (held neutral by CapturesInput).
// Moves or closes the list (lock held). finish: 1 accept, 2 cancel.
void ChoiceStep(int move, int finish) {
    if (!choice_active) {
        return;
    }
    const int count = int(choice_items.size());
    if (move && count) {
        choice_index = (choice_index + move + count) % count;
    }
    if (finish) {
        choice_result = finish == 1 && count ? choice_index : -2;
        choice_active = false;
        RetireChoiceTextures();
    }
}

// The runtime's buttons for the list (gamepad and keyboard as mapped, scripted input, the left
// stick as up/down), polled every frame: the game may stop reading the pad during the dialog and
// raw window events depend on focus. Holding up or down repeats.
uint32_t (*choice_input)() = nullptr;

void PollChoiceInput() {
    static std::mutex poll_mutex; // the present thread and the game thread both poll
    std::scoped_lock poll_lock{poll_mutex};
    static uint32_t previous = 0;
    static bool open = false;
    static std::chrono::steady_clock::time_point repeat_at{};
    if (!choice_input) {
        return;
    }
    if (!choice_active) {
        open = false;
        return;
    }
    const uint32_t buttons = choice_input();
    const auto now = std::chrono::steady_clock::now();
    if (!open) { // buttons held when the list opened (the press that opened it) wait for release
        open = true;
        previous = buttons;
        return;
    }
    constexpr uint32_t Up = 0x10, Down = 0x40, Circle = 0x2000, Cross = 0x4000;
    const uint32_t pressed = buttons & ~previous;
    previous = buttons;
    int move = (pressed & Up) ? -1 : (pressed & Down) ? 1 : 0;
    if (move) {
        repeat_at = now + std::chrono::milliseconds(400);
    } else if ((buttons & (Up | Down)) && now >= repeat_at) {
        move = (buttons & Up) ? -1 : 1;
        repeat_at = now + std::chrono::milliseconds(120);
    }
    const int finish = (pressed & Cross) ? 1 : (pressed & Circle) ? 2 : 0;
    if (move || finish) {
        std::scoped_lock lock{imgui_mutex};
        ChoiceStep(move, finish);
    }
}

bool HandleChoiceEvent(const SDL_Event& event) {
    int move = 0, finish = 0; // finish: 1 accept, 2 cancel
    if (event.type == SDL_EVENT_KEY_DOWN) {
        const SDL_Keycode key = event.key.key;
        move = key == SDLK_UP || key == SDLK_W ? -1 : key == SDLK_DOWN || key == SDLK_S ? 1 : 0;
        finish = key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE ? 1
                 : key == SDLK_ESCAPE || key == SDLK_BACKSPACE                   ? 2
                                                                                 : 0;
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (choice_input) {
            return true; // PollChoiceInput reads the gamepad
        }
        const u8 button = event.gbutton.button;
        move = button == SDL_GAMEPAD_BUTTON_DPAD_UP ? -1 : button == SDL_GAMEPAD_BUTTON_DPAD_DOWN ? 1 : 0;
        finish = button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : button == SDL_GAMEPAD_BUTTON_EAST ? 2 : 0;
    } else {
        return event.type == SDL_EVENT_KEY_UP || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
    }
    ChoiceStep(move, finish);
    return true;
}

void SetChoiceInput(uint32_t (*buttons)()) {
    choice_input = buttons;
}

int NoClothesSceneCount() {
    return cfb_no_clothes_scene_count ? int(cfb_no_clothes_scene_count()) : 0;
}

void MoveNoClothesScene(int delta) {
    const int count = NoClothesSceneCount();
    if (count <= 0) return;
    nc_scene_index = (nc_scene_index + delta + count) % count;
}

void ConfirmNoClothesScene() {
    if (cfb_no_clothes_scene_request) cfb_no_clothes_scene_request(size_t(nc_scene_index));
    nc_scenes_open = false;
}

bool HandleNoClothesEvent(const SDL_Event& event) {
    if (event.type == SDL_EVENT_KEY_DOWN) {
        if (event.key.repeat) return true;
        const SDL_Keycode key = event.key.key;
        if (key == SDLK_UP || key == SDLK_W) MoveNoClothesScene(-1);
        else if (key == SDLK_DOWN || key == SDLK_S) MoveNoClothesScene(1);
        else if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) ConfirmNoClothesScene();
        else if (key == SDLK_ESCAPE || key == SDLK_BACKSPACE || event.key.scancode == SDL_SCANCODE_F9)
            nc_scenes_open = false;
        return true;
    }
    if (event.type == SDL_EVENT_KEY_UP) return true;
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_UP) MoveNoClothesScene(-1);
        else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_DOWN) MoveNoClothesScene(1);
        else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) ConfirmNoClothesScene();
        else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) nc_scenes_open = false;
        return true;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) return true;
    return false;
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) return false;
    if (nc_scenes_open) return HandleNoClothesEvent(event);
    if (!choice_active && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
        event.key.scancode == SDL_SCANCODE_F9 && cfb_no_clothes_scenes_enabled &&
        cfb_no_clothes_scenes_enabled()) {
        nc_scenes_open = true;
        nc_scene_index = 0;
        return true;
    }
    if (!choice_active) return false;
    return HandleChoiceEvent(event);
}

void SetBackgroundLoading(u32 done, u32 total) {
    background_done = done;
    background_total = total;
}

void SetLoading(bool active, u32 done, u32 total) {
    loading_done = done;
    loading_total = total;
    loading = active;
}

bool Visible() {
    if (!initialized) return false;
    online_shown = runtime_online_menu_view && runtime_online_menu_view(&online_view);
    const auto& s = CfbSettings::Get();
    return online_shown || loading || background_total || text_entry_active || choice_active || nc_scenes_open ||
           choice_retiring || s.show_fps || toast_queue.Busy();
}

void SetDisplayScale(float scale) {
    display_scale = scale > 0.0f ? scale : 1.0f;
}

bool CapturesInput() {
    return text_entry_active || choice_active || nc_scenes_open;
}

void BeginChoice(const std::string& title, const std::vector<std::string>& items,
                 std::vector<CfbPng::Image> pictures, int focus) {
    std::scoped_lock lock{imgui_mutex};
    RetireChoiceTextures();
    choice_pictures = std::move(pictures);
    choice_pictures.resize(items.size());
    choice_title = title;
    choice_items = items;
    choice_index = focus >= 0 && focus < int(items.size()) ? focus : 0;
    choice_result = -1;
    choice_active = true;
}

int PollChoice() {
    return choice_result;
}

void SetTextEntry(bool active, const std::string& prompt, const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
    text_entry_active = active;
    text_entry_prompt = prompt;
    text_entry_text = text;
}

void LogPresent(bool repeat) {
    if (repeat) {
        repeated_frames.fetch_add(1, std::memory_order_relaxed);
    }
    presented_frames.fetch_add(1, std::memory_order_relaxed);
}

void LogGuestFlip() {
    guest_flips.fetch_add(1, std::memory_order_relaxed);
}

CfbFrameReport::Counters FrameCounters() {
    CfbGpuEngineSample engine{};
    const bool sampled = CfbFrameReport::Engine().Sample(engine);
    return {.guest_flips = guest_flips.load(std::memory_order_relaxed),
            .presents = presented_frames.load(std::memory_order_relaxed),
            .repeats = repeated_frames.load(std::memory_order_relaxed),
            .simulation_ticks = sampled ? engine.frame_count : 0};
}

void PostTrophy(int id, int grade, const std::string& name, const std::string& icon_path) {
    if (!CfbSettings::Get().trophy_notifications) {
        return;
    }
    std::scoped_lock lock{toast_feeder_mutex};
    if (!toast_feeder) {
        toast_feeder = new CfbTrophyToast::Feeder(toast_queue, [](const std::string& path, CfbPng::Image& out) {
            return CfbPng::LoadRgba(path.c_str(), out);
        });
    }
    toast_feeder->Post({id, grade, name, icon_path});
}

void Shutdown() {
    std::scoped_lock lock{imgui_mutex};
    toast_queue.Clear();
    if (ToastIcon* icon = std::exchange(toast_icon, nullptr)) {
        ImGui_ImplVulkan_RemoveTexture(icon->set);
        delete icon;
    }
    toast_serial = 0;
}

void SetGameViewport(float x, float y, float width, float height) {
    g_game_viewport = {x, y, width, height, true};
}

void ClearGameViewport() { g_game_viewport.valid = false; }

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent, Vulkan::Scheduler& scheduler) {
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_render).count();
    last_render = now;
    PollChoiceInput();
    std::scoped_lock lock{imgui_mutex};
    UpdateCounterText(now);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1).
    const float scale = std::max(float(extent.height) / 1080.0f, 0.75f);
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
        style.FontScaleMain = scale;
        base_scale = scale;
    }

    UpdateChoiceTextures();
    const CfbTrophyToast::Queue::Shown toast = toast_queue.Update(SteadySeconds());
    if (toast.serial != toast_serial) {
        toast_serial = toast.serial;
        RetireToastIcon(scheduler);
        if (toast.toast && !toast.toast->icon.rgba.empty()) {
            UploadToastIcon(cmdbuf, scheduler, toast.toast->icon);
        }
    }
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    if (loading) {
        LoadingScreen();
    }
    if (CfbSettings::Get().show_fps) {
        FpsCounter();
    }
    if (toast.toast) {
        TrophyNotice(*toast.toast, toast.opacity);
    }
    if (background_total && !loading) {
        BackgroundLoading();
    }
    if (text_entry_active) {
        TextEntryBox();
    }
    if (choice_active) {
        ChoiceBox();
    }
    if (nc_scenes_open) {
        NoClothesSceneList();
    }
    if (online_shown) {
        OnlineOverlay(online_view);
    }
    ImGui::Render();

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

} // namespace CfbOverlay
