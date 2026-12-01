// The game window. It is created, and its events are pumped, on the window thread (cfbgpu.cpp).
#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include "common/types.h"
#include "cfb_cursor.h"
#include "cfb_exit_request.h"
#include "cfb_frame_report.h"
#include "cfb_present.h"

struct SDL_Window;
union SDL_Event;

namespace Frontend {

enum class WindowSystemType : u8 { Headless, Windows, X11, Wayland, Metal };

struct WindowSystemInfo {
    void* display_connection = nullptr;
    void* render_surface = nullptr;
    float render_surface_scale = 1.0f;
    WindowSystemType type = WindowSystemType::Headless;
};

class WindowSDL {
public:
    WindowSDL(s32 width, s32 height, const char* title);
    ~WindowSDL();
    s32 GetWidth() const { return width.load(std::memory_order_relaxed); }
    s32 GetHeight() const { return height.load(std::memory_order_relaxed); }
    /// Minimized or hidden as of the window thread's last event pass; any thread.
    CfbPresent::WindowVisibility Visibility() const {
        return CfbPresent::WindowVisibility::Unpack(visibility.load(std::memory_order_relaxed));
    }
    SDL_Window* GetSDLWindow() const { return window; }
    WindowSystemInfo GetWindowInfo() const { return window_info; }
    bool IsOpen() const { return is_open.load(std::memory_order_relaxed); }
    /// Exit Game: closes the window as the player's own close does, once no save data is mounted; any thread. True
    /// for the first request.
    bool RequestClose() { return exit_request.Request(); }
    /// Processes pending window events. Returns false once the user closed the window.
    bool PollEvents();
    /// Keyboard text entry for the system IME dialog; typed text shows in the title bar.
    void BeginTextInput(const std::string& initial, const std::string& prompt);
    /// 0 while typing, 1 confirmed (Enter), 2 cancelled (Escape); text is UTF-8.
    int PollTextInput(std::string& text);

private:
    std::atomic<s32> width, height;
    std::atomic<u8> visibility{0};
    std::atomic<bool> is_open{true};
    CfbExitRequest::State exit_request;
    bool exit_waiting_logged{}; ///< window thread
    std::mutex text_mutex;
    bool text_requested{}, text_active{};
    int display_mode = -1; ///< applied CfbSettings display mode (window thread)
    struct PadActivity {
        CfbCursor::ControllerState state;
        CfbCursor::ControllerActivityFilter filter;
    };
    void ApplyDisplayMode(int mode);
    void PollExitRequest();
    void ToggleBorderless();
    void UpdateFpsTitle();
    void UpdateDisplayRefresh();
    void UpdateCursor();
    bool TrackControllerEvent(const SDL_Event& event);
    std::unordered_map<u32, PadActivity> pad_activity; ///< window thread
    CfbCursor::State cursor; ///< window thread
    CfbCursor::PointerMotionFilter pointer_motion; ///< window thread
    void RefreshTitle();
    std::chrono::steady_clock::time_point fps_started{};
    CfbFrameReport::Counters fps_counters{};
    double fps = -1.0;           ///< the game's frame rate shown in the title; negative: none
    double presented_fps = -1.0; ///< presents per second shown beside it when they differ
    double simulation_fps = -1.0; ///< 60 FPS (Experimental): the game's logic steps per second
    std::string title_shown;
    int text_state{};
    std::string text, text_prompt, base_title;
    void UpdateTextTitle();
    SDL_Window* window{};
    WindowSystemInfo window_info{};
};

} // namespace Frontend
