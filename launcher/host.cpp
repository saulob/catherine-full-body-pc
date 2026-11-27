#include "host.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "backends/imgui_impl_sdl3.h"
#include "backends/imgui_impl_sdlrenderer3.h"
#include "cfb_displays.h"

namespace cfb {
namespace {

#ifdef _WIN32
constexpr bool kWindows = true;

int64_t UiThreadCpuNs() {
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
        return -1;
    }
    const auto ticks = [](const FILETIME& time) {
        return (static_cast<int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    return (ticks(kernel) + ticks(user)) * 100;
}
#else
constexpr bool kWindows = false;

int64_t UiThreadCpuNs() {
    return -1;
}
#endif

int64_t MonotonicNs() {
    return static_cast<int64_t>(SDL_GetTicksNS());
}

} // namespace

class LauncherHost::GraphicsOps final : public LauncherGraphicsOps {
public:
    explicit GraphicsOps(LauncherHost& host) : host_(host) {}

    bool CreateRenderer(std::string_view name) override {
        const std::string driver(name);
        if (kWindows && name == kSoftwareRenderer) {
            // Keeps the window surface on GDI: an environment hint could otherwise put a Direct3D device behind it.
            SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0", SDL_HINT_OVERRIDE);
        }
        SDL_ClearError();
        host_.renderer_ = SDL_CreateRenderer(host_.window_, driver.empty() ? nullptr : driver.c_str());
        return host_.renderer_ != nullptr;
    }

    bool CreateImGuiContext() override {
        IMGUI_CHECKVERSION();
        host_.imgui_ = ImGui::CreateContext();
        if (!host_.imgui_) {
            return false;
        }
        ImGui::SetCurrentContext(host_.imgui_);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        return true;
    }

    bool InitImGuiPlatform() override { return ImGui_ImplSDL3_InitForSDLRenderer(host_.window_, host_.renderer_); }
    bool InitImGuiRenderer() override { return ImGui_ImplSDLRenderer3_Init(host_.renderer_); }

    void DestroyTextures() override {
        for (SDL_Texture* texture : host_.textures_) {
            SDL_DestroyTexture(texture);
        }
        host_.textures_.clear();
    }

    void ShutdownImGuiRenderer() override {
        ImGui::SetCurrentContext(host_.imgui_);
        ImGui_ImplSDLRenderer3_Shutdown();
    }

    void ShutdownImGuiPlatform() override {
        ImGui::SetCurrentContext(host_.imgui_);
        ImGui_ImplSDL3_Shutdown();
    }

    void DestroyImGuiContext() override {
        ImGui::DestroyContext(host_.imgui_);
        host_.imgui_ = nullptr;
    }

    void DestroyRenderer() override {
        SDL_DestroyRenderer(host_.renderer_);
        host_.renderer_ = nullptr;
    }

    void DestroyWindow() override {
        SDL_DestroyWindow(host_.window_);
        host_.window_ = nullptr;
    }

    // Nothing else uses SDL yet: the game window thread starts it again from scratch.
    void QuitSdl() override { SDL_Quit(); }

    std::string LastError() override {
        const char* error = SDL_GetError();
        return error && *error ? error : "unknown error";
    }

private:
    LauncherHost& host_;
};

class LauncherHost::LoopOps final : public LoopPlatform {
public:
    explicit LoopOps(LauncherHost& host) : host_(host) {}

    bool PumpEvents() override { return host_.PumpEvents(); }
    bool Minimized() override { return host_.Idle(); }
    int64_t NowNs() override { return MonotonicNs(); }
    void SleepNs(int64_t ns) override { SDL_DelayNS(static_cast<Uint64>(ns)); }
    int64_t ThreadCpuNs() override { return UiThreadCpuNs(); }
    void Log(const std::string& line) override { std::printf("%s\n", line.c_str()); }

private:
    LauncherHost& host_;
};

bool LauncherHost::Open(const HostOptions& options) {
    size_ = options;
    startup_ = LauncherStartup(MonotonicNs());
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        std::printf("Launcher: SDL video failed: %s\n", SDL_GetError());
        LogStartup(startup_.Failed(LauncherStage::kVideo, MonotonicNs()));
        return false;
    }
    graphics_.sdl = true;
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    LogStartup(startup_.Reached(LauncherStage::kVideo, MonotonicNs()));

    const std::vector<Display> displays = ListDisplays();
    if (displays.empty()) {
        std::printf("Launcher: no display found\n");
        LogStartup(startup_.Failed(LauncherStage::kDisplays, MonotonicNs()));
        Close();
        return false;
    }
    const int count = static_cast<int>(displays.size());
    for (size_t i = 0; i < displays.size() && i < kMostDisplayLines; ++i) {
        const Display& display = displays[i];
        std::printf("%s\n", DisplayLine(static_cast<int>(i) + 1, count, display.primary, RectOf(display.bounds),
                                        RectOf(display.usable), display.scale).c_str());
    }
    LogStartup(startup_.Reached(LauncherStage::kDisplays, MonotonicNs(), "count=" + std::to_string(count)));

    const OpenPlacement open = ChooseOpenPlacement(options.restore, UsableAreas(displays));
    restored_ = open.restore;
    if (open.source == PlacementSource::kOffscreen) {
        std::printf("%s\n", PlacementLine("rejected", 0, count, 0.0, options.restore->normal, options.restore->maximized,
                                          options.restore->fullscreen).c_str());
    }
    const LauncherWindowPlan plan =
        PlanLauncherWindow(displays, open, options.width, options.height, options.min_width, options.min_height);
    const Display& target = displays[plan.display];
    const bool maximized = restored_ && restored_->maximized;
    const bool fullscreen = restored_ && restored_->fullscreen;
    std::printf("%s\n", PlacementLine(plan.moved ? "moved" : OpenPlacementStage(plan.source), static_cast<int>(plan.display) + 1, count,
                                      target.scale, plan.rect, maximized, fullscreen).c_str());

    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options.title.c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, plan.rect.left);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, plan.rect.top);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, plan.rect.width());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, plan.rect.height());
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
    window_ = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window_) {
        std::printf("Launcher: cannot create the window: %s\n", SDL_GetError());
        LogStartup(startup_.Failed(LauncherStage::kWindow, MonotonicNs()));
        Close();
        return false;
    }
    graphics_.window = true;
    SDL_SetWindowMinimumSize(window_, plan.min_width, plan.min_height);
    std::printf("%s\n", WindowMetricsLine("created", Metrics()).c_str());
    LogStartup(startup_.Reached(LauncherStage::kWindow, MonotonicNs()));

    const std::vector<std::string_view> order = LauncherRendererOrder(kWindows);
    GraphicsOps ops(*this);
    const GraphicsOpen opened = OpenLauncherGraphics(graphics_, ops, order);
    for (const RendererAttempt& attempt : opened.failed) {
        std::printf("Launcher: no %s renderer (%s)\n", attempt.name.c_str(), attempt.error.c_str());
    }
    for (const std::string& line : GraphicsStartupLines(startup_, opened, MonotonicNs())) {
        std::printf("%s\n", line.c_str());
    }
    if (!opened.ok()) {
        if (*opened.failure == GraphicsStage::kRenderer) {
            std::printf("Launcher: cannot create a renderer\n");
        } else {
            std::printf("Launcher: cannot start Dear ImGui (%s)\n", GraphicsStageName(*opened.failure));
        }
        Close();
        return false;
    }
    const char* name = SDL_GetRendererName(renderer_);
    renderer_name_ = name ? name : "";
    std::printf("%s\n", RendererSelectedLine(renderer_name_, order, opened).c_str());

    hidden_ = options.hidden;
    // The hidden page screenshots are not paced.
    loop_ = LauncherLoop(hidden_ ? 0 : kLauncherFrameNs);
    loop_.SetRenderer(renderer_name_);
    ConfigureVsync();
    LogStartup(startup_.Reached(LauncherStage::kVsync, MonotonicNs()));
    std::printf("Launcher: window %dx%d at %.2fx display scale, %s renderer\n", plan.rect.width(), plan.rect.height(),
                target.scale, renderer_name_.c_str());
    return true;
}

void LauncherHost::LogStartup(const std::optional<std::string>& line) const {
    if (line) {
        std::printf("%s\n", line->c_str());
    }
}

void LauncherHost::StartupReached(LauncherStage stage, std::string_view detail) {
    LogStartup(startup_.Reached(stage, MonotonicNs(), detail));
}

WindowMetrics LauncherHost::Metrics() const {
    WindowMetrics m;
    SDL_GetWindowPosition(window_, &m.x, &m.y);
    SDL_GetWindowSize(window_, &m.width, &m.height);
    SDL_GetWindowSizeInPixels(window_, &m.pixel_width, &m.pixel_height);
    m.display_scale = SDL_GetWindowDisplayScale(window_);
    m.pixel_density = SDL_GetWindowPixelDensity(window_);
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    m.flags = flags;
    m.hidden = (flags & SDL_WINDOW_HIDDEN) != 0;
    m.minimized = (flags & SDL_WINDOW_MINIMIZED) != 0;
    m.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    m.fullscreen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
    return m;
}

void LauncherHost::LogPlacement(std::string_view stage, const WindowPlacement& placement) const {
    if (!graphics_.sdl) {
        return;
    }
    const std::vector<Display> displays = ListDisplays();
    int index = 0;
    float scale = 0.0f;
    if (!displays.empty()) {
        const size_t holding = DisplayHolding(displays, placement.normal);
        index = static_cast<int>(holding) + 1;
        scale = displays[holding].scale;
    }
    std::printf("%s\n", PlacementLine(stage, index, static_cast<int>(displays.size()), scale, placement.normal,
                                      placement.maximized, placement.fullscreen).c_str());
}

// A window moved to a display of another scale, or a display that changed under it, gets the minimum it would have been
// opened with there.
void LauncherHost::NoteDisplayChange() {
    const std::vector<Display> displays = ListDisplays();
    const SDL_DisplayID id = SDL_GetDisplayForWindow(window_);
    for (const Display& display : displays) {
        if (display.id == id) {
            const MinimumSize minimum =
                MinimumSizeOn(display, size_.width, size_.height, size_.min_width, size_.min_height);
            SDL_SetWindowMinimumSize(window_, minimum.width, minimum.height);
        }
    }
    displays_changed_ = true;
    if (++display_changes_ > kLoggedDisplayChanges) {
        return;
    }
    const int count = static_cast<int>(displays.size());
    for (size_t i = 0; i < displays.size() && i < kMostDisplayLines; ++i) {
        std::printf("%s\n", DisplayLine(static_cast<int>(i) + 1, count, displays[i].primary, RectOf(displays[i].bounds),
                                        RectOf(displays[i].usable), displays[i].scale).c_str());
    }
    std::printf("%s%s\n", WindowMetricsLine("display_changed", Metrics()).c_str(),
                display_changes_ == kLoggedDisplayChanges ? " further_changes=not_logged" : "");
}

void LauncherHost::ConfigureVsync() {
    const bool set = SDL_SetRenderVSync(renderer_, 1);
    int value = 0;
    SDL_GetRenderVSync(renderer_, &value);
    const bool software = renderer_name_ == kSoftwareRenderer;
    int surface = 0;
    const bool surface_vsync = software && SDL_GetWindowSurfaceVSync(window_, &surface) && surface != 0;
    const VsyncState state = DecideVsync(set, value, software, surface_vsync);
    if (state.turn_off) {
        SDL_SetRenderVSync(renderer_, 0);
    }
    std::printf("%s\n", PacingModeLine(renderer_name_, state).c_str());
}

class LauncherHost::FirstFrame final : public FirstFrameOps {
public:
    FirstFrame(LauncherHost& host, const ImVec4& clear, const std::function<void()>& draw)
        : host_(host), clear_(clear), draw_(draw) {}

    void Build() override {
        host_.BeginFrame();
        draw_();
        host_.SubmitFrame(clear_, nullptr);
    }
    bool Present() override { return host_.PresentFrame(); }
    std::string PresentError() override { return host_.present_error_; }
    void Show() override { host_.Show(); }
    int64_t NowNs() override { return MonotonicNs(); }
    void Log(const std::string& line) override { std::printf("%s\n", line.c_str()); }

private:
    LauncherHost& host_;
    ImVec4 clear_;
    const std::function<void()>& draw_;
};

bool LauncherHost::RevealFirstFrame(const ImVec4& clear, const std::function<void()>& draw) {
    FirstFrame ops(*this, clear, draw);
    return RevealAfterFirstFrame(startup_, ops, !hidden_);
}

// Maximized and fullscreen are restored just before the window appears, once.
void LauncherHost::Show() {
    if (!window_ || hidden_ || shown_) {
        return;
    }
    shown_ = true;
    if (restored_ && restored_->maximized) {
        SDL_MaximizeWindow(window_);
    }
    if (restored_ && restored_->fullscreen) {
        SDL_SetWindowFullscreen(window_, true);
    }
    SDL_ShowWindow(window_);
    SDL_RaiseWindow(window_);
    std::printf("%s\n", WindowMetricsLine("shown", Metrics()).c_str());
}

ImTextureID LauncherHost::CreateTexture(const uint8_t* rgba, int width, int height) {
    if (!renderer_ || !rgba || width <= 0 || height <= 0) {
        return ImTextureID{};
    }
    SDL_Texture* texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
    if (!texture) {
        return ImTextureID{};
    }
    if (!SDL_UpdateTexture(texture, nullptr, rgba, width * 4)) {
        SDL_DestroyTexture(texture);
        return ImTextureID{};
    }
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    textures_.push_back(texture);
    return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture));
}

void LauncherHost::Close() {
    GraphicsOps ops(*this);
    ReleaseLauncherGraphics(graphics_, ops);
    renderer_name_.clear();
    shown_ = false;
}

bool LauncherHost::PumpEvents() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        switch (event.type) {
        case SDL_EVENT_QUIT:
            quit_ = true;
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (event.window.windowID == SDL_GetWindowID(window_)) {
                quit_ = true;
            }
            break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            if (event.window.windowID == SDL_GetWindowID(window_)) {
                display_event_ = true;
            }
            break;
        case SDL_EVENT_KEY_DOWN:
            if (event.key.key == SDLK_F11 && !event.key.repeat) {
                SetFullscreen(!Fullscreen());
            }
            break;
        default:
            if (event.type >= SDL_EVENT_DISPLAY_FIRST && event.type <= SDL_EVENT_DISPLAY_LAST) {
                display_event_ = true;
            }
            break;
        }
    }
    return !quit_;
}

bool LauncherHost::Idle() const {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    return LauncherIdle((flags & SDL_WINDOW_MINIMIZED) != 0, (flags & SDL_WINDOW_HIDDEN) != 0, hidden_);
}

bool LauncherHost::WaitForFrame() {
    LoopOps ops(*this);
    const bool running = loop_.WaitForFrame(ops);
    if (running && std::exchange(display_event_, false)) {
        NoteDisplayChange();
    }
    return running;
}

void LauncherHost::BeginFrame() {
    frame_begin_ns_ = MonotonicNs();
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    const float scale = SDL_GetWindowDisplayScale(window_);
    ImGui::GetStyle().FontScaleDpi = scale > 0.0f ? scale : 1.0f;
    ImGui::NewFrame();
}

bool LauncherHost::EndFrame(const ImVec4& clear, const char* capture_path) {
    SubmitFrame(clear, capture_path);
    return PresentFrame();
}

void LauncherHost::SubmitFrame(const ImVec4& clear, const char* capture_path) {
    submit_begin_ns_ = MonotonicNs();
    ImGui::Render();
    const ImGuiIO& io = ImGui::GetIO();
    SDL_SetRenderScale(renderer_, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColorFloat(renderer_, clear.x, clear.y, clear.z, 1.0f);
    SDL_RenderClear(renderer_);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    if (capture_path) {
        if (SDL_Surface* frame = SDL_RenderReadPixels(renderer_, nullptr)) {
            SDL_SavePNG(frame, capture_path);
            SDL_DestroySurface(frame);
        }
    }
    submit_end_ns_ = MonotonicNs();
}

bool LauncherHost::PresentFrame() {
    const int64_t submitting = submit_begin_ns_, presenting = submit_end_ns_;
    SDL_ClearError();
    const bool ok = SDL_RenderPresent(renderer_);
    const int64_t presented = MonotonicNs();
    if (!ok) {
        const char* error = SDL_GetError();
        present_error_ = error && *error ? error : "unknown error";
    }
    LoopOps ops(*this);
    loop_.FrameDrawn(ops, presented, {submitting - frame_begin_ns_, presenting - submitting, presented - presenting});
    return ok;
}

bool LauncherHost::Fullscreen() const {
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
}

void LauncherHost::SetFullscreen(bool fullscreen) {
    SDL_SetWindowFullscreen(window_, fullscreen);
    // X11 and Wayland apply it later; a frame in between could record the fullscreen size as the window's own.
    SDL_SyncWindow(window_);
}

std::optional<WindowState> LauncherHost::State() const {
    if (!window_) {
        return std::nullopt;
    }
    int x = 0, y = 0, width = 0, height = 0;
    SDL_GetWindowPosition(window_, &x, &y);
    SDL_GetWindowSize(window_, &width, &height);
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    return WindowState{{x, y, x + width, y + height}, (flags & SDL_WINDOW_MAXIMIZED) != 0,
                       (flags & SDL_WINDOW_MINIMIZED) != 0};
}

} // namespace cfb
