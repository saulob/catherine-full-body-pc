#include "cfb_launcher.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cfloat>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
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
#include "trg/platform.h"

#include "cfb_accent.h"
#include "cfb_displays.h"
#include "cfb_graphics.h"
#include "bug_report_page.h"
#include "cfb_png.h"
#include "crash_session.h"
#include "game_files.h"
#include "build_diagnostics.h"
#include "game_install.h"
#include "gpu_probe_process.h"
#include "graphics_cards.h"
#include "host.h"
#include "launcher_quit.h"
#include "options.h"
#include "package_browser.h"
#include "placement.h"
#include "play_gate.h"
#include "problem_dialog.h"
#include "settings.h"
#include "shift_key.h"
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

const ImVec4 kAccent = PaletteColor(kAccentRed, kAccentGreen, kAccentBlue);
const ImVec4 kAccentHot = PaletteColor(kAccentHotRed, kAccentHotGreen, kAccentHotBlue);
const ImVec4 kAccentPressed = PaletteColor(kAccentPressedRed, kAccentPressedGreen, kAccentPressedBlue);
const ImVec4 kAccentSubtle = PaletteColor(kAccentSubtleRed, kAccentSubtleGreen, kAccentSubtleBlue);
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
    return "Select your own legally obtained Catherine: Full Body package (.pkg). Supported: " + SupportedBuildsText() +
           ". The game is unpacked into the game folder next to the program (about 13 GB). No game files are included. "
           "Reinstalling keeps your saves and settings.";
}
#ifdef _WIN32
constexpr char kShowLauncherHelp[] = "Off starts the game directly. Hold Shift while starting to bring it back.";
#else
constexpr char kShowLauncherHelp[] =
    "Off starts the game directly. Hold Shift while starting, or start the program with --launcher, to bring it back.";
#endif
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
    trg::Theme theme = trg::Theme::Midnight().WithAccent(kAccent);
    theme.accent_hot = kAccentHot;
    theme.on_accent = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    theme.frame_active = kAccentPressed;
    theme.popup = ImVec4(kAccentSubtle.x, kAccentSubtle.y, kAccentSubtle.z, 0.99f);
    // Warnings stay red-orange so they are never mistaken for the ruby accent.
    theme.warn = ImVec4(0.47f, 0.18f, 0.10f, 1.0f);
    theme.warn_dot = ImVec4(1.0f, 0.45f, 0.30f, 1.0f);
    return theme;
}

struct HeaderArt {
    ImTextureID texture{};
    float aspect = 0.0f;
};

trg::HeaderPainter LauncherHeader(HeaderArt art) {
    const trg::HeaderPainter gradient =
        trg::headers::Gradient(IM_COL32(10, 12, 24, 255),
                               IM_COL32(kAccentSubtleRed, kAccentSubtleGreen, kAccentSubtleBlue, 255),
                               IM_COL32(kAccentPressedRed / 2, kAccentPressedGreen / 2, kAccentPressedBlue / 2, 255),
                               IM_COL32(6, 8, 14, 255));
    return [gradient, art](const trg::HeaderContext& c) {
        gradient(c);
        if (art.texture == ImTextureID{}) {
            return;
        }
        const float height = c.max.y - c.min.y;
        const float width = height * art.aspect;
        const ImVec2 top_left(c.max.x - width, c.min.y);
        c.draw->AddImage(ImTextureRef(art.texture), top_left, c.max);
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

// Optional: without it the header keeps its plain gradient.
HeaderArt LoadHeaderArt(LauncherHost& host) {
    const char* base = SDL_GetBasePath();
    if (!base) {
        return {};
    }
    const std::filesystem::path path = PathFromUtf8(base) / "assets" / "launcher" / "header-art.png";
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        Log("header art not found: %s", Utf8(path).c_str());
        return {};
    }
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CfbPng::Image image;
    if (!CfbPng::DecodeRgba(bytes.data(), bytes.size(), image)) {
        Log("header art could not be decoded: %s", Utf8(path).c_str());
        return {};
    }
    const ImTextureID texture = host.CreateTexture(image.rgba.data(), image.width, image.height);
    if (texture == ImTextureID{}) {
        Log("header art could not be uploaded: %s", Utf8(path).c_str());
        return {};
    }
    return {texture, float(image.width) / float(image.height)};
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
        Log("build %s", check.build->label);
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

enum class Outcome { kRunning, kPlay, kQuit };

class LauncherApp {
public:
    LauncherApp(const CfbLauncherConfig& config, LauncherSettings& settings, GamePaths paths, GameCheck check,
                std::optional<PreviousSession> previous)
        : config_(config), settings_(settings), paths_(std::move(paths)), files_(check.state), build_(check.build),
          previous_(std::move(previous)), bug_report_(MakeBugReportPage()) {}
    // The content's unload reaches members destroyed before the host.
    ~LauncherApp() { host_.Close(); }
    LauncherApp(const LauncherApp&) = delete;
    LauncherApp& operator=(const LauncherApp&) = delete;

    // Runs the launcher window until Play or Quit. False when no window could be opened.
    bool Run(Outcome& outcome) {
        HostOptions options;
        options.title = kGameTitle;
        options.restore = ReadPlacement(settings_);
        // CFB_LAUNCHER_SHOTS=<folder>: every page into the folder, hidden, then quit (development aid).
        const char* shots = std::getenv("CFB_LAUNCHER_SHOTS");
        options.hidden = shots != nullptr;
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
        SavePlacement(placement_.Flush());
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
        fonts_ = trg::LoadSystemFonts(18.0f);
        host.StartupReached(LauncherStage::kFonts, fonts_.regular ? "system=1" : "system=0");
        header_art_ = LoadHeaderArt(host);
        host.StartupReached(LauncherStage::kTextures, header_art_.texture != ImTextureID{} ? "header_art=1" : "header_art=0");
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
        header_art_ = {};
        fonts_ = {};
    }

    Outcome Frame() {
        TrackPlacement();
        PollInstall();
        bug_report_->Poll(ImGui::GetTime());
        PollGraphicsForPlay();
        if (play_.starting() && ImGui::GetTime() - play_started_ >= kPlayFeedbackSeconds) {
            return Outcome::kPlay;
        }
        ImGuiIO& io = ImGui::GetIO();
        if (play_.starting()) {
            io.ClearInputKeys();
            io.ClearInputMouse();
        }
        ImGui::BeginDisabled(play_.starting());
        const trg::Result result = launcher_->Frame();
        ImGui::EndDisabled();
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

    // PLAY saves the settings once here, then starts the transition. A failed save keeps the launcher open.
    void RequestPlay() {
        if (play_.starting()) {
            return;
        }
        Recheck();
        if (files_ == GameFileState::kValid && !GraphicsUsable()) {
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
            launcher_->SetStatus(std::string(StatusTitle(files_)) + ". Install the game files first.", 6.0);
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
        ImGui::GetForegroundDrawList()->AddText(ImGui::GetFont(), size, pos, ImGui::GetColorU32(kAccent), kText);
        ImGui::PopFont();
    }

    trg::LauncherConfig MakeConfig() {
        trg::LauncherConfig c;
        c.settings = &settings_;
        c.save_on_play = false;
        c.theme = LauncherTheme();
        c.fonts = fonts_;
        c.branding.title = "CATHERINE: FULL BODY";
        c.branding.subtitle_color = kAccent;
        c.branding.subtitle_segments = {
            {"PC PORT   \xC2\xB7   ", ""},
            {"v" CFB_PORT_VERSION "   \xC2\xB7   ", ""},
            {"BY SAULOB", kAuthorUrl},
        };
        c.branding.background = LauncherHeader(header_art_);
        c.hints = "Enter  Play     Alt+F4  Quit     Ctrl+S  Save";
        c.note = "Play applies the changes. Save keeps them without starting.";
        for (const PageId page : kPageOrder) {
            c.pages.push_back(MakePage(page));
        }
        c.can_play = [this] {
            if (install_.running()) {
                return trg::PlayCheck{false, "Wait for the installation to finish.", 0};
            }
            if (files_ == GameFileState::kValid) {
                return trg::PlayCheck{};
            }
            return trg::PlayCheck{false, "The game files are not ready: see the Play page.", 0};
        };
        return c;
    }

    trg::Page MakePage(PageId page) {
        const std::string name(PageName(page));
        switch (page) {
        case PageId::kPlay:
            return {name, "Check the game files and start playing.", [this](trg::Ui& ui) { PagePlay(ui); },
                    [this] { return files_ != GameFileState::kValid; }};
        case PageId::kDisplay:
            return {name, "Window, monitor, graphics card and VSync.", [this](trg::Ui& ui) { PageDisplay(ui); },
                    nullptr};
        case PageId::kControls:
            return {name, "Controller and keyboard.", [this](trg::Ui& ui) { PageControls(ui); }, nullptr};
        case PageId::kBugReport:
            return {name, "Report a problem to the developer and follow your reports.",
                    [this](trg::Ui& ui) { bug_report_->Draw(ui); }, [this] { return bug_report_->HasNotification(); }};
        case PageId::kAbout:
            return {name, "This port, and where your files and settings live.", [this](trg::Ui& ui) { PageAbout(ui); },
                    nullptr};
        }
        return {};
    }

    void PagePlay(trg::Ui& ui) {
        const bool ready = files_ == GameFileState::kValid;
        const std::string title = ready && build_ ? std::string(StatusTitle(files_)) + " \xC2\xB7 " + build_->label
                                                  : StatusTitle(files_);
        const std::string detail = ready && build_ ? BuildMetadataText(*build_) : StatusDetail(files_);
        ui.StatusCard(ready ? trg::Status::kReady : trg::Status::kAttention, title.c_str(), detail.c_str());
        if (ready && build_) {
            if (const GameBuild* update = UpdateBuildOf(*build_)) {
                const std::string text = "Install the " + std::string(update->label) + " update package to play it.";
                ui.Info("Update available", text.c_str());
            }
        }
        if (!install_failure_.empty()) {
            ui.Spacer(4);
            ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().warn_dot);
            ImGui::TextUnformatted(install_failure_.c_str());
            ImGui::PopStyleColor();
            ui.Help(install_failure_text_.c_str());
            ui.Spacer(4);
            if (install_failure_logged_ &&
                ui.ButtonRow("Diagnostics", "The log holds the technical details of this version.", "Open logs folder")) {
                OpenLogsFolder();
            }
            if (install_failure_logged_ &&
                ui.ButtonRow("Report this build", "Opens Bug Report with this session's diagnostics selected. Nothing is sent "
                             "until you review it and press Send report.", "Open Bug Report")) {
                bug_report_->SelectDiagnosticsLog();
                GoToPage(PageId::kBugReport);
            }
        }
        DrawPreviousCrash(ui);
        const std::string files_help = GameFilesHelp();
        ui.Row("Game files", files_help.c_str());
        if (!ui.TaskProgress(install_)) {
            const bool clicked = ready ? ImGui::Button("Reinstall game...", ImVec2(-FLT_MIN, 0))
                                       : ui.AccentButton("Install game...");
            if (clicked) {
                BrowseAndInstall();
            }
        }
        ui.Toggle("Show this launcher", kShowLauncherHelp, kShowLauncherKey, true, "Off", "On");
        ui.EndRows();
    }

    // Nothing is sent from here: Bug Report opens with this session's log selected.
    void DrawPreviousCrash(trg::Ui& ui) {
        if (!previous_ || !previous_->Crashed()) {
            return;
        }
        const std::vector<std::string> lines = CrashNoticeLines(*previous_);
        std::string detail;
        for (size_t i = 1; i < lines.size(); ++i) {
            detail += lines[i] + (i + 1 < lines.size() ? "\n" : "");
        }
        ui.Spacer(4);
        ui.StatusCard(trg::Status::kAttention, lines.front().c_str(), detail.c_str());
        if (ui.ButtonRow("Crash files", "The previous session's log and minidump stay in the logs folder.", "Open logs folder")) {
            OpenLogsFolder();
        }
        if (ui.ButtonRow("Report this crash", "Opens Bug Report with this session's log selected.", "Open Bug Report")) {
            bug_report_->SelectLog(previous_->log.name);
            GoToPage(PageId::kBugReport);
        }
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

    // The desktop's chooser (Windows' own, zenity or kdialog) unless there is none or CFB_FILE_CHOOSER=builtin.
    static bool UseBuiltInChooser() {
#ifdef _WIN32
        return false;
#else
        const std::string_view preference = FileChooserPreference();
        if (preference != "") {
            return preference == "builtin";
        }
        return std::system("command -v zenity >/dev/null 2>&1 || command -v kdialog >/dev/null 2>&1") != 0;
#endif
    }

    void BrowseAndInstall() {
        if (install_.running() || browser_.active()) {
            return;
        }
        if (UseBuiltInChooser()) {
            browser_.Open(paths_.app0.parent_path().parent_path().parent_path());
            return;
        }
        StartInstall(trg::BrowseForFile("Select your Catherine: Full Body package", {{"PS4 packages (*.pkg)", "*.pkg"}}));
    }

    void StartInstall(const std::string& picked) {
        if (picked.empty()) {
            return;
        }
        install_failure_.clear();
        install_failure_text_.clear();
        install_failure_logged_ = false;
        outcome_ = std::make_shared<InstallResult>();
        const bool started = install_.Start(
            "Checking the package...",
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
        ui.EndRows();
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
                if (ImGui::Selectable(WindowSizeLabel(size).c_str(), selected) && !selected) {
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
        if (ImGui::BeginCombo("##graphics_card", row.preview.c_str())) {
            for (const std::string& name : cards_.names()) {
                if (ImGui::Selectable(name.c_str(), name == current) && name != current) {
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
                if (ImGui::Selectable(MonitorLabel(i, displays_).c_str(), i == current) && i != current) {
                    settings_.SetInt(kMonitorKey, i);
                }
            }
            ImGui::EndCombo();
        }
    }

    void PageControls(trg::Ui& ui) {
        ui.Info("Controller", "Automatic: Xbox controllers work without setup.");
        ui.Info("Keyboard", "Always on, together with the controller.");
        if (ui.ConfirmRow("Keyboard defaults", "Puts the keyboard controls and the port hotkeys back to their defaults.",
                          "Reset to defaults", "Put every key back to its default?", "Reset")) {
            ResetKeys(settings_);
            ui.SetStatus("Keys reset to defaults.");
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

    void PageAbout(trg::Ui& ui) {
        ui.Paragraph("Catherine: Full Body for PlayStation 4, running natively on this PC. No game files are included; "
                     "the game runs from the user's own copy.");
        ui.Spacer(4);
        std::error_code ec;
        if (std::filesystem::is_directory(paths_.app0, ec)) {
            ui.FolderRow("Game files", "Where the prepared game is read from.", "Open game folder", Utf8(paths_.app0));
        }
        const std::filesystem::path user = UserDir();
        std::filesystem::create_directories(user, ec);
        ui.FolderRow("Saves and settings", "Settings, saves and caches.", "Open user folder", Utf8(user));
        if (ui.ButtonRow("Settings file", "Launcher choices stored as plain text.", "Show settings file") &&
            launcher_->Save()) {
            trg::OpenInFileManager(Utf8(std::filesystem::exists(settings_.file(), ec) ? settings_.file() : user));
        }
        if (ui.ConfirmRow("Reset settings", "Put the launcher and display settings back to their defaults.",
                          "Reset all settings", "Put every setting back to its default?", "Reset")) {
            settings_.ResetToDefaults();
            SelectListedGpu();
            launcher_->SetStatus("Settings reset to defaults. Save or press Play to keep them.", 6.0);
            Log("settings reset to defaults (pending)");
        }
        ui.Heading("Diagnostics");
        ui.Toggle("Detailed logging", "Keeps logs for normal sessions. Crash diagnostics are always preserved.",
                  kDetailedLoggingKey, true);
        if (ui.ButtonRow("Logs folder", "Open the folder containing session and crash logs", "Open logs folder")) {
            OpenLogsFolder();
        }
        ui.Info("Port version", CFB_PORT_VERSION);
        const std::string game = InstalledGameName(files_, build_);
        ui.Info("Game", game.c_str());
        ui.Info("Renderer", "Vulkan");
#ifdef _WIN32
        ui.Info("Platform", "Windows x64");
#else
        ui.Info("Platform", "Linux x86-64 (experimental)");
#endif
        char libraries[96];
        std::snprintf(libraries, sizeof(libraries), "SDL %d.%d.%d  \xC2\xB7  Dear ImGui %s  \xC2\xB7  TRG Launcher %s",
                      SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
                      SDL_VERSIONNUM_MICRO(SDL_GetVersion()), IMGUI_VERSION, CFB_TRG_LAUNCHER_VERSION);
        ui.Info("Libraries", libraries);
        ui.Link(kPortRepository, kPortUrl);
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
    HeaderArt header_art_;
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
};

// Play without the launcher on screen: the same check, explained in a window of its own.
CfbLauncherResult PlayOrExplain(const CfbLauncherConfig& config) {
    char cause[320] = "", advice[320] = "";
    if (!config.check_graphics || config.check_graphics(cause, sizeof(cause), advice, sizeof(advice))) {
        return CFB_LAUNCHER_PLAY;
    }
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
    const GamePaths paths{PathFromUtf8(config->app0 ? config->app0 : ""), PathFromUtf8(config->image_dir ? config->image_dir : "")};
    LauncherSettings settings(SettingsPath(*config));
    const GameCheck check = CheckAndLog(paths);
    std::optional<PreviousSession> previous = NotePreviousSession(*config);
    const bool ready = check.state == GameFileState::kValid;
    const bool show_setting = settings.GetBool(kShowLauncherKey, true);
    const bool shift = ShiftHeldAtStart() || config->force_show != 0;
    if (!LauncherWanted(ready, show_setting, shift, config->skip_once != 0)) {
        Log("skipped (show_launcher %s%s)", show_setting ? "on" : "off", config->skip_once ? ", skip requested" : "");
        return PlayOrExplain(*config);
    }
    Log("settings file %s", Utf8(settings.file()).c_str());
    Log("opening: %s%s%s", ready ? "game ready" : "game files not ready", show_setting ? ", show_launcher on" : "",
        shift ? ", Shift held or --launcher" : "");
    if (SoftwareRecovery(*config)) {
        Log("software recovery mode: --launcher-renderer software");
    }

    LauncherApp app(*config, settings, paths, check, std::move(previous));
    Outcome outcome = Outcome::kRunning;
    if (!app.Run(outcome)) {
        std::fprintf(stderr, "Launcher: could not open its window; %s\n", ready ? "starting the game" : "game files are not ready");
        return ready ? PlayOrExplain(*config) : CFB_LAUNCHER_QUIT;
    }
    return outcome == Outcome::kPlay ? CFB_LAUNCHER_PLAY : CFB_LAUNCHER_QUIT;
}

extern "C" int cfb_launcher_renderer_known(const char* value) {
    return value && cfb::ParseLauncherRenderer(value) ? 1 : 0;
}
