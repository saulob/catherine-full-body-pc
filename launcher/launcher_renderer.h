// Which SDL renderer the launcher window uses, how each attempt proves itself with the launcher's real first frame, and
// the order its window, renderer, Dear ImGui and content are opened and released in.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "frame_pacer.h"

namespace cfb {

inline constexpr std::string_view kSoftwareRenderer = "software";
inline constexpr std::string_view kDirect3D11Renderer = "direct3d11";
inline constexpr std::string_view kAutoRenderer = "auto";

// --launcher-renderer: "auto" (the order below) or "software", the recovery mode that never creates an accelerated
// renderer. Only the launcher's own windows of that run; never saved.
inline std::optional<std::string_view> ParseLauncherRenderer(std::string_view value) {
    if (value == kAutoRenderer) {
        return kAutoRenderer;
    }
    if (value == kSoftwareRenderer) {
        return kSoftwareRenderer;
    }
    return std::nullopt;
}

// SDL renderer names to try in order; an empty name lets SDL pick its first working renderer.
inline std::vector<std::string_view> LauncherRendererOrder(bool windows, std::string_view request = kAutoRenderer) {
    if (request == kSoftwareRenderer) {
        return {kSoftwareRenderer};
    }
    if (windows) {
        return {kDirect3D11Renderer, kSoftwareRenderer};
    }
    return {"", kSoftwareRenderer};
}

// System modules a renderer loads that must stay mapped until the process exits. SDL unloads d3d11.dll right after the
// device's last Release, while an NVIDIA driver thread can still be returning through it.
inline std::vector<std::string_view> RendererModulesToPin(std::string_view renderer) {
    if (renderer == kDirect3D11Renderer) {
        return {"d3d11.dll", "dxgi.dll"};
    }
    return {};
}

inline std::string RendererAttemptLabel(std::string_view name) {
    return name.empty() ? "accelerated" : std::string(name);
}

enum class GraphicsStage {
    kPin,
    kWindow,
    kRenderer,
    kImGuiContext,
    kImGuiPlatform,
    kImGuiRenderer,
    kProbeTexture,
    kProbeClear,
    kProbeDraw,
    kProbePresent,
    kResources,
    kFontAtlas,
    kClear,
    kDraw,
    kPresent,
};

inline const char* GraphicsStageName(GraphicsStage stage) {
    switch (stage) {
    case GraphicsStage::kPin: return "pin";
    case GraphicsStage::kWindow: return "window";
    case GraphicsStage::kRenderer: return "renderer";
    case GraphicsStage::kImGuiContext: return "imgui_context";
    case GraphicsStage::kImGuiPlatform: return "imgui_platform";
    case GraphicsStage::kImGuiRenderer: return "imgui_renderer";
    case GraphicsStage::kProbeTexture: return "probe_texture";
    case GraphicsStage::kProbeClear: return "probe_clear";
    case GraphicsStage::kProbeDraw: return "probe_draw";
    case GraphicsStage::kProbePresent: return "probe_present";
    case GraphicsStage::kResources: return "resources";
    case GraphicsStage::kFontAtlas: return "font_atlas";
    case GraphicsStage::kClear: return "clear";
    case GraphicsStage::kDraw: return "draw";
    case GraphicsStage::kPresent: return "present";
    }
    return "unknown";
}

// A failed present of the real first frame is drawn and presented again, up to this many presents.
inline constexpr int kFirstFrameAttempts = 3;

// The SDL, Dear ImGui, module and launcher content calls behind the launcher window; the host makes them, the tests fake
// them.
class LauncherGraphicsOps {
public:
    virtual ~LauncherGraphicsOps() = default;
    virtual void BeginAttempt(std::string_view name) = 0;
    virtual void EndAttempt(bool accepted) = 0;
    virtual bool PinModule(std::string_view module) = 0;
    virtual bool OpenWindow() = 0;  // hidden
    virtual bool CreateRenderer(std::string_view name) = 0;
    virtual bool CreateImGuiContext() = 0;
    virtual bool InitImGuiPlatform() = 0;
    virtual bool InitImGuiRenderer() = 0;
    // A synthetic frame first: one texture, one clear, one draw and one present, before any launcher content is loaded.
    virtual bool CreateProbeTexture() = 0;
    virtual bool UploadProbeTexture() = 0;
    virtual bool DrawProbeTexture() = 0;
    virtual void DestroyProbeTexture() = 0;
    // Then the launcher itself: fonts, required textures and pages, and its real first frame. Optional art degrades
    // inside LoadResources and does not fail it.
    virtual bool LoadResources() = 0;
    virtual void BuildFrame() = 0;
    virtual bool UploadFrameTextures() = 0;  // the font atlas and any texture Dear ImGui still has to create
    virtual bool DrawFrame() = 0;
    virtual void ReleaseResources() = 0;
    virtual bool ClearFrame() = 0;
    virtual bool PresentFrame() = 0;
    virtual void DestroyTextures() = 0;
    virtual void ShutdownImGuiRenderer() = 0;
    virtual void ShutdownImGuiPlatform() = 0;
    virtual void DestroyImGuiContext() = 0;
    virtual void DestroyRenderer() = 0;
    virtual void DestroyWindow() = 0;
    virtual void QuitSdl() = 0;
    virtual std::string LastError() = 0;
};

// What is open, so that a release undoes exactly that, once.
struct LauncherGraphics {
    bool sdl = false;
    bool window = false;
    bool renderer = false;
    bool imgui = false;
    bool imgui_platform = false;
    bool imgui_renderer = false;
    bool probe_texture = false;
    bool resources = false;
};

struct RendererAttempt {
    std::string name;
    GraphicsStage stage = GraphicsStage::kRenderer;
    std::string error;
};

struct GraphicsOpen {
    std::string requested{kAutoRenderer};
    std::vector<RendererAttempt> failed;  // attempts that did not present the launcher's first frame, in order
    std::string renderer;                 // the attempt that did
    bool fallback = false;
    int pinned = 0;                       // modules kept loaded for the rest of the process
    int presents = 0;                     // presents the accepted first frame took
    std::optional<GraphicsStage> failure; // the last failed attempt's stage when none worked

    bool ok() const { return !failure; }
};

// Launcher content, textures, Dear ImGui's backends and context, renderer, then the window: what one attempt opened.
// SDL stays.
inline void DiscardRendererAttempt(LauncherGraphics& open, LauncherGraphicsOps& ops) {
    if (open.resources) {
        ops.ReleaseResources();
        open.resources = false;
    }
    if (open.probe_texture) {
        ops.DestroyProbeTexture();
        open.probe_texture = false;
    }
    if (open.renderer) {
        ops.DestroyTextures();
    }
    if (open.imgui_renderer) {
        ops.ShutdownImGuiRenderer();
        open.imgui_renderer = false;
    }
    if (open.imgui_platform) {
        ops.ShutdownImGuiPlatform();
        open.imgui_platform = false;
    }
    if (open.imgui) {
        ops.DestroyImGuiContext();
        open.imgui = false;
    }
    if (open.renderer) {
        ops.DestroyRenderer();
        open.renderer = false;
    }
    if (open.window) {
        ops.DestroyWindow();
        open.window = false;
    }
}

namespace renderer_detail {
inline std::optional<RendererAttempt> Fail(std::string_view name, GraphicsStage stage, std::string error) {
    return RendererAttempt{RendererAttemptLabel(name), stage, std::move(error)};
}

// Modules are pinned before the renderer exists, so no teardown of this attempt or a later one can unload them.
inline std::optional<RendererAttempt> OpenAttempt(LauncherGraphics& open, LauncherGraphicsOps& ops, std::string_view name,
                                                  int& pinned, int& presents) {
    for (const std::string_view module : RendererModulesToPin(name)) {
        if (!ops.PinModule(module)) {
            return Fail(name, GraphicsStage::kPin, "cannot keep " + std::string(module) + " loaded");
        }
        ++pinned;
    }
    const auto step = [&](bool done, GraphicsStage stage) {
        return done ? std::nullopt : Fail(name, stage, ops.LastError());
    };
    if (!open.window) {
        if (auto failed = step(open.window = ops.OpenWindow(), GraphicsStage::kWindow)) return failed;
    }
    if (auto failed = step(open.renderer = ops.CreateRenderer(name), GraphicsStage::kRenderer)) return failed;
    if (auto failed = step(open.imgui = ops.CreateImGuiContext(), GraphicsStage::kImGuiContext)) return failed;
    if (auto failed = step(open.imgui_platform = ops.InitImGuiPlatform(), GraphicsStage::kImGuiPlatform)) return failed;
    if (auto failed = step(open.imgui_renderer = ops.InitImGuiRenderer(), GraphicsStage::kImGuiRenderer)) return failed;
    if (auto failed = step(open.probe_texture = ops.CreateProbeTexture(), GraphicsStage::kProbeTexture)) return failed;
    if (auto failed = step(ops.UploadProbeTexture(), GraphicsStage::kProbeTexture)) return failed;
    if (auto failed = step(ops.ClearFrame(), GraphicsStage::kProbeClear)) return failed;
    if (auto failed = step(ops.DrawProbeTexture(), GraphicsStage::kProbeDraw)) return failed;
    if (auto failed = step(ops.PresentFrame(), GraphicsStage::kProbePresent)) return failed;
    ops.DestroyProbeTexture();
    open.probe_texture = false;

    if (auto failed = step(open.resources = ops.LoadResources(), GraphicsStage::kResources)) return failed;
    std::string present_error;
    for (presents = 1; presents <= kFirstFrameAttempts; ++presents) {
        ops.BuildFrame();
        if (auto failed = step(ops.UploadFrameTextures(), GraphicsStage::kFontAtlas)) return failed;
        if (auto failed = step(ops.ClearFrame(), GraphicsStage::kClear)) return failed;
        if (auto failed = step(ops.DrawFrame(), GraphicsStage::kDraw)) return failed;
        if (ops.PresentFrame()) {
            return std::nullopt;
        }
        present_error = ops.LastError();
    }
    presents = kFirstFrameAttempts;
    return Fail(name, GraphicsStage::kPresent, present_error);
}
} // namespace renderer_detail

// Opens the first renderer of `order` that presents the launcher's real first frame, with Dear ImGui and the launcher's
// content on it; the window is still hidden then. A failed attempt releases what it opened, window included, and the
// next one starts on a new window. After a total failure only SDL is left open.
inline GraphicsOpen OpenLauncherGraphics(LauncherGraphics& open, LauncherGraphicsOps& ops,
                                         const std::vector<std::string_view>& order) {
    GraphicsOpen result;
    for (size_t i = 0; i < order.size(); ++i) {
        ops.BeginAttempt(order[i]);
        std::optional<RendererAttempt> failed =
            renderer_detail::OpenAttempt(open, ops, order[i], result.pinned, result.presents);
        if (!failed) {
            ops.EndAttempt(true);
            result.renderer = RendererAttemptLabel(order[i]);
            result.fallback = i > 0;
            result.failure.reset();
            return result;
        }
        result.failure = failed->stage;
        result.failed.push_back(std::move(*failed));
        DiscardRendererAttempt(open, ops);
        ops.EndAttempt(false);
    }
    result.presents = 0;
    if (order.empty()) {
        result.failure = GraphicsStage::kRenderer;
    }
    return result;
}

// Everything an attempt opened, then SDL. Safe to repeat.
inline void ReleaseLauncherGraphics(LauncherGraphics& open, LauncherGraphicsOps& ops) {
    DiscardRendererAttempt(open, ops);
    if (open.sdl) {
        ops.QuitSdl();
        open.sdl = false;
    }
}

// One line of at most `limit` bytes for the log.
inline std::string LogText(std::string_view text, size_t limit = 200) {
    std::string line;
    for (const char c : text.substr(0, limit)) {
        line += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
    }
    return line.empty() ? "unknown error" : line;
}

inline std::string RendererRequestLine(std::string_view requested, const std::vector<std::string_view>& order) {
    std::string tried;
    for (const std::string_view name : order) {
        tried += (tried.empty() ? "" : ",") + RendererLabel(RendererAttemptLabel(name));
    }
    return "Launcher: renderer requested=" + std::string(requested) + " order=" + tried;
}

inline std::string RendererAttemptLine(const RendererAttempt& attempt) {
    return "Launcher: renderer attempt=" + RendererLabel(attempt.name) + " result=failed stage=" +
           GraphicsStageName(attempt.stage) + " reason=" + LogText(attempt.error);
}

inline std::string RendererSelectedLine(std::string_view renderer, const std::vector<std::string_view>& order,
                                        const GraphicsOpen& opened) {
    std::string tried;
    for (const std::string_view name : order) {
        tried += (tried.empty() ? "" : ",") + RendererLabel(RendererAttemptLabel(name));
    }
    std::string line = "Launcher telemetry: renderer_selected renderer=" + RendererLabel(renderer) +
                       " requested=" + opened.requested + " order=" + tried + " fallback=" + (opened.fallback ? "1" : "0") +
                       " pinned_modules=" + std::to_string(opened.pinned);
    if (opened.fallback && !opened.failed.empty()) {
        line += " fallback_from=" + RendererLabel(opened.failed.front().name) +
                " fallback_stage=" + GraphicsStageName(opened.failed.front().stage);
    }
    return line;
}

} // namespace cfb
