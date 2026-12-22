#include "cfb_launcher.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cfloat>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <imgui.h>

#include "trg/headers.h"
#include "trg/launcher.h"
#include "trg/layout.h"
#include "trg/platform.h"

#include "cfb_accent.h"
#include "cfb_frame_rate.h"
#include "cfb_instance.h"
#include "cfb_displays.h"
#include "cfb_graphics.h"
#include "bug_report_page.h"
#include "cfb_png.h"
#include "crash_session.h"
#include "game_files.h"
#include "build_diagnostics.h"
#include "game_install.h"
#include "game_process.h"
#include "gpu_probe_process.h"
#include "graphics_cards.h"
#include "header_art.h"
#include "host.h"
#include "install_source.h"
#include "cfb_pad_assign.h"
#include "launcher_pages.h"
#include "launcher_quit.h"
#include "launcher_theme.h"
#include "localization/ui_text.h"
#include "net/online_version.h"
#include "online_page.h"
#include "online_settings.h"
#include "online_view.h"
#include "options.h"
#include "package_browser.h"
#include "pad_capture.h"
#include "page_icons.h"
#include "placement.h"
#include "play_gate.h"
#include "problem_dialog.h"
#include "settings.h"
#include "shift_key.h"
#include "trophy_page.h"
#include "update_config.h"
#include "updater/update_platform.h"
#include "updater/update_ui.h"
#include "utf8.h"

#ifndef CFB_PORT_VERSION
#define CFB_PORT_VERSION "unknown"
#endif
#define CFB_TRG_LAUNCHER_VERSION "1.1.0"

// Dear ImGui's SDL3 backend; it is not declared in its header.
ImGuiKey ImGui_ImplSDL3_KeyEventToImGuiKey(SDL_Keycode keycode, SDL_Scancode scancode);

namespace cfb {
namespace {

ImVec4 PaletteColor(int red, int green, int blue, float alpha = 1.0f) {
    return ImVec4(red / 255.0f, green / 255.0f, blue / 255.0f, alpha);
}

ImVec4 Hex(int rgb) { return PaletteColor((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

ImU32 Col32(int rgb) { return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255); }

const ImVec4 kAccent = PaletteColor(kAccentRed, kAccentGreen, kAccentBlue);
constexpr double kPlayFeedbackSeconds = 0.4;
constexpr char kPortTitle[] = "Catherine: Full Body PC";
const std::string kPortUrl = std::string("https://") + kPortRepository;

ImGuiKey ImGuiKeyOf(int scancode) {
    const SDL_Keycode keycode = SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(scancode), SDL_KMOD_NONE, false);
    return ImGui_ImplSDL3_KeyEventToImGuiKey(keycode, static_cast<SDL_Scancode>(scancode));
}

// The physical key behind a key ImGui reported; 0 when none is bindable.
int ScancodeOf(ImGuiKey key) {
    for (int scancode = 1; scancode < SDL_SCANCODE_COUNT; ++scancode) {
        if (cfb_key_bindable(scancode) && ImGuiKeyOf(scancode) == key) {
            return scancode;
        }
    }
    return 0;
}

std::string GameFilesHelp() {
    return "Select your own legally obtained Catherine: Full Body PKG, or an already extracted game folder (the one with "
           "eboot.bin, sce_module and sce_sys). Supported: " +
           SupportedBuildsText() +
           ". The game is prepared in the game folder next to the program (about 13 GB). No game files are included. "
           "Reinstalling keeps your saves and settings.";
}
constexpr char kWindowSizeHelp[] =
    "The game window's size in pixels in Windowed mode. The picture keeps its shape: other window shapes get black bars.";
constexpr char kGraphicsCardHelp[] =
    "The graphics card the game runs on. If the selected card is no longer available, the first card in the list is "
    "used.";
constexpr char kMonitorHelp[] = "The display the game opens on.";
constexpr char kVSyncHelp[] = "On prevents tearing. Off allows it, for the lowest latency and G-Sync/FreeSync.";
constexpr char kWindowModeKeyHelp[] = "Switches between Windowed and Borderless Fullscreen while playing.";

std::string RequestedRenderer(const CfbLauncherConfig& config) {
    return config.launcher_renderer && *config.launcher_renderer ? config.launcher_renderer : std::string(kAutoRenderer);
}

bool SoftwareRecovery(const CfbLauncherConfig& config) {
    return RequestedRenderer(config) == kSoftwareRenderer;
}

trg::Theme LauncherTheme() {
    // Accent text is the light pink, readable on the neutral panels; fills of selected and primary controls keep the
    // deep pink.
    trg::Theme theme = trg::Theme::Midnight().WithAccent(Hex(palette::kActionLink))
                           .WithAction(kAccent, Hex(palette::kActionEdge), Hex(palette::kActionLink));
    theme.bg = Hex(palette::kBackground);
    theme.panel = Hex(palette::kPanel);
    theme.frame = Hex(palette::kFrame);
    theme.frame_hot = Hex(palette::kFrameHot);
    theme.frame_active = Hex(palette::kFrameActive);
    theme.popup = Hex(palette::kPopup);
    theme.popup.w = 0.99f;
    theme.border_row = Hex(palette::kRowBorder);
    theme.border_panel = Hex(palette::kPanelBorder);
    theme.text = Hex(palette::kText);
    theme.dim = Hex(palette::kDim);
    theme.action_hot = Hex(palette::kAccentHot);
    theme.action_active = Hex(palette::kActionPressed);
    theme.on_action = Hex(palette::kOnAction);
    theme.warn = Hex(palette::kWarning);
    theme.warn_dot = Hex(palette::kWarningDot);
    theme.action_edge_width = palette::kActionEdgeWidth;
    return theme;
}

// The gradient with the header art over it; `art` returns the picture for a size in pixels, or none.
trg::HeaderPainter LauncherHeader(std::function<ImTextureID(int, int)> art) {
    const trg::HeaderPainter gradient = trg::headers::Gradient(
        Col32(palette::kHeaderEdge), Col32(palette::kHeaderGlow), Col32(palette::kHeaderMid), Col32(palette::kHeaderBottom));
    return [gradient, art = std::move(art)](const trg::HeaderContext& c) {
        gradient(c);
        const HeaderArtRect rect{c.min.x, c.min.y, c.max.x, c.max.y};
        const float framebuffer = std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1.0f);
        const ImTextureID texture = art(static_cast<int>((rect.max_x - rect.min_x) * framebuffer + 0.5f),
                                        static_cast<int>((rect.max_y - rect.min_y) * framebuffer + 0.5f));
        if (texture == ImTextureID{}) {
            return;
        }
        for (const HeaderArtStrip& strip : SplitHeaderArt(rect)) {
            c.draw->AddImage(ImTextureRef(texture), ImVec2(strip.min_x, rect.min_y), ImVec2(strip.max_x, rect.max_y),
                             ImVec2(strip.min_u, 0.0f), ImVec2(strip.max_u, 1.0f));
        }
    };
}

__attribute__((format(printf, 1, 2))) void Log(const char* format, ...) {
    std::printf("Launcher: ");
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::printf("\n");
}

std::filesystem::path LauncherAsset(const char* file) {
    const char* base = SDL_GetBasePath();
    return base ? PathFromUtf8(base) / "assets" / "launcher" / file : std::filesystem::path();
}

// An image of assets/launcher beside the executable; false when it is missing or cannot be decoded.
bool LoadLauncherImage(const char* file, CfbPng::Image& image) {
    const std::filesystem::path path = LauncherAsset(file);
    std::ifstream in(path, std::ios::binary);
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (path.empty() || !in || !CfbPng::DecodeRgba(bytes.data(), bytes.size(), image) || image.width <= 0 ||
        image.height <= 0) {
        Log("launcher image unavailable: %s", file);
        image = {};
        return false;
    }
    return true;
}

ImTextureID LoadSponsorIcon(LauncherHost& host) {
    CfbPng::Image image;
    if (!LoadLauncherImage("sponsor-heart.png", image)) {
        return ImTextureID{};
    }
    // Transparent texels are white too, so linear filtering does not darken the heart's edge.
    for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
        if (image.rgba[i + 3] == 0) {
            image.rgba[i] = image.rgba[i + 1] = image.rgba[i + 2] = 255;
        }
    }
    return host.CreateTexture(image.rgba.data(), image.width, image.height);
}

const char* StatusTitle(GameFileState state) {
    switch (state) {
    case GameFileState::kValid: return "Ready to play";
    case GameFileState::kMissing: return "Game files needed";
    case GameFileState::kDifferentVersion: return "Different version of Catherine: Full Body";
    case GameFileState::kReadError: return "Could not read the game files";
    }
    return "";
}

std::string StatusDetail(GameFileState state) {
    switch (state) {
    case GameFileState::kValid: return "";
    case GameFileState::kMissing: return "Install the game from your own .pkg file.";
    case GameFileState::kDifferentVersion: return "Install a supported build from your own .pkg file.";
    case GameFileState::kReadError: return "Check that the game folder can be read, then install again.";
    }
    return "";
}

GameCheck CheckAndLog(const GamePaths& paths) {
    const GameCheck check = CheckGameFiles(paths);
    Log("game files in %s: %s%s%s%s", Utf8(paths.app0).c_str(), StateName(check.state), check.detail.empty() ? "" : " (",
        check.detail.c_str(), check.detail.empty() ? "" : ")");
    if (check.build) {
        Log("build %s: executable family %s, assets %s, trophies %s%s", check.build->label,
            ExecutableFamily(*check.build), check.build->asset_family ? check.build->asset_family : "unknown",
            check.build->np_comm_id ? check.build->np_comm_id : "unknown",
            check.build->backport ? "; a backport of the same code, not a gameplay update" : "");
    }
    if (!check.eboot_sha256.empty()) {
        Log("eboot.bin SHA-256 %s", check.eboot_sha256.c_str());
    }
    return check;
}

std::filesystem::path SettingsPath(const CfbLauncherConfig& config) {
    if (config.settings_file && *config.settings_file) {
        return PathFromUtf8(config.settings_file);
    }
    return PathFromUtf8(config.user_dir ? config.user_dir : "user") / "cfb.ini";
}

bool SeparateGameProcess(const CfbLauncherConfig& config, const LauncherSettings& settings) {
    return config.game_process && SeparateGameProcessWanted(settings.GetBool(kAllowOverlayProgramsKey, false));
}

// The saved settings are final here: the game process reads them from the same file.
bool StartGameProcess(const CfbLauncherConfig& config, std::string& error) {
    Log("starting overlay-compatible game process");
    const std::vector<std::string> arguments =
        GameProcessArguments(CurrentProcessArguments(), config.session_log ? config.session_log : "");
    if (!CreateGameProcess(CurrentExecutablePath(), arguments, error)) {
        Log("could not start the game process: %s", error.c_str());
        return false;
    }
    return true;
}

std::filesystem::path InstallDir() {
    const std::filesystem::path executable = trg::update::CurrentExecutablePath();
    return executable.has_parent_path() ? executable.parent_path() : std::filesystem::current_path();
}

bool UndoingInterruptedUpdate() {
    std::string error;
    if (trg::update::StartInterruptedInstallRecovery(InstallDir(), error)) {
        std::printf("Updater: an interrupted update is being undone; the launcher restarts after it\n");
        return true;
    }
    if (!error.empty()) std::printf("Updater: %s\n", error.c_str());
    return false;
}

enum class Outcome { kRunning, kPlay, kQuit };

class LauncherApp {
public:
    LauncherApp(const CfbLauncherConfig& config, LauncherSettings& settings, GamePaths paths, GameCheck check,
                std::optional<PreviousSession> previous)
        : config_(config), settings_(settings), paths_(std::move(paths)), files_(check.state), build_(check.build),
          previous_(std::move(previous)), bug_report_(MakeBugReportPage()),
          online_page_(std::make_unique<OnlinePage>(UserDir())) {}
    // The content's unload reaches members destroyed before the host.
    ~LauncherApp() {
        controllers_.Close();
        host_.Close();
    }
    LauncherApp(const LauncherApp&) = delete;
    LauncherApp& operator=(const LauncherApp&) = delete;

    bool game_process_started() const { return game_process_started_; }

    // Runs the launcher window until Play or Quit. False when no window could be opened.
    bool Run(Outcome& outcome) {
        HostOptions options;
        options.title = kGameTitle;
        if (const std::string instance = cfb_instance_label(); !instance.empty()) options.title += " [" + instance + "]";
        options.restore = ReadPlacement(settings_);
        // CFB_LAUNCHER_SHOTS=<folder>: every page into the folder, hidden, then quit (development aid).
        const char* shots = std::getenv("CFB_LAUNCHER_SHOTS");
        options.hidden = shots != nullptr;
        if (!shots) {
            updater_ = std::make_unique<trg::update::UpdateController>(MakeUpdateConfig(InstallDir()));
            updater_->StartCheck();
        }
        options.renderer = RequestedRenderer(config_);
        options.clear = LauncherTheme().bg;
        PrepareGraphicsCards();
        content_ = {[this](LauncherHost& host) { return LoadContent(host); }, [this] { first_outcome_ = Frame(); },
                    [this] { UnloadContent(); }};
        if (!host_.Open(options, content_)) {
            return false;
        }
        outcome = first_outcome_;
        shown_at_ = ImGui::GetTime();

        while (outcome == Outcome::kRunning) {
            if (!host_.WaitForFrame()) {
                outcome = Outcome::kQuit;
                break;
            }
            if (host_.TakeDisplaysChanged()) {
                displays_ = ListDisplays();
            }
            host_.BeginFrame();
            outcome = Frame();
            std::string shot;
            if (shots) {
                constexpr int kFramesPerPage = 8;
                const int page = frames_ / kFramesPerPage;
                if (page >= static_cast<int>(std::size(kPageOrder))) {
                    outcome = Outcome::kQuit;
                } else if (frames_ % kFramesPerPage == 0) {
                    launcher_->GoToPage(page);
                } else if (frames_ % kFramesPerPage == kFramesPerPage - 1) {
                    shot = std::string(shots) + "/page_" + std::to_string(page) + "_" + PageName(kPageOrder[page]) + ".png";
                }
                ++frames_;
            }
            host_.EndFrame(LauncherTheme().bg, shot.empty() ? nullptr : shot.c_str());
            PumpGraphicsProbe(++frames_shown_);
        }
        if (probe_task_.Shutdown()) {
            std::printf("%s\n", ProbeCancelledLine(cards_.generation()).c_str());
        }
        bug_report_->Shutdown();
        online_page_.reset();
        controllers_.Close();
        if (updater_) {
            updater_->Cancel();
            if (updater_->Busy()) {
                // Do not join a network call on the UI thread when the launcher leaves.
                updater_.release();
            }
        }
        if (!skip_finish_save_) {
            SavePlacement(placement_.Flush());
        }
        if (placement_.Current()) {
            host_.LogPlacement("close", *placement_.Current());
        }
        launcher_.reset();
        host_.Close();
        Log(outcome == Outcome::kPlay ? "closed, starting the game" : "closed");
        return true;
    }

private:
    // Everything that lives in one renderer attempt's Dear ImGui context and renderer. Header art is optional.
    bool LoadContent(LauncherHost& host) {
        displays_ = ListDisplays();
        placement_ = PlacementTracker(host.Restored());
        fonts_ = trg::LoadSystemFonts(trg::layout::kTextBody);
        ImGui::GetStyle().DisabledAlpha = palette::kDisabledAlpha;
        host.StartupReached(LauncherStage::kFonts, fonts_.regular ? "system=1" : "system=0");
        sponsor_icon_ = LoadSponsorIcon(host);
        LoadLauncherImage("header-art.png", header_art_image_);
        host.StartupReached(LauncherStage::kTextures, sponsor_icon_ != ImTextureID{} ? "sponsor=1" : "sponsor=0");
        trophy_page_ = std::make_unique<TrophyPage>(host, UserDir());
        localization::SetActiveLanguage(settings_.Get(kTextLanguageKey, kDefaultTextLanguage));
        trg::SetTranslator(&localization::TranslateLauncherText);
        launcher_ = std::make_unique<trg::Launcher>(MakeConfig());
        launcher_->GoToPage(page_);
        host.StartupReached(LauncherStage::kPages, "pages=" + std::to_string(std::size(kPageOrder)));
        return true;
    }

    void UnloadContent() {
        if (launcher_) {
            page_ = launcher_->page();
        }
        launcher_.reset();
        trophy_page_.reset();
        // The attempt's textures go with its renderer.
        sponsor_icon_ = {};
        header_art_ = {};
        header_art_width_ = header_art_height_ = 0;
        header_art_image_ = {};
        page_icons_.clear();
        fonts_ = {};
    }

    // Made again whenever the header's size changes; none when the picture is missing.
    ImTextureID HeaderArtTexture(int width, int height) {
        if (header_art_image_.rgba.empty() || width <= 0 || height <= 0) {
            return ImTextureID{};
        }
        if (width != header_art_width_ || height != header_art_height_) {
            header_art_width_ = width;
            header_art_height_ = height;
            host_.DestroyTexture(header_art_);
            const std::vector<uint8_t> rgba = BuildHeaderArt(header_art_image_.rgba.data(), header_art_image_.width,
                                                             header_art_image_.height, width, height);
            header_art_ = rgba.empty() ? ImTextureID{} : host_.CreateTexture(rgba.data(), width, height);
        }
        return header_art_;
    }

    // Rasterized once per page and pixel size; a size the sidebar no longer uses keeps its texture until the renderer goes.
    ImTextureID PageIconTexture(PageId page, int pixels) {
        const auto [icon, is_new] = page_icons_.try_emplace({page, pixels});
        if (is_new) {
            const std::vector<uint8_t> rgba = RenderPageIcon(page, pixels);
            if (!rgba.empty()) {
                icon->second = host_.CreateTexture(rgba.data(), pixels, pixels);
            }
            if (icon->second == ImTextureID{}) {
                Log("sidebar icon unavailable: %s at %d px", PageName(page), pixels);
            }
        }
        return icon->second;
    }

    Outcome Frame() {
        TrackPlacement();
        PollPadCapture();
        PollInstall();
        PollOnline();
        PollUpdate();
        bug_report_->Poll(ImGui::GetTime());
        PollGraphicsForPlay();
        if (play_.starting() && ImGui::GetTime() - play_started_ >= kPlayFeedbackSeconds) {
            if (!SeparateGameProcess(config_, settings_)) {
                return Outcome::kPlay;
            }
            std::string error;
            if (StartGameProcess(config_, error)) {
                game_process_started_ = true;
                return Outcome::kPlay;
            }
            play_.Cancel();
            launcher_->SetStatus("Could not start the game. " + error, 10.0);
        }
        ImGuiIO& io = ImGui::GetIO();
        if (play_.starting()) {
            io.ClearInputKeys();
            io.ClearInputMouse();
        }
        ImGui::BeginDisabled(play_.starting());
        localization::SetActiveLanguage(settings_.Get(kTextLanguageKey, kDefaultTextLanguage));
        const trg::Result result = launcher_->Frame();
        ImGui::EndDisabled();
        if (updater_ && result == trg::Result::kNone && !play_.starting()) {
            if (HandleUpdateAction(trg::update::DrawUpdateBanner(updater_->snapshot(), launcher_->config().theme, fonts_))) {
                return Outcome::kQuit;
            }
        }
        if (const std::optional<std::filesystem::path> picked = browser_.Draw(fonts_.regular, fonts_.size, LauncherTheme())) {
            StartInstall(Utf8(*picked));
        }
        if (play_.starting()) {
            DrawStartingMessage();
        }
        problem_.Draw(fonts_, LauncherTheme());
        switch (result) {
        case trg::Result::kPlay:
            RequestPlay();
            break;
        case trg::Result::kQuit:
            if (LauncherQuits(true, play_.starting(), ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
                return Outcome::kQuit;
            }
            break;
        case trg::Result::kNone:
            break;
        }
        return Outcome::kRunning;
    }

    void PollUpdate() {
        if (updater_) {
            updater_->Poll();
        }
    }

    // True when the launcher must close because the update helper took over.
    bool HandleUpdateAction(trg::update::UpdateUiAction action) {
        const auto ready_to_leave = [this] {
            if (install_.running()) {
                launcher_->SetStatus(Tr("Wait for the current install to finish."), 5.0);
                return false;
            }
            if (!launcher_->Save()) {
                return false;
            }
            SavePlacement(placement_.Flush());
            return true;
        };
        switch (action) {
        case trg::update::UpdateUiAction::kDownload:
            updater_->StartDownload();
            break;
        case trg::update::UpdateUiAction::kRetry:
            if (!updater_->RetryNeedsInstall()) {
                updater_->Retry();
            } else if (ready_to_leave() && updater_->Retry()) {
                skip_finish_save_ = true;
                return true;
            }
            break;
        case trg::update::UpdateUiAction::kRestart:
            if (ready_to_leave() && updater_->BeginInstall()) {
                skip_finish_save_ = true;
                return true;
            }
            break;
        case trg::update::UpdateUiAction::kNone:
            break;
        }
        return false;
    }

    // PLAY saves the settings once here, then starts the transition. A failed save keeps the launcher open.
    void RequestPlay() {
        if (play_.starting()) {
            return;
        }
        Recheck();
        if (files_ == GameFileState::kValid && !GraphicsUsable()) {
            return;
        }
        if (files_ == GameFileState::kValid && online_page_ && online_page_->PlayNeedsTest(settings_)) {
            online_page_->PointToConnectionTest();
            GoToPage(PageId::kOnline);
            launcher_->SetStatus(kConnectionTestRequired, 6.0);
            return;
        }
        const bool busy = install_.running();
        switch (play_.Request(busy, files_ == GameFileState::kValid, [this] { return launcher_->Save(); })) {
        case PlayRequest::kStarting:
            play_started_ = ImGui::GetTime();
            launcher_->SetStatus("", 0.0);
            Log("settings saved, starting the game");
            break;
        case PlayRequest::kFilesNotReady:
            launcher_->SetStatus(std::string(Tr(StatusTitle(files_))) + ". Install the game files first.", 6.0);
            break;
        case PlayRequest::kBusy:
            launcher_->SetStatus("Wait for the game file changes to finish.", 6.0);
            break;
        case PlayRequest::kSaveFailed:
            Log("could not save the settings");
            break;
        }
    }

    // The processor check, then Vulkan as a probe found it; a probe that has not answered, or said no, is asked again and
    // Play waits for it.
    bool GraphicsUsable() {
        char cause[320] = "", advice[320] = "";
        if (config_.check_graphics && !config_.check_graphics(cause, sizeof(cause), advice, sizeof(advice))) {
            problem_.Show(cause, advice);
            Log("graphics unavailable, staying open");
            return false;
        }
        switch (cards_.CheckForPlay()) {
        case GraphicsCards::Play::kReady:
            return true;
        case GraphicsCards::Play::kWait:
            Log("waiting for the graphics card detection before starting");
            return false;
        case GraphicsCards::Play::kRefuse:
            ShowVulkanProblem();
            return false;
        }
        return false;
    }

    void ShowVulkanProblem() {
        const GpuProbeOutcome& last = cards_.last();
        problem_.Show(last.cause.empty() ? "Vulkan is not available on this system." : last.cause.c_str(),
                      last.advice.empty() ? "Update your graphics driver and try again." : last.advice.c_str());
        Log("graphics compatibility check: %s, staying open",
            last.answered() ? CfbVulkanProbe::StatusName(last.status) : ProbeEndName(last.end));
    }

    void PollGraphicsForPlay() {
        if (cards_.play_waiting() && cards_.PlaceholderDue(ImGui::GetTime()) && !play_check_noted_) {
            play_check_noted_ = true;
            launcher_->SetStatus("Checking the graphics card...", 10.0);
        }
        const std::optional<GraphicsCards::Play> answer = cards_.TakePlayAnswer();
        if (!answer) {
            return;
        }
        if (std::exchange(play_check_noted_, false)) {
            launcher_->SetStatus("", 0.0);
        }
        if (*answer == GraphicsCards::Play::kRefuse) {
            ShowVulkanProblem();
        } else {
            RequestPlay();
        }
    }

    void PrepareGraphicsCards() {
        cards_ = GraphicsCards(settings_.Get(kGraphicsCardKey));
        const std::filesystem::path marker = UserDir() / kGpuProbeMarker;
        const ProbeMarker last = ReadProbeMarker(marker);
        if (last == ProbeMarker::kStale) {
            RemoveProbeMarker(marker);
        }
        if (SoftwareRecovery(config_)) {
            cards_.DisableAutoProbe(GraphicsCards::AutoProbe::kRecovery);
        } else if (ProbeInterrupted(last)) {
            cards_.DisableAutoProbe(GraphicsCards::AutoProbe::kInterrupted);
        }
        if (cards_.auto_probe() != GraphicsCards::AutoProbe::kOn) {
            std::printf("%s\n", ProbeSkippedLine(cards_.auto_probe(), last).c_str());
        }
    }

    // Once per drawn frame: the startup probe after the first complete frames, then any probe Play asked for.
    void PumpGraphicsProbe(int frames_shown) {
        const double now = ImGui::GetTime();
        cards_.FrameShown(frames_shown, now - shown_at_);
        if (std::optional<GpuProbeTask::Finished> finished = probe_task_.Take()) {
            if (cards_.Accept(finished->generation, finished->outcome)) {
                if (finished->generation <= kLoggedProbeRuns) {
                    std::printf("%s\n", ProbeFinishedLine(finished->generation, finished->outcome, now - probe_started_).c_str());
                }
                SelectListedGpu();
            }
        }
        if (probe_task_.running()) {
            return;
        }
        if (const std::optional<uint64_t> run = cards_.Begin(now)) {
            probe_started_ = now;
            if (*run <= kLoggedProbeRuns) {
                std::printf("%s\n", ProbeStartedLine(*run, frames_shown, now - shown_at_).c_str());
            }
            const std::filesystem::path marker = UserDir() / kGpuProbeMarker;
            const uint64_t id = *run;
            const auto probe = [marker, id](const CancelFlag& cancel) {
                return ProbeWithMarker(marker, cancel, [id](const CancelFlag& stop) { return ProbeInChildProcess(id, stop); });
            };
            if (!probe_task_.Start(id, probe)) {
                cards_.Abandon(*run);
            }
        }
    }

    void Recheck() {
        const GameCheck check = CheckAndLog(paths_);
        files_ = check.state;
        build_ = check.build;
    }

    // While a binding waits, and until the pressed button is released, the controller must not also drive the
    // launcher: Menu would press Play. A capture whose row is no longer drawn (another page) is cancelled.
    void PollPadCapture() {
        if (pad_capture_.active() && !pad_capture_drawn_) {
            pad_capture_.Cancel();
            pad_hold_ = true;
        }
        pad_capture_drawn_ = false;
        if (!pad_capture_.active() && !pad_hold_) {
            return;
        }
        const std::vector<PadSample> pads = controllers_.Read();
        if (pad_capture_.active()) {
            const CfbPadAction action = pad_capture_.action();
            const PadCaptureResult result = pad_capture_.Update(pads, ImGui::IsKeyPressed(ImGuiKey_Escape, false));
            if (result.kind == PadCaptureResult::Kind::kAssigned && !SetPadSource(settings_, action, result.source)) {
                launcher_->SetStatus("A trigger can only stay L2 or R2. Choose a button.", 6.0);
            } else if (result.kind == PadCaptureResult::Kind::kNoController) {
                launcher_->SetStatus("No controller connected. Connect one to change this binding.", 6.0);
            }
            pad_hold_ = !pad_capture_.active();
        } else if (std::none_of(pads.begin(), pads.end(),
                                [](const PadSample& pad) { return FirstPressedSource(pad) != CFB_PAD_SOURCE_NONE; })) {
            pad_hold_ = false;
            controllers_.Close();
        }
        ImGui::GetIO().ClearInputKeys();
    }

    void TrackPlacement() {
        const auto state = host_.State();
        if (!state) {
            return;
        }
        placement_.Observe(*state, host_.Fullscreen(), ImGui::GetTime());
        SavePlacement(placement_.TakeSettled(ImGui::GetTime()));
    }

    void SavePlacement(const std::optional<WindowPlacement>& placement) {
        if (placement && !settings_.SaveNow(PlacementValues(*placement))) {
            Log("could not save the launcher window placement");
        }
    }

    void DrawStartingMessage() {
        constexpr const char* kText = "Settings saved. Starting game...";
        ImGui::PushFont(fonts_.semibold, fonts_.size * 1.25f);
        const float size = ImGui::GetFontSize();
        const ImVec2 text_size = ImGui::CalcTextSize(kText);
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const ImVec2 pos(viewport->Pos.x + (viewport->Size.x - text_size.x) * 0.5f,
                         viewport->Pos.y + (viewport->Size.y - text_size.y) * 0.5f);
        ImGui::GetForegroundDrawList()->AddText(ImGui::GetFont(), size, pos, Col32(palette::kActionLink), kText);
        ImGui::PopFont();
    }

    trg::LauncherConfig MakeConfig() {
        trg::LauncherConfig c;
        c.settings = &settings_;
        c.save_on_play = false;
        c.theme = LauncherTheme();
        c.fonts = fonts_;
        c.branding.title = "CATHERINE: FULL BODY";
        c.branding.fade_into_page = false;
        c.branding.subtitle_color = Hex(palette::kActionLink);
        c.branding.subtitle_segments = {
            {"PC PORT   \xC2\xB7   ", ""},
            {"v" CFB_PORT_VERSION "   \xC2\xB7   ", ""},
            {"BY SAULOB", kAuthorUrl},
        };
        c.branding.background = LauncherHeader([this](int width, int height) { return HeaderArtTexture(width, height); });
        c.sponsor = {"Sponsor on GitHub", kSponsorUrl, sponsor_icon_};
        c.hints = "Enter  Play     Alt+F4  Quit     Ctrl+S  Save";
        c.note = "Play applies the changes. Save keeps them without starting.";
        for (const PageId page : kPageOrder) {
            c.pages.push_back(MakePage(page));
            c.pages.back().icon = [this, page](int pixels) { return PageIconTexture(page, pixels); };
        }
        c.can_play = [this] {
            if (install_.running()) {
                return trg::PlayCheck{false, "Wait for the installation to finish.", 0};
            }
            if (files_ != GameFileState::kValid) {
                return trg::PlayCheck{false, "The game files are not ready: see the Play page.", 0};
            }
            if (frame_rate::EngineHz(frame_rate::Parse(settings_.Get(kFrameRateKey, frame_rate::kDefault.id))) == 0) {
                const auto gameplay = std::find(std::begin(kPageOrder), std::end(kPageOrder), PageId::kGameplay);
                return trg::PlayCheck{false, frame_rate::kUnlimitedUnavailable,
                                      static_cast<int>(gameplay - std::begin(kPageOrder))};
            }
            if (online_page_ && online_page_->PlayNeedsTest(settings_)) {
                if (play_attempts_.Pressed(ImGui::GetFrameCount())) online_page_->PointToConnectionTest();
                const auto online = std::find(std::begin(kPageOrder), std::end(kPageOrder), PageId::kOnline);
                return trg::PlayCheck{false, kConnectionTestRequired, static_cast<int>(online - std::begin(kPageOrder))};
            }
            return trg::PlayCheck{};
        };
        return c;
    }

    trg::Page MakePage(PageId page) {
        const std::string name(PageName(page));
        switch (page) {
        case PageId::kPlay:
            return {name, "Check the game files and start playing.", [this](trg::Ui& ui) { PagePlay(ui); },
                    [this] { return files_ != GameFileState::kValid; }, nullptr};
        case PageId::kDisplay:
            return {name, "Window, monitor, graphics card, scaling and presentation.",
                    [this](trg::Ui& ui) { PageDisplay(ui); }, nullptr, nullptr};
        case PageId::kGraphics:
            return {name, "Render resolution, anti-aliasing and texture filtering.", [](trg::Ui& ui) { GraphicsRows(ui); }, nullptr,
                    nullptr};
        case PageId::kGameplay:
            return {name, "Readouts and how the game starts.",
                    [](trg::Ui& ui) { GameplayRows(ui, kSeparateGameProcessAvailable); }, nullptr, nullptr};
        case PageId::kOnline:
            return {name, "Online play: connection status and friends.",
                    [this](trg::Ui& ui) { online_page_->Draw(ui); }, nullptr,
                    [this] { return online_page_ ? static_cast<int>(online_page_->PendingRequests()) : 0; }};
        case PageId::kControls:
            return {name, "Controller and keyboard.", [this](trg::Ui& ui) { PageControls(ui); }, nullptr, nullptr};
        case PageId::kTrophies:
            return {name, "Your trophies on this PC.", [this](trg::Ui& ui) { PageTrophies(ui); }, nullptr, nullptr};
        case PageId::kBugReport:
            return {name, "Report a problem to the developer and follow your reports.",
                    [this](trg::Ui& ui) { bug_report_->Draw(ui); }, [this] { return bug_report_->HasNotification(); },
                    nullptr};
        case PageId::kAbout:
            return {name, "This port, and where your files and settings live.", [this](trg::Ui& ui) { PageAbout(ui); },
                    nullptr, nullptr};
        }
        return {};
    }

    void PagePlay(trg::Ui& ui) {
        PlayPageView view;
        view.ready = files_ == GameFileState::kValid;
        view.title = view.ready && build_ ? JoinWithDot(Tr(StatusTitle(files_)), build_->label) : StatusTitle(files_);
        view.detail = view.ready && build_ ? BuildMetadataText(*build_) : StatusDetail(files_);
        if (view.ready && build_) {
            if (const GameBuild* update = UpdateBuildOf(*build_)) {
                view.update_note = "Install the " + std::string(update->label) + " update package to play it.";
            }
        }
        view.failure_title = install_failure_;
        view.failure_text = install_failure_text_;
        view.failure_logged = install_failure_logged_;
        if (previous_ && previous_->Crashed()) {
            view.crash_lines = CrashNoticeLines(*previous_);
        }
        view.files_help = GameFilesHelp();
        view.install = &install_;
        // Nothing is sent from here: Bug Report opens with the session's log selected.
        PlayRows(ui, view,
                 {[this](InstallSource source) { BrowseAndInstall(source); }, [this] { OpenLogsFolder(); },
                  [this] {
                      bug_report_->SelectDiagnosticsLog();
                      GoToPage(PageId::kBugReport);
                  },
                  [this] {
                      bug_report_->SelectLog(previous_->log.name);
                      GoToPage(PageId::kBugReport);
                  }});
    }

    void GoToPage(PageId page) {
        for (size_t i = 0; i < std::size(kPageOrder); ++i) {
            if (kPageOrder[i] == page) launcher_->GoToPage(int(i));
        }
    }

    std::unique_ptr<BugReportPage> MakeBugReportPage() {
        BugReportPage::Places places;
        places.logs_dir = PathFromUtf8(config_.logs_dir ? config_.logs_dir : "");
        places.running_log = PathFromUtf8(config_.session_log ? config_.session_log : "");
        places.user_dir = UserDir();
        if (const char* base = SDL_GetBasePath()) places.install_folders.push_back(PathFromUtf8(base));
        places.install_folders.insert(places.install_folders.end(), {paths_.app0, paths_.image_dir, places.user_dir, places.logs_dir});
        const std::string endpoint = ConfiguredReportEndpoint();
        Log("bug reports: %s", endpoint.empty() ? "online reports off, no report service configured" : "report service configured");
        return std::make_unique<BugReportPage>(std::move(places), ReportClient(endpoint, HttpReportPost(endpoint)),
                                               [this] { return CurrentReportFacts(); }, [this] { OpenLogsFolder(); });
    }

    ReportFacts CurrentReportFacts() const {
        ReportFacts facts;
        facts.launcher_version = CFB_PORT_VERSION;
        facts.game_build = files_ == GameFileState::kValid && build_ ? build_->label : InstalledGameName(files_, build_);
        facts.game_version = build_ ? BuildMetadataText(*build_) : std::string();
        facts.title_id = build_ ? build_->title_id : std::string();
        facts.operating_system = OperatingSystemText();
        return facts;
    }

    void BrowseAndInstall(InstallSource source) {
        if (install_.running() || browser_.active()) {
            return;
        }
        if (UseBuiltInChooser()) {
            browser_.Open(paths_.app0.parent_path().parent_path().parent_path(),
                          source == InstallSource::kFolder ? BrowseFor::kGameFolder : BrowseFor::kPackage);
            return;
        }
        SourceChoosers choosers;
        choosers.file = [](const std::string& title, const std::vector<trg::FileFilter>& filters) {
            return trg::BrowseForFile(title, filters);
        };
        choosers.folder = [](const std::string& title) { return trg::BrowseForFolder(title); };
        StartInstall(ChooseInstallSource(source, choosers));
    }

    // A test instance keeps its CFB_GAME_BUILD: installing another build would move the active build of every other
    // instance.
    bool BuildPinned() const {
        const char* pinned = std::getenv(kPinnedBuildVariable);
        if (!pinned || !*pinned) {
            return false;
        }
        Log("game build pinned by %s=%s: package selection is off", kPinnedBuildVariable, pinned);
        return true;
    }

    void StartInstall(const std::string& picked) {
        if (picked.empty() || BuildPinned()) {
            return;
        }
        install_failure_.clear();
        install_failure_text_.clear();
        install_failure_logged_ = false;
        outcome_ = std::make_shared<InstallResult>();
        const bool started = install_.Start(
            kInstallStartLabel,
            [outcome = outcome_, source = PathFromUtf8(picked), roots = RootsOf(paths_),
             replace = files_ == GameFileState::kValid](trg::Task& task) {
                InstallHooks hooks;
                hooks.replace_active = replace;
                hooks.phase = [&task](const char* text) {
                    task.SetLabel(text);
                    task.Progress(0, 0);
                };
                hooks.progress = [&task](uint64_t done, uint64_t total) {
                    task.Progress(static_cast<long long>(done), static_cast<long long>(total));
                    return !task.cancelled();
                };
                *outcome = InstallGame(source, roots, hooks);
                WriteDiagnostics(outcome->diagnostics);
                return outcome->ok() ? std::string() : std::string(DescribeInstall(outcome->status).title);
            });
        if (started) {
            Log("installing the game from %s", picked.c_str());
        }
    }

    // On the install thread, so a block written before a cancelled install or a closing launcher still reaches the
    // log; one write keeps other threads' lines out of it.
    static void WriteDiagnostics(const std::vector<std::string>& lines) {
        if (lines.empty()) {
            return;
        }
        std::string block;
        for (const std::string& line : lines) {
            block += line + "\n";
        }
        std::fputs(block.c_str(), stdout);
        std::fflush(stdout);
        KeepSessionLog();
    }

    // Runs every frame so a finished install is picked up whichever page is open.
    void PollInstall() {
        if (install_.Finish() == trg::Task::State::kIdle) {
            return;
        }
        const std::shared_ptr<InstallResult> outcome = std::move(outcome_);
        if (!outcome) {
            return;
        }
        const InstallMessage message = DescribeInstall(outcome->status);
        if (outcome->ok()) {
            if (outcome->status == InstallStatus::kUpToDate) {
                Log("game already up to date: %s", outcome->detail.c_str());
            } else if (outcome->status == InstallStatus::kActivated) {
                Log("game activated: %s", outcome->build->label);
            } else {
                Log("game installed: %zu files (%zu linked), %llu bytes", outcome->files, outcome->linked,
                    static_cast<unsigned long long>(outcome->bytes));
            }
            paths_ = ActiveBuildPaths(RootsOf(paths_));
            Recheck();
            launcher_->SetStatus(std::string(message.title) + ". " + message.text, 6.0);
            return;
        }
        if (outcome->status == InstallStatus::kCancelled) {
            Log("game install cancelled");
            launcher_->SetStatus(std::string(message.title) + ". " + message.text, 6.0);
            return;
        }
        Log("game install failed: %s (%s)", message.title.c_str(), LogSafe(outcome->detail, 600).c_str());
        install_failure_ = message.title;
        install_failure_text_ = message.text;
        install_failure_logged_ = !outcome->diagnostics.empty();
        launcher_->SetStatus(std::string("Install failed: ") + install_failure_, 8.0);
    }

    const Display* SelectedDisplay() const { return DisplayForSetting(displays_, settings_.GetInt(kMonitorKey, 1)); }

    void PageDisplay(trg::Ui& ui) {
        ui.Choice("Display mode", "Borderless Fullscreen fills the monitor. F11 switches while playing.", kDisplayModeKey,
                  "windowed", {{"windowed", "Windowed"}, {"borderless", "Borderless Fullscreen"}}, 2);
        ui.Row("Window size", kWindowSizeHelp);
        WindowSizeCombo();
        ui.Row("Monitor", kMonitorHelp);
        MonitorCombo();
        ui.Row("Graphics card", kGraphicsCardHelp);
        GraphicsCardCombo(ui);
        ui.Toggle("VSync", kVSyncHelp, kVSyncKey, true, "Off", "On");
        PresentationRows(ui);
    }

    void WindowSizeCombo() {
        int width = settings_.GetInt(kWindowWidthKey, kDefaultWindowWidth);
        int height = settings_.GetInt(kWindowHeightKey, kDefaultWindowHeight);
        if (width <= 0 || height <= 0) {
            width = kDefaultWindowWidth;
            height = kDefaultWindowHeight;
        }
        const WindowSize current{width, height};
        const Display* display = SelectedDisplay();
        if (ImGui::BeginCombo("##window_size", WindowSizeLabel(current).c_str())) {
            for (const WindowSize size : kWindowSizes) {
                const bool selected = size == current;
                if (!selected && display && !WindowSizeFits(size, *display)) {
                    continue;
                }
                if (ImGui::Selectable(Verbatim(WindowSizeLabel(size)), selected) && !selected) {
                    settings_.SetInt(kWindowWidthKey, size.width);
                    settings_.SetInt(kWindowHeightKey, size.height);
                }
            }
            ImGui::EndCombo();
        }
    }

    // Only a list a probe found replaces the saved card.
    void SelectListedGpu() {
        const std::string card = CfbGraphics::ResolveGpu(cards_.names(), settings_.Get(kGraphicsCardKey));
        if (!card.empty() && card != settings_.Get(kGraphicsCardKey)) {
            settings_.Set(kGraphicsCardKey, card);
        }
    }

    void GraphicsCardCombo(trg::Ui& ui) {
        const std::string current = settings_.Get(kGraphicsCardKey);
        const GraphicsCardRow row = DescribeGraphicsCardRow(cards_, current, ImGui::GetTime());
        ImGui::BeginDisabled(!row.enabled);
        if (ImGui::BeginCombo("##graphics_card", TrValue(row.preview).c_str())) {
            for (const std::string& name : cards_.names()) {
                if (ImGui::Selectable(Verbatim(name), name == current) && name != current) {
                    settings_.Set(kGraphicsCardKey, name);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (!row.note.empty()) {
            ui.Help(row.note.c_str());
        }
    }

    void MonitorCombo() {
        const int current = settings_.GetInt(kMonitorKey, 1);
        if (ImGui::BeginCombo("##monitor", MonitorLabel(current, displays_).c_str())) {
            for (int i = 1; i <= static_cast<int>(displays_.size()); ++i) {
                if (ImGui::Selectable(Verbatim(MonitorLabel(i, displays_)), i == current) && i != current) {
                    settings_.SetInt(kMonitorKey, i);
                }
            }
            ImGui::EndCombo();
        }
    }

    void PageControls(trg::Ui& ui) {
        ControllerRows(ui, DetectControllers(), [this] { OpenUserFolder(); });
        if (ui.ConfirmRow("Keyboard defaults", "Puts the keyboard controls and the port hotkeys back to their defaults.",
                          "Reset to defaults", "Put every key back to its default?", "Reset")) {
            ResetKeys(settings_);
            ui.SetStatus("Keys reset to defaults.");
        }
        const PadBindingRequest request = ControllerBindingRows(ui, pad_capture_.active() ? int(pad_capture_.action()) : -1);
        pad_capture_drawn_ = pad_capture_.active();
        if (request.cancel) {
            pad_capture_.Cancel();
            pad_hold_ = true;
        } else if (request.begin >= 0) {
            if (pad_capture_.Begin(static_cast<CfbPadAction>(request.begin), ControllerReader::Connected())) {
                pad_capture_drawn_ = true;
            } else {
                ui.SetStatus("No controller connected. Connect one to change this binding.");
            }
        }
        if (ui.Section("Keyboard controls", true)) {
            ui.Help("Click a key, then press the new one. Esc cancels. A key can be used for more than one control.");
            for (int action = 0; action < CFB_KEY_FIRST_HOTKEY; ++action) {
                KeyRow(ui, static_cast<CfbKeyAction>(action));
            }
        }
        if (ui.Section("Port hotkeys", true)) {
            ui.Help(kWindowModeKeyHelp);
            for (int action = CFB_KEY_FIRST_HOTKEY; action < CFB_KEY_COUNT; ++action) {
                KeyRow(ui, static_cast<CfbKeyAction>(action));
            }
        }
    }

    void KeyRow(trg::Ui& ui, CfbKeyAction action) {
        const std::optional<ImGuiKey> key =
            ui.KeyBindRow(cfb_key_actions[action].label, nullptr, KeyDisplayName(SavedKey(settings_, action)));
        if (!key) {
            return;
        }
        if (const int scancode = ScancodeOf(*key)) {
            SetKey(settings_, action, scancode);
        } else {
            ui.SetStatus("That key cannot be used.");
        }
    }

    std::filesystem::path UserDir() const { return PathFromUtf8(config_.user_dir ? config_.user_dir : "user"); }

    void OpenUserFolder() {
        std::error_code ec;
        const std::filesystem::path user = UserDir();
        std::filesystem::create_directories(user, ec);
        trg::OpenInFileManager(Utf8(user));
    }

    // The launcher's own SDL gamepad list: the names SDL knows, read only while the Controls page is drawn.
    static std::vector<DetectedController> DetectControllers() {
        std::vector<DetectedController> found;
        if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
            return found;
        }
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        for (int i = 0; ids && i < count; ++i) {
            DetectedController controller;
            const SDL_GUID guid = SDL_GetGamepadGUIDForID(ids[i]);
            controller.key = cfb_pad_assign_key_from_guid(guid.data, sizeof(guid.data));
            const char* name = SDL_GetGamepadNameForID(ids[i]);
            controller.name = name && *name ? name : "Controller";
            controller.vendor = SDL_GetGamepadVendorForID(ids[i]);
            controller.product = SDL_GetGamepadProductForID(ids[i]);
            controller.type = GamepadTypeLabel(SDL_GetGamepadTypeForID(ids[i]));
            controller.virtual_device = SDL_IsJoystickVirtual(ids[i]) || (controller.vendor == 0x28de && controller.product == 0x11ff);
            found.push_back(std::move(controller));
        }
        SDL_free(ids);
        return found;
    }

    // Every frame, whatever page is shown: the link and a finished Connection test do not wait for the Online page.
    void PollOnline() {
        if (!online_page_) {
            return;
        }
        OnlineClient::Game game;
        if (build_ && files_ == GameFileState::kValid) {
            game.build = build_->folder;
            game.dlc = settings_.GetBool(kEnableDlcContentKey, false) && HasBuiltinAddons(*build_) ? 1 : 0;
            // The same key the game sends: only the same build, engine rate and DLC setting play together.
            const int engine_hz = frame_rate::EngineHz(frame_rate::Parse(settings_.Get(kFrameRateKey, frame_rate::kDefault.id)));
            game.compat = net::compat_key(game.build, engine_hz, game.dlc == 1);
        }
        online_page_->Tick(settings_, game, ImGui::GetTime());
    }

    void PageTrophies(trg::Ui& ui) {
        trophy_page_->SetGame(files_ == GameFileState::kValid ? paths_.app0 : std::filesystem::path());
        trophy_page_->Draw(ui);
    }

    void PageAbout(trg::Ui& ui) {
        AboutPageView view;
        view.description = "Catherine: Full Body for PlayStation 4, running natively on this PC from your own package (" +
                           SupportedBuildsText() + "). No game files are included.";
        std::error_code ec;
        if (std::filesystem::is_directory(paths_.app0, ec)) {
            view.game_folder = paths_.app0;
        }
        view.user_folder = UserDir();
        std::filesystem::create_directories(view.user_folder, ec);
        if (const std::filesystem::path saves = view.user_folder / "savedata"; std::filesystem::is_directory(saves, ec)) {
            view.saves_folder = saves;
        }
#ifdef _WIN32
        const char* platform = "Windows x64";
#else
        const char* platform = "Linux x86-64";
#endif
        view.facts = {{"Port version", CFB_PORT_VERSION},
                      {"Game", InstalledGameName(files_, build_)},
                      {"Renderer", "Vulkan"},
                      {"Platform", platform}};
        char libraries[96];
        std::snprintf(libraries, sizeof(libraries), "SDL %d.%d.%d  \xC2\xB7  Dear ImGui %s  \xC2\xB7  TRG Launcher %s",
                      SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
                      SDL_VERSIONNUM_MICRO(SDL_GetVersion()), IMGUI_VERSION, CFB_TRG_LAUNCHER_VERSION);
        view.libraries = libraries;
        view.repository = kPortRepository;
        view.repository_url = kPortUrl;
        AboutRows(ui, view,
                  {[](const std::filesystem::path& folder) { trg::OpenInFileManager(Utf8(folder)); },
                   [this] {
                       std::error_code exists;
                       if (launcher_->Save()) {
                           trg::OpenInFileManager(
                               Utf8(std::filesystem::exists(settings_.file(), exists) ? settings_.file() : UserDir()));
                       }
                   },
                   [this] {
                       settings_.ResetToDefaults();
                       SelectListedGpu();
                       launcher_->SetStatus("Settings reset to defaults. Save or press Play to keep them.", 6.0);
                       Log("settings reset to defaults (pending)");
                   },
                   [this] { OpenLogsFolder(); }});
    }

    void OpenLogsFolder() {
        if (!config_.logs_dir || !*config_.logs_dir) {
            Log("could not open the logs folder: no logs directory is configured");
            launcher_->SetStatus("Could not open the logs folder.", 6.0);
            return;
        }
        std::error_code ec;
        std::filesystem::path folder = PathFromUtf8(config_.logs_dir);
        std::filesystem::create_directories(folder, ec);
        if (!std::filesystem::is_directory(folder, ec)) {
            Log("could not create the logs folder %s: %s", Utf8(folder).c_str(), ec.message().c_str());
            const std::filesystem::path parent = folder.parent_path();
            ec.clear();
            if (parent.empty() || !std::filesystem::is_directory(parent, ec)) {
                launcher_->SetStatus("Could not open the logs folder.", 6.0);
                return;
            }
            folder = parent;
        }
        trg::OpenInFileManager(Utf8(folder));
    }

    const CfbLauncherConfig& config_;
    LauncherSettings& settings_;
    GamePaths paths_;
    GameFileState files_;
    const GameBuild* build_ = nullptr;
    LauncherHost host_;
    LauncherContent content_;
    Outcome first_outcome_ = Outcome::kRunning;
    int page_ = 0;
    std::vector<Display> displays_;
    GraphicsCards cards_;
    GpuProbeTask probe_task_;
    double shown_at_ = 0.0;
    double probe_started_ = 0.0;
    int frames_shown_ = 0;
    bool play_check_noted_ = false;
    trg::Fonts fonts_;
    ImTextureID sponsor_icon_{};
    CfbPng::Image header_art_image_;
    ImTextureID header_art_{};
    int header_art_width_ = 0;
    int header_art_height_ = 0;
    std::map<std::pair<PageId, int>, ImTextureID> page_icons_;
    std::unique_ptr<TrophyPage> trophy_page_;
    std::unique_ptr<trg::Launcher> launcher_;
    PlayGate play_;
    ProblemDialog problem_;
    PlacementTracker placement_;
    int frames_ = 0;
    double play_started_ = 0.0;
    std::shared_ptr<InstallResult> outcome_;
    trg::Task install_;
    PackageBrowser browser_;
    std::string install_failure_;
    std::string install_failure_text_;
    bool install_failure_logged_ = false;
    std::optional<PreviousSession> previous_;
    std::unique_ptr<BugReportPage> bug_report_;
    std::unique_ptr<OnlinePage> online_page_;
    std::unique_ptr<trg::update::UpdateController> updater_;
    bool skip_finish_save_ = false;
    PlayAttemptDetector play_attempts_;
    PadCapture pad_capture_;
    ControllerReader controllers_;
    bool pad_capture_drawn_ = false;
    bool pad_hold_ = false;
    bool game_process_started_ = false;
};

CfbLauncherResult ExplainInWindow(const CfbLauncherConfig& config, const char* cause, const char* advice) {
    const trg::Theme theme = LauncherTheme();
    ProblemDialog dialog;
    dialog.Show(cause, advice);
    trg::Fonts fonts;
    LauncherContent content{[&](LauncherHost& opened) {
                                fonts = trg::LoadSystemFonts(18.0f);
                                opened.StartupReached(LauncherStage::kFonts, fonts.regular ? "system=1" : "system=0");
                                return true;
                            },
                            [&] { dialog.Draw(fonts, theme); }, [&] { fonts = {}; }};
    LauncherHost host;
    HostOptions options;
    options.title = kPortTitle;
    options.renderer = RequestedRenderer(config);
    options.clear = theme.bg;
    options.width = 640;
    options.height = 300;
    options.min_width = 360;
    options.min_height = 220;
    if (!host.Open(options, content)) {
        std::fprintf(stderr, "Graphics: %s %s\n", cause, advice);
        return CFB_LAUNCHER_BLOCKED;
    }
    while (dialog.open() && host.WaitForFrame()) {
        host.BeginFrame();
        dialog.Draw(fonts, theme);
        host.EndFrame(theme.bg);
    }
    return CFB_LAUNCHER_BLOCKED;
}

// Play without the launcher on screen: the same checks, explained in a window of their own.
CfbLauncherResult PlayOrExplain(const CfbLauncherConfig& config, const LauncherSettings& settings) {
    char cause[320] = "", advice[320] = "";
    if (config.check_graphics && !config.check_graphics(cause, sizeof(cause), advice, sizeof(advice))) {
        return ExplainInWindow(config, cause, advice);
    }
    if (!SeparateGameProcess(config, settings)) {
        return CFB_LAUNCHER_PLAY;
    }
    std::string error;
    if (StartGameProcess(config, error)) {
        return CFB_LAUNCHER_GAME_STARTED;
    }
    return ExplainInWindow(config, "Could not start the game.", error.c_str());
}

// One line in this session's log about how the previous one ended.
std::optional<PreviousSession> NotePreviousSession(const CfbLauncherConfig& config) {
    if (!config.logs_dir || !*config.logs_dir) {
        return std::nullopt;
    }
    std::optional<PreviousSession> previous =
        FindPreviousSession(PathFromUtf8(config.logs_dir), PathFromUtf8(config.session_log ? config.session_log : ""));
    if (!previous) {
        return previous;
    }
    const SessionDiagnostics& d = previous->diagnostics;
    std::string note = TerminationText(d.termination);
    if (d.exit_code) {
        note += ", exit code " + std::to_string(*d.exit_code);
    }
    if (!d.last_stage.empty()) {
        note += ", last startup stage " + d.last_stage;
    }
    if (const std::string launcher = LauncherStartupNote(d); !launcher.empty()) {
        note += ", " + launcher;
    }
    if (previous->dump) {
        note += previous->CanAttachDump() ? "; minidump " + DumpLabel(*previous->dump)
                                          : "; minidump " + previous->dump->name + " " + DumpProblemText(previous->dump_problem);
    }
    Log("previous session %s: %s%s", previous->log.name.c_str(), previous->Crashed() ? "crash detected, " : "", note.c_str());
    return previous;
}

} // namespace
} // namespace cfb

extern "C" CfbLauncherResult cfb_launcher_run(const CfbLauncherConfig* config) {
    using namespace cfb;
    // Before anything else, so a hidden launcher cannot start the game from a half-replaced installation.
    if (!std::getenv("CFB_LAUNCHER_SHOTS") && UndoingInterruptedUpdate()) return CFB_LAUNCHER_QUIT;
    const GamePaths paths{PathFromUtf8(config->app0 ? config->app0 : ""), PathFromUtf8(config->image_dir ? config->image_dir : "")};
    LauncherSettings settings(SettingsPath(*config));
    const GameCheck check = CheckAndLog(paths);
    std::optional<PreviousSession> previous = NotePreviousSession(*config);
    const bool ready = check.state == GameFileState::kValid;
    const bool show_setting = settings.GetBool(kShowLauncherKey, true);
    const bool shift = ShiftHeldAtStart() || config->force_show != 0;
    if (!LauncherWanted(ready, show_setting, shift, config->skip_once != 0)) {
        Log("skipped (show_launcher %s%s)", show_setting ? "on" : "off", config->skip_once ? ", skip requested" : "");
        return PlayOrExplain(*config, settings);
    }
    Log("settings file %s", Utf8(settings.file()).c_str());
    Log("opening: %s%s%s", ready ? "game ready" : "game files not ready", show_setting ? ", show_launcher on" : "",
        shift ? ", Shift held or --launcher" : "");
    if (DropOnlineOverrideForLauncher()) {
        Log("CFB_ONLINE ignored: the launcher's Online play setting decides for the launcher and the game");
    }
    if (SoftwareRecovery(*config)) {
        Log("software recovery mode: --launcher-renderer software");
    }

    LauncherApp app(*config, settings, paths, check, std::move(previous));
    Outcome outcome = Outcome::kRunning;
    if (!app.Run(outcome)) {
        std::fprintf(stderr, "Launcher: could not open its window; %s\n", ready ? "starting the game" : "game files are not ready");
        return ready ? PlayOrExplain(*config, settings) : CFB_LAUNCHER_QUIT;
    }
    if (app.game_process_started()) {
        return CFB_LAUNCHER_GAME_STARTED;
    }
    return outcome == Outcome::kPlay ? CFB_LAUNCHER_PLAY : CFB_LAUNCHER_QUIT;
}

extern "C" int cfb_launcher_renderer_known(const char* value) {
    return value && cfb::ParseLauncherRenderer(value) ? 1 : 0;
}
