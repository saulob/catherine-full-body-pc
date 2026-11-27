// Which SDL renderer the launcher window uses, and the order its renderer and Dear ImGui are opened and released in.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "frame_pacer.h"

namespace cfb {

inline constexpr std::string_view kSoftwareRenderer = "software";

// SDL renderer names to try in order; an empty name lets SDL pick its first working renderer. Windows creates no
// Direct3D device: one created here can crash in the NVIDIA driver's threads when it is torn down.
inline std::vector<std::string_view> LauncherRendererOrder(bool windows) {
    if (windows) {
        return {kSoftwareRenderer};
    }
    return {"", kSoftwareRenderer};
}

inline std::string RendererAttemptLabel(std::string_view name) {
    return name.empty() ? "accelerated" : std::string(name);
}

enum class GraphicsStage { kRenderer, kImGuiContext, kImGuiPlatform, kImGuiRenderer };

inline const char* GraphicsStageName(GraphicsStage stage) {
    switch (stage) {
    case GraphicsStage::kRenderer: return "renderer";
    case GraphicsStage::kImGuiContext: return "imgui_context";
    case GraphicsStage::kImGuiPlatform: return "imgui_platform";
    case GraphicsStage::kImGuiRenderer: return "imgui_renderer";
    }
    return "unknown";
}

// The SDL and Dear ImGui calls behind the launcher window; the host makes them, the tests fake them.
class LauncherGraphicsOps {
public:
    virtual ~LauncherGraphicsOps() = default;
    virtual bool CreateRenderer(std::string_view name) = 0;
    virtual bool CreateImGuiContext() = 0;
    virtual bool InitImGuiPlatform() = 0;
    virtual bool InitImGuiRenderer() = 0;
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
};

struct RendererAttempt {
    std::string name;
    std::string error;
};

struct GraphicsOpen {
    std::vector<RendererAttempt> failed;  // renderers that could not be created, in order
    std::string renderer;                 // the attempt that was created
    bool fallback = false;
    std::optional<GraphicsStage> failure;

    bool ok() const { return !failure; }
};

// Creates the first renderer of `order` that works on the open window, then Dear ImGui on it. After a failure the
// caller releases what was opened.
inline GraphicsOpen OpenLauncherGraphics(LauncherGraphics& open, LauncherGraphicsOps& ops,
                                         const std::vector<std::string_view>& order) {
    GraphicsOpen result;
    for (size_t i = 0; i < order.size() && !open.renderer; ++i) {
        if (ops.CreateRenderer(order[i])) {
            open.renderer = true;
            result.renderer = RendererAttemptLabel(order[i]);
            result.fallback = i > 0;
        } else {
            result.failed.push_back({RendererAttemptLabel(order[i]), ops.LastError()});
        }
    }
    if (!open.renderer) {
        result.failure = GraphicsStage::kRenderer;
    } else if (!(open.imgui = ops.CreateImGuiContext())) {
        result.failure = GraphicsStage::kImGuiContext;
    } else if (!(open.imgui_platform = ops.InitImGuiPlatform())) {
        result.failure = GraphicsStage::kImGuiPlatform;
    } else if (!(open.imgui_renderer = ops.InitImGuiRenderer())) {
        result.failure = GraphicsStage::kImGuiRenderer;
    }
    return result;
}

// Textures, Dear ImGui's backends and context, renderer, window, then SDL: each only if it is open. Safe to repeat.
inline void ReleaseLauncherGraphics(LauncherGraphics& open, LauncherGraphicsOps& ops) {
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
    if (open.sdl) {
        ops.QuitSdl();
        open.sdl = false;
    }
}

inline std::string RendererSelectedLine(std::string_view renderer, const std::vector<std::string_view>& order,
                                        const GraphicsOpen& opened) {
    std::string tried;
    for (const std::string_view name : order) {
        tried += (tried.empty() ? "" : ",") + RendererLabel(RendererAttemptLabel(name));
    }
    std::string line = "Launcher telemetry: renderer_selected renderer=" + RendererLabel(renderer) + " order=" + tried +
                       " fallback=" + (opened.fallback ? "1" : "0");
    if (opened.fallback && !opened.failed.empty()) {
        line += " fallback_from=" + RendererLabel(opened.failed.front().name);
    }
    return line;
}

} // namespace cfb
