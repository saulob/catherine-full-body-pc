#include "host.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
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
#include "cfb_sdl_compat.h"
#include "file_browser.h"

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

// Resolved like SDL_LoadObject resolves it, so the pinned module is the one the renderer uses. Never released.
bool PinSystemModule(std::string_view name) {
    const std::wstring wide(name.begin(), name.end());
    if (!LoadLibraryW(wide.c_str())) {
        return false;
    }
    HMODULE pinned = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, wide.c_str(), &pinned) != 0;
}
#else
constexpr bool kWindows = false;

int64_t UiThreadCpuNs() {
    timespec time{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0) {
        return -1;
    }
    return static_cast<int64_t>(time.tv_sec) * kNsPerSecond + time.tv_nsec;
}

bool PinSystemModule(std::string_view) {
    return false;
}
#endif

constexpr int kProbeTextureSize = 256;

int64_t MonotonicNs() {
    return static_cast<int64_t>(SDL_GetTicksNS());
}

} // namespace

class LauncherHost::GraphicsOps final : public LauncherGraphicsOps {
public:
    explicit GraphicsOps(LauncherHost& host) : host_(host) {}

    void BeginAttempt(std::string_view name) override {
        ++host_.attempt_index_;
        host_.attempt_presents_ = 0;
        host_.startup_.BeginAttempt();
        // Flushed: the next call may be a driver call that ends the process.
        std::printf("Launcher: renderer trying=%s attempt=%d\n", RendererLabel(RendererAttemptLabel(name)).c_str(),
                    host_.attempt_index_);
        std::fflush(stdout);
    }

    void EndAttempt(bool accepted) override {
        for (const std::string& line : host_.startup_.EndAttempt(accepted, host_.attempt_presents_, MonotonicNs())) {
            std::printf("%s\n", line.c_str());
        }
    }

    bool PinModule(std::string_view module) override { return PinSystemModule(module); }
    bool OpenWindow() override { return host_.OpenWindow(); }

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

    bool CreateProbeTexture() override {
        SDL_ClearError();
        host_.probe_texture_ = SDL_CreateTexture(host_.renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
                                                 kProbeTextureSize, kProbeTextureSize);
        return host_.probe_texture_ != nullptr;
    }

    bool UploadProbeTexture() override {
        const std::vector<uint8_t> pixels(static_cast<size_t>(kProbeTextureSize) * kProbeTextureSize * 4, 255);
        SDL_ClearError();
        return SDL_UpdateTexture(host_.probe_texture_, nullptr, pixels.data(), kProbeTextureSize * 4) &&
               SDL_SetTextureBlendMode(host_.probe_texture_, SDL_BLENDMODE_BLEND);
    }

    bool DrawProbeTexture() override {
        const SDL_FRect area{0.0f, 0.0f, float(kProbeTextureSize), float(kProbeTextureSize)};
        SDL_ClearError();
        return SDL_RenderTexture(host_.renderer_, host_.probe_texture_, nullptr, &area);
    }

    bool LoadResources() override {
        const char* name = SDL_GetRendererName(host_.renderer_);
        host_.renderer_name_ = name ? name : "";
        host_.StartupReached(LauncherStage::kRenderer, "renderer=" + RendererLabel(host_.renderer_name_) +
                                                           " attempt=" + std::to_string(host_.attempt_index_));
        host_.StartupReached(LauncherStage::kImGui);
        host_.ConfigureVsync();
        host_.StartupReached(LauncherStage::kVsync);
        return host_.content_->load(host_);
    }

    void BuildFrame() override {
        host_.BeginFrame();
        host_.content_->draw();
        host_.PrepareDrawData();
    }

    bool UploadFrameTextures() override { return host_.UploadTextures(); }

    // Draw commands are queued until a flush or present, so the flush is what proves they were submitted.
    bool DrawFrame() override {
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), host_.renderer_);
        SDL_ClearError();
        return SDL_FlushRenderer(host_.renderer_);
    }

    void ReleaseResources() override { host_.content_->unload(); }

    bool ClearFrame() override { return host_.ClearFrame(host_.size_.clear); }

    bool PresentFrame() override {
        host_.attempt_presents_ += host_.graphics_.resources ? 1 : 0;
        SDL_ClearError();
        return SDL_RenderPresent(host_.renderer_);
    }

    void DestroyProbeTexture() override {
        SDL_DestroyTexture(host_.probe_texture_);
        host_.probe_texture_ = nullptr;
    }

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

bool LauncherHost::Open(const HostOptions& options, LauncherContent& content) {
    size_ = options;
    content_ = &content;
    hidden_ = options.hidden;
    startup_ = StartupRecorder(MonotonicNs());
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        std::printf("Launcher: SDL video failed: %s\n", SDL_GetError());
        LogStartup(startup_.Failed(LauncherStage::kVideo, MonotonicNs()));
        return false;
    }
    graphics_.sdl = true;
    // Gamescope (Steam Deck Game Mode) may give the launcher no focus; the controller must still reach it.
#ifndef _WIN32
    if (InGamescopeSession()) {
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    }
#endif
    cfb_prepare_sdl_gamepad();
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

    plan_ = plan;

    const std::vector<std::string_view> order = LauncherRendererOrder(kWindows, options.renderer);
    std::printf("%s\n", RendererRequestLine(options.renderer, order).c_str());
    GraphicsOps ops(*this);
    GraphicsOpen opened = OpenLauncherGraphics(graphics_, ops, order);
    opened.requested = options.renderer;
    for (const RendererAttempt& attempt : opened.failed) {
        std::printf("%s\n", RendererAttemptLine(attempt).c_str());
    }
    if (!opened.ok()) {
        LogStartup(RendererStartupFailure(startup_.committed(), opened, MonotonicNs()));
        std::printf("Launcher: no renderer presented the first frame%s\n",
                    options.renderer == kSoftwareRenderer ? "" : "; --launcher --launcher-renderer software forces the software one");
        Close();
        return false;
    }
    std::printf("%s\n", RendererSelectedLine(renderer_name_, order, opened).c_str());

    // The hidden page screenshots are not paced.
    loop_ = LauncherLoop(hidden_ ? 0 : kLauncherFrameNs);
    loop_.SetRenderer(renderer_name_);
    std::printf("Launcher: window %dx%d at %.2fx display scale, %s renderer\n", plan.rect.width(), plan.rect.height(),
                target.scale, renderer_name_.c_str());
    Show();
    return true;
}

// Hidden until its first frame is presented. A failed renderer attempt destroys it, and the next attempt opens a new one.
bool LauncherHost::OpenWindow() {
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, size_.title.c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, plan_.rect.left);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, plan_.rect.top);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, plan_.rect.width());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, plan_.rect.height());
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
    window_ = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window_) {
        std::printf("Launcher: cannot create the window: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetWindowMinimumSize(window_, plan_.min_width, plan_.min_height);
    std::printf("%s\n", WindowMetricsLine("created", Metrics()).c_str());
    StartupReached(LauncherStage::kWindow);
    return true;
}

void LauncherHost::LogStartup(const std::optional<std::string>& line) {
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
    StartupReached(LauncherStage::kShown);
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

void LauncherHost::DestroyTexture(ImTextureID texture) {
    SDL_Texture* sdl_texture = reinterpret_cast<SDL_Texture*>(static_cast<uintptr_t>(texture));
    const auto found = std::find(textures_.begin(), textures_.end(), sdl_texture);
    if (found != textures_.end()) {
        SDL_DestroyTexture(sdl_texture);
        textures_.erase(found);
    }
}

void LauncherHost::Close() {
    GraphicsOps ops(*this);
    ReleaseLauncherGraphics(graphics_, ops);
    renderer_name_.clear();
    content_ = nullptr;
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
    PrepareDrawData();
    ClearFrame(clear);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    if (capture_path) {
        if (SDL_Surface* frame = SDL_RenderReadPixels(renderer_, nullptr)) {
            SDL_SavePNG(frame, capture_path);
            SDL_DestroySurface(frame);
        }
    }
    submit_end_ns_ = MonotonicNs();
    return PresentFrame();
}

void LauncherHost::PrepareDrawData() {
    submit_begin_ns_ = MonotonicNs();
    ImGui::Render();
    const ImGuiIO& io = ImGui::GetIO();
    SDL_SetRenderScale(renderer_, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
}

bool LauncherHost::ClearFrame(const ImVec4& clear) {
    SDL_ClearError();
    return SDL_SetRenderDrawColorFloat(renderer_, clear.x, clear.y, clear.z, 1.0f) && SDL_RenderClear(renderer_);
}

// The backend marks a texture it could not create as ready, so new and changed ones (the font atlas first) are uploaded
// here, each checked, before the draw.
bool LauncherHost::UploadTextures() {
    for (ImTextureData* texture : ImGui::GetPlatformIO().Textures) {
        if (texture->Status != ImTextureStatus_WantCreate && texture->Status != ImTextureStatus_WantUpdates) {
            continue;
        }
        SDL_ClearError();
        ImGui_ImplSDLRenderer3_UpdateTexture(texture);
        const char* error = SDL_GetError();
        if (texture->TexID == ImTextureID_Invalid || (error && *error)) {
            return false;
        }
    }
    return true;
}

bool LauncherHost::PresentFrame() {
    const int64_t submitting = submit_begin_ns_, presenting = submit_end_ns_;
    const bool ok = SDL_RenderPresent(renderer_);
    const int64_t presented = MonotonicNs();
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
