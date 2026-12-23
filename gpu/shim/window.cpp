// The game window (SDL3) the Vulkan swapchain presents to.
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include <SDL3/SDL.h>
#include "common/assert.h"
#include "cfb_displays.h"
#include "cfb_instance.h"
#include "cfb_sdl_compat.h"
#include "cfb_window_fit.h"
#include "common/logging/log.h"
#include "sdl_window.h"
#include "cfb_overlay.h"
#include "cfb_graphics.h"
#include "cfb_settings.h"
#include "cfb_title.h"

extern "C" void runtime_log_flush(void);
// Weak: the video core is also linked into tests without the runtime.
extern "C" __attribute__((weak)) int runtime_savedata_pending(void);

namespace Frontend {
namespace {

// Without the input focus SDL drops pad and keyboard input and the mouse is released, so the
// window thread pumps events less often then (idle CPU); a request for it ends the wait at once.
std::mutex g_wake_mutex;
std::condition_variable g_wake_cv;
bool g_wake = false; ///< guarded by g_wake_mutex

void WakeWindowThread() {
    {
        std::scoped_lock lock{g_wake_mutex};
        g_wake = true;
    }
    g_wake_cv.notify_one();
}

// Window thread, after a pass over the events (the caller adds 2 ms): 8 ms between passes without
// the focus, 16 ms minimized.
void IdleInBackground(SDL_Window* window) {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    const bool minimized = (flags & SDL_WINDOW_MINIMIZED) != 0;
    if ((flags & SDL_WINDOW_INPUT_FOCUS) && !minimized) {
        return;
    }
    std::unique_lock lock{g_wake_mutex};
    g_wake_cv.wait_for(lock, std::chrono::milliseconds(minimized ? 14 : 6), [] { return g_wake; });
    g_wake = false;
}

// No window means no game: say why and exit with an error, not through UNREACHABLE (no crash, no abort).
[[noreturn]] void ExitNoWindow(const char* what, const char* sdl_error) {
    std::fprintf(stderr,
                 "Error: %s: %s\nNo display is available. Run from a graphical session "
                 "(DISPLAY for X11 or WAYLAND_DISPLAY for Wayland must be set).\n",
                 what, sdl_error && *sdl_error ? sdl_error : "unknown SDL error");
    std::fflush(stderr);
    runtime_log_flush();
    std::_Exit(1);
}

} // namespace

WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title) : width{width_}, height{height_} {
    // Gamepads are sampled by runtime_pad.c; their events are pumped here with the window's.
    cfb_prepare_sdl_gamepad();
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        ExitNoWindow("Cannot initialize SDL video", SDL_GetError());
    }
    // The launcher's Window size and Monitor settings; the same display list as its Monitor row.
    const auto& settings = CfbSettings::Get();
    const std::vector<cfb::Display> displays = cfb::ListDisplays();
    const cfb::Display* display = cfb::DisplayForSetting(displays, settings.monitor);
    int window_width = settings.requested_width > 0 ? settings.requested_width.load() : width_;
    int window_height = settings.requested_height > 0 ? settings.requested_height.load() : height_;
    int window_x = SDL_WINDOWPOS_CENTERED, window_y = SDL_WINDOWPOS_CENTERED;
    if (display) {
        cfb::FitToDisplay(window_width, window_height, *display);
        window_x = window_y = SDL_WINDOWPOS_CENTERED_DISPLAY(display->id);
    }
    SDL_PropertiesID props = SDL_CreateProperties();
    const std::string instance = cfb_instance_label();
    const std::string labelled = instance.empty() ? std::string(title) : std::string(title) + " [" + instance + "]";
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, labelled.c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, window_x);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, window_y);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, window_width);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, window_height);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
    base_title = labelled;
    title_shown = labelled;
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window) {
        ExitNoWindow("Cannot create the game window", SDL_GetError());
    }

    const char* driver = SDL_GetCurrentVideoDriver();
    const SDL_PropertiesID wp = SDL_GetWindowProperties(window);
#ifdef _WIN32
    if (driver && !std::strcmp(driver, "windows")) {
        window_info.type = WindowSystemType::Windows;
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    } else
#endif
    if (driver && !std::strcmp(driver, "x11")) {
        window_info.type = WindowSystemType::X11;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        window_info.render_surface = reinterpret_cast<void*>(SDL_GetNumberProperty(wp, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    } else if (driver && !std::strcmp(driver, "wayland")) {
        window_info.type = WindowSystemType::Wayland;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    } else {
        UNREACHABLE_MSG("Unsupported SDL video driver {}", driver ? driver : "(none)");
    }
    if (display) {
        // Hidden until the real title bar and frame are known, so the decorated window is fitted and centred once.
        cfb::WindowBorders borders;
        SDL_GetWindowBordersSize(window, &borders.top, &borders.left, &borders.bottom, &borders.right);
        const cfb::WindowFit fit = cfb::FitWindowToArea(window_width, window_height, borders, display->usable.x,
                                                        display->usable.y, display->usable.w, display->usable.h);
        window_width = fit.width;
        window_height = fit.height;
        SDL_SetWindowSize(window, fit.width, fit.height);
        SDL_SetWindowPosition(window, fit.x, fit.y);
    }
    ApplyDisplayMode(CfbSettings::Get().display_mode);
    SDL_ShowWindow(window);
    UpdateDisplayRefresh();
    float pointer_x = 0, pointer_y = 0;
    SDL_GetGlobalMouseState(&pointer_x, &pointer_y);
    pointer_motion.Moved(pointer_x, pointer_y);
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width = w;
    height = h;
    LOG_INFO(Frontend, "Window {}x{} on {}", w, h, driver);
    const std::string display_name = display && !display->name.empty() ? " (" + display->name + ")" : "";
    std::printf("Window: display %d of %zu%s, requested %dx%d, VSync %s, frame rate in title %s, "
                "resolution in title %s\n",
                display ? int(display - displays.data()) + 1 : 0, displays.size(), display_name.c_str(),
                window_width, window_height, settings.vsync ? "on" : "off", settings.show_fps_title ? "on" : "off",
                settings.show_resolution_title ? "on" : "off");
}

// Borderless is a desktop-sized fullscreen window, without a display mode change. Window thread only (SDL); the
// swapchain follows the size events.
void WindowSDL::ApplyDisplayMode(int mode) {
    display_mode = mode;
    const bool borderless = mode == CfbGraphics::Borderless;
    if (borderless && !SDL_SetWindowFullscreenMode(window, nullptr)) {
        LOG_WARNING(Frontend, "Borderless fullscreen: {}", SDL_GetError());
    }
    SDL_SetWindowFullscreen(window, borderless);
    SDL_SyncWindow(window);
    std::printf("Window: %s\n", CfbGraphics::DisplayModeNames[borderless ? CfbGraphics::Borderless : CfbGraphics::Windowed]);
}

WindowSDL::~WindowSDL() {
    SDL_ShowCursor();
    SDL_DestroyWindow(window);
}

void WindowSDL::BeginTextInput(const std::string& initial, const std::string& prompt) {
    {
        std::scoped_lock lock{text_mutex};
        text = initial;
        text_prompt = prompt;
        text_state = 0;
        text_requested = true;
    }
    WakeWindowThread();
}

int WindowSDL::PollTextInput(std::string& out) {
    std::scoped_lock lock{text_mutex};
    out = text;
    return text_state;
}

void WindowSDL::UpdateTextTitle() {
    RefreshTitle();
    CfbOverlay::SetTextEntry(text_active, text_prompt, text);
}

// Window thread. The title is the game's, then the render resolution, then the text being typed or the frame rate.
void WindowSDL::RefreshTitle() {
    const auto& settings = CfbSettings::Get();
    std::string entry;
    if (text_active) {
        entry = " \u2014 " + text_prompt + ": " + text + "_  (Enter = OK, Esc = cancel)";
    }
    const std::string title = CfbTitle::Compose({
        .base = base_title,
        .show_resolution = settings.show_resolution_title,
        .width = settings.image_width,
        .height = settings.image_height,
        .show_fps = settings.show_fps_title,
        .fps = fps,
        .presented_fps = presented_fps,
        .simulation_fps = simulation_fps,
        .entry = entry,
    });
    if (title != title_shown) {
        SDL_SetWindowTitle(window, title.c_str());
        title_shown = title;
    }
}

// The refresh of the display the window is on bounds the Frame rate's repeats (VSync on or off).
void WindowSDL::UpdateDisplayRefresh() {
    if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window))) {
        auto& refresh = CfbSettings::Get().display_refresh_hz;
        if (refresh.exchange(mode->refresh_rate) != mode->refresh_rate) {
            std::printf("Window: display refresh %.2f Hz\n", mode->refresh_rate);
        }
    }
}

// The game's frames and the presents per second, measured about once a second.
void WindowSDL::UpdateFpsTitle() {
    if (!CfbSettings::Get().show_fps_title) {
        fps = -1.0;
        presented_fps = -1.0;
        simulation_fps = -1.0;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const CfbFrameReport::Counters counters = CfbOverlay::FrameCounters();
    if (fps_started == std::chrono::steady_clock::time_point{}) {
        fps_started = now;
        fps_counters = counters;
        return;
    }
    const double elapsed = std::chrono::duration<double>(now - fps_started).count();
    if (elapsed < 1.0) {
        return;
    }
    const CfbFrameReport::Rates rates = CfbFrameReport::RatesBetween(fps_counters, counters, elapsed);
    fps = rates.game_fps;
    presented_fps = rates.presented_fps;
    simulation_fps = rates.simulation_fps;
    fps_started = now;
    fps_counters = counters;
}

// F11: Windowed and Borderless, saved as the Display mode like the launcher's row.
void WindowSDL::ToggleBorderless() {
    auto& mode = CfbSettings::Get().display_mode;
    mode = mode.load() == CfbGraphics::Windowed ? CfbGraphics::Borderless : CfbGraphics::Windowed;
    CfbSettings::SaveDisplayMode();
}

// Window thread. Visible while a game dialog needs it or focus is away; otherwise the last
// gameplay input device decides, in Windowed and Borderless alike.
void WindowSDL::UpdateCursor() {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    const bool focused =
        CfbCursor::HasGameplayFocus((flags & SDL_WINDOW_INPUT_FOCUS) != 0, (flags & SDL_WINDOW_MINIMIZED) != 0);
    if (const auto visible = cursor.Update(true, focused, CfbOverlay::CapturesInput())) {
        if (*visible) {
            SDL_ShowCursor();
        } else {
            SDL_HideCursor();
        }
    }
}

// Window thread. Only the gamepads runtime_pad.c opened produce these events.
bool WindowSDL::TrackControllerEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
        pad_activity.erase(event.gdevice.which);
        return false;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        PadActivity& pad = pad_activity[event.gbutton.which];
        const u32 bit = event.gbutton.button < 32 ? 1u << event.gbutton.button : 0u;
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            pad.state.buttons |= bit;
        } else {
            pad.state.buttons &= ~bit;
        }
        return pad.filter.Update(pad.state);
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        PadActivity& pad = pad_activity[event.gaxis.which];
        switch (event.gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX: pad.state.left_x = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_LEFTY: pad.state.left_y = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_RIGHTX: pad.state.right_x = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_RIGHTY: pad.state.right_y = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: pad.state.left_trigger = event.gaxis.value; break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: pad.state.right_trigger = event.gaxis.value; break;
        default: return false;
        }
        return pad.filter.Update(pad.state);
    }
    default:
        return false;
    }
}

void WindowSDL::PollExitRequest() {
    if (!exit_request.Requested()) {
        return;
    }
    const uint64_t now_ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    const int saving = runtime_savedata_pending ? runtime_savedata_pending() : 0;
    const CfbExitRequest::Step step = exit_request.Poll(now_ms, saving);
    if (step == CfbExitRequest::Step::kWaitingForSave && !exit_waiting_logged) {
        exit_waiting_logged = true;
        std::printf("Closing the game: waiting for the save data being written\n");
    } else if ((step == CfbExitRequest::Step::kClose || step == CfbExitRequest::Step::kCloseSaveStillMounted) &&
               is_open.exchange(false)) {
        std::printf("Closing the game: the window closes%s\n",
                    step == CfbExitRequest::Step::kCloseSaveStillMounted ? " (save data still being written after the wait)" : "");
    }
}

bool WindowSDL::PollEvents() {
    PollExitRequest();
    {
        std::scoped_lock lock{text_mutex};
        if (text_requested) { // SDL text input must be toggled from the window thread
            text_requested = false;
            text_active = true;
            SDL_StartTextInput(window);
            UpdateTextTitle();
        }
    }
    if (const int mode = CfbSettings::Get().display_mode; mode != display_mode) {
        ApplyDisplayMode(mode);
    }
    UpdateFpsTitle();
    RefreshTitle();
    CfbOverlay::SetDisplayScale(SDL_GetWindowDisplayScale(window));
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        const bool ui = CfbOverlay::CapturesInput();
        const bool controller_activity = TrackControllerEvent(event);
        if (text_active && (event.type == SDL_EVENT_TEXT_INPUT || event.type == SDL_EVENT_KEY_DOWN)) {
            std::scoped_lock lock{text_mutex};
            if (event.type == SDL_EVENT_TEXT_INPUT) {
                text += event.text.text;
            } else if (event.key.key == SDLK_BACKSPACE && !text.empty()) {
                size_t cut = text.size() - 1; // drop one UTF-8 code point
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
                text.erase(cut);
            } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_ESCAPE) {
                text_state = event.key.key == SDLK_ESCAPE ? 2 : 1;
                text_active = false;
                SDL_StopTextInput(window);
            }
            UpdateTextTitle();
            continue;
        }
        // The controller finishes the text dialog too: Cross (A) accepts, Circle (B) cancels.
        if (text_active && event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
            (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ||
             event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST)) {
            std::scoped_lock lock{text_mutex};
            text_state = event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : 2;
            text_active = false;
            SDL_StopTextInput(window);
            UpdateTextTitle();
            continue;
        }
        if (CfbOverlay::HandleEvent(event)) {
            continue;
        }
        if (controller_activity && !ui) {
            cursor.ControllerActivity();
        }
        switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION: {
            float desktop_x = 0, desktop_y = 0;
            SDL_GetGlobalMouseState(&desktop_x, &desktop_y);
            if (pointer_motion.Moved(desktop_x, desktop_y) && !ui) {
                cursor.MouseMoved();
            }
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (!ui) {
                cursor.MouseButtonPressed();
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (!ui) {
                cursor.MouseWheelMoved();
            }
            break;
        case SDL_EVENT_KEY_DOWN: {
            const bool window_shortcut = event.key.scancode == CfbSettings::Get().window_mode_key;
            const bool host_shortcut = window_shortcut;
            if (window_shortcut && !event.key.repeat) {
                ToggleBorderless();
            } else if (CfbCursor::IsGameplayKey(event.key.repeat, host_shortcut) && !ui) {
                cursor.KeyboardActivity();
            }
            break;
        }
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            width = w;
            height = h;
            break;
        }
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
        case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
            UpdateDisplayRefresh();
            break;
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            exit_request.Request();
            PollExitRequest();
            break;
        default:
            break;
        }
    }
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    visibility.store(CfbPresent::WindowVisibility{(flags & SDL_WINDOW_MINIMIZED) != 0, (flags & SDL_WINDOW_HIDDEN) != 0}
                         .Pack(),
                     std::memory_order_relaxed);
    UpdateCursor();
    if (is_open) {
        IdleInBackground(window);
    }
    return is_open;
}

} // namespace Frontend
