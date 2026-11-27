// The launcher's window: SDL3, an SDL renderer and Dear ImGui. It exists only until Play or Quit, before the loader
// creates the game window and its Vulkan presenter, so only one SDL window and one ImGui context are alive at a time.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include "frame_pacer.h"
#include "launcher_renderer.h"
#include "launcher_startup.h"
#include "launcher_window.h"
#include "placement.h"

struct SDL_Renderer;
struct SDL_Texture;
struct SDL_Window;

namespace cfb {

struct HostOptions {
    std::string title;
    int width = 1280;  // logical, scaled by the display's content scale
    int height = 720;
    int min_width = 900;
    int min_height = 560;
    std::optional<WindowPlacement> restore;  // its rectangle is used when it lies on a display
    bool hidden = false;                     // page screenshots without showing the window
};

class LauncherHost {
public:
    LauncherHost() = default;
    ~LauncherHost() { Close(); }
    LauncherHost(const LauncherHost&) = delete;
    LauncherHost& operator=(const LauncherHost&) = delete;

    // False when no window or renderer could be created; nothing is left open then.
    bool Open(const HostOptions& options);
    // Draws the first frame with `draw` while the window is still hidden, then shows it (RevealAfterFirstFrame). False
    // when no frame could be presented: the window was never shown and the caller closes the host.
    bool RevealFirstFrame(const ImVec4& clear, const std::function<void()>& draw);
    void Close();

    // Logs a launcher startup stage reached after Open.
    void StartupReached(LauncherStage stage, std::string_view detail = {});
    // One "Launcher placement:" line for the placement, with the display that holds its rectangle.
    void LogPlacement(std::string_view stage, const WindowPlacement& placement) const;

    // Handles the window's events (F11 switches the launcher's own fullscreen) and sleeps until the next frame is due, at
    // most 60 per second and none while minimized. False once the window was closed.
    bool WaitForFrame();
    // True once after the displays changed (added, removed, moved, rescaled), for a caller that lists them.
    bool TakeDisplaysChanged() { return std::exchange(displays_changed_, false); }

    // Between these two the caller draws the launcher with ImGui. A capture path saves the frame as a PNG. False when the
    // frame could not be presented.
    void BeginFrame();
    bool EndFrame(const ImVec4& clear, const char* capture_path = nullptr);

    bool Fullscreen() const;
    void SetFullscreen(bool fullscreen);
    std::optional<WindowState> State() const;

    // A picture for ImGui to draw (RGBA8, width * height * 4 bytes). The host owns it until Close; 0 when it could not be made.
    ImTextureID CreateTexture(const uint8_t* rgba, int width, int height);

    // The saved placement the window was opened with; its rectangle is empty when it no longer lay on a display.
    const std::optional<WindowPlacement>& Restored() const { return restored_; }

private:
    class GraphicsOps;
    class LoopOps;
    class FirstFrame;

    void Show();
    void SubmitFrame(const ImVec4& clear, const char* capture_path);
    bool PresentFrame();
    bool PumpEvents();
    bool Idle() const;
    void ConfigureVsync();
    void LogStartup(const std::optional<std::string>& line) const;
    WindowMetrics Metrics() const;
    void NoteDisplayChange();

    HostOptions size_;
    LauncherStartup startup_;
    std::optional<WindowPlacement> restored_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    ImGuiContext* imgui_ = nullptr;
    std::vector<SDL_Texture*> textures_;
    LauncherGraphics graphics_;
    bool hidden_ = false;
    bool shown_ = false;
    bool quit_ = false;
    bool display_event_ = false;
    bool displays_changed_ = false;
    int display_changes_ = 0;
    LauncherLoop loop_;
    std::string renderer_name_;
    std::string present_error_;
    int64_t frame_begin_ns_ = 0;
    int64_t submit_begin_ns_ = 0;
    int64_t submit_end_ns_ = 0;
};

} // namespace cfb
