// Launcher window tests: placement and size per display and scale, startup stages and hang notes, the hidden first frame,
// Escape precedence, the launcher without Vulkan and its deferred graphics card probe, and the scrolling sidebar at 100,
// 150 and 225 percent. Dear ImGui and TRG's launcher run without a window or renderer; no SDL call is made and Vulkan is
// never loaded.
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <SDL3/SDL_gamepad.h>

#include "cfb_frame_rate.h"
#include "cfb_settings.h"
#include "cfb_vulkan_probe.h"
#include "embedded_file.h"
#include "graphics_cards.h"
#include "cfb_accent.h"
#include "cfb_launcher.h"
#include "cfb_pad_assign.h"
#include "cfb_pad_face.h"
#include "game_process.h"
#include "header_art.h"
#include "launcher_pages.h"
#include "launcher_theme.h"
#include "localization/ui_text.h"

#include "launcher_quit.h"
#include "launcher_startup.h"
#include "launcher_window.h"
#include "options.h"
#include "pad_capture.h"
#include "page_icons.h"
#include "placement.h"
#include "problem_dialog.h"
#include "runtime_log.h"
#include "session_diagnostics.h"
#include "settings.h"
#include "startup_stage.h"
#include "trg/launcher.h"
#include "trg/platform.h"
#include "utf8.h"
#include "trg/layout.h"

namespace cfb {
extern const EmbeddedFile kPageIconFiles[];
}

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

using namespace cfb;

std::string ReadSource(const std::string& path) {
    std::ifstream file(std::string(CFB_SOURCE_DIR) + "/" + path, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

size_t Count(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
        ++count;
    }
    return count;
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
    const size_t start = text.find(from);
    if (start == std::string::npos) {
        return {};
    }
    const size_t end = text.find(to, start + from.size());
    return end == std::string::npos ? std::string() : text.substr(start, end - start);
}

bool InOrder(const std::string& text, std::initializer_list<const char*> needles) {
    size_t at = 0;
    for (const char* needle : needles) {
        const size_t found = text.find(needle, at);
        if (found == std::string::npos) {
            std::printf("  not found in order: %s\n", needle);
            return false;
        }
        at = found + std::string_view(needle).size();
    }
    return true;
}

WindowPlacement Placed(int x, int y, int width, int height, bool maximized = false, bool fullscreen = false) {
    return {{x, y, x + width, y + height}, maximized, fullscreen};
}

Display MakeDisplay(int x, int y, int width, int height, SDL_Rect usable, float scale, bool primary = false) {
    Display display;
    display.bounds = {x, y, width, height};
    display.usable = usable;
    display.scale = scale;
    display.primary = primary;
    return display;
}

Display Bottom(int x, int y, int width, int height, int taskbar, float scale, bool primary = false) {
    return MakeDisplay(x, y, width, height, {x, y, width, height - taskbar}, scale, primary);
}

bool Inside(const Rect& rect, const SDL_Rect& area) {
    return rect.left >= area.x && rect.top >= area.y && rect.right <= area.x + area.w && rect.bottom <= area.y + area.h;
}

// ---- Placement ----

// A primary 1920x1080 at 100%, a 2560x1440 at 150% to its left and a 1280x1024 above it.
const std::vector<Display> kThree = {Bottom(0, 0, 1920, 1080, 40, 1.0f, true), Bottom(-2560, -200, 2560, 1440, 60, 1.5f),
                                     Bottom(200, -1024, 1280, 1024, 0, 1.0f)};

constexpr int kWidth = 1280, kHeight = 720, kMinWidth = 900, kMinHeight = 560;

LauncherWindowPlan Plan(const std::vector<Display>& displays, const std::optional<WindowPlacement>& saved) {
    return PlanLauncherWindow(displays, ChooseOpenPlacement(saved, UsableAreas(displays)), kWidth, kHeight, kMinWidth,
                              kMinHeight);
}

void TestOpenPlacement() {
    const std::vector<Rect> areas = UsableAreas(kThree);
    OpenPlacement open = ChooseOpenPlacement(std::nullopt, areas);
    CHECK(!open.restore && open.source == PlacementSource::kNone && std::string(OpenPlacementStage(open.source)) == "default");
    open = ChooseOpenPlacement(WindowPlacement{}, areas);
    CHECK(!open.restore && open.source == PlacementSource::kNone);

    // On any display, negative coordinates included, the window comes back exactly where it was.
    for (const WindowPlacement& saved : {Placed(120, 80, 1280, 720), Placed(-2400, -100, 1600, 900),
                                         Placed(400, -900, 1000, 700), Placed(-640, 300, 1280, 720)}) {
        open = ChooseOpenPlacement(saved, areas);
        CHECK(open.source == PlacementSource::kSaved && open.restore && *open.restore == saved);
        CHECK(std::string(OpenPlacementStage(open.source)) == "restored");
    }
    // Partly off screen but enough to grab is kept; 99 wide or 49 high on a display is not.
    CHECK(ChooseOpenPlacement(Placed(1820, 990, 1280, 720), areas).source == PlacementSource::kSaved);
    const std::vector<Rect> primary = {{0, 0, 1920, 1040}};
    CHECK(ChooseOpenPlacement(Placed(1821, 100, 1280, 720), primary).source == PlacementSource::kOffscreen);
    CHECK(ChooseOpenPlacement(Placed(100, 991, 1280, 720), primary).source == PlacementSource::kOffscreen);

    // The saved display is gone: the default place, maximized and fullscreen kept.
    for (const bool maximized : {false, true}) {
        for (const bool fullscreen : {false, true}) {
            open = ChooseOpenPlacement(Placed(-2400, -100, 1600, 900, maximized, fullscreen), primary);
            CHECK(open.source == PlacementSource::kOffscreen && open.restore && !PlacementIsSet(*open.restore));
            CHECK(open.restore->maximized == maximized && open.restore->fullscreen == fullscreen);
            CHECK(std::string(OpenPlacementStage(open.source)) == "offscreen");
        }
    }
    // A taller taskbar: a window left only in the strip it now covers is rejected.
    CHECK(ChooseOpenPlacement(Placed(300, 1010, 800, 600), std::vector<Rect>{{0, 0, 1920, 1000}}).source ==
          PlacementSource::kOffscreen);
    // A too small saved rectangle is no placement; its maximized flag still is.
    open = ChooseOpenPlacement(Placed(100, 100, 200, 100, true), areas);
    CHECK(open.source == PlacementSource::kNone && open.restore && open.restore->maximized);
    CHECK(ChooseOpenPlacement(Placed(120, 80, 1280, 720), std::vector<Rect>{}).source == PlacementSource::kOffscreen);
}

void TestWindowPlan() {
    // First run: 1280x720 at 100%, centred in the primary's usable area.
    LauncherWindowPlan plan = Plan(kThree, std::nullopt);
    CHECK(plan.display == 0 && plan.source == PlacementSource::kNone);
    CHECK(plan.rect == (Rect{320, 160, 1600, 880}) && plan.min_width == 900 && plan.min_height == 560);

    // Restored on the secondary at negative coordinates: as saved, with that display's 150% minimum.
    plan = Plan(kThree, Placed(-2400, -100, 1600, 900));
    CHECK(plan.display == 1 && plan.source == PlacementSource::kSaved && plan.rect == Placed(-2400, -100, 1600, 900).normal);
    CHECK(plan.min_width == 1350 && plan.min_height == 840);
    // Straddling two displays: the one holding its centre.
    CHECK(Plan(kThree, Placed(-700, 100, 1000, 600)).display == 1);
    CHECK(Plan(kThree, Placed(-300, 100, 1000, 600)).display == 0);
    CHECK(Plan(kThree, Placed(400, -900, 1000, 700)).display == 2);
    // A centre on no display: the display it overlaps most.
    CHECK(DisplayHolding(kThree, Placed(1800, 900, 400, 400).normal) == 0);

    // The saved monitor is unplugged: default place on the primary, flags kept for Show.
    const std::vector<Display> primary_only = {kThree[0]};
    const OpenPlacement gone = ChooseOpenPlacement(Placed(-2400, -100, 1600, 900, true), UsableAreas(primary_only));
    plan = PlanLauncherWindow(primary_only, gone, kWidth, kHeight, kMinWidth, kMinHeight);
    CHECK(plan.display == 0 && plan.source == PlacementSource::kOffscreen && plan.rect == (Rect{320, 160, 1600, 880}));
    CHECK(gone.restore && gone.restore->maximized);

    // 100, 150 and 225 percent, with the minimum never above the window.
    struct Case {
        Display display;
        Rect rect;
        int min_width, min_height;
    };
    for (const Case& c : {Case{Bottom(0, 0, 1920, 1080, 40, 1.0f, true), {320, 160, 1600, 880}, 900, 560},
                          Case{Bottom(0, 0, 2560, 1440, 60, 1.5f, true), {320, 150, 2240, 1230}, 1350, 840},
                          Case{Bottom(0, 0, 3840, 2160, 60, 2.25f, true), {480, 240, 3360, 1860}, 2025, 1260},
                          // Smaller than the preferred size: 90% of the usable area.
                          Case{Bottom(0, 0, 1366, 768, 40, 1.0f, true), {68, 36, 1297, 691}, 900, 560},
                          Case{Bottom(0, 0, 1920, 1080, 40, 2.25f, true), {96, 52, 1824, 988}, 1728, 936},
                          Case{Bottom(0, 0, 1280, 720, 40, 1.5f, true), {64, 34, 1216, 646}, 1152, 612}}) {
        plan = PlanLauncherWindow({c.display}, OpenPlacement{}, kWidth, kHeight, kMinWidth, kMinHeight);
        CHECK(plan.rect == c.rect && plan.min_width == c.min_width && plan.min_height == c.min_height);
        CHECK(Inside(plan.rect, c.display.usable));
        CHECK(plan.min_width <= plan.rect.width() && plan.min_height <= plan.rect.height());
    }

    // Work areas: taskbar left, top, and a primary left of the origin.
    const std::vector<Display> left = {MakeDisplay(0, 0, 1920, 1080, {60, 0, 1860, 1080}, 1.0f, true)};
    plan = Plan(left, std::nullopt);
    CHECK(plan.rect == (Rect{350, 180, 1630, 900}) && Inside(plan.rect, left[0].usable));
    const std::vector<Display> top = {MakeDisplay(0, 0, 1920, 1080, {0, 48, 1920, 1032}, 1.0f, true)};
    plan = Plan(top, std::nullopt);
    CHECK(plan.rect == (Rect{320, 204, 1600, 924}) && Inside(plan.rect, top[0].usable));
    const std::vector<Display> negative = {Bottom(-1920, -300, 1920, 1080, 40, 1.0f, true), Bottom(0, 0, 1920, 1080, 40, 1.0f)};
    plan = Plan(negative, std::nullopt);
    CHECK(plan.display == 0 && plan.rect == (Rect{-1600, -140, -320, 580}));
    // No usable area reported: centred on the bounds, size unfitted.
    const std::vector<Display> unusable = {MakeDisplay(0, 0, 1920, 1080, {0, 0, 0, 0}, 1.0f, true)};
    plan = Plan(unusable, std::nullopt);
    CHECK(plan.rect == (Rect{320, 180, 1600, 900}));
}

void TestMinimumOnDisplayChange() {
    // Moved to a display of another scale: the minimum it would have opened with there.
    CHECK((MinimumSizeOn(Bottom(0, 0, 1920, 1080, 40, 1.0f), kWidth, kHeight, kMinWidth, kMinHeight) == MinimumSize{900, 560}));
    CHECK((MinimumSizeOn(Bottom(0, 0, 2560, 1440, 60, 1.5f), kWidth, kHeight, kMinWidth, kMinHeight) == MinimumSize{1350, 840}));
    CHECK((MinimumSizeOn(Bottom(0, 0, 3840, 2160, 60, 2.25f), kWidth, kHeight, kMinWidth, kMinHeight) ==
           MinimumSize{2025, 1260}));
    CHECK((MinimumSizeOn(Bottom(0, 0, 1920, 1080, 40, 2.25f), kWidth, kHeight, kMinWidth, kMinHeight) ==
           MinimumSize{1728, 936}));
    // The explanation window's 640x300 and 360x220.
    CHECK((MinimumSizeOn(Bottom(0, 0, 3840, 2160, 60, 2.25f), 640, 300, 360, 220) == MinimumSize{810, 495}));
}

void TestPlacementLines() {
    CHECK(PlacementLine("restored", 2, 3, 1.5, {120, 80, 1400, 800}, false, false) ==
          "Launcher placement: stage=restored display=2/3 scale=1.50 x=120 y=80 width=1280 height=720 maximized=0 "
          "fullscreen=0");
    CHECK(PlacementLine("rejected", 0, 1, 0.0, {-2400, -100, -800, 800}, true, true) ==
          "Launcher placement: stage=rejected display=0/1 scale=0.00 x=-2400 y=-100 width=1600 height=900 maximized=1 "
          "fullscreen=1");
    CHECK(DisplayLine(2, 2, false, {-2560, -200, 0, 1240}, {-2560, -200, 0, 1180}, 2.25) ==
          "Launcher display: display=2/2 primary=0 scale=2.25 x=-2560 y=-200 width=2560 height=1440 usable_x=-2560 "
          "usable_y=-200 usable_width=2560 usable_height=1380");
    WindowMetrics m;
    m.x = -2400;
    m.y = -100;
    m.width = 1600;
    m.height = 900;
    m.pixel_width = 1600;
    m.pixel_height = 900;
    m.display_scale = 1.5f;
    m.pixel_density = 1.0f;
    m.flags = 0x28;
    m.hidden = true;
    CHECK(WindowMetricsLine("created", m) ==
          "Launcher window: stage=created x=-2400 y=-100 width=1600 height=900 pixel_width=1600 pixel_height=900 "
          "display_scale=1.50 pixel_density=1.00 hidden=1 minimized=0 maximized=0 fullscreen=0 flags=0x28");
    // Numbers and tokens only: never a display name or a path.
    for (const std::string& line : {PlacementLine("close", 1, 1, 1.0, {0, 0, 1280, 720}, false, false),
                                    DisplayLine(1, 1, true, {0, 0, 1920, 1080}, {0, 0, 1920, 1040}, 1.0),
                                    WindowMetricsLine("shown", m)}) {
        for (const char c : line.substr(line.find(':') + 1)) {
            CHECK((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '=' || c == '.' || c == ' ' ||
                  c == '/' || c == '-');
        }
    }
    // One line per display, at most kMostDisplayLines; display changes are logged a bounded number of times.
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(Count(host, "i < kMostDisplayLines") == 2 && Contains(host, "++display_changes_ > kLoggedDisplayChanges"));
    CHECK(Count(host, "PlacementLine(") == 3);
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(Count(app, "LogPlacement(") == 1 && !Contains(Between(app, "Outcome Frame() {", "void RequestPlay()"), "LogPlacement"));
}

void TestHostPlacementWiring() {
    const std::string host = ReadSource("launcher/host.cpp");
    const std::string open = Between(host, "bool LauncherHost::Open(", "void LauncherHost::LogStartup(");
    CHECK(InOrder(open, {"ListDisplays()", "DisplayLine(", "ChooseOpenPlacement(options.restore, UsableAreas(displays))",
                         "PlanLauncherWindow(displays, open,", "PlacementLine(plan.moved ? \"moved\" : OpenPlacementStage(plan.source)",
                         "plan_ = plan;", "OpenLauncherGraphics(graphics_, ops, order)",
                         "SDL_PROP_WINDOW_CREATE_X_NUMBER, plan_.rect.left", "SDL_CreateWindowWithProperties(props)",
                         "SDL_SetWindowMinimumSize(window_, plan_.min_width, plan_.min_height)",
                         "WindowMetricsLine(\"created\", Metrics())"}));
    CHECK(!Contains(host, "SDL_GetDisplayForPoint"));
    // A display or scale change updates the minimum once per wait and tells the launcher to list the displays again.
    const std::string pump = Between(host, "bool LauncherHost::PumpEvents() {", "bool LauncherHost::Idle()");
    CHECK(InOrder(pump, {"case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:", "display_event_ = true;",
                         "SDL_EVENT_DISPLAY_FIRST", "display_event_ = true;"}));
    CHECK(InOrder(Between(host, "void LauncherHost::NoteDisplayChange() {", "void LauncherHost::ConfigureVsync() {"),
                  {"SDL_GetDisplayForWindow(window_)", "MinimumSizeOn(display,", "SDL_SetWindowMinimumSize(window_,",
                   "displays_changed_ = true;"}));
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(app, {"if (!host_.WaitForFrame()) {", "if (host_.TakeDisplaysChanged()) {", "displays_ = ListDisplays();"}));
    // The saved placement is still read from and written to the same settings.
    CHECK(Contains(app, "options.restore = ReadPlacement(settings_);") && Contains(app, "SavePlacement(placement_.Flush());"));
}

// ---- Startup stages ----

constexpr int64_t kMs = kNsPerMs;

std::vector<std::string> AllLines(LauncherStartup& startup, int64_t step_ns) {
    std::vector<std::string> lines;
    int64_t now = 0;
    for (int i = 0; i < kLauncherStageCount; ++i) {
        now += step_ns;
        if (const std::optional<std::string> line = startup.Reached(static_cast<LauncherStage>(i), now)) {
            lines.push_back(*line);
        }
    }
    return lines;
}

void TestStartupOrder() {
    LauncherStartup startup(0);
    const std::vector<std::string> lines = AllLines(startup, 5 * kMs);
    CHECK(lines.size() == size_t(kLauncherStageCount));
    const char* names[] = {"sdl_video", "displays", "window", "renderer", "imgui", "vsync", "fonts", "textures", "pages",
                           "first_frame", "first_present", "shown"};
    for (size_t i = 0; i < lines.size(); ++i) {
        CHECK(lines[i] == "Launcher startup: stage=" + std::string(names[i]) + " status=ok step_ms=5 total_ms=" +
                              std::to_string(5 * (i + 1)));
        CHECK(!lines[i].starts_with(CFB_STARTUP_PREFIX));
    }
    // Once each, never back: repeats and earlier stages write nothing, however often they are reported.
    for (int round = 0; round < 100; ++round) {
        for (int i = 0; i < kLauncherStageCount; ++i) {
            CHECK(!startup.Reached(static_cast<LauncherStage>(i), 1000 * kMs));
            CHECK(!startup.Failed(static_cast<LauncherStage>(i), 1000 * kMs));
        }
    }
    CHECK(startup.last() == LauncherStage::kShown && !startup.failed());

    // Stages may be skipped (the explanation window has no pages), keeping the order.
    LauncherStartup skipping(0);
    CHECK(skipping.Reached(LauncherStage::kVsync, 1 * kMs));
    CHECK(!skipping.Reached(LauncherStage::kWindow, 2 * kMs));
    const std::optional<std::string> fonts = skipping.Reached(LauncherStage::kFonts, 4 * kMs, "system=1");
    CHECK(fonts && *fonts == "Launcher startup: stage=fonts status=ok step_ms=3 total_ms=4 system=1");

    // Slow but successful is not a failure; a step under the threshold is not slow; a clock going back reads 0.
    LauncherStartup slow(0);
    const std::optional<std::string> slow_line = slow.Reached(LauncherStage::kRenderer, kSlowLauncherStageNs);
    CHECK(slow_line && Contains(*slow_line, "status=ok") && Contains(*slow_line, " slow=1") && !slow.failed());
    const std::optional<std::string> quick = slow.Reached(LauncherStage::kImGui, kSlowLauncherStageNs * 2 - 1);
    CHECK(quick && !Contains(*quick, "slow"));
    const std::optional<std::string> back = slow.Reached(LauncherStage::kVsync, 0);
    CHECK(back && Contains(*back, "step_ms=0 total_ms=0"));
}

// Fails one step of every attempt; -1 fails none.
void TestStartupFailures() {
    // The steps the host takes before any renderer: one failed line, and the host returns after it.
    for (const LauncherStage stage : {LauncherStage::kVideo, LauncherStage::kDisplays}) {
        LauncherStartup startup(0);
        const std::optional<std::string> line = startup.Failed(stage, 3 * kMs);
        CHECK(line && Contains(*line, std::string("stage=") + LauncherStageName(stage) + " status=failed") && startup.failed());
    }
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(InOrder(host, {"startup_.Failed(LauncherStage::kVideo", "return false;", "startup_.Failed(LauncherStage::kDisplays",
                         "Close();", "return false;"}));
    // The window, renderer, Dear ImGui, vsync, fonts, textures, pages and first frame stages belong to an attempt: they
    // are written through the recorder, once that attempt is accepted.
    CHECK(Contains(Between(host, "bool LauncherHost::OpenWindow() {", "void LauncherHost::LogStartup("),
                   "StartupReached(LauncherStage::kWindow);"));
    CHECK(InOrder(Between(host, "bool LoadResources() override {", "void BuildFrame() override {"),
                  {"StartupReached(LauncherStage::kRenderer", "StartupReached(LauncherStage::kImGui);", "ConfigureVsync();",
                   "StartupReached(LauncherStage::kVsync);", "return host_.content_->load(host_);"}));
    CHECK(InOrder(Between(host, "void BeginAttempt(std::string_view name) override {", "bool PinModule("),
                  {"host_.startup_.BeginAttempt();", "renderer trying=", "std::fflush(stdout);",
                   "host_.startup_.EndAttempt(accepted, host_.attempt_presents_, MonotonicNs())"}));

    // Every attempt failing at one step: the renderer stage failed there, after both attempts, and nothing else written.
    for (const GraphicsStage step : {GraphicsStage::kWindow, GraphicsStage::kResources, GraphicsStage::kFontAtlas,
                                     GraphicsStage::kPresent}) {
        GraphicsOpen opened;
        opened.failed = {{"direct3d11", step, "a"}, {"software", step, "b"}};
        opened.failure = step;
        LauncherStartup startup(0);
        CHECK(startup.Reached(LauncherStage::kDisplays, 0));
        const std::optional<std::string> line = RendererStartupFailure(startup, opened, 0);
        CHECK(line && *line == "Launcher startup: stage=renderer status=failed step_ms=0 total_ms=0 attempts=2 step=" +
                                   std::string(GraphicsStageName(step)));
        CHECK(startup.failed() && startup.last() == LauncherStage::kRenderer);
    }
    GraphicsOpen accepted;
    LauncherStartup startup(0);
    CHECK(!RendererStartupFailure(startup, accepted, 0));
}

void TestHangNotes() {
    const std::string start = "[run] log x\nStartup: log ready\nLauncher: opening: game ready\n";
    const auto stage = [](const char* name, const char* status = "ok") {
        return std::string("Launcher startup: stage=") + name + " status=" + status + " step_ms=1 total_ms=1\n";
    };
    // Killed during window creation: the next launch names the step after the last one logged.
    SessionDiagnostics d = ClassifySessionLog(start + stage("sdl_video") + stage("displays"));
    CHECK(d.launcher_stage == "displays" && d.launcher_failed_stage.empty() && d.termination == Termination::kUnknown);
    CHECK(LauncherStartupNote(d) == "launcher stopped after displays");
    CHECK(d.last_stage == "log ready" && !IsCrash(d.termination));
    // A slow stage that completed and then hung on the first present.
    d = ClassifySessionLog(start + stage("renderer") + std::string("Launcher startup: stage=first_frame status=ok step_ms=4000 "
                                                                    "total_ms=4100 slow=1\n"));
    CHECK(LauncherStartupNote(d) == "launcher stopped after first_frame");
    // A failure is a failure, not a hang.
    d = ClassifySessionLog(start + stage("window") + stage("renderer", "failed") + "Launcher: cannot create a renderer\n");
    CHECK(LauncherStartupNote(d) == "launcher failed at renderer");
    // Shown, then killed while installing or minimized: no hang note.
    d = ClassifySessionLog(start + stage("first_present") + stage("shown") + "Launcher: installing the game from x\n");
    CHECK(LauncherStartupNote(d).empty());
    // Screenshots without showing the window, closed cleanly: no note.
    d = ClassifySessionLog(start + stage("first_present") + "Launcher: closed\n" + RUNTIME_LOG_CLEAN_EXIT_LINE + "\n");
    CHECK(d.termination == Termination::kCleanExit && LauncherStartupNote(d).empty());
    // A first present that failed but was shown.
    d = ClassifySessionLog(start + stage("first_present", "failed") + stage("shown"));
    CHECK(LauncherStartupNote(d) == "launcher failed at first_present");
    // No launcher lines (older logs, launcher skipped): nothing.
    d = ClassifySessionLog(start + "Startup: game files ready\n");
    CHECK(d.launcher_stage.empty() && LauncherStartupNote(d).empty() && d.last_stage == "game files ready");

    bool has_fact = false;
    for (const auto& [key, value] : SessionFacts(ClassifySessionLog(start + stage("window")))) {
        has_fact = has_fact || (key == "launcher_startup" && value == "launcher stopped after window");
    }
    CHECK(has_fact);
    for (const auto& [key, value] : SessionFacts(ClassifySessionLog(start))) {
        CHECK(key != "launcher_startup");
    }
    CHECK(Contains(ReadSource("launcher/launcher.cpp"), "LauncherStartupNote(d)"));
    // No launcher watchdog: nothing in the launcher starts a thread or watches the window from one.
    for (const char* path : {"launcher/host.cpp", "launcher/launcher.cpp", "launcher/launcher_startup.h"}) {
        const std::string text = ReadSource(path);
        CHECK(!Contains(text, "std::thread") && !Contains(text, "CreateThread") && !Contains(text, "hang_watchdog"));
    }
    // A game hang report keeps the session log (Detailed logging off).
    CHECK(InOrder(ReadSource("src/hang_watchdog.c"),
                  {"static void write_report(const char *reason) {", "runtime_log_mark_crash();", "create_report("}));
}

// ---- Hidden first frame ----

// A renderer whose real first frame presents as scripted; every resource counted so that releases are exact and single.
class ScriptedWindow final : public LauncherGraphicsOps {
public:
    std::map<std::string, int> live{{"sdl", 1}};
    std::map<std::string, int> released;
    std::vector<bool> presents;  // the real first frame's present results in order, true once exhausted
    std::vector<std::string> written;
    std::vector<std::string> attempts;
    StartupRecorder startup;

    void BeginAttempt(std::string_view name) override {
        attempts.push_back(RendererAttemptLabel(name));
        attempt_presents_ = 0;
        startup.BeginAttempt();
    }
    void EndAttempt(bool accepted) override {
        for (const std::string& line : startup.EndAttempt(accepted, attempt_presents_, 0)) {
            written.push_back(line);
        }
    }
    bool PinModule(std::string_view) override { return true; }
    bool OpenWindow() override {
        Write(startup.Reached(LauncherStage::kWindow, 0));
        return Open("window");
    }
    bool CreateRenderer(std::string_view) override { return Open("renderer"); }
    bool CreateImGuiContext() override { return Open("imgui"); }
    bool InitImGuiPlatform() override { return Open("imgui_platform"); }
    bool InitImGuiRenderer() override { return Open("imgui_renderer"); }
    bool CreateProbeTexture() override { return Open("probe_texture"); }
    bool UploadProbeTexture() override { return true; }
    bool DrawProbeTexture() override { return true; }
    void DestroyProbeTexture() override { Release("probe_texture"); }
    bool LoadResources() override {
        Write(startup.Reached(LauncherStage::kRenderer, 0, "renderer=" + attempts.back()));
        for (const LauncherStage stage : {LauncherStage::kImGui, LauncherStage::kVsync, LauncherStage::kFonts,
                                          LauncherStage::kTextures, LauncherStage::kPages}) {
            Write(startup.Reached(stage, 0));
        }
        return Open("resources");
    }
    void BuildFrame() override { ++builds; }
    bool UploadFrameTextures() override { return true; }
    bool DrawFrame() override { return true; }
    void ReleaseResources() override { Release("resources"); }
    bool ClearFrame() override { return true; }
    bool PresentFrame() override {
        if (live["resources"] == 0) {
            return true;  // the synthetic frame
        }
        ++attempt_presents_;
        const size_t index = frame_presents_++;
        return index < presents.size() ? presents[index] : true;
    }
    void DestroyTextures() override { ++released["textures"]; }
    void ShutdownImGuiRenderer() override { Release("imgui_renderer"); }
    void ShutdownImGuiPlatform() override { Release("imgui_platform"); }
    void DestroyImGuiContext() override { Release("imgui"); }
    void DestroyRenderer() override { Release("renderer"); }
    void DestroyWindow() override { Release("window"); }
    void QuitSdl() override { Release("sdl"); }
    std::string LastError() override { return "Window surface is invalid"; }

    int builds = 0;
    bool Written(const std::string& part) const {
        for (const std::string& line : written) {
            if (Contains(line, part)) {
                return true;
            }
        }
        return false;
    }
    bool AllReleased() const {
        for (const auto& [name, count] : live) {
            if (count != 0) {
                return false;
            }
        }
        return true;
    }

private:
    void Write(const std::optional<std::string>& line) {
        if (line) {
            written.push_back(*line);
        }
    }
    bool Open(const std::string& name) {
        ++live[name];
        return true;
    }
    void Release(const std::string& name) {
        --live[name];
        ++released[name];
    }
    int attempt_presents_ = 0;
    size_t frame_presents_ = 0;
};

void TestFirstFrameBeforeShow() {
    // The launcher's own first frame is presented before the attempt counts; the window is shown by the host after it.
    ScriptedWindow window;
    LauncherGraphics open;
    open.sdl = true;
    GraphicsOpen opened = OpenLauncherGraphics(open, window, LauncherRendererOrder(true));
    CHECK(opened.ok() && opened.renderer == "direct3d11" && opened.presents == 1 && window.builds == 1);
    CHECK(window.Written("stage=first_frame status=ok") && window.Written("stage=first_present status=ok") &&
          window.Written("attempts=1") && !window.Written("stage=shown"));
    CHECK(window.startup.Reached(LauncherStage::kShown, 0) && !window.startup.Reached(LauncherStage::kShown, 0));
    ReleaseLauncherGraphics(open, window);

    // A present that fails is drawn and presented again on the same renderer, up to three presents.
    for (const std::vector<bool>& presents : {std::vector<bool>{false, true}, std::vector<bool>{false, false, true}}) {
        ScriptedWindow retry;
        retry.presents = presents;
        LauncherGraphics retry_open;
        retry_open.sdl = true;
        opened = OpenLauncherGraphics(retry_open, retry, LauncherRendererOrder(true));
        CHECK(opened.ok() && opened.renderer == "direct3d11" && !opened.fallback);
        CHECK(opened.presents == int(presents.size()) && retry.builds == int(presents.size()));
        CHECK(retry.Written("attempts=" + std::to_string(presents.size())) && retry.attempts.size() == 1);
        ReleaseLauncherGraphics(retry_open, retry);
        CHECK(retry.AllReleased());
    }

    // Three failed presents: Direct3D 11 is given up hidden, with its error, and software presents the frame instead.
    ScriptedWindow fallback;
    fallback.presents = {false, false, false};
    LauncherGraphics fallback_open;
    fallback_open.sdl = true;
    opened = OpenLauncherGraphics(fallback_open, fallback, LauncherRendererOrder(true));
    CHECK(opened.ok() && opened.renderer == "software" && opened.fallback && opened.presents == 1);
    CHECK(opened.failed.size() == 1 && opened.failed[0].stage == GraphicsStage::kPresent &&
          opened.failed[0].error == "Window surface is invalid");
    CHECK(RendererAttemptLine(opened.failed[0]) ==
          "Launcher: renderer attempt=direct3d11 result=failed stage=present reason=Window surface is invalid");
    CHECK(fallback.Written("renderer=software") && !fallback.Written("renderer=direct3d11"));
    CHECK(fallback.released["resources"] == 1 && fallback.released["window"] == 1 && fallback.live["window"] == 1);
    ReleaseLauncherGraphics(fallback_open, fallback);
    CHECK(fallback.AllReleased());

    // The host shows the window once, only after a renderer was accepted, and the page screenshots never.
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(InOrder(Between(host, "bool LauncherHost::Open(", "bool LauncherHost::OpenWindow() {"),
                  {"hidden_ = options.hidden;", "OpenLauncherGraphics(graphics_, ops, order)", "if (!opened.ok()) {",
                   "return false;", "Show();"}));
    CHECK(InOrder(Between(host, "void LauncherHost::Show() {", "ImTextureID LauncherHost::CreateTexture("),
                  {"if (!window_ || hidden_ || shown_) {", "shown_ = true;", "SDL_ShowWindow(window_);",
                   "StartupReached(LauncherStage::kShown);"}));
}

class FakeLoop final : public LoopPlatform {
public:
    int minimized_polls = 0;
    int64_t now = 0;
    int64_t slept = 0;
    int sleeps = 0;
    bool PumpEvents() override { return true; }
    bool Minimized() override { return minimized_polls > 0 && minimized_polls-- > 0; }
    int64_t NowNs() override { return now; }
    void SleepNs(int64_t ns) override {
        ++sleeps;
        slept += ns;
        now += ns;
    }
    int64_t ThreadCpuNs() override { return -1; }
    void Log(const std::string&) override {}
};

void TestHiddenGateInteraction() {
    // The first frame never waits in the loop: a hidden window is not minimized, and the loop's first frame is due at once.
    LauncherLoop loop;
    FakeLoop platform;
    CHECK(loop.WaitForFrame(platform) && platform.sleeps == 0);
    // Shown minimized (a minimized shortcut): the loop idles until restored and then draws, without a deadlock.
    LauncherLoop minimized_loop;
    FakeLoop minimized;
    minimized.minimized_polls = 5;
    CHECK(minimized_loop.WaitForFrame(minimized) && minimized.sleeps == 5 && minimized.slept == 5 * kMinimizedSleepNs);

    const std::string host = ReadSource("launcher/host.cpp");
    const std::string app = ReadSource("launcher/launcher.cpp");
    // Created hidden; only Show reveals it, once, after a first frame drawn outside WaitForFrame.
    CHECK(Contains(host, "SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);"));
    CHECK(Count(host, "SDL_ShowWindow(") == 1 && Count(host, "SDL_RaiseWindow(") == 1);
    CHECK(InOrder(Between(host, "void LauncherHost::Show() {", "ImTextureID LauncherHost::CreateTexture("),
                  {"if (!window_ || hidden_ || shown_) {", "shown_ = true;", "SDL_MaximizeWindow(window_);",
                   "SDL_SetWindowFullscreen(window_, true);", "SDL_ShowWindow(window_);", "SDL_RaiseWindow(window_);"}));
    // The first frame is the content's own, drawn by the attempt outside WaitForFrame and its idle gate.
    const std::string first = Between(host, "void BuildFrame() override {", "void ReleaseResources() override");
    CHECK(InOrder(first, {"host_.BeginFrame();", "host_.content_->draw();", "host_.PrepareDrawData();"}));
    CHECK(!Contains(first, "WaitForFrame") && !Contains(first, "Minimized") && !Contains(first, "Idle"));
    CHECK(Contains(Between(host, "bool LauncherHost::PresentFrame() {", "bool LauncherHost::Fullscreen()"),
                   "const bool ok = SDL_RenderPresent(renderer_);"));
    CHECK(!Contains(app, ".Show()") && Count(app, "host_.Open(options, content_)") == 1);
    const std::string run = Between(app, "bool Run(Outcome& outcome) {", "private:");
    CHECK(InOrder(run, {"PrepareGraphicsCards();", "content_ = {", "if (!host_.Open(options, content_)) {",
                        "outcome = first_outcome_;", "while (outcome == Outcome::kRunning) {", "host_.WaitForFrame()",
                        "host_.Close();"}));
    // Loaded again on each attempt, the page kept across them; header art stays optional.
    CHECK(InOrder(Between(app, "bool LoadContent(LauncherHost& host) {", "void UnloadContent() {"),
                  {"LoadSystemFonts(", "StartupReached(LauncherStage::kFonts", "LoadSponsorIcon(host)",
                   "StartupReached(LauncherStage::kTextures", "std::make_unique<trg::Launcher>(MakeConfig())",
                   "launcher_->GoToPage(page_);", "StartupReached(LauncherStage::kPages", "return true;"}));
    CHECK(InOrder(Between(app, "void UnloadContent() {", "Outcome Frame() {"),
                  {"page_ = launcher_->page();", "launcher_.reset();", "sponsor_icon_ = {};", "fonts_ = {};"}));
    const std::string explain = Between(app, "CfbLauncherResult ExplainInWindow(", "CfbLauncherResult PlayOrExplain(");
    CHECK(InOrder(explain, {"LauncherContent content{", "if (!host.Open(options, content)) {",
                            "while (dialog.open() && host.WaitForFrame())"}));
    // Direct3D 11, then software, on Windows; each attempt's window is created hidden and its probe frame never shows it.
    CHECK(Contains(host, "LauncherRendererOrder(kWindows, options.renderer)") &&
          Contains(host, "ReleaseLauncherGraphics(graphics_, ops)"));
    CHECK((LauncherRendererOrder(true) == std::vector<std::string_view>{kDirect3D11Renderer, kSoftwareRenderer}));
    CHECK(!Contains(Between(host, "class LauncherHost::GraphicsOps final", "class LauncherHost::LoopOps final"), "Show("));
}

// A launcher whose first frame never presents on any renderer is released like any failed start: everything opened, once
// per attempt, never shown, then the existing window failure path.
void TestPermanentPresentFailureCleanup() {
    ScriptedWindow window;
    window.presents = std::vector<bool>(size_t(kFirstFrameAttempts) * 2, false);
    LauncherGraphics open;
    open.sdl = true;
    const GraphicsOpen opened = OpenLauncherGraphics(open, window, LauncherRendererOrder(true));
    CHECK(!opened.ok() && opened.failed.size() == 2 && opened.failure == GraphicsStage::kPresent);
    CHECK(window.written.empty());
    ReleaseLauncherGraphics(open, window);
    ReleaseLauncherGraphics(open, window);
    CHECK(window.AllReleased());
    for (const char* name : {"probe_texture", "resources", "imgui_renderer", "imgui_platform", "imgui", "renderer", "window",
                             "textures"}) {
        CHECK(window.released[name] == 2);
    }
    CHECK(window.released["sdl"] == 1);
    const std::optional<std::string> failure = RendererStartupFailure(window.startup.committed(), opened, 0);
    CHECK(failure && Contains(*failure, "stage=renderer status=failed") && Contains(*failure, "attempts=2 step=present"));

    // The launcher takes the existing window failure path; so does the explanation window. Nothing stays hidden and running.
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(Between(app, "bool Run(Outcome& outcome) {", "Outcome Frame() {"),
                  {"if (!host_.Open(options, content_)) {", "return false;", "while (outcome == Outcome::kRunning) {"}));
    CHECK(InOrder(app, {"if (!app.Run(outcome)) {", "could not open its window",
                        "return ready ? PlayOrExplain(*config, settings) : CFB_LAUNCHER_QUIT;"}));
    CHECK(InOrder(Between(app, "CfbLauncherResult ExplainInWindow(", "CfbLauncherResult PlayOrExplain("),
                  {"if (!host.Open(options, content)) {", "return CFB_LAUNCHER_BLOCKED;"}));
    CHECK(InOrder(Between(app, "CfbLauncherResult PlayOrExplain(", "std::optional<PreviousSession> NotePreviousSession("),
                  {"return ExplainInWindow(config, cause, advice);", "if (!SeparateGameProcess(config, settings)) {",
                   "return CFB_LAUNCHER_PLAY;", "return CFB_LAUNCHER_GAME_STARTED;",
                   "return ExplainInWindow(config, \"Could not start the game.\", error.c_str());"}));
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(InOrder(Between(host, "bool LauncherHost::Open(", "bool LauncherHost::OpenWindow() {"),
                  {"if (!opened.ok()) {", "RendererStartupFailure(startup_.committed(), opened, MonotonicNs())", "Close();",
                   "return false;"}));
}

class IdleLoop final : public LoopPlatform {
public:
    bool minimized = false;
    bool hidden = false;
    bool screenshots = false;
    int show_after_sleeps = -1;
    int sleeps = 0;
    int64_t now = 0;
    bool PumpEvents() override { return true; }
    bool Minimized() override { return LauncherIdle(minimized, hidden, screenshots); }
    int64_t NowNs() override { return now; }
    void SleepNs(int64_t ns) override {
        now += ns;
        if (++sleeps == show_after_sleeps) {
            hidden = minimized = false;
        }
    }
    int64_t ThreadCpuNs() override { return -1; }
    void Log(const std::string&) override {}
};

void TestHiddenIdle() {
    CHECK(!LauncherIdle(false, false, false) && LauncherIdle(true, false, false) && LauncherIdle(false, true, false));
    CHECK(LauncherIdle(true, true, false) && !LauncherIdle(false, true, true) && LauncherIdle(true, false, true));

    // Hidden after it was shown (by the system or a window manager): no frames, events every 30 ms, back at once.
    LauncherLoop hidden_loop;
    IdleLoop hidden;
    hidden.hidden = true;
    hidden.show_after_sleeps = 100;
    CHECK(hidden_loop.WaitForFrame(hidden) && hidden.sleeps == 100 && hidden.now == 100 * kMinimizedSleepNs);
    LauncherLoop minimized_loop;
    IdleLoop minimized;
    minimized.minimized = true;
    minimized.show_after_sleeps = 3;
    CHECK(minimized_loop.WaitForFrame(minimized) && minimized.sleeps == 3);
    // Page screenshots draw into their hidden window unpaced, as before.
    LauncherLoop shots_loop(0);
    IdleLoop shots;
    shots.hidden = shots.screenshots = true;
    for (int frame = 0; frame < 50; ++frame) {
        CHECK(shots_loop.WaitForFrame(shots));
    }
    CHECK(shots.sleeps == 0);

    // The host idles on minimized or hidden; the first frame is drawn before the loop runs, so a hidden start never waits
    // for itself.
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(Contains(host, "bool Minimized() override { return host_.Idle(); }"));
    CHECK(InOrder(Between(host, "bool LauncherHost::Idle() const {", "bool LauncherHost::WaitForFrame()"),
                  {"SDL_WINDOW_MINIMIZED", "SDL_WINDOW_HIDDEN", "hidden_);"}));
    CHECK(Contains(host, "loop_ = LauncherLoop(hidden_ ? 0 : kLauncherFrameNs);"));
}

void TestUnreachableTitleBar() {
    const std::vector<Rect> areas = UsableAreas(kThree);
    // Valid saved windows stay exactly where they were, including partly off screen with the title bar in reach.
    for (const WindowPlacement& saved : {Placed(120, 80, 1280, 720), Placed(-2400, -100, 1600, 900),
                                         Placed(400, -900, 1000, 700), Placed(1820, 990, 1280, 720),
                                         Placed(-1180, 300, 1280, 720), Placed(120, 8, 1280, 720)}) {
        CHECK(TitleBarReachable(saved.normal, areas));
        const LauncherWindowPlan plan = Plan(kThree, saved);
        CHECK(!plan.moved && plan.rect == saved.normal);
    }

    // Title bar above the primary's top with no display over that part: moved down, same size and column.
    LauncherWindowPlan plan = Plan(kThree, Placed(1500, -200, 400, 600));
    CHECK(plan.moved && plan.source == PlacementSource::kSaved && plan.rect == (Rect{1500, 40, 1900, 640}));
    CHECK(TitleBarReachable(plan.rect, areas));
    // Above a 150% display: the title bar room grows with the scale.
    plan = Plan(kThree, Placed(-2000, -230, 1000, 800));
    CHECK(plan.moved && plan.display == 1 && plan.rect == (Rect{-2000, -140, -1000, 660}));
    // Low on the display with 50 pixels showing: its title bar is in reach, so it stays.
    const std::vector<Display> one = {Bottom(0, 0, 1920, 1080, 40, 1.0f, true)};
    plan = Plan(one, Placed(300, 990, 800, 600));
    CHECK(!plan.moved && plan.rect == Placed(300, 990, 800, 600).normal);
    // Past the right edge and above the top: moved down only, keeping the 120 pixels that were in reach.
    plan = Plan(one, Placed(1800, -50, 1280, 720));
    CHECK(plan.moved && plan.rect == (Rect{1800, 40, 3080, 760}) && TitleBarReachable(plan.rect, UsableAreas(one)));
    // Larger than the display: kept at its size, title bar at the top.
    const std::vector<Display> small = {Bottom(0, 0, 1366, 768, 40, 1.0f, true)};
    plan = Plan(small, Placed(-200, -100, 1600, 900));
    CHECK(plan.moved && plan.rect == (Rect{-200, 40, 1400, 940}) && TitleBarReachable(plan.rect, UsableAreas(small)));
    // Fully gone is still the default place, not a moved one.
    plan = Plan(one, Placed(-2400, -100, 1600, 900));
    CHECK(!plan.moved && plan.source == PlacementSource::kOffscreen);
    CHECK(PlacementLine("moved", 1, 1, 1.0, plan.rect, false, false).starts_with("Launcher placement: stage=moved "));
}

// ---- Escape, on real Dear ImGui and TRG's launcher ----

class MemorySettings final : public trg::SettingsStore {
public:
    std::map<std::string, std::string, std::less<>> values;
    std::string Get(std::string_view key, std::string_view def) const override {
        const auto it = values.find(key);
        return it == values.end() || it->second.empty() ? std::string(def) : it->second;
    }
    void Set(std::string_view key, std::string value) override { values[std::string(key)] = std::move(value); }
    bool Save() override { return true; }
};

struct Rects {
    ImVec2 key_min, key_max, confirm_min, confirm_max, combo_min, combo_max, text_min, text_max;
};

class HeadlessLauncher {
public:
    HeadlessLauncher() {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = ImVec2(1280, 720);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        fonts_.regular = io.Fonts->AddFontDefault();
        fonts_.size = 13.0f;
        settings_.Set("jump", "Space");
        settings_.Set("choice", "a");
        trg::LauncherConfig config;
        config.settings = &settings_;
        config.fonts = fonts_;
        config.save_on_play = false;
        config.pages.push_back({"Controls", "", [this](trg::Ui& ui) { Page(ui); }, nullptr, nullptr});
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
    }
    ~HeadlessLauncher() {
        launcher_.reset();
        ImGui::DestroyContext(context_);
    }
    HeadlessLauncher(const HeadlessLauncher&) = delete;
    HeadlessLauncher& operator=(const HeadlessLauncher&) = delete;

    trg::Task task;
    ProblemDialog dialog;
    bool starting = false;
    int quit_requests = 0;
    int quits = 0;
    int resets = 0;
    int key_results = 0;
    Rects rects;

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            ImGuiIO& io = ImGui::GetIO();
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            if (starting) {
                io.ClearInputKeys();
                io.ClearInputMouse();
            }
            const trg::Result result = launcher_->Frame();
            dialog.Draw(fonts_, trg::Theme::Midnight());
            quit_requests += result == trg::Result::kQuit ? 1 : 0;
            quits += LauncherQuits(result == trg::Result::kQuit, starting, ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ? 1 : 0;
            ImGui::Render();
        }
    }
    void Key(ImGuiKey key) {
        ImGui::GetIO().AddKeyEvent(key, true);
        Frames();
        ImGui::GetIO().AddKeyEvent(key, false);
        Frames(2);
    }
    void Click(ImVec2 min, ImVec2 max) {
        ImGui::GetIO().AddMousePosEvent((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
        Frames(2);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
    }
    bool capturing() const { return launcher_->capturing_key(); }
    bool AnyPopup() const { return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId); }
    std::string Get(const char* key) const { return settings_.Get(key, ""); }

private:
    void Page(trg::Ui& ui) {
        if (const std::optional<ImGuiKey> key = ui.KeyBindRow("Jump", nullptr, settings_.Get("jump", ""))) {
            ++key_results;
            settings_.Set("jump", ImGui::GetKeyName(*key));
        }
        rects.key_min = ImGui::GetItemRectMin();
        rects.key_max = ImGui::GetItemRectMax();
        if (ui.ConfirmRow("Reset", nullptr, "Reset keys", "Put every key back?", "Reset")) {
            ++resets;
        }
        rects.confirm_min = ImGui::GetItemRectMin();
        rects.confirm_max = ImGui::GetItemRectMax();
        ui.Row("Choice", nullptr);
        const std::string current = settings_.Get("choice", "");
        const bool open = ImGui::BeginCombo("##choice", current.c_str());
        rects.combo_min = ImGui::GetItemRectMin();
        rects.combo_max = ImGui::GetItemRectMax();
        if (open) {
            for (const char* value : {"a", "b", "c"}) {
                if (ImGui::Selectable(value, current == value)) {
                    settings_.Set("choice", value);
                }
            }
            ImGui::EndCombo();
        }
        ui.InputText("Name", nullptr, "name", "");
        rects.text_min = ImGui::GetItemRectMin();
        rects.text_max = ImGui::GetItemRectMax();
        ui.TaskProgress(task);
        ui.EndRows();
    }

    ImGuiContext* context_ = nullptr;
    trg::Fonts fonts_;
    MemorySettings settings_;
    std::unique_ptr<trg::Launcher> launcher_;
};

void TestEscapeOnMainPage() {
    HeadlessLauncher launcher;
    launcher.Frames(3);
    // TRG asks to quit on a bare Escape; the launcher keeps running. Quit, Alt+F4 and the close button still quit.
    launcher.Key(ImGuiKey_Escape);
    CHECK(launcher.quit_requests == 1 && launcher.quits == 0);
    CHECK(LauncherQuits(true, false, false) && !LauncherQuits(true, false, true) && !LauncherQuits(false, false, false));
    // Held for a second and a half: one press, never repeated.
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    launcher.Frames(90);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    launcher.Frames(2);
    CHECK(launcher.quit_requests == 2 && launcher.quits == 0);
    // While the game is starting, input is dropped and nothing quits.
    launcher.starting = true;
    launcher.Key(ImGuiKey_Escape);
    CHECK(launcher.quit_requests == 2 && launcher.quits == 0 && !LauncherQuits(true, true, false));
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(Contains(Between(app, "case trg::Result::kQuit:", "case trg::Result::kNone:"),
                   "LauncherQuits(true, play_.starting(), ImGui::IsKeyPressed(ImGuiKey_Escape, false))"));
    CHECK(InOrder(app, {"if (play_.starting()) {", "io.ClearInputKeys();", "io.ClearInputMouse();", "launcher_->Frame();"}));
    // Each SDL event reaches Dear ImGui once; the host never acts on Escape itself.
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(Count(host, "ImGui_ImplSDL3_ProcessEvent(") == 1 && !Contains(host, "SDLK_ESCAPE") && !Contains(host, "ImGuiKey_Escape"));
    CHECK(InOrder(Between(host, "bool LauncherHost::PumpEvents() {", "bool LauncherHost::Idle()"),
                  {"case SDL_EVENT_QUIT:", "quit_ = true;", "case SDL_EVENT_WINDOW_CLOSE_REQUESTED:", "quit_ = true;",
                   "SDLK_F11 && !event.key.repeat"}));
}

void TestEscapeCancelsRebinding() {
    HeadlessLauncher launcher;
    launcher.Frames(3);
    launcher.Click(launcher.rects.key_min, launcher.rects.key_max);
    CHECK(launcher.capturing());
    // Escape ends the capture without binding anything, and does not quit.
    launcher.Key(ImGuiKey_Escape);
    CHECK(!launcher.capturing() && launcher.Get("jump") == "Space" && launcher.key_results == 0 && launcher.quits == 0);
    // A real key binds.
    launcher.Click(launcher.rects.key_min, launcher.rects.key_max);
    CHECK(launcher.capturing());
    launcher.Key(ImGuiKey_K);
    CHECK(!launcher.capturing() && launcher.Get("jump") == "K" && launcher.key_results == 1);
    // Cancelling again keeps the new assignment, even with Escape held.
    launcher.Click(launcher.rects.key_min, launcher.rects.key_max);
    CHECK(launcher.capturing());
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    launcher.Frames(60);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    launcher.Frames(2);
    CHECK(!launcher.capturing() && launcher.Get("jump") == "K" && launcher.key_results == 1 && launcher.quits == 0);
}

void TestEscapeClosesPopupsOnly() {
    // Confirmation: Escape cancels it, the action does not run, the launcher stays.
    HeadlessLauncher confirm;
    confirm.Frames(3);
    confirm.Click(confirm.rects.confirm_min, confirm.rects.confirm_max);
    CHECK(confirm.AnyPopup());
    confirm.Key(ImGuiKey_Escape);
    CHECK(!confirm.AnyPopup() && confirm.resets == 0 && confirm.quits == 0);

    // Dropdown: Escape closes it, the choice is unchanged.
    HeadlessLauncher combo;
    combo.Frames(3);
    combo.Click(combo.rects.combo_min, combo.rects.combo_max);
    CHECK(combo.AnyPopup());
    combo.Key(ImGuiKey_Escape);
    CHECK(!combo.AnyPopup() && combo.Get("choice") == "a" && combo.quits == 0);

    // The graphics problem dialog: Escape closes the modal; TRG does not even ask to quit.
    HeadlessLauncher problem;
    problem.Frames(3);
    problem.dialog.Show("cause", "advice");
    problem.Frames(3);
    CHECK(problem.dialog.open() && problem.AnyPopup());
    problem.Key(ImGuiKey_Escape);
    CHECK(!problem.dialog.open() && problem.quit_requests == 0 && problem.quits == 0);

    // Text field: Escape leaves the field and does not quit.
    HeadlessLauncher text;
    text.Frames(3);
    text.Click(text.rects.text_min, text.rects.text_max);
    CHECK(ImGui::GetIO().WantTextInput);
    ImGui::GetIO().AddInputCharactersUTF8("abc");
    text.Frames(2);
    text.Key(ImGuiKey_Escape);
    CHECK(!ImGui::GetIO().WantTextInput && text.quits == 0);
}

void TestEscapeKeepsInstallation() {
    HeadlessLauncher launcher;
    std::atomic<bool> release{false};
    std::atomic<bool> saw_cancel{false};
    CHECK(launcher.task.Start("Installing...", [&](trg::Task& task) {
        while (!release.load()) {
            saw_cancel = saw_cancel.load() || task.cancelled();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return std::string();
    }));
    launcher.Frames(3);
    for (int i = 0; i < 5; ++i) {
        launcher.Key(ImGuiKey_Escape);
    }
    CHECK(launcher.task.running() && !launcher.task.cancelled() && !saw_cancel.load() && launcher.quits == 0);
    release = true;
    trg::Task::State finished = trg::Task::State::kIdle;
    for (int i = 0; i < 5000 && finished == trg::Task::State::kIdle; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        finished = launcher.task.Finish();
    }
    CHECK(finished == trg::Task::State::kDone && !launcher.task.running());
}

} // namespace

// ---- Launcher without Vulkan: the probe's steps on a scripted system ----

class ScriptedVulkan final : public CfbVulkanProbe::Source {
public:
    bool loader = true, entry_points = true, version_query = true;
    uint32_t version = CfbVulkanProbe::MakeVersion(1, 3);
    CfbVulkanProbe::InstanceOutcome instance = CfbVulkanProbe::InstanceOutcome::Created;
    bool enumerate = true;
    std::vector<CfbVulkanProbe::Device> devices{{"Card A", true}};
    std::vector<std::string> calls;

    bool OpenLoader() override { return Call("loader", loader); }
    bool LoadEntryPoints() override { return Call("entry_points", entry_points); }
    bool QueryInstanceVersion(uint32_t& out, int& code) override {
        out = version;
        code = version_query ? 0 : -3;
        return Call("version", version_query);
    }
    CfbVulkanProbe::InstanceOutcome CreateInstance(int& code) override {
        calls.push_back("instance");
        code = instance == CfbVulkanProbe::InstanceOutcome::Created ? 0 : -9;
        return instance;
    }
    bool EnumerateDevices(std::vector<CfbVulkanProbe::Device>& out, int& code) override {
        out = devices;
        code = enumerate ? 0 : -2;
        return Call("enumerate", enumerate);
    }

private:
    bool Call(const char* name, bool result) {
        calls.push_back(name);
        return result;
    }
};

void TestVulkanProbeSteps() {
    using CfbVulkanProbe::Status;
    const uint32_t required = CfbVulkanProbe::MakeVersion(1, 3);
    struct Case {
        std::function<void(ScriptedVulkan&)> setup;
        Status status;
        size_t calls;
    };
    const std::vector<Case> cases = {
        {[](ScriptedVulkan& v) { v.loader = false; }, Status::LoaderMissing, 1},
        {[](ScriptedVulkan& v) { v.entry_points = false; }, Status::EntryPointMissing, 2},
        {[](ScriptedVulkan& v) { v.version_query = false; }, Status::VersionQueryFailed, 3},
        {[](ScriptedVulkan& v) { v.version = CfbVulkanProbe::MakeVersion(1, 2); }, Status::ApiTooOld, 3},
        {[](ScriptedVulkan& v) { v.instance = CfbVulkanProbe::InstanceOutcome::IncompatibleDriver; }, Status::NoDriver, 4},
        {[](ScriptedVulkan& v) { v.instance = CfbVulkanProbe::InstanceOutcome::Failed; }, Status::InstanceFailed, 4},
        {[](ScriptedVulkan& v) { v.enumerate = false; }, Status::EnumerationFailed, 5},
        {[](ScriptedVulkan& v) { v.devices.clear(); }, Status::NoDriver, 5},
        {[](ScriptedVulkan& v) { v.devices = {{"Old", false}}; }, Status::NoUsableDevice, 5},
        {[](ScriptedVulkan&) {}, Status::Available, 5},
    };
    for (const Case& c : cases) {
        ScriptedVulkan vulkan;
        c.setup(vulkan);
        const CfbVulkanProbe::Report report = CfbVulkanProbe::Run(vulkan, required);
        CHECK(report.status == c.status);
        // Nothing is asked after the step that failed.
        CHECK(vulkan.calls.size() == c.calls);
        const CfbVulkanProbe::Problem problem = CfbVulkanProbe::Describe(report, required);
        CHECK(report.available() == problem.cause.empty());
        CHECK(report.available() || !problem.advice.empty());
        const std::string line = CfbVulkanProbe::SummaryLine(report);
        CHECK(Contains(line, std::string("status=") + CfbVulkanProbe::StatusName(c.status)));
        CHECK(!Contains(line, "Card A") && !Contains(line, "Old"));
        if (c.status == Status::EnumerationFailed) {
            CHECK(report.devices.empty());
        }
    }
    ScriptedVulkan old;
    old.version = CfbVulkanProbe::MakeVersion(1, 1);
    CHECK(CfbVulkanProbe::Describe(CfbVulkanProbe::Run(old, required), required).cause ==
          "This system's Vulkan runtime supports only 1.1, but Vulkan 1.3 or newer is required.");

    // Usable cards only, each once, in the order the source ranked them, at most `max`.
    CfbVulkanProbe::Report report;
    report.devices = {{"B", true}, {"Old", false}, {"A", true}, {"B", true}, {"", true}, {"C", true}};
    CHECK((CfbVulkanProbe::UsableNames(report, 16) == std::vector<std::string>{"B", "A", "C"}));
    CHECK((CfbVulkanProbe::UsableNames(report, 2) == std::vector<std::string>{"B", "A"}));

    // The shim asks Vulkan one step at a time and never through the asserting renderer instance.
    const std::string shim = ReadSource("gpu/shim/cfb_gpu_list.cpp");
    CHECK(Contains(shim, "CfbVulkanProbe::Run(source, Vulkan::TargetVulkanApiVersion)"));
    CHECK(Contains(shim, "Vulkan::CreateProbeInstance()") && !Contains(shim, "CreateInstance(Frontend"));
    CHECK(Contains(shim, "VULKAN_HPP_DEFAULT_DISPATCHER = saved_;") && Contains(shim, "const std::lock_guard guard(lock);"));
    CHECK(!Contains(shim, "cfb_gpu_names"));
}

// ---- Deferred graphics card probe ----

GpuProbeOutcome Found(std::vector<std::string> names) {
    GpuProbeOutcome outcome;
    outcome.status = CfbVulkanProbe::Status::Available;
    outcome.names = std::move(names);
    return outcome;
}

GpuProbeOutcome Missing(CfbVulkanProbe::Status status = CfbVulkanProbe::Status::LoaderMissing) {
    GpuProbeOutcome outcome;
    outcome.status = status;
    outcome.cause = "Vulkan is not installed on this system.";
    outcome.advice = "Install your graphics driver's Vulkan support and try again.";
    return outcome;
}

void TestProbeAnswerFormat() {
    CfbVulkanProbe::Answer answer;
    answer.status = CfbVulkanProbe::Status::Available;
    answer.api_version = CfbVulkanProbe::MakeVersion(1, 3);
    answer.names = {"Card A", "Card\nB"};
    const std::string text = CfbVulkanProbe::FormatAnswer(answer);
    const std::optional<CfbVulkanProbe::Answer> read = CfbVulkanProbe::ParseAnswer(text);
    CHECK(read && read->status == CfbVulkanProbe::Status::Available && read->api_version == answer.api_version);
    CHECK(read && (read->names == std::vector<std::string>{"Card A", "Card B"}));
    CfbVulkanProbe::Answer missing;
    missing.status = CfbVulkanProbe::Status::ApiTooOld;
    missing.code = -9;
    missing.cause = "old";
    missing.advice = "update";
    const std::optional<CfbVulkanProbe::Answer> old = CfbVulkanProbe::ParseAnswer(CfbVulkanProbe::FormatAnswer(missing));
    CHECK(old && old->status == CfbVulkanProbe::Status::ApiTooOld && old->code == -9 && old->cause == "old" && old->names.empty());
    // A cut, foreign or contradictory file is no answer.
    CHECK(!CfbVulkanProbe::ParseAnswer(text.substr(0, text.size() - 4)));
    CHECK(!CfbVulkanProbe::ParseAnswer(""));
    CHECK(!CfbVulkanProbe::ParseAnswer("hello\nend\n"));
    CHECK(!CfbVulkanProbe::ParseAnswer("cfb-gpu-probe 1\nstatus=42\nend\n"));
    CHECK(!CfbVulkanProbe::ParseAnswer("cfb-gpu-probe 1\nstatus=x\nend\n"));
    CHECK(!CfbVulkanProbe::ParseAnswer("cfb-gpu-probe 1\nstatus=0\nend\n"));            // available without a card
    CHECK(!CfbVulkanProbe::ParseAnswer("cfb-gpu-probe 1\nstatus=1\nname=A\nend\n"));    // missing with a card
    CHECK(!CfbVulkanProbe::ParseAnswer("cfb-gpu-probe 1\nname=A\nend\n"));              // no status
}

// The probe process on a simulated clock: it may answer, crash, hang or never start, and it is ended within bounds.
class FakeProbeProcess final : public ProbeProcess {
public:
    int64_t now = 0;
    bool starts = true;
    std::optional<int64_t> exits_at;  // never exits by itself when empty
    int exit_code = 0;
    std::optional<CfbVulkanProbe::Answer> answer;
    bool dies_when_killed = true;
    CancelFlag* cancel_at_time = nullptr;
    int64_t cancel_at = -1;
    int kills = 0;
    int waits = 0;
    int64_t max_wait = 0;
    bool result_read = false;
    std::optional<int64_t> killed_at;

    bool Start() override { return starts; }
    std::optional<int> WaitExit(int64_t ns) override {
        ++waits;
        max_wait = std::max(max_wait, ns);
        const int64_t until = now + ns;
        const std::optional<int64_t> ends = killed_at && dies_when_killed ? killed_at : exits_at;
        if (cancel_at_time && cancel_at >= now && cancel_at < until) {
            *cancel_at_time = true;
        }
        if (ends && *ends <= until) {
            now = std::max(now, *ends);
            return killed_at && dies_when_killed ? 1 : exit_code;
        }
        now = until;
        return std::nullopt;
    }
    void Kill() override {
        ++kills;
        killed_at = now;
    }
    std::optional<CfbVulkanProbe::Answer> Result() override {
        result_read = true;
        return answer;
    }
    int64_t NowNs() override { return now; }
};

CfbVulkanProbe::Answer UsableAnswer() {
    CfbVulkanProbe::Answer answer;
    answer.status = CfbVulkanProbe::Status::Available;
    answer.names = {"Card A"};
    return answer;
}

void TestProbeProcessBounds() {
    const int64_t second = kNsPerSecond;
    // Answers: read once it exits cleanly.
    {
        FakeProbeProcess process;
        process.exits_at = 2 * second;
        process.answer = UsableAnswer();
        CancelFlag cancel{false};
        const GpuProbeOutcome outcome = RunProbeProcess(process, cancel);
        CHECK(outcome.available() && outcome.names.size() == 1 && process.kills == 0 && process.max_wait == kProbePollNs);
    }
    // Vulkan missing is an answer, not a failure of the probe.
    {
        FakeProbeProcess process;
        process.exits_at = second;
        CfbVulkanProbe::Answer missing;
        missing.status = CfbVulkanProbe::Status::LoaderMissing;
        missing.cause = "Vulkan is not installed on this system.";
        process.answer = missing;
        CancelFlag cancel{false};
        const GpuProbeOutcome outcome = RunProbeProcess(process, cancel);
        CHECK(outcome.answered() && !outcome.available() && outcome.cause == missing.cause);
    }
    // A driver that crashes the process, or a clean exit without a readable answer: crashed, never usable.
    for (const int code : {int(0xC0000005u), 0}) {
        FakeProbeProcess process;
        process.exits_at = second;
        process.exit_code = code;
        CancelFlag cancel{false};
        const GpuProbeOutcome outcome = RunProbeProcess(process, cancel);
        CHECK(outcome.end == ProbeEnd::kCrashed && !outcome.available() && !outcome.cause.empty());
        CHECK(process.result_read == (code == 0));
    }
    // A probe that never completes: killed at the timeout, waited for at most the kill wait, timed out.
    {
        FakeProbeProcess process;
        CancelFlag cancel{false};
        const GpuProbeOutcome outcome = RunProbeProcess(process, cancel);
        CHECK(outcome.end == ProbeEnd::kTimedOut && !outcome.available() && process.kills == 1);
        CHECK(process.now >= kProbeTimeoutNs && process.now <= kProbeTimeoutNs + kProbePollNs + kProbeKillWaitNs);
        CHECK(!process.result_read);
    }
    // Even a process the system cannot end at once: the wait stays bounded and the result is never read.
    {
        FakeProbeProcess process;
        process.dies_when_killed = false;
        CancelFlag cancel{false};
        const GpuProbeOutcome outcome = RunProbeProcess(process, cancel, 3 * second);
        CHECK(outcome.end == ProbeEnd::kTimedOut && process.now <= 3 * second + kProbePollNs + kProbeKillWaitNs);
        CHECK(!process.result_read);
    }
    // Closing the launcher while it hangs: cancelled within one poll, killed, bounded.
    {
        FakeProbeProcess process;
        process.dies_when_killed = false;
        CancelFlag cancel{false};
        process.cancel_at_time = &cancel;
        process.cancel_at = 4 * second + 7;
        const GpuProbeOutcome outcome = RunProbeProcess(process, cancel);
        CHECK(outcome.end == ProbeEnd::kCancelled && process.kills == 1 && !process.result_read);
        CHECK(process.now - process.cancel_at <= kProbePollNs + kProbeKillWaitNs);
    }
    // Cancelled before it started, or unable to start: nothing is run.
    {
        FakeProbeProcess process;
        CancelFlag cancel{true};
        CHECK(RunProbeProcess(process, cancel).end == ProbeEnd::kCancelled && process.waits == 0);
        FakeProbeProcess broken;
        broken.starts = false;
        CancelFlag go{false};
        const GpuProbeOutcome outcome = RunProbeProcess(broken, go);
        CHECK(outcome.end == ProbeEnd::kNotStarted && !outcome.available() && broken.waits == 0);
    }
}

void TestProbeWaitsForFirstFrames() {
    using AutoProbe = GraphicsCards::AutoProbe;
    CHECK(!GraphicsProbeDue(2, 10.0) && !GraphicsProbeDue(100, 0.49) && GraphicsProbeDue(3, 0.5));
    // Frames at 60 Hz: nothing is asked before the third frame and half a second on screen, then exactly once.
    GraphicsCards cards("Card A");
    int begun = 0;
    int frame_begun = 0;
    for (int frame = 1; frame <= 120; ++frame) {
        const double seconds = frame / 60.0;
        cards.FrameShown(frame, seconds);
        if (cards.Begin(seconds)) {
            ++begun;
            frame_begun = frame;
        }
    }
    CHECK(begun == 1 && frame_begun == 30 && cards.state() == GraphicsCards::State::kPending);
    GraphicsCards slow("Card A");
    slow.FrameShown(1, 2.0);
    slow.FrameShown(2, 2.1);
    CHECK(!slow.Begin(2.1));
    slow.FrameShown(3, 2.2);
    CHECK(slow.Begin(2.2) == uint64_t(1));
    // Recovery mode and an interrupted earlier probe never ask on their own, on every start; only Play asks.
    for (const AutoProbe why : {AutoProbe::kRecovery, AutoProbe::kInterrupted}) {
        for (int start = 0; start < 3; ++start) {
            GraphicsCards skipped("Card A");
            skipped.DisableAutoProbe(why);
            for (int frame = 1; frame <= 600; ++frame) {
                skipped.FrameShown(frame, frame / 60.0);
                CHECK(!skipped.Begin(frame / 60.0));
            }
            CHECK(skipped.state() == GraphicsCards::State::kCached && !std::string(GraphicsCardsProblem(skipped)).empty());
            CHECK(skipped.CheckForPlay() == GraphicsCards::Play::kWait && skipped.Begin(11.0) == uint64_t(1));
        }
    }
    CHECK(ProbeSkippedLine(AutoProbe::kRecovery, ProbeMarker::kNone) ==
          "Launcher startup: probe=graphics_cards status=skipped reason=software_recovery");
    CHECK(ProbeSkippedLine(AutoProbe::kInterrupted, ProbeMarker::kTimedOut) ==
          "Launcher startup: probe=graphics_cards status=skipped reason=interrupted_last_time last=timed_out");
}

void TestProbeResultsAndCache() {
    using State = GraphicsCards::State;
    GraphicsCards cards("Saved Card");
    GraphicsCardRow row = DescribeGraphicsCardRow(cards, "Saved Card", 0.0);
    CHECK(row.preview == "Saved Card" && !row.enabled && row.note.empty());
    cards.Want();
    const std::optional<uint64_t> run = cards.Begin(10.0);
    CHECK(run == uint64_t(1) && cards.state() == State::kPending && !cards.Begin(10.0));
    cards.Want();
    CHECK(!cards.Begin(10.1) && !cards.wanted());
    CHECK(!cards.PlaceholderDue(10.74) && cards.PlaceholderDue(10.75));
    CHECK(DescribeGraphicsCardRow(cards, "Saved Card", 11.0).preview == "Saved Card");
    GraphicsCards blank;
    blank.Want();
    CHECK(blank.Begin(0.0));
    CHECK(DescribeGraphicsCardRow(blank, "", 0.5).preview.empty());
    CHECK(DescribeGraphicsCardRow(blank, "", 0.8).preview == "Detecting graphics cards...");

    CHECK(cards.Accept(*run, Found({"Card B", "Saved Card"})));
    CHECK(cards.state() == State::kAvailable && cards.names().size() == 2 && cards.answers() == 1);
    row = DescribeGraphicsCardRow(cards, "Saved Card", 12.0);
    CHECK(row.enabled && row.preview == "Saved Card" && row.note.empty());

    // Failed refreshes, answered or not, keep the list found earlier and the saved card, and say so.
    for (const GpuProbeOutcome& failure : {Missing(), Unanswered(ProbeEnd::kTimedOut), Unanswered(ProbeEnd::kCrashed)}) {
        cards.Want();
        CHECK(cards.Accept(*cards.Begin(20.0), failure));
        CHECK(cards.state() == State::kUnavailable && cards.names().size() == 2 && cards.saved() == "Saved Card");
        row = DescribeGraphicsCardRow(cards, "Saved Card", 21.0);
        CHECK(row.enabled && row.preview == "Saved Card" && !row.note.empty());
    }
    CHECK(std::string(GraphicsCardsProblem(cards)) == "Graphics card detection did not finish.");

    GraphicsCards failed("Saved Card");
    failed.Want();
    CHECK(failed.Accept(*failed.Begin(0.0), Missing(CfbVulkanProbe::Status::ApiTooOld)));
    row = DescribeGraphicsCardRow(failed, "Saved Card", 1.0);
    CHECK(!row.enabled && row.preview == "Saved Card" && Contains(row.note, "Vulkan version"));
    CHECK(DescribeGraphicsCardRow(failed, "", 1.0).preview == "None found");

    CHECK(ProbeStartedLine(1, 3, 0.5) == "Launcher startup: probe=graphics_cards status=started run=1 after_frames=3 after_ms=500");
    CHECK(ProbeFinishedLine(1, Found({"X"}), 0.25) ==
          "Launcher startup: probe=graphics_cards status=ok run=1 vulkan=available cards=1 step_ms=250");
    CHECK(ProbeFinishedLine(2, Missing(), 0.1) ==
          "Launcher startup: probe=graphics_cards status=failed run=2 vulkan=loader_missing cards=0 step_ms=100");
    CHECK(ProbeFinishedLine(3, Unanswered(ProbeEnd::kTimedOut), 15.0) ==
          "Launcher startup: probe=graphics_cards status=timed_out run=3 vulkan=unknown cards=0 step_ms=15000");
    CHECK(ProbeCancelledLine(4) == "Launcher startup: probe=graphics_cards status=cancelled run=4 reason=launcher_closed");
    CHECK(!Contains(ProbeFinishedLine(1, Found({"Secret Card"}), 0.1), "Secret"));
}

void TestStaleProbeResults() {
    GraphicsCards cards("A");
    CHECK(!cards.Accept(1, Found({"A"})));
    cards.Want();
    const uint64_t first = *cards.Begin(0.0);
    CHECK(!cards.Accept(first + 1, Found({"Stale"})));
    CHECK(!cards.Accept(first - 1, Found({"Stale"})));
    CHECK(cards.state() == GraphicsCards::State::kPending && cards.names().empty());
    CHECK(cards.Accept(first, Found({"A", "B"})));
    CHECK(!cards.Accept(first, Found({"Stale"})));
    cards.Want();
    const uint64_t second = *cards.Begin(1.0);
    CHECK(!cards.Accept(first, Missing()));
    CHECK(cards.Accept(second, Found({"B"})));
    CHECK((cards.names() == std::vector<std::string>{"B"}) && cards.answers() == 2);
    cards.Want();
    const uint64_t third = *cards.Begin(2.0);
    cards.Abandon(third);
    CHECK(cards.state() == GraphicsCards::State::kAvailable);
    CHECK(!cards.Accept(third, Missing()));
}

// Play starts the game only after a probe found Vulkan usable, in every mode; anything else is explained and the
// launcher stays open and drawing.
void TestPlayValidatesVulkan() {
    using Play = GraphicsCards::Play;
    using AutoProbe = GraphicsCards::AutoProbe;
    struct Case {
        const char* name;
        std::optional<AutoProbe> auto_probe;
        GpuProbeOutcome answer;
        Play expected;
    };
    const std::vector<Case> cases = {
        {"usable", std::nullopt, Found({"A"}), Play::kReady},
        {"missing vulkan", std::nullopt, Missing(), Play::kRefuse},
        {"incompatible card", std::nullopt, Missing(CfbVulkanProbe::Status::NoUsableDevice), Play::kRefuse},
        {"old vulkan", std::nullopt, Missing(CfbVulkanProbe::Status::ApiTooOld), Play::kRefuse},
        {"hung probe", std::nullopt, Unanswered(ProbeEnd::kTimedOut), Play::kRefuse},
        {"crashed probe", std::nullopt, Unanswered(ProbeEnd::kCrashed), Play::kRefuse},
        {"probe not started", std::nullopt, Unanswered(ProbeEnd::kNotStarted), Play::kRefuse},
        {"recovery, usable", AutoProbe::kRecovery, Found({"A"}), Play::kReady},
        {"recovery, no vulkan", AutoProbe::kRecovery, Missing(), Play::kRefuse},
        {"interrupted, usable", AutoProbe::kInterrupted, Found({"A"}), Play::kReady},
        {"interrupted, hangs again", AutoProbe::kInterrupted, Unanswered(ProbeEnd::kTimedOut), Play::kRefuse},
    };
    for (const Case& c : cases) {
        GraphicsCards cards("A");
        if (c.auto_probe) {
            cards.DisableAutoProbe(*c.auto_probe);
        }
        // Unknown is never ready: Play asks and waits, the launcher drawing meanwhile.
        CHECK(cards.CheckForPlay() == Play::kWait && cards.wanted() && cards.play_waiting());
        const uint64_t run = *cards.Begin(0.1);
        for (int frame = 0; frame < 100; ++frame) {
            CHECK(!cards.TakePlayAnswer());
            CHECK(cards.CheckForPlay() == Play::kWait && !cards.wanted());  // a second press waits for the same probe
            DescribeGraphicsCardRow(cards, "A", 0.1 + frame / 60.0);
        }
        CHECK(cards.Accept(run, c.answer));
        CHECK(cards.TakePlayAnswer() == c.expected && !cards.TakePlayAnswer());
        if (c.expected == Play::kRefuse) {
            CHECK(!cards.last().cause.empty() && !cards.last().advice.empty());
            // The next Play asks again: a driver installed meanwhile is found.
            CHECK(cards.CheckForPlay() == Play::kWait && cards.wanted());
            CHECK(cards.Accept(*cards.Begin(5.0), Found({"A"})));
            CHECK(cards.TakePlayAnswer() == Play::kReady);
        }
        CHECK(cards.CheckForPlay() == Play::kReady);
    }

    // Without a Play waiting, a probe answering gives no Play answer.
    GraphicsCards quiet("A");
    quiet.Want();
    CHECK(quiet.Accept(*quiet.Begin(0.0), Found({"A"})) && !quiet.TakePlayAnswer());

    const std::string app = ReadSource("launcher/launcher.cpp");
    const std::string usable = Between(app, "bool GraphicsUsable() {", "void ShowVulkanProblem() {");
    CHECK(InOrder(usable, {"config_.check_graphics(cause,", "return false;", "switch (cards_.CheckForPlay()) {",
                           "case GraphicsCards::Play::kReady:", "return true;", "case GraphicsCards::Play::kWait:",
                           "return false;", "case GraphicsCards::Play::kRefuse:", "ShowVulkanProblem();", "return false;"}));
    CHECK(Count(usable, "return true;") == 1 && !Contains(app, "kUnchecked") && !Contains(app, "SoftwareRecovery(config_) &&"));
    CHECK(InOrder(Between(app, "void PollGraphicsForPlay() {", "void PrepareGraphicsCards() {"),
                  {"cards_.TakePlayAnswer()", "GraphicsCards::Play::kRefuse", "ShowVulkanProblem();", "RequestPlay();"}));
    CHECK(InOrder(Between(app, "void RequestPlay() {", "bool GraphicsUsable() {"),
                  {"Recheck();", "!GraphicsUsable()", "return;", "play_.Request("}));
}

// One probe on a worker thread while the UI keeps drawing; results reach the UI thread only through Take, and closing
// cancels a probe that never completes within a bound.
void TestProbeTaskThreads() {
    const std::thread::id ui = std::this_thread::get_id();
    std::atomic<bool> on_ui_thread{false};
    std::atomic<bool> finished_after_cancel{false};
    // Never completes on its own; stops only when cancelled, like RunProbeProcess.
    const auto endless = [&](const CancelFlag& cancel) {
        on_ui_thread = on_ui_thread || std::this_thread::get_id() == ui;
        while (!cancel) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        finished_after_cancel = true;
        return Found({"Late Card"});
    };

    {
        GpuProbeTask task;
        GraphicsCards cards("Card A");
        cards.Want();
        const uint64_t run = *cards.Begin(0.0);
        CHECK(task.Start(run, endless));
        CHECK(!task.Start(run + 1, endless));  // no second probe while one runs
        const auto begin = std::chrono::steady_clock::now();
        for (int frames = 0; frames < 2000; ++frames) {
            CHECK(!task.Take() && task.running());
            DescribeGraphicsCardRow(cards, "Card A", frames / 60.0);
        }
        CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2));
        // Closing while it is pending: cancelled, bounded, and its late result never reaches the launcher.
        const auto closing = std::chrono::steady_clock::now();
        CHECK(task.Shutdown());
        CHECK(std::chrono::steady_clock::now() - closing < std::chrono::seconds(1));
        CHECK(finished_after_cancel && !task.Take() && !task.running());
        CHECK(cards.state() == GraphicsCards::State::kPending && cards.names().empty());
        CHECK(!task.Start(run + 1, endless) && !on_ui_thread);
        CHECK(!task.Shutdown());  // a second close has nothing to cancel
    }

    // A probe that answers: taken once, on the UI thread, then the next one can start.
    {
        GpuProbeTask task;
        CHECK(task.Start(1, [](const CancelFlag&) { return Found({"A"}); }));
        std::optional<GpuProbeTask::Finished> finished;
        for (int i = 0; i < 2000 && !finished; ++i) {
            finished = task.Take();
            if (!finished) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        CHECK(finished && finished->generation == 1 && finished->outcome.available());
        CHECK(!task.Take() && task.Start(2, [](const CancelFlag&) { return Missing(); }));
        task.Shutdown();
        CHECK(!task.Take());
    }
    // Destroyed with a finished, untaken probe, or a running one: joined, nothing leaks.
    {
        GpuProbeTask task;
        CHECK(task.Start(1, [](const CancelFlag&) { return Found({"A"}); }));
    }
    {
        GpuProbeTask task;
        CHECK(task.Start(1, endless));
    }
    // A probe that throws is a crashed probe, not a crash of the launcher.
    GpuProbeTask throwing;
    CHECK(throwing.Start(1, [](const CancelFlag&) -> GpuProbeOutcome { throw std::runtime_error("driver"); }));
    std::optional<GpuProbeTask::Finished> failed;
    for (int i = 0; i < 2000 && !failed; ++i) {
        failed = throwing.Take();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(failed && failed->outcome.end == ProbeEnd::kCrashed && !failed->outcome.available());
}

// A fresh folder under the system temporary folder; removed afterwards only when it is still that folder and lies
// outside the repository.
class TempDir {
public:
    TempDir() {
        const std::filesystem::path temp = Canonical(std::filesystem::temp_directory_path());
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path candidate =
            temp / ("cfb-launcher-ui-tests-" + std::to_string(std::random_device{}()) + "-" + std::to_string(stamp));
        const std::filesystem::path source = Canonical(std::filesystem::path(CFB_SOURCE_DIR));
        std::error_code ec;
        if (!temp.empty() && !source.empty() && IsWithin(candidate, temp) && !IsWithin(candidate, source) &&
            !IsWithin(source, candidate) && std::filesystem::create_directory(candidate, ec) && !ec) {
            path = candidate;
        }
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty() && path.filename().string().rfind("cfb-launcher-ui-tests-", 0) == 0 &&
            IsWithin(path, Canonical(std::filesystem::temp_directory_path())) && !std::filesystem::is_symlink(path, ec)) {
            std::filesystem::remove_all(path, ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    std::filesystem::path path;

private:
    static std::filesystem::path Canonical(const std::filesystem::path& path) {
        std::error_code ec;
        const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
        return ec ? std::filesystem::path() : canonical;
    }
    static bool IsWithin(const std::filesystem::path& path, const std::filesystem::path& root) {
        const std::filesystem::path relative = path.lexically_relative(root);
        return !root.empty() && !relative.empty() && *relative.begin() != ".." && relative != ".";
    }
};

void TestProbeMarker() {
    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) {
        return;
    }
    const std::filesystem::path marker = temp.path / kGpuProbeMarker;
    CHECK(ReadProbeMarker(marker) == ProbeMarker::kNone && ReadProbeMarker({}) == ProbeMarker::kNone);
    CancelFlag go{false};
    // "started" while the probe runs; an answer, Vulkan missing included, clears it.
    for (const GpuProbeOutcome& answer : {Found({"A"}), Missing()}) {
        ProbeMarker during = ProbeMarker::kNone;
        ProbeWithMarker(marker, go, [&](const CancelFlag&) {
            during = ReadProbeMarker(marker);
            return answer;
        });
        CHECK(during == ProbeMarker::kStarted && ReadProbeMarker(marker) == ProbeMarker::kNone);
    }
    // Closing the launcher is intentional: no marker, and the next start probes as usual.
    CancelFlag closing{true};
    ProbeWithMarker(marker, closing, [](const CancelFlag& cancel) {
        return cancel ? Unanswered(ProbeEnd::kCancelled) : Found({"A"});
    });
    CHECK(ReadProbeMarker(marker) == ProbeMarker::kNone && !ProbeInterrupted(ReadProbeMarker(marker)));
    // A probe that crashed or hung leaves its reason, and later starts do not probe on their own.
    ProbeWithMarker(marker, go, [](const CancelFlag&) { return Unanswered(ProbeEnd::kCrashed); });
    CHECK(ReadProbeMarker(marker) == ProbeMarker::kCrashed && ProbeInterrupted(ProbeMarker::kCrashed));
    ProbeWithMarker(marker, go, [](const CancelFlag&) { return Unanswered(ProbeEnd::kTimedOut); });
    CHECK(ReadProbeMarker(marker) == ProbeMarker::kTimedOut);
    // A Play check that answers clears it, so a healthy system probes on its own again.
    ProbeWithMarker(marker, go, [](const CancelFlag&) { return Found({"A"}); });
    CHECK(ReadProbeMarker(marker) == ProbeMarker::kNone);
    // A run that stopped during a probe left "started"; the earlier launcher's text counts the same way.
    WriteProbeMarker(marker, "started");
    CHECK(ProbeInterrupted(ReadProbeMarker(marker)));
    std::ofstream(marker, std::ios::trunc) << "graphics card detection started\n";
    CHECK(ReadProbeMarker(marker) == ProbeMarker::kStarted);
    // Anything else is stale: it does not disable probing, and the launcher removes it.
    for (const char* text : {"", "garbage\n", "state=answered\n", "state=cancelled\n"}) {
        std::ofstream(marker, std::ios::trunc) << text;
        CHECK(ReadProbeMarker(marker) == ProbeMarker::kStale && !ProbeInterrupted(ProbeMarker::kStale));
    }
    RemoveProbeMarker(marker);
    CHECK(ReadProbeMarker(marker) == ProbeMarker::kNone);

    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(Between(app, "void PrepareGraphicsCards() {", "void PumpGraphicsProbe("),
                  {"ReadProbeMarker(marker)", "if (last == ProbeMarker::kStale) {", "RemoveProbeMarker(marker);",
                   "SoftwareRecovery(config_)", "DisableAutoProbe(GraphicsCards::AutoProbe::kRecovery);",
                   "ProbeInterrupted(last)", "DisableAutoProbe(GraphicsCards::AutoProbe::kInterrupted);"}));
}

// The launcher draws, presents and shows before anything asks Vulkan; Vulkan is asked by a child process that a worker
// waits for, and the worker is cancelled before the launcher hands over to the game.
void TestStartupProbeWiring() {
    const std::string app = ReadSource("launcher/launcher.cpp");
    const std::string run = Between(app, "bool Run(Outcome& outcome) {", "private:");
    CHECK(InOrder(run, {"options.renderer = RequestedRenderer(config_);", "PrepareGraphicsCards();",
                        "host_.Open(options, content_)", "shown_at_ = ImGui::GetTime();", "host_.WaitForFrame()",
                        "host_.EndFrame(", "PumpGraphicsProbe(++frames_shown_);", "probe_task_.Shutdown()",
                        "ProbeCancelledLine(cards_.generation())", "host_.Close();"}));
    CHECK(!Contains(app, "cfb_gpu_probe") && !Contains(app, "AskVulkan") && !Contains(app, "cfb_check_vulkan"));
    const std::string pump = Between(app, "void PumpGraphicsProbe(int frames_shown) {", "void Recheck() {");
    CHECK(InOrder(pump, {"cards_.FrameShown(frames_shown, now - shown_at_);", "probe_task_.Take()",
                         "cards_.Accept(finished->generation, finished->outcome)", "SelectListedGpu();",
                         "if (probe_task_.running()) {", "cards_.Begin(now)", "ProbeWithMarker(marker, cancel,",
                         "ProbeInChildProcess(id, stop)", "probe_task_.Start(id, probe)", "cards_.Abandon(*run);"}));
    CHECK(Contains(app, "CfbGraphics::ResolveGpu(cards_.names(), settings_.Get(kGraphicsCardKey))"));
    CHECK(Contains(app, "DescribeGraphicsCardRow(cards_, current, ImGui::GetTime())"));
    // The child process: started suspended in a job that ends it with the launcher, killed through the job, never a thread.
    const std::string process = ReadSource("launcher/gpu_probe_process.cpp");
    CHECK(InOrder(process, {"JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE", "CREATE_SUSPENDED | CREATE_NO_WINDOW",
                            "AssignProcessToJobObject(job_, process_)", "ResumeThread(info.hThread);"}));
    CHECK(Contains(process, "void Kill() override { TerminateJobObject(job_, 1); }"));
    CHECK(Contains(process, "return RunProbeProcess(process, cancel);"));
    CHECK(!Contains(process, "TerminateThread") && !Contains(process, ".detach()"));
    const std::string header = ReadSource("launcher/graphics_cards.h");
    CHECK(!Contains(header, "SDL_") && !Contains(header, "#include <SDL") && !Contains(header, "ImGui::") &&
          !Contains(header, "windows.h") && !Contains(header, "vulkan.h") && !Contains(header, ".detach()"));
    // The probe process starts nothing else, and never the launcher or the game.
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, {"setvbuf(stdout, NULL, _IONBF, 0);",
                           "if (argc == 3 && !strcmp(argv[1], CFB_GPU_PROBE_OPTION)) return cfb_gpu_probe_child(argv[2]);",
                           "--prepare-image", "runtime_memory_reserve();", "cfb_launcher_run(&launcher)"}));
    const std::string shim = ReadSource("gpu/shim/cfb_gpu_list.cpp");
    CHECK(InOrder(Between(shim, "extern \"C\" int cfb_gpu_probe_child(", "\n}\n"),
                  {"SEM_NOGPFAULTERRORBOX", "ProbeVulkan()", "FormatAnswer(answer)", "std::filesystem::rename(part, file, ec);"}));
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(!Contains(host, "ulkan") && !Contains(host, "cfb_gpu") && !Contains(host, "cfbgpu"));
    CHECK(InOrder(app, {"if (!app.Run(outcome)) {", "return ready ? PlayOrExplain(*config, settings) : CFB_LAUNCHER_QUIT;",
                        "if (app.game_process_started()) {", "return CFB_LAUNCHER_GAME_STARTED;"}));
    CHECK(Contains(app, "extern \"C\" int cfb_launcher_renderer_known(const char* value) {"));
}

// ---- Sidebar scrolling and icons, on real Dear ImGui and TRG's launcher with the production page list ----

constexpr int kPages = int(std::size(kPageOrder));

void TestSidebarScrollRange() {
    using namespace trg::layout;
    const float row = SidebarRowFor(kPages, 1000.0f);
    CHECK(row == kSidebarRow);
    CHECK(SidebarRowTop(0, row) == kSidebarPadding && SidebarRowTop(3, row) == kSidebarPadding + 3 * (row + kSidebarGap));
    CHECK(SidebarHeight(kPages, row) == SidebarRowTop(kPages - 1, row) + row + kSidebarPadding);
    // Rows shrink before the list scrolls, never below their minimum.
    const float tight = SidebarRowFor(kPages, SidebarHeight(kPages, kSidebarRowMin) + 10.0f);
    CHECK(tight >= kSidebarRowMin && tight < kSidebarRow);
    CHECK(SidebarRowFor(kPages, 50.0f) == kSidebarRowMin);
    CHECK(SidebarScrollMax(kPages, row, 1000.0f) == 0.0f);
    CHECK(SidebarScrollMax(kPages, kSidebarRowMin, 150.0f) == SidebarHeight(kPages, kSidebarRowMin) - 150.0f);
    CHECK(SidebarRowWidth(200.0f, 0.0f) == 200.0f - 2 * kSidebarPadding && SidebarRowWidth(200.0f, 22.5f) == 200.0f - kSidebarPadding - 22.5f);
    const float view = 150.0f;
    for (int page = 0; page < kPages; ++page) {
        for (const float from : {0.0f, 40.0f, SidebarScrollMax(kPages, kSidebarRowMin, view)}) {
            const float scroll = SidebarScrollToShow(page, kPages, kSidebarRowMin, view, from);
            CHECK(scroll >= 0.0f && scroll <= SidebarScrollMax(kPages, kSidebarRowMin, view));
            CHECK(SidebarRowTop(page, kSidebarRowMin) - kSidebarPadding >= scroll - 0.01f &&
                  SidebarRowTop(page, kSidebarRowMin) + kSidebarRowMin + kSidebarPadding <= scroll + view + 0.01f);
        }
    }
    // A row already in view keeps the scroll as it is; a list that fits is never scrolled.
    CHECK(SidebarScrollToShow(1, kPages, kSidebarRowMin, view, 20.0f) == 20.0f);
    CHECK(SidebarScrollToShow(kPages - 1, kPages, row, 1000.0f, 30.0f) == 0.0f);
}

struct Box {
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    bool empty() const { return x0 > x1; }
};

// The bounds of the vertices of one colour drawn between two heights.
Box ColorBox(const ImDrawList* list, ImU32 color, float top, float bottom) {
    Box box;
    for (const ImDrawVert& v : list->VtxBuffer) {
        if (v.col == color && v.pos.y >= top && v.pos.y <= bottom) {
            box.x0 = std::min(box.x0, v.pos.x);
            box.y0 = std::min(box.y0, v.pos.y);
            box.x1 = std::max(box.x1, v.pos.x);
            box.y1 = std::max(box.y1, v.pos.y);
        }
    }
    return box;
}

// The bounds of what one texture draws in a list.
Box TextureBox(const ImDrawList* list, ImTextureID texture) {
    Box box;
    for (const ImDrawCmd& cmd : list->CmdBuffer) {
        if (cmd.TexRef.GetTexID() != texture) {
            continue;
        }
        for (unsigned i = 0; i < cmd.ElemCount; ++i) {
            const ImDrawVert& v = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i]];
            box.x0 = std::min(box.x0, v.pos.x);
            box.y0 = std::min(box.y0, v.pos.y);
            box.x1 = std::max(box.x1, v.pos.x);
            box.y1 = std::max(box.y1, v.pos.y);
        }
    }
    return box;
}

ImTextureID FakeIcon(int page) { return ImTextureID(0x1000 + page); }

class HeadlessSidebar {
public:
    HeadlessSidebar(float scale, float width, float height) : scale_(scale) {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        fonts_.regular = io.Fonts->AddFontDefault();
        fonts_.size = 13.0f;
        Resize(width, height);
        trg::LauncherConfig config;
        config.settings = &settings_;
        config.fonts = fonts_;
        config.save_on_play = false;
        config.theme = trg::Theme::Midnight();
        for (int i = 0; i < kPages; ++i) {
            const PageId id = kPageOrder[i];
            const std::string page = PageName(id);
            config.pages.push_back({page, "", [this, page](trg::Ui& ui) { Page(ui, page); },
                                    id == PageId::kPlay ? std::function<bool()>([] { return true; }) : nullptr, nullptr});
            config.pages.back().icon = [this, i](int pixels) {
                icon_pixels_.push_back(pixels);
                return FakeIcon(i);
            };
        }
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
    }
    ~HeadlessSidebar() {
        launcher_.reset();
        ImGui::DestroyContext(context_);
    }
    HeadlessSidebar(const HeadlessSidebar&) = delete;
    HeadlessSidebar& operator=(const HeadlessSidebar&) = delete;

    void Resize(float width, float height) { ImGui::GetIO().DisplaySize = ImVec2(width * scale_, height * scale_); }

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            ImGuiIO& io = ImGui::GetIO();
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::GetStyle().FontScaleDpi = scale_;
            ImGui::NewFrame();
            // TRG's own scale: Dear ImGui rounds the scaled font size.
            ImGui::PushFont(fonts_.regular, fonts_.size);
            s_ = ImGui::GetFontSize() / fonts_.size;
            ImGui::PopFont();
            launcher_->Frame();
            ImGui::Render();
        }
    }
    void Key(ImGuiKey key) {
        ImGui::GetIO().AddKeyEvent(key, true);
        Frames();
        ImGui::GetIO().AddKeyEvent(key, false);
        Frames(2);
    }
    void Click(ImVec2 at) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames(2);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
    }
    void Wheel(ImVec2 at, float steps) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames(2);
        ImGui::GetIO().AddMouseWheelEvent(0.0f, steps);
        Frames(2);
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        Frames();
    }

    static ImGuiWindow* Window(const char* part) {
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (std::strstr(window->Name, part) && window->Active) {
                return window;
            }
        }
        return nullptr;
    }
    ImGuiWindow* sidebar() const { return Window("##sidebar"); }
    ImGuiWindow* body() const { return Window("##page_body"); }
    float s() const { return s_; }
    int page() const { return launcher_->page(); }
    void GoTo(int page) { launcher_->GoToPage(page); }
    const std::vector<int>& icon_pixels() const { return icon_pixels_; }

    float RowHeight() const { return trg::layout::SidebarRowFor(kPages, sidebar()->Size.y / s_); }
    // Screen rectangle of a row as the layout places it, at the current scroll.
    ImRect Row(int index) const {
        const ImGuiWindow* w = sidebar();
        const float row = RowHeight();
        const float top = w->Pos.y + trg::layout::SidebarRowTop(index, row) * s_ - w->Scroll.y;
        const float scrollbar = w->ScrollbarY ? ImGui::GetWindowScrollbarRect(const_cast<ImGuiWindow*>(w), ImGuiAxis_Y).GetWidth() : 0.0f;
        const float width = trg::layout::SidebarRowWidth(w->Size.x / s_, scrollbar / s_) * s_;
        const float left = w->Pos.x + trg::layout::kSidebarPadding * s_;
        return ImRect(left, top, left + width, top + row * s_);
    }
    bool RowVisible(int index) const {
        const ImRect row = Row(index);
        const ImRect inner = sidebar()->InnerRect;
        return row.Min.y >= inner.Min.y - 1.0f && row.Max.y <= inner.Max.y + 1.0f;
    }

private:
    void Page(trg::Ui& ui, const std::string& name) {
        ui.Info("Page", name.c_str());
        ImGui::Dummy(ImVec2(10.0f, 3000.0f * scale_));  // a long page that scrolls on its own
        ui.EndRows();
    }

    float scale_;
    float s_ = 1.0f;
    ImGuiContext* context_ = nullptr;
    trg::Fonts fonts_;
    MemorySettings settings_;
    std::unique_ptr<trg::Launcher> launcher_;
    std::vector<int> icon_pixels_;
};

// Each row's icon at the sidebar's icon size, inside its row and before its label, in every state.
void CheckRowIcons(HeadlessSidebar& ui, const trg::Theme& theme) {
    ImGuiWindow* sidebar = ui.sidebar();
    const ImRect inner = sidebar->InnerRect;
    for (int row = 0; row < kPages; ++row) {
        if (!ui.RowVisible(row)) {
            continue;
        }
        const ImRect rect = ui.Row(row);
        const Box icon = TextureBox(sidebar->DrawList, FakeIcon(row));
        CHECK(!icon.empty());
        if (icon.empty()) {
            continue;
        }
        const float size = trg::layout::kSidebarIcon * ui.s();
        CHECK(std::fabs((icon.x1 - icon.x0) - size) <= 1.0f && std::fabs((icon.y1 - icon.y0) - size) <= 1.0f);
        CHECK(icon.x0 >= rect.Min.x && icon.y0 >= rect.Min.y - 0.5f && icon.y1 <= rect.Max.y + 0.5f);
        CHECK(icon.y0 >= inner.Min.y - 0.5f || icon.y1 <= inner.Max.y + 0.5f);
        // A selected row tints its icon with its label's colour, so the label is what lies right of the icon.
        const ImU32 text = ImGui::ColorConvertFloat4ToU32(ui.page() == row ? theme.on_action : theme.text);
        const Box label = ColorBox(sidebar->DrawList, text, rect.Min.y, rect.Max.y);
        CHECK(!label.empty() && label.x1 > icon.x1 && label.x1 <= rect.Max.x);
        if (ui.page() != row) {
            CHECK(label.x0 >= icon.x1);
        }
    }
}

void TestSidebarFrames() {
    for (const float scale : {1.0f, 1.25f, 1.5f, 2.25f}) {
        // Every page fits: no scrollbar, never scrolled, full rows with icons.
        {
            HeadlessSidebar tall(scale, 1280.0f, 720.0f);
            tall.Frames(3);
            CHECK(tall.sidebar() && tall.sidebar()->ScrollMax.y == 0.0f && !tall.sidebar()->ScrollbarY);
            CHECK(tall.RowHeight() == trg::layout::kSidebarRow);
            tall.GoTo(kPages - 1);
            tall.Frames(3);
            CHECK(tall.sidebar()->Scroll.y == 0.0f && tall.RowVisible(kPages - 1));
            CheckRowIcons(tall, trg::Theme::Midnight());
            // Icons are asked for at whole pixels of the scaled icon box, the same size for every page.
            const int expected = int(trg::layout::kSidebarIcon * tall.s() + 0.5f);
            CHECK(!tall.icon_pixels().empty());
            CHECK(std::all_of(tall.icon_pixels().begin(), tall.icon_pixels().end(), [&](int p) { return p == expected; }));
        }

        // A short window (a restricted work area at this scale): rows shrink to their minimum, then only the list scrolls.
        HeadlessSidebar ui(scale, 900.0f, 300.0f);
        ui.Frames(3);
        ImGuiWindow* sidebar = ui.sidebar();
        CHECK(sidebar && ui.body());
        if (!sidebar || !ui.body()) {
            continue;
        }
        const float s = ui.s();
        CHECK(s >= scale * 0.95f && s <= scale * 1.05f);
        const float view = sidebar->Size.y / s;
        CHECK(ui.RowHeight() == trg::layout::kSidebarRowMin);
        CHECK(sidebar->ScrollMax.y > 0.0f && sidebar->ScrollbarY);
        CHECK(std::fabs(sidebar->ScrollMax.y - trg::layout::SidebarScrollMax(kPages, ui.RowHeight(), view) * s) <= 1.5f);
        CHECK(sidebar->Scroll.y == 0.0f && ui.RowVisible(0));

        // Clipping and spacing: rows end before the scrollbar, the attention dot sits inside its row after the label,
        // icons stay in their rows, and nothing is drawn outside the sidebar.
        const trg::Theme theme = trg::Theme::Midnight();
        ui.GoTo(1);
        ui.Frames(3);
        const ImRect scrollbar = ImGui::GetWindowScrollbarRect(sidebar, ImGuiAxis_Y);
        for (int row = 0; row < kPages; ++row) {
            CHECK(ui.Row(row).Max.x <= scrollbar.Min.x + 0.5f);
            CHECK(ui.Row(row).Min.x >= sidebar->Pos.x);
        }
        const ImRect play = ui.Row(0);
        const Box badge = ColorBox(sidebar->DrawList, ImGui::ColorConvertFloat4ToU32(theme.warn_dot), play.Min.y, play.Max.y);
        const Box label = ColorBox(sidebar->DrawList, ImGui::ColorConvertFloat4ToU32(theme.text), play.Min.y, play.Max.y);
        const Box selected = ColorBox(sidebar->DrawList, ImGui::ColorConvertFloat4ToU32(theme.action), ui.Row(1).Min.y - 1.0f,
                                      ui.Row(1).Max.y + 1.0f);
        CHECK(!badge.empty() && !label.empty() && !selected.empty());
        CHECK(badge.x0 >= play.Min.x && badge.x1 <= play.Max.x && badge.y0 >= play.Min.y && badge.y1 <= play.Max.y);
        CHECK(label.x1 < badge.x0 && label.x0 >= play.Min.x);
        // The action edge's antialiasing fringe may reach just past the row: half a line and one pixel at most.
        const float fringe = trg::layout::LineThickness(s) * 0.5f + 1.0f;
        CHECK(selected.x1 <= scrollbar.Min.x + fringe && selected.x0 >= ui.Row(1).Min.x - fringe);
        CheckRowIcons(ui, theme);
        for (const ImDrawCmd& cmd : sidebar->DrawList->CmdBuffer) {
            CHECK(cmd.ClipRect.x >= sidebar->Pos.x - 0.5f && cmd.ClipRect.y >= sidebar->Pos.y - 0.5f &&
                  cmd.ClipRect.z <= sidebar->Pos.x + sidebar->Size.x + 0.5f &&
                  cmd.ClipRect.w <= sidebar->Pos.y + sidebar->Size.y + 0.5f);
        }

        // The current page is brought into view when it changes.
        const int last = kPages - 1;
        ui.GoTo(last);
        ui.Frames(3);
        CHECK(ui.page() == last && ui.RowVisible(last) && sidebar->Scroll.y > 0.0f);

        // The wheel over the sidebar scrolls only the sidebar; the scroll then stays where it was left.
        const float body_scroll = ui.body()->Scroll.y;
        ui.Wheel(ImVec2(sidebar->Pos.x + sidebar->Size.x * 0.5f, sidebar->Pos.y + sidebar->Size.y * 0.5f), 5.0f);
        CHECK(sidebar->Scroll.y == 0.0f && ui.body()->Scroll.y == body_scroll);
        ui.Frames(10);
        CHECK(sidebar->Scroll.y == 0.0f && !ui.RowVisible(last) && ui.page() == last);
        // The wheel over the page scrolls only the page.
        ImGuiWindow* body = ui.body();
        ui.Wheel(ImVec2(body->Pos.x + body->Size.x * 0.5f, body->Pos.y + body->Size.y * 0.5f), -3.0f);
        CHECK(body->Scroll.y > body_scroll && sidebar->Scroll.y == 0.0f);

        // A resize brings the current page back into view.
        ui.Resize(900.0f, 290.0f);
        ui.Frames(3);
        CHECK(ui.RowVisible(last));
        ui.Resize(900.0f, 300.0f);
        ui.Frames(3);

        // A click on a scrolled row opens its page.
        ui.Wheel(ImVec2(sidebar->Pos.x + sidebar->Size.x * 0.5f, sidebar->Pos.y + sidebar->Size.y * 0.5f), -10.0f);
        CHECK(sidebar->Scroll.y == sidebar->ScrollMax.y);
        ui.Click(ui.Row(last - 1).GetCenter());
        CHECK(ui.page() == last - 1);

        // Keyboard: from a clicked row the arrows walk the list, keeping the focused row in view; Space opens it.
        ui.Wheel(ImVec2(sidebar->Pos.x + 4.0f, sidebar->Pos.y + 4.0f), 10.0f);
        ui.Click(ui.Row(0).GetCenter());
        CHECK(ui.page() == 0 && sidebar->Scroll.y == 0.0f);
        for (int i = 0; i < last; ++i) {
            ui.Key(ImGuiKey_DownArrow);
        }
        CHECK(ui.RowVisible(last) && ui.page() == 0);
        ui.Key(ImGuiKey_Space);
        CHECK(ui.page() == last && ui.RowVisible(last));
        ui.Key(ImGuiKey_UpArrow);
        ui.Key(ImGuiKey_Space);
        CHECK(ui.page() == last - 1 && ui.RowVisible(last - 1));

        // Tab moves through the rows in order.
        ui.Wheel(ImVec2(sidebar->Pos.x + 4.0f, sidebar->Pos.y + 4.0f), 10.0f);
        ui.Click(ui.Row(0).GetCenter());
        CHECK(ui.page() == 0);
        // After a click the first Tab shows the keyboard focus on the clicked row; the next one moves on.
        ui.Key(ImGuiKey_Tab);
        CHECK(ui.page() == 0);
        ui.Key(ImGuiKey_Tab);
        ui.Key(ImGuiKey_Space);
        CHECK(ui.page() == 1 && ui.RowVisible(1));

        // Controller: the D-pad walks the rows and A opens one, the row kept in view.
        ui.Wheel(ImVec2(sidebar->Pos.x + 4.0f, sidebar->Pos.y + 4.0f), 10.0f);
        ui.Click(ui.Row(0).GetCenter());
        CHECK(ui.page() == 0);
        for (int i = 0; i < last; ++i) {
            ui.Key(ImGuiKey_GamepadDpadDown);
        }
        ui.Key(ImGuiKey_GamepadFaceDown);
        CHECK(ui.page() == last && ui.RowVisible(last));
        ui.Key(ImGuiKey_GamepadDpadUp);
        ui.Key(ImGuiKey_GamepadFaceDown);
        CHECK(ui.page() == last - 1 && ui.RowVisible(last - 1));

        // The smallest window the launcher allows keeps a usable list.
        ui.Resize(360.0f, 220.0f);
        ui.GoTo(last);
        ui.Frames(3);
        CHECK(ui.sidebar()->InnerRect.GetHeight() > 0.0f && ui.RowVisible(last));
    }
}

// ---- Page icons, the gradient header, text encoding and the application icon ----

void TestPageIcons() {
    // Every page has one icon; every embedded SVG belongs to a page.
    std::vector<std::string> used;
    for (const PageId page : kPageOrder) {
        const PageIconAsset* asset = FindPageIcon(page);
        CHECK(asset != nullptr);
        if (!asset) {
            continue;
        }
        CHECK(std::find(used.begin(), used.end(), asset->file) == used.end());
        used.emplace_back(asset->file);
        CHECK(asset->optical_scale > 0.5f && asset->optical_scale <= 1.0f);
    }
    CHECK(PageIconAssets().size() == std::size(kPageOrder));
    int embedded = 0;
    for (const EmbeddedFile* file = kPageIconFiles; file->name; ++file, ++embedded) {
        CHECK(std::find(used.begin(), used.end(), file->name) != used.end());
        CHECK(file->size > 0 && std::filesystem::exists(std::filesystem::path(CFB_SOURCE_DIR) / "assets/launcher/icons" / file->name));
    }
    CHECK(embedded == int(used.size()));
    // Attribution travels with the icons.
    const std::string sources = ReadSource("assets/launcher/icons/SOURCES.md");
    for (const std::string& file : used) {
        CHECK(Contains(sources, "`" + file + "`"));
    }

    // At the sidebar's sizes for 100, 150 and 225 percent: white, square, the artwork centred and inside the box.
    for (const int pixels : {21, 32, 47}) {
        for (const PageId page : kPageOrder) {
            const std::vector<uint8_t> rgba = RenderPageIcon(page, pixels);
            CHECK(rgba.size() == size_t(pixels) * size_t(pixels) * 4);
            if (rgba.size() != size_t(pixels) * size_t(pixels) * 4) {
                continue;
            }
            int covered = 0, min_x = pixels, max_x = -1, min_y = pixels, max_y = -1;
            bool white = true;
            for (int y = 0; y < pixels; ++y) {
                for (int x = 0; x < pixels; ++x) {
                    const uint8_t* p = &rgba[(size_t(y) * size_t(pixels) + size_t(x)) * 4];
                    white = white && p[0] == 255 && p[1] == 255 && p[2] == 255;
                    if (p[3] > 32) {
                        ++covered;
                        min_x = std::min(min_x, x), max_x = std::max(max_x, x);
                        min_y = std::min(min_y, y), max_y = std::max(max_y, y);
                    }
                }
            }
            CHECK(white && covered > pixels * pixels / 20 && covered < pixels * pixels);
            CHECK(std::abs((min_x + max_x) - (pixels - 1)) <= 2 && std::abs((min_y + max_y) - (pixels - 1)) <= 2);
        }
    }
    // Bad input draws nothing instead of failing later.
    const uint8_t bogus[] = "<svg";
    CHECK(RasterizeIcon(nullptr, 0, 0.9f, 21).empty() && RasterizeIcon(bogus, sizeof(bogus), 0.9f, 21).empty());
    CHECK(RenderPageIcon(PageId::kPlay, 0).empty() && RenderPageIcon(PageId::kPlay, 2048).empty());
}

// The middle dot as the launcher sources spell it: the escape text, not its bytes.
std::string DotEscape() {
    const std::string backslash(1, char(92));
    return backslash + "xC2" + backslash + "xB7";
}

// The header art as the program draws it: shaded and cropped without stretching, never needed to start.
void TestHeaderArtImage() {
    // The crop keeps the target's shape and is centred on the focus, inside the picture.
    const HeaderArtCrop wide = CoverHeaderArt(2172, 724, 1200, 150, 0.46f);
    CHECK(wide.x == 0 && wide.width == 2172 && wide.height == 272 && wide.y + wide.height <= 724 && wide.y >= 0);
    CHECK(std::abs((wide.y + wide.height / 2) - int(0.46f * 724)) <= 1);
    const HeaderArtCrop tall = CoverHeaderArt(2172, 724, 300, 300, 0.5f);
    CHECK(tall.height == 724 && tall.width == 724 && tall.x == (2172 - 724) / 2 && tall.y == 0);
    CHECK(CoverHeaderArt(2172, 724, 1200, 150, 0.0f).y == 0 && CoverHeaderArt(2172, 724, 1200, 150, 1.0f).y == 724 - 272);
    CHECK(CoverHeaderArt(0, 724, 10, 10, 0.5f).width == 0 && CoverHeaderArt(10, 10, 0, 10, 0.5f).width == 0);

    // The art is faint under the title, full on the right, and never brighter than the picture.
    const float left = HeaderArtOpacity(0.05f, 0.4f), middle = HeaderArtOpacity(0.5f, 0.4f), right = HeaderArtOpacity(0.95f, 0.4f);
    CHECK(left <= 0.35f && left < middle && middle < right && right <= 1.0f && right > 0.8f);
    CHECK(HeaderArtOpacity(0.9f, 1.0f) < HeaderArtOpacity(0.9f, 0.0f));
    for (float x = 0.0f; x <= 1.0f; x += 0.05f) {
        for (float y = 0.0f; y <= 1.0f; y += 0.1f) {
            CHECK(HeaderArtOpacity(x, y) >= 0.0f && HeaderArtOpacity(x, y) <= 1.0f);
        }
    }

    // Scaling a crop averages only the crop's pixels: left half red, right half blue, cropped to the right half.
    std::vector<uint8_t> halves(8 * 4 * 4);
    for (size_t i = 0; i < halves.size(); i += 4) {
        const bool blue = (i / 4) % 8 >= 4;
        halves[i] = blue ? 0 : 255;
        halves[i + 2] = blue ? 255 : 0;
        halves[i + 3] = 255;
    }
    const std::vector<uint8_t> right_half = ScaleArtRgba(halves.data(), 8, 4, {4, 0, 4, 4}, 2, 2);
    CHECK(right_half.size() == 2 * 2 * 4);
    for (size_t i = 0; i + 3 < right_half.size(); i += 4) {
        CHECK(right_half[i] == 0 && right_half[i + 2] == 255 && right_half[i + 3] == 255);
    }
    CHECK(ScaleArtRgba(halves.data(), 8, 4, {0, 0, 4, 4}, 8, 4).size() == 8 * 4 * 4);
    CHECK(ScaleArtRgba(nullptr, 8, 4, {0, 0, 4, 4}, 2, 2).empty() && ScaleArtRgba(halves.data(), 8, 4, {6, 0, 4, 4}, 2, 2).empty());
    CHECK(ScaleArtRgba(halves.data(), 8, 4, {0, 0, 4, 4}, 0, 2).empty() && ScaleArtRgba(halves.data(), 8, 4, {0, 0, 0, 4}, 2, 2).empty());

    // Strips cover the header exactly, none wider than the software renderer's limit.
    for (const float width : {1.0f, 127.0f, 128.0f, 129.0f, 1250.0f}) {
        const std::vector<HeaderArtStrip> strips = SplitHeaderArt({0.0f, 0.0f, width, 100.0f});
        CHECK(!strips.empty() && strips.front().min_x == 0.0f && strips.front().min_u == 0.0f);
        CHECK(strips.back().max_x == width && strips.back().max_u == 1.0f);
        for (size_t i = 0; i < strips.size(); ++i) {
            CHECK(strips[i].max_x - strips[i].min_x <= float(kHeaderArtStripWidth) && strips[i].max_x > strips[i].min_x);
            if (i > 0) CHECK(strips[i].min_x == strips[i - 1].max_x && strips[i].min_u == strips[i - 1].max_u);
        }
    }

    // The shipped picture: a PNG of the size the crop is made for, built into every size the header takes at 100 to 225 percent.
    const std::filesystem::path file = std::filesystem::path(CFB_SOURCE_DIR) / "assets" / "launcher" / "header-art.png";
    std::ifstream in(file, std::ios::binary);
    const std::string png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(png.size() > 24 && png.compare(0, 4, "\x89PNG") == 0);
    const auto be32 = [&](size_t at) {
        return (uint32_t(uint8_t(png[at])) << 24) | (uint32_t(uint8_t(png[at + 1])) << 16) | (uint32_t(uint8_t(png[at + 2])) << 8) |
               uint32_t(uint8_t(png[at + 3]));
    };
    CHECK(png.size() > 24 && be32(16) == 2172 && be32(20) == 724);
    const std::vector<uint8_t> flat(2172 * 724 * 4, 200);
    for (const int scale : {100, 150, 225}) {
        const int width = 1000 * scale / 100, height = 150 * scale / 100;
        const std::vector<uint8_t> art = BuildHeaderArt(flat.data(), 2172, 724, width, height);
        CHECK(art.size() == size_t(width) * size_t(height) * 4);
        if (art.size() != size_t(width) * size_t(height) * 4) continue;
        const auto alpha = [&](int x, int y) { return art[(size_t(y) * size_t(width) + size_t(x)) * 4 + 3]; };
        CHECK(alpha(width / 20, height / 2) < alpha(width * 19 / 20, height / 2));
        CHECK(alpha(width * 19 / 20, height - 1) < alpha(width * 19 / 20, 0));
        CHECK(art[0] < 200 && art[0] > 100);
    }
    CHECK(BuildHeaderArt(nullptr, 2172, 724, 100, 100).empty() && BuildHeaderArt(flat.data(), 2172, 724, 0, 100).empty());
}

// The header is the launcher's gradient with the header art over it, in strips, and the title, version and author on top.
void TestGradientHeader() {
    TestHeaderArtImage();
    const std::string app = ReadSource("launcher/launcher.cpp");
    const std::string header = Between(app, "trg::HeaderPainter LauncherHeader(", "__attribute__((format(printf");
    CHECK(InOrder(header, {"trg::headers::Gradient(", "gradient(c);", "SplitHeaderArt(rect)", "c.draw->AddImage("}));
    CHECK(Contains(header, "if (texture == ImTextureID{}) {") && !Contains(header, "std::async"));
    CHECK(Contains(app, "LauncherHeader([this](int width, int height) { return HeaderArtTexture(width, height); });") &&
          !Contains(app, "branding.icon"));
    // The picture is read beside the executable, made at the header's size once per size, replaced rather than piled up, and
    // goes with its renderer attempt; without it the gradient stays.
    CHECK(Contains(app, "LoadLauncherImage(\"header-art.png\", header_art_image_);"));
    CHECK(InOrder(Between(app, "ImTextureID HeaderArtTexture(int width, int height) {", "ImTextureID PageIconTexture("),
                  {"header_art_image_.rgba.empty()", "if (width != header_art_width_ || height != header_art_height_) {",
                   "host_.DestroyTexture(header_art_);", "BuildHeaderArt(", "host_.CreateTexture("}));
    CHECK(InOrder(Between(app, "void UnloadContent() {", "ImTextureID HeaderArtTexture("),
                  {"launcher_.reset();", "sponsor_icon_ = {};", "header_art_ = {};", "header_art_image_ = {};"}));
    const std::string port = "{\"PC PORT   " + DotEscape() + "   \", \"\"},";
    const std::string version = "{\"v\" CFB_PORT_VERSION \"   " + DotEscape() + "   \", \"\"},";
    CHECK(InOrder(app, {"c.branding.title = \"CATHERINE: FULL BODY\";", port.c_str(), version.c_str(),
                        "{\"BY SAULOB\", kAuthorUrl},"}));
    // No game artwork is read for the header, and the program's own picture is built, shipped and checked with the images.
    for (const char* source : {"launcher/launcher.cpp", "launcher/launcher_pages.cpp", "launcher/host.cpp", "CMakeLists.txt",
                               "launcher/CMakeLists.txt", "launcher/header_art.cpp"}) {
        const std::string text = ReadSource(source);
        for (const char* art : {"pic0.png", "pic1.png", "icon0.png", "std::async"}) {
            CHECK(!Contains(text, art));
        }
    }
    CHECK(Contains(ReadSource("CMakeLists.txt"), "foreach(asset header-art.png sponsor-heart.png)"));
    CHECK(Contains(ReadSource("launcher/CMakeLists.txt"), "game_profile.cpp header_art.cpp incident_report.cpp"));
    CHECK(Contains(ReadSource("tools/package.ps1"), "foreach ($file in @('header-art.png', 'sponsor-heart.png'))"));
    CHECK(Contains(ReadSource("tools/check-release-folder.ps1"),
                   "$AssetFiles = @('assets\\launcher\\header-art.png', 'assets\\launcher\\sponsor-heart.png')"));

    // Icons are made once per page and size, and every cache goes with its renderer attempt.
    CHECK(InOrder(Between(app, "ImTextureID PageIconTexture(PageId page, int pixels) {", "Outcome Frame() {"),
                  {"page_icons_.try_emplace({page, pixels});", "if (is_new) {", "RenderPageIcon(page, pixels);"}));
    CHECK(InOrder(Between(app, "void UnloadContent() {", "ImTextureID PageIconTexture("),
                  {"launcher_.reset();", "sponsor_icon_ = {};", "page_icons_.clear();", "fonts_ = {};"}));
    CHECK(Contains(app, "c.pages.back().icon = [this, page](int pixels) { return PageIconTexture(page, pixels); };"));
}

// Code points of a UTF-8 text; empty when it is not valid UTF-8.
std::optional<std::u32string> DecodeUtf8(const std::string& text) {
    std::u32string out;
    for (size_t i = 0; i < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        const int length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;
        if (!length || i + size_t(length) > text.size()) return std::nullopt;
        char32_t code = length == 1 ? lead : lead & (0x7F >> length);
        for (int k = 1; k < length; ++k) {
            const unsigned char next = static_cast<unsigned char>(text[i + size_t(k)]);
            if ((next & 0xC0) != 0x80) return std::nullopt;
            code = (code << 6) | (next & 0x3F);
        }
        out.push_back(code);
        i += size_t(length);
    }
    return out;
}

// UTF-8 read as Latin-1 and written out again: U+00C2 or U+00C3 followed by another character from U+0080 to U+00BF.
bool HasMojibake(const std::u32string& text) {
    for (size_t i = 0; i + 1 < text.size(); ++i) {
        if ((text[i] == 0xC2 || text[i] == 0xC3) && text[i + 1] >= 0x80 && text[i + 1] <= 0xBF) return true;
    }
    return false;
}

void TestUtf8Text() {
    // The Play title: the middle dot U+00B7 as its two UTF-8 bytes, with nothing before them.
    const std::string title = JoinWithDot("Ready to play", "CUSA14836 1.00 USA");
    CHECK(title == "Ready to play \xC2\xB7 CUSA14836 1.00 USA");
    const std::optional<std::u32string> decoded = DecodeUtf8(title);
    CHECK(decoded && decoded->find(char32_t(0xB7)) == 14 && decoded->find(char32_t(0xC2)) == std::u32string::npos);
    CHECK(DecodeUtf8("Ready to play \xC3\x82\xC2\xB7 x") && HasMojibake(*DecodeUtf8("Ready to play \xC3\x82\xC2\xB7 x")));
    CHECK(!HasMojibake(*DecodeUtf8("1920 \xC3\x97 1080")) && !DecodeUtf8("\xC2"));
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(Contains(app, "JoinWithDot(Tr(StatusTitle(files_)), build_->label)"));
    CHECK(Contains(app, "\"SDL %d.%d.%d  " + DotEscape() + "  Dear ImGui %s  " + DotEscape() + "  TRG Launcher %s\""));

    // Every launcher, runtime and documentation text is valid UTF-8 without double-encoded characters.
    const std::filesystem::path root(CFB_SOURCE_DIR);
    int scanned = 0;
    for (const char* folder : {"launcher", "src", "tests", "tools", "docs", "assets/launcher", "gpu/patches/trg-launcher",
                               "gpu/shim"}) {
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(root / folder, ec)) {
            const std::string ext = entry.path().extension().string();
            if (!entry.is_regular_file() || (ext != ".cpp" && ext != ".h" && ext != ".c" && ext != ".inc" && ext != ".ps1" &&
                                              ext != ".md" && ext != ".patch" && ext != ".py")) {
                continue;
            }
            std::ifstream in(entry.path(), std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(in)), {});
            const std::optional<std::u32string> code = DecodeUtf8(text);
            const bool clean = code && !HasMojibake(*code);
            CHECK(clean);
            if (!clean) std::printf("  not clean UTF-8: %s\n", entry.path().string().c_str());
            ++scanned;
        }
    }
    for (const char* file : {"README.md", "CMakeLists.txt"}) {
        const std::optional<std::u32string> code = DecodeUtf8(ReadSource(file));
        CHECK(code && !HasMojibake(*code));
    }
    CHECK(scanned > 100);
}

uint16_t Le16(const std::string& s, size_t at) { return uint16_t(uint8_t(s[at]) | uint8_t(s[at + 1]) << 8); }
uint32_t Le32(const std::string& s, size_t at) { return uint32_t(Le16(s, at)) | uint32_t(Le16(s, at + 2)) << 16; }

void TestApplicationIcon() {
    // The executable's first icon: Explorer, the taskbar and SDL's windows (launcher and game) all take it.
    const std::string rc = ReadSource("src/catherine_full_body.rc");
    CHECK(InOrder(rc, {"1 ICON \"../packaging/icons/app-icon.ico\"", "CREATEPROCESS_MANIFEST_RESOURCE_ID"}));
    CHECK(Contains(ReadSource("CMakeLists.txt"), "${CMAKE_SOURCE_DIR}/packaging/icons/app-icon.ico;"));
    const std::string ico = ReadSource("packaging/icons/app-icon.ico");
    CHECK(ico.size() > 6 && Le16(ico, 0) == 0 && Le16(ico, 2) == 1);
    const int frames = ico.size() > 6 ? Le16(ico, 4) : 0;
    CHECK(frames == 7);
    const int sizes[] = {16, 24, 32, 48, 64, 128, 256};
    for (int i = 0; i < frames && i < 7; ++i) {
        const size_t entry = 6 + size_t(i) * 16;
        const int width = uint8_t(ico[entry]) ? uint8_t(ico[entry]) : 256;
        const uint32_t length = Le32(ico, entry + 8), offset = Le32(ico, entry + 12);
        CHECK(width == sizes[i] && Le16(ico, entry + 6) == 32 && offset + length <= ico.size());
    }
    // The SVG is the source of truth and uses the launcher's accent and action edge.
    const std::string svg = ReadSource("packaging/icons/app-icon.svg");
    CHECK(Contains(svg, "fill:#D12A78;") && Contains(svg, "fill:#5C0F37;"));
    CHECK(Contains(ReadSource("launcher/launcher_theme.h"), "kActionEdge = 0x5C0F37;"));
    CHECK(Contains(ReadSource("src/cfb_accent.h"), "kAccentRed = 209;"));
}

// ---- The Display, Graphics and Controls rows on real Dear ImGui and TRG, with the production settings file ----

class HeadlessPages {
public:
    HeadlessPages(float scale, const std::filesystem::path& file) : scale_(scale), settings_(file) {
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.DisplaySize = ImVec2(1280.0f * scale, 720.0f * scale);
        fonts_.regular = io.Fonts->AddFontDefault();
        fonts_.size = 13.0f;
        trg::LauncherConfig config;
        config.settings = &settings_;
        config.fonts = fonts_;
        config.save_on_play = false;
        config.pages.push_back({"Display", "", [](trg::Ui& ui) { PresentationRows(ui); }, nullptr, nullptr});
        config.pages.push_back({"Graphics", "", [](trg::Ui& ui) { GraphicsRows(ui); }, nullptr, nullptr});
        config.pages.push_back({"Gameplay", "", [](trg::Ui& ui) { GameplayRows(ui, true); }, nullptr, nullptr});
        config.pages.push_back({"Controls", "",
                                [this](trg::Ui& ui) { ControllerRows(ui, controllers, [this] { ++folder_opens; }); },
                                nullptr, nullptr});
        config.pages.push_back({"Bindings", "",
                                [this](trg::Ui& ui) {
                                    const PadBindingRequest request = ControllerBindingRows(ui, capturing);
                                    if (request.begin >= 0) begins.insert(request.begin);
                                    cancels += request.cancel ? 1 : 0;
                                },
                                nullptr, nullptr});
        config.pages.push_back({"Play", "", [this](trg::Ui& ui) { PlayRows(ui, play, PlayCalls()); }, nullptr, nullptr});
        config.pages.push_back({"About", "", [this](trg::Ui& ui) { AboutRows(ui, about, AboutCalls()); }, nullptr, nullptr});
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
    }
    ~HeadlessPages() {
        launcher_.reset();
        ImGui::DestroyContext(context_);
    }
    HeadlessPages(const HeadlessPages&) = delete;
    HeadlessPages& operator=(const HeadlessPages&) = delete;

    std::vector<DetectedController> controllers;
    int folder_opens = 0;
    int capturing = -1;
    std::set<int> begins;
    int cancels = 0;
    PlayPageView play;
    AboutPageView about;
    std::map<std::string, int> calls;  // mocked actions: nothing is opened, installed or sent

    void Frames(int count = 1) {
        for (int i = 0; i < count; ++i) {
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::GetStyle().FontScaleDpi = scale_;
            ImGui::NewFrame();
            launcher_->Frame();
            ImGui::Render();
        }
    }
    void Key(ImGuiKey key) {
        ImGui::GetIO().AddKeyEvent(key, true);
        Frames();
        ImGui::GetIO().AddKeyEvent(key, false);
        Frames(2);
    }
    void Click(ImVec2 at) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frames(2);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frames();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frames(2);
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        Frames();
    }
    void GoTo(int page) {
        launcher_->GoToPage(page);
        Frames(3);
    }
    LauncherSettings& settings() { return settings_; }
    PlayPageActions PlayCalls() {
        return {[this](InstallSource source) {
                    ++calls["install"];
                    ++calls[source == InstallSource::kFolder ? "install_folder" : "install_package"];
                },
                [this] { ++calls["logs"]; }, [this] { ++calls["report_build"]; },
                [this] { ++calls["report_crash"]; }};
    }
    AboutPageActions AboutCalls() {
        return {[this](const std::filesystem::path& folder) { ++calls["folder:" + folder.filename().string()]; },
                [this] { ++calls["settings_file"]; }, [this] { ++calls["reset"]; }, [this] { ++calls["logs"]; }};
    }
    ImGuiWindow* body() const {
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (std::strstr(window->Name, "##page_body") && window->Active) return window;
        }
        return nullptr;
    }
    // The control keyboard focus is on, in screen pixels; 0 when none.
    ImGuiID Focused(ImRect& rect) const {
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        if (!g.NavWindow || !g.NavId) return 0;
        rect = ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[0]);
        return g.NavId;
    }

private:
    float scale_;
    ImGuiContext* context_ = nullptr;
    trg::Fonts fonts_;
    LauncherSettings settings_;
    std::unique_ptr<trg::Launcher> launcher_;
};

struct Walk {
    std::vector<ImRect> rects;
    std::set<std::string> changed;
};

// Tab through every control of the current page and press each one, choosing the next entry in a list; a slider is
// stepped once. Records where each control lies and which settings changed.
Walk WalkPage(HeadlessPages& ui, bool press = true) {
    Walk walk;
    std::set<ImGuiID> seen;
    const auto snapshot = [&] {
        std::map<std::string, std::string> values;
        for (const ManagedSetting& setting : ManagedSettings()) {
            values[std::string(setting.key)] = ui.settings().Get(setting.key, "");
        }
        return values;
    };
    // Keyboard focus starts in the page itself, so the sidebar and PLAY are never pressed.
    if (ImGuiWindow* body = ui.body()) {
        ui.Click(ImVec2(body->Pos.x + 4.0f, body->Pos.y + body->Size.y - 4.0f));
    }
    ImGuiID clicked = 0;
    for (int step = 0; step < 60; ++step) {
        ui.Key(ImGuiKey_Tab);
        ImRect rect;
        ImGuiID id = ui.Focused(rect);
        // After a click the first Tab only shows the keyboard focus on the clicked control.
        if (clicked && id == clicked) {
            ui.Key(ImGuiKey_Tab);
            id = ui.Focused(rect);
        }
        clicked = 0;
        ImGuiWindow* body = ui.body();
        if (!id || !body || ImGui::GetCurrentContext()->NavWindow != body || !seen.insert(id).second) {
            break;
        }
        walk.rects.push_back(rect);
        // A section title spans the page, a control only its column: pressing a title would hide the rows being walked.
        if (!press || rect.GetWidth() > body->Size.x * 0.6f) {
            continue;
        }
        const auto before = snapshot();
        ui.Key(ImGuiKey_Space);
        if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            ui.Key(ImGuiKey_DownArrow);
            ui.Key(ImGuiKey_Space);
        } else if (snapshot() == before) {
            // Not a button or a list: a slider, set with the mouse at two fifths of its track.
            // Not a button or a list: a slider. Ctrl+click turns it into a text field for a typed value.
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
            ui.Click(rect.GetCenter());
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
            ui.Frames(2);
            if (ImGui::GetCurrentContext()->TempInputId != 0) {
                ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
                ui.Key(ImGuiKey_A);
                ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
                ImGui::GetIO().AddInputCharactersUTF8("40");
                ui.Frames(2);
                ui.Key(ImGuiKey_Enter);
            }

            clicked = id;
        }
        if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            ui.Key(ImGuiKey_Escape);
        }
        for (const auto& [key, value] : snapshot()) {
            if (before.at(key) != value) walk.changed.insert(key);
        }
    }
    return walk;
}

void CheckLayout(HeadlessPages& ui, const Walk& walk, const char* page) {
    ImGuiWindow* body = ui.body();
    CHECK(body != nullptr && !walk.rects.empty());
    if (!body) {
        return;
    }
    // Nothing wider than the page; no horizontal scrolling; every control left of the page's scrollbar.
    // trg's stable scrollbar gutter can leave a fraction of a pixel of horizontal range at 225 percent; never a bar.
    CHECK(!body->ScrollbarX && body->ScrollMax.x < 1.0f);
    const float right = body->ScrollbarY ? ImGui::GetWindowScrollbarRect(body, ImGuiAxis_Y).Min.x : body->Pos.x + body->Size.x;
    for (size_t i = 0; i < walk.rects.size(); ++i) {
        const ImRect& r = walk.rects[i];
        const bool inside = r.Min.x >= body->Pos.x - 0.5f && r.Max.x <= right + 0.5f && r.GetWidth() > 0.0f && r.GetHeight() > 0.0f;
        CHECK(inside);
        if (!inside) std::printf("  %s control %zu at %.1f..%.1f outside %.1f..%.1f\n", page, i, r.Min.x, r.Max.x, body->Pos.x, right);
    }
}

void TestSettingsPages() {
    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) {
        return;
    }
    const std::set<std::string> display = {kPresentationKey, kUpscaleKey, kSharpenKey, kSharpenStrengthKey};
    const std::set<std::string> graphics = {kRenderResolutionKey, kAntiAliasingKey, kAnisotropyKey};
    // The readouts moved here from Graphics keep their keys, so earlier choices stay as they were.
    const std::set<std::string> gameplay = {kFrameRateKey,    kTextLanguageKey,        kFpsInTitleKey,
                                            kResolutionInTitleKey, kFrameCounterKey,   kSkipIntroKey,
                                            kEnableDlcContentKey, kTrophyNotificationsKey, kAllowOverlayProgramsKey,
                                            kNoClothesKey,         kRemoveCutsceneBordersKey};
    for (const float scale : {1.0f, 1.25f, 1.5f, 2.25f}) {
        const std::filesystem::path file = temp.path / ("cfb-" + std::to_string(int(scale * 100)) + ".ini");
        HeadlessPages ui(scale, file);
        ui.Frames(3);
        // Defaults: everything off, as the game ran before these rows existed.
        CHECK(ui.settings().Get(kPresentationKey, "letterbox") == "letterbox" && !ui.settings().GetBool(kUpscaleKey, false) &&
              !ui.settings().GetBool(kSharpenKey, false) && ui.settings().GetInt(kSharpenStrengthKey, 75) == 75 &&
              ui.settings().Get(kAnisotropyKey, "0") == "0");

        // Sharpening strength is not reachable while sharpening is off.
        Walk walk = WalkPage(ui, false);
        CheckLayout(ui, walk, "Display");
        const size_t without_strength = walk.rects.size();
        // Every control pressed in order: Sharpening ends On, so its strength is reachable and takes a typed value.
        walk = WalkPage(ui);
        CheckLayout(ui, walk, "Display");
        CHECK(walk.rects.size() == without_strength + 1);
        for (const std::string& key : display) {
            CHECK(walk.changed.count(key) == 1);
        }
        CHECK(ui.settings().GetBool(kSharpenKey, false));
        const int strength = ui.settings().GetInt(kSharpenStrengthKey, -1);
        CHECK(strength == 40);
        for (const std::string& key : walk.changed) {
            CHECK(display.count(key) == 1);
        }

        ui.GoTo(1);
        walk = WalkPage(ui);
        CheckLayout(ui, walk, "Graphics");
        for (const std::string& key : graphics) {
            CHECK(walk.changed.count(key) == 1);
        }
        for (const std::string& key : walk.changed) {
            CHECK(graphics.count(key) == 1);
        }

        CHECK(ui.settings().Get(kTextLanguageKey, kDefaultTextLanguage) == "english" &&
              !ui.settings().GetBool(kAllowOverlayProgramsKey, false) &&
              ui.settings().Get(kFrameRateKey, frame_rate::kDefault.id) == "30");
        ui.GoTo(2);
        walk = WalkPage(ui);
        CheckLayout(ui, walk, "Gameplay");
        for (const std::string& key : gameplay) {
            CHECK(walk.changed.count(key) == 1);
        }
        for (const std::string& key : walk.changed) {
            CHECK(gameplay.count(key) == 1);
        }
        CHECK(ui.settings().Get(kTextLanguageKey, "") == "pt-BR" && ui.settings().GetBool(kAllowOverlayProgramsKey, false));
        // The first row is Frame rate: its next choice after 30 FPS (Original) is 60 FPS.
        CHECK(ui.settings().Get(kFrameRateKey, "") == "60");

        // Controls: simulated controllers listed by name, Controller prompts bound, the mapping folder opened through the
        // callback.
        ui.controllers = {{1, "Xbox Series X Controller", 0x045e, 0x0b12, "Xbox One", false, 1},
                          {2, "Controller", 0x057e, 0x2009, "Nintendo Switch Pro", false, 1},
                          {3, "A controller with a rather long name that has to wrap in its row", 0x28de, 0x11ff, "", true, 1},
                          {3, "A controller with a rather long name that has to wrap in its row", 0x28de, 0x11ff, "", true, 1}};
        ui.GoTo(3);
        walk = WalkPage(ui);
        CheckLayout(ui, walk, "Controls");
        // Controller prompts' next choice after Automatic is Xbox and Nintendo Controls turns on; Keyboard Player and the
        // assignments are the only other settings on the page.
        CHECK(walk.changed.count(kControllerPromptsKey) == 1 && walk.changed.count(kNintendoControlsKey) == 1);
        for (const std::string& key : walk.changed) {
            CHECK(key == kControllerPromptsKey || key == kNintendoControlsKey || key == kKeyboardPlayerKey ||
                  key == kControllerAssignmentsKey);
        }
        CHECK(ui.settings().Get(kControllerPromptsKey, "") == "xbox");
        CHECK(ui.folder_opens >= 1);

        // Saved, then read back by a new launcher and by the video core itself.
        CHECK(ui.settings().Save());
        const LauncherSettings reloaded(file);
        CfbSettings::Values core;
        CHECK(CfbSettings::Read(Utf8(file), core));
        CHECK(core.presentation == (reloaded.Get(kPresentationKey, "letterbox") == "stretch" ? 1 : 0));
        CHECK(core.fsr1 == reloaded.GetBool(kUpscaleKey, false) && core.rcas == reloaded.GetBool(kSharpenKey, false));
        CHECK(core.rcas_strength == reloaded.GetInt(kSharpenStrengthKey, 75) && core.rcas_strength == strength);
        CHECK(core.smaa == reloaded.GetBool(kAntiAliasingKey, false) && core.smaa);
        CHECK(core.anisotropy == reloaded.GetInt(kAnisotropyKey, 0) && core.anisotropy == 2);
        CHECK(core.show_fps && core.show_fps_title && core.show_resolution_title);
        CHECK(reloaded.Get(kControllerPromptsKey, "") == "xbox");
        CHECK(reloaded.GetBool(kNintendoControlsKey, false) == ui.settings().GetBool(kNintendoControlsKey, false));
        CHECK(cfb_text_language(Utf8(file).c_str()) == 1 && cfb_text_language_is_pt_br(Utf8(file).c_str()) == 1 &&
              SystemLanguageOf(reloaded.Get(kTextLanguageKey, "")) == 1);
        CHECK(reloaded.Get(kRenderResolutionKey, "") == "480p" && cfb_render_resolution(Utf8(file).c_str()) == 1);
        CHECK(cfb_skip_intro(Utf8(file).c_str()) == 1 && reloaded.GetBool(kSkipIntroKey, false));
        CHECK(cfb_remove_cutscene_borders(Utf8(file).c_str()) == 1 && reloaded.GetBool(kRemoveCutsceneBordersKey, false));
        CHECK(cfb_no_clothes_setting(Utf8(file).c_str()) == 1 && reloaded.GetBool(kNoClothesKey, false));
        CHECK(core.trophy_notifications == reloaded.GetBool(kTrophyNotificationsKey, false) && core.trophy_notifications);
        CHECK(core.frame_rate == 60 && reloaded.Get(kFrameRateKey, "") == "60" &&
              std::string(cfb_frame_rate_label(Utf8(file).c_str())) == "60 FPS" &&
              cfb_frame_rate_engine_hz(Utf8(file).c_str()) == 60);
    }

    CHECK(ControllersText({}).find("None connected") == 0);
    CHECK(ControllersText({"Pad A", "", "Pad B"}) == "Pad A, Controller, Pad B");
}

// Every Frame rate choice the launcher saves is read the same by the video core; a missing, older or invalid value is
// the original 30 FPS on both sides, and Reset brings it back.
void TestFrameRateReadByVideoCore() {
    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) {
        return;
    }
    const std::filesystem::path file = temp.path / "cfb.ini";
    const auto core_rate = [&] {
        CfbSettings::Values core;
        CfbSettings::Read(Utf8(file), core);
        return core.frame_rate.load();
    };
    CHECK(core_rate() == 30);
    for (const frame_rate::Choice& choice : frame_rate::kChoices) {
        LauncherSettings settings(file);
        settings.Set(kFrameRateKey, choice.id);
        CHECK(settings.Save() && core_rate() == choice.fps && LauncherSettings(file).Get(kFrameRateKey, "") == choice.id);
    }
    for (const char* invalid : {"59", "15", "abc", "", "30fps"}) {
        std::ofstream(file, std::ios::trunc) << "frame_rate = " << invalid << "\r\nvsync = 0\r\n";
        CHECK(core_rate() == 30 && LauncherSettings(file).Get(kFrameRateKey, "30") == "30");
    }
    LauncherSettings settings(file);
    settings.Set(kFrameRateKey, "0");
    CHECK(settings.Save() && core_rate() == 0);
    settings.ResetToDefaults();
    CHECK(settings.Save() && core_rate() == 30 && LauncherSettings(file).Get(kFrameRateKey, "") == "30");
    // Unlimited is not offered; an older setting holding it makes Play refuse with the reason and point at Gameplay,
    // and the game start refuses it too.
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(app, {"c.can_play = [this] {", "The game files are not ready",
                        "frame_rate::EngineHz(frame_rate::Parse(settings_.Get(kFrameRateKey, frame_rate::kDefault.id))) == 0",
                        "PageId::kGameplay", "frame_rate::kUnlimitedUnavailable", "online_page_->PlayNeedsTest("}));
    CHECK(InOrder(app, {"const int engine_hz = frame_rate::EngineHz(", "net::compat_key(game.build, engine_hz, game.dlc == 1);"}));
    const std::string pt_br = ReadSource("launcher/localization/pt_br_ui_text.cpp");
    for (const char* english : {frame_rate::kHelp, frame_rate::kUnlimitedUnavailable, "30 FPS (Original)", "Unlimited"})
        CHECK(Contains(pt_br, std::string("\n") + english + "\t"));
    for (const char* old : {"(Experimental)", "(Original, Recommended)", "gameplay + repeats"})
        CHECK(!Contains(pt_br, old) && !Contains(app, old));
}

// ---- Palette, page order, the separate game process and the text language ----

double Luminance(int rgb) {
    const auto channel = [](int value) {
        const double c = value / 255.0;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel((rgb >> 16) & 255) + 0.7152 * channel((rgb >> 8) & 255) + 0.0722 * channel(rgb & 255);
}

double Contrast(int a, int b) {
    const double la = Luminance(a), lb = Luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

int Blend(int over, int under, double alpha) {
    int out = 0;
    for (const int shift : {16, 8, 0}) {
        const double value = ((over >> shift) & 255) * alpha + ((under >> shift) & 255) * (1.0 - alpha);
        out |= int(std::lround(value)) << shift;
    }
    return out;
}

// Largest difference between the channels: 0 for a pure gray.
int Tint(int rgb) {
    const int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    return std::max({r, g, b}) - std::min({r, g, b});
}

void TestPaletteContrast() {
    namespace p = palette;
    const int accent = (kAccentRed << 16) | (kAccentGreen << 8) | kAccentBlue;
    for (const int surface : {p::kBackground, p::kPanel, p::kFrame, p::kFrameHot, p::kPopup}) {
        CHECK(Contrast(p::kText, surface) >= 9.0);
        CHECK(Contrast(p::kDim, surface) >= 6.0);
        CHECK(Contrast(p::kActionLink, surface) >= 4.5);
        CHECK(Contrast(p::kWarningDot, surface) >= 4.5);
        // Disabled text and help keep 4.5:1 where Dear ImGui fades them.
        CHECK(Contrast(Blend(p::kText, surface, p::kDisabledAlpha), surface) >= 4.5);
        CHECK(Contrast(Blend(p::kDim, surface, p::kDisabledAlpha), surface) >= 4.5);
        // Surfaces are neutral: no plum tint behind the text.
        CHECK(Tint(surface) <= 16);
    }
    CHECK(Contrast(p::kText, p::kFrameActive) >= 9.0 && Tint(p::kFrameActive) <= 16);
    CHECK(Tint(p::kText) <= 8 && Tint(p::kDim) <= 20);
    // White on the pink fills: the selected page, PLAY, accent buttons, hovered and pressed.
    for (const int fill : {accent, p::kAccentHot, p::kActionPressed}) CHECK(Contrast(p::kOnAction, fill) >= 4.5);
    CHECK(Contrast(p::kRowBorder, p::kPanel) > 1.15 && Contrast(p::kPanelBorder, p::kPanel) > Contrast(p::kRowBorder, p::kPanel));
    CHECK(Contains(ReadSource("launcher/launcher.cpp"), "WithAccent(Hex(palette::kActionLink))"));
    CHECK(Contains(ReadSource("launcher/launcher.cpp"), "ImGui::GetStyle().DisabledAlpha = palette::kDisabledAlpha;"));
}

void TestPageOrder() {
    const PageId expected[] = {PageId::kPlay,     PageId::kDisplay,  PageId::kGraphics,  PageId::kGameplay, PageId::kOnline,
                               PageId::kControls, PageId::kTrophies, PageId::kBugReport, PageId::kAbout};
    CHECK(std::size(kPageOrder) == std::size(expected) && std::equal(std::begin(expected), std::end(expected), kPageOrder));
    std::set<std::string> names;
    for (const PageId page : kPageOrder) names.insert(PageName(page));
    CHECK(names == std::set<std::string>({"Play", "Display", "Graphics", "Gameplay", "Online", "Controls", "Trophies",
                                          "Bug Report", "About"}));
    CHECK(FindPageIcon(PageId::kGameplay) && std::string(FindPageIcon(PageId::kGameplay)->file) == "gameplay.svg");
    CHECK(FindPageIcon(PageId::kTrophies) && std::string(FindPageIcon(PageId::kTrophies)->file) == "trophies.svg");
    CHECK(FindPageIcon(PageId::kOnline) && std::string(FindPageIcon(PageId::kOnline)->file) == "online.svg");
    const std::string sources = ReadSource("assets/launcher/icons/SOURCES.md");
    CHECK(Contains(sources, "`gameplay.svg`") && Contains(sources, "`trophies.svg`") && Contains(sources, "`online.svg`"));
    // The Online page polls on every frame, PLAY waits for its Connection test, and nothing there starts or joins a match:
    // the game's own Online menu does.
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(app, {"Outcome Frame() {", "PollInstall();", "PollOnline();", "const trg::Result result = launcher_->Frame();"}));
    CHECK(InOrder(app, {"c.can_play = [this] {", "online_page_->PlayNeedsTest(settings_)", "kConnectionTestRequired"}));
    CHECK(InOrder(app, {"void RequestPlay() {", "online_page_->PlayNeedsTest(settings_)", "play_.Request("}));
    for (const char* source : {"launcher/online_page.cpp", "launcher/online_client.cpp", "launcher/online_view.cpp"}) {
        const std::string text = ReadSource(source);
        for (const char* gone : {"\"Join\"", "session", "online_join", "invite.", "Hardcore", "squad"}) {
            CHECK(!Contains(text, gone));
        }
    }
    // Settings, Friends and a Lobby of players: no private match, no public rooms, no variable names shown.
    const std::string page = ReadSource("launcher/online_page.cpp") + ReadSource("launcher/online_page.h");
    const std::string view = ReadSource("launcher/online_view.cpp") + ReadSource("launcher/online_view.h");
    for (const std::string& text : {page, view}) {
        for (const char* gone : {"Private match", "Public rooms", "rooms.list", "room.search",
                                 "match code", "Match code", "match_code", "MatchCode"}) {
            CHECK(!Contains(text, gone));
        }
    }
    CHECK(!Contains(page, "CFB_ONLINE") && !Contains(page, "(CFB_"));
    CHECK(!Contains(page, "ui.Info(\"Online play\"") && Contains(page, "ui.Toggle(\"Online play\""));
    CHECK(Contains(page, "ui.Toggle(\"Show me in Lobby\"") && Contains(page, "\"Players in Lobby\"") &&
          Contains(page, "\"Refresh lobby\"") && Contains(page, "LobbyUpdatedText"));
    const std::string client = ReadSource("launcher/online_client.cpp");
    CHECK(Contains(client, "\"lobby.publish\"") && Contains(client, "\"lobby.list\"") && Contains(client, "body.set(\"player\", player)"));
    // A shown launcher's switch decides: CFB_ONLINE is dropped before the window opens.
    CHECK(InOrder(app, {"if (!LauncherWanted(", "DropOnlineOverrideForLauncher()", "LauncherApp app("}));
    CHECK(!Contains(ReadSource("launcher/online_client.cpp"), "rooms.list"));
}

void TestGameProcess() {
    CHECK(!SeparateGameProcessWanted(false, true) && SeparateGameProcessWanted(true, true) && !SeparateGameProcessWanted(true, false));
    // The launcher's own choices, its renderer and its log are dropped; the game continues the same log.
    const std::vector<std::string> launcher = {"--launcher", "--launcher-renderer", "software", "--cfb-skip-launcher",
                                               "--log", "old.log", "--user", "C:\\My User", "--cfb-game", "--timeout", "5"};
    const std::vector<std::string> game = GameProcessArguments(launcher, "C:\\logs\\catherine_full_body_007.log");
    const std::vector<std::string> expected = {"--user", "C:\\My User", "--timeout", "5", "--cfb-game", "--log",
                                               "C:\\logs\\catherine_full_body_007.log"};
    CHECK(game == expected);
    // Exactly one --cfb-game: the game process never opens a launcher or starts another game.
    CHECK(std::count(game.begin(), game.end(), std::string(kGameProcessArgument)) == 1);
    CHECK(GameProcessArguments({}, "") == std::vector<std::string>({"--cfb-game"}));
#ifdef _WIN32
    CHECK(WindowsCommandLine(L"C:\\Game Folder\\catherine_full_body.exe", {"--user", "C:\\a b\\", "x\"y"}) ==
          L"\"C:\\Game Folder\\catherine_full_body.exe\" --user \"C:\\a b\\\\\" \"x\\\"y\"");
#endif
    CHECK(kSeparateGameProcessAvailable);
    CHECK(!CurrentExecutablePath().empty());
    std::string error;
    CHECK(!CreateGameProcess({}, {}, error) && !error.empty());
    // Off by default, a boolean like the others, and read only by the launcher.
    CHECK(IsValidSetting(kAllowOverlayProgramsKey, "1") && IsValidSetting(kAllowOverlayProgramsKey, "off") &&
          !IsValidSetting(kAllowOverlayProgramsKey, "sometimes"));
    const auto managed = ManagedSettings();
    CHECK(std::any_of(managed.begin(), managed.end(), [](const ManagedSetting& s) {
        return s.key == kAllowOverlayProgramsKey && s.default_value == "0";
    }));
    const std::string loader = ReadSource("src/loader.c");
    CHECK(Contains(loader, "game_child && log_file && runtime_log_continue(") &&
          Contains(loader, "!cpu_only && !check_imports && !game_child") && Contains(loader, "cfb_resume_game_process()"));
}

// Nintendo Controls, Keyboard Player and the controller assignments: defaults, validation, the saved list the page edits, and
// the reset that touches nothing else.
void TestControllerOptions() {
    for (const char* on : {"1", "on", "yes", "true", "0", "off"}) CHECK(IsValidSetting(kNintendoControlsKey, on));
    CHECK(!IsValidSetting(kNintendoControlsKey, "sometimes"));
    for (const char* player : {"1", "2", "disabled"}) CHECK(IsValidSetting(kKeyboardPlayerKey, player));
    for (const char* player : {"", "3", "off", "Player 1"}) CHECK(!IsValidSetting(kKeyboardPlayerKey, player));
    CHECK(IsValidSetting(kControllerAssignmentsKey, "") && IsValidSetting(kControllerAssignmentsKey, "not an entry"));
    const auto managed = ManagedSettings();
    const auto default_of = [&](const char* key) {
        for (const ManagedSetting& setting : managed) {
            if (setting.key == key) return std::string(setting.default_value);
        }
        return std::string("missing");
    };
    CHECK(default_of(kNintendoControlsKey) == "0" && default_of(kKeyboardPlayerKey) == "1" &&
          default_of(kControllerAssignmentsKey).empty());

    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) return;
    LauncherSettings settings(temp.path / "cfb.ini");
    const std::vector<DetectedController> found = {{0x1111, "Pad A", 0x045e, 0x0b12, "", false, 1},
                                                   {0x2222, "Pad B", 0x057e, 0x2009, "", false, 1},
                                                   {0x1111, "Pad A", 0x045e, 0x0b12, "", false, 1}};
    const std::vector<DetectedController> grouped = GroupControllers(found);
    CHECK(grouped.size() == 2 && grouped[0].count == 2 && grouped[1].count == 1);

    CHECK(ApplyAssignment(settings, 0x1111, 2) && ApplyAssignment(settings, 0x2222, CFB_PAD_REQUEST_DISABLED));
    CfbPadRequests saved;
    cfb_pad_assign_parse(settings.Get(kControllerAssignmentsKey, "").c_str(), &saved);
    CHECK(saved.count == 2 && cfb_pad_assign_lookup(&saved, 0x1111) == 2 &&
          cfb_pad_assign_lookup(&saved, 0x2222) == CFB_PAD_REQUEST_DISABLED);
    CHECK(ForgetAbsentAssignments(settings, {grouped[0]}) == 1);
    cfb_pad_assign_parse(settings.Get(kControllerAssignmentsKey, "").c_str(), &saved);
    CHECK(saved.count == 1 && cfb_pad_assign_lookup(&saved, 0x1111) == 2);
    CHECK(OfferedRequests() == std::vector<int>({CFB_PAD_REQUEST_AUTO, 1, 2, CFB_PAD_REQUEST_DISABLED}));

    settings.Set(kNintendoControlsKey, "1");
    settings.Set(kKeyboardPlayerKey, "disabled");
    settings.Set(kControllerPromptsKey, "playstation");
    ResetControllerOptions(settings);
    CHECK(settings.Get(kNintendoControlsKey, "") == "0" && settings.Get(kKeyboardPlayerKey, "") == "1" &&
          settings.Get(kControllerAssignmentsKey, "none") == "none");
    CHECK(settings.Get(kControllerPromptsKey, "") == "playstation");
}

void TestTextLanguage() {
    CHECK(SystemLanguageOf("english") == 1 && SystemLanguageOf("french") == 2 && SystemLanguageOf("italian") == 5 &&
          SystemLanguageOf("german") == 4 && SystemLanguageOf("spanish") == 3);
    CHECK(SystemLanguageOf("") == 1 && SystemLanguageOf("japanese") == 1 && SystemLanguageOf("French") == 1);
    for (const TextLanguage& language : kTextLanguages) CHECK(IsValidSetting(kTextLanguageKey, language.key));
    for (const char* value : {"", "japanese", "French", "1"}) CHECK(!IsValidSetting(kTextLanguageKey, value));
    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) return;
    const std::filesystem::path file = temp.path / "language.ini";
    CHECK(cfb_text_language(Utf8(file).c_str()) == 1 && cfb_text_language(nullptr) == 1);
    std::ofstream(file) << "text_language = german\n";
    CHECK(cfb_text_language(Utf8(file).c_str()) == 4);
    std::ofstream(file) << "text_language = klingon\n";
    CHECK(cfb_text_language(Utf8(file).c_str()) == 1);
}

void TestSettingsFiles() {
    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) {
        return;
    }
    // A file from before these settings: every new one reads as its default on both sides.
    const std::filesystem::path old_file = temp.path / "old.ini";
    std::ofstream(old_file) << "# Catherine: Full Body user settings\nshow_launcher = 1\ndisplay_mode = borderless\nvsync = 0\n";
    {
        const LauncherSettings settings(old_file);
        CfbSettings::Values core;
        CHECK(CfbSettings::Read(Utf8(old_file), core));
        CHECK(settings.Get(kDisplayModeKey, "") == "borderless" && !settings.GetBool(kVSyncKey, true));
        CHECK(settings.Get(kPresentationKey, "letterbox") == "letterbox" && core.presentation == 0);
        CHECK(!core.fsr1 && !core.rcas && core.rcas_strength == 75 && !core.smaa && core.anisotropy == 0 && !core.show_fps &&
              !core.show_fps_title && !core.show_resolution_title);
    }
    // Invalid values: the launcher shows the default the video core uses for them.
    const std::filesystem::path bad = temp.path / "bad.ini";
    std::ofstream(bad) << "presentation = sideways\nfsr1 = maybe\nrcas = 2\nrcas_strength = 150\nsmaa = yes\nanisotropy = 3\n"
                          "show_fps = on\ncontroller_rumble = off\nrcas_strength_extra = 1\n";
    {
        const LauncherSettings settings(bad);
        CfbSettings::Values core;
        CHECK(CfbSettings::Read(Utf8(bad), core));
        CHECK(settings.Get(kPresentationKey, "letterbox") == "letterbox" && core.presentation == 0);
        CHECK(!settings.GetBool(kUpscaleKey, false) && !core.fsr1);
        CHECK(!settings.GetBool(kSharpenKey, false) && !core.rcas);
        CHECK(settings.GetInt(kSharpenStrengthKey, 75) == 75 && core.rcas_strength == 75);
        CHECK(settings.GetBool(kAntiAliasingKey, false) && core.smaa);
        CHECK(settings.Get(kAnisotropyKey, "0") == "0" && core.anisotropy == 0);
        CHECK(settings.GetBool(kFrameCounterKey, false) && core.show_fps);
    }
    // The removed Controller Rumble line: read by nothing, left out of the file on the next save, the rest kept.
    const std::filesystem::path legacy = temp.path / "legacy.ini";
    std::ofstream(legacy) << "# kept\nvsync = 0\ncontroller_rumble = 0\npad_cross = b\nunknown_line = 1\n";
    {
        LauncherSettings settings(legacy);
        settings.Set(kAnisotropyKey, "4");
        CHECK(settings.Save());
    }
    {
        std::ifstream in(legacy);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        CHECK(text.find("controller_rumble") == std::string::npos);
        CHECK(text.find("# kept") != std::string::npos && text.find("vsync = 0") != std::string::npos &&
              text.find("pad_cross = b") != std::string::npos && text.find("unknown_line = 1") != std::string::npos);
        const LauncherSettings reread(legacy);
        CHECK(reread.Get(kAnisotropyKey, "") == "4" && !reread.GetBool(kVSyncKey, true) && reread.Get("pad_cross", "") == "b");
    }
    for (const char* value : {"0", "2", "4", "8", "16"}) CHECK(IsValidSetting(kAnisotropyKey, value));
    for (const char* value : {"", "1", "32", "-2", "4x"}) CHECK(!IsValidSetting(kAnisotropyKey, value));
    for (const char* value : {"0", "75", "100"}) CHECK(IsValidSetting(kSharpenStrengthKey, value));
    for (const char* value : {"", "-1", "101", "7.5", "75%", " 75"}) CHECK(!IsValidSetting(kSharpenStrengthKey, value));

    // Reset: every new setting back to its default, the launcher's window placement kept, saves and game files untouched.
    const std::filesystem::path file = temp.path / "reset.ini";
    const std::filesystem::path saves = temp.path / "savedata" / "1" / "CUSA14836" / "SAVE0";
    std::filesystem::create_directories(saves);
    std::ofstream(saves / "data.bin") << "save";
    {
        LauncherSettings settings(file);
        for (const auto& [key, value] : std::map<std::string, std::string>{{kPresentationKey, "stretch"}, {kUpscaleKey, "1"},
                                                                           {kSharpenKey, "1"}, {kSharpenStrengthKey, "40"},
                                                                           {kAntiAliasingKey, "1"}, {kAnisotropyKey, "16"}}) {
            settings.Set(key, value);
        }
        CHECK(settings.SaveNow({{kLauncherWidthKey, "1000"}}) && settings.Save());
        settings.ResetToDefaults();
        CHECK(settings.Save());
    }
    const LauncherSettings after(file);
    CHECK(after.Get(kPresentationKey, "") == "letterbox" && after.Get(kUpscaleKey, "") == "0" && after.Get(kSharpenKey, "") == "0" &&
          after.Get(kSharpenStrengthKey, "") == "75" && after.Get(kAntiAliasingKey, "") == "0" &&
          after.Get(kAnisotropyKey, "") == "0");
    CHECK(after.Get(kLauncherWidthKey, "") == "1000");
    std::ifstream save(saves / "data.bin");
    std::string kept;
    std::getline(save, kept);
    CHECK(kept == "save");
}

// ---- Controller bindings: the shared table, the settings, the capture and the launcher's wiring ----

const char* ButtonEnumName(int source) {
    switch (source) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return "SDL_GAMEPAD_BUTTON_SOUTH";
    case SDL_GAMEPAD_BUTTON_EAST: return "SDL_GAMEPAD_BUTTON_EAST";
    case SDL_GAMEPAD_BUTTON_WEST: return "SDL_GAMEPAD_BUTTON_WEST";
    case SDL_GAMEPAD_BUTTON_NORTH: return "SDL_GAMEPAD_BUTTON_NORTH";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "SDL_GAMEPAD_BUTTON_LEFT_SHOULDER";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "SDL_GAMEPAD_BUTTON_LEFT_STICK";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "SDL_GAMEPAD_BUTTON_RIGHT_STICK";
    case SDL_GAMEPAD_BUTTON_START: return "SDL_GAMEPAD_BUTTON_START";
    case SDL_GAMEPAD_BUTTON_BACK: return "SDL_GAMEPAD_BUTTON_BACK";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "SDL_GAMEPAD_BUTTON_DPAD_UP";
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "SDL_GAMEPAD_BUTTON_DPAD_DOWN";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "SDL_GAMEPAD_BUTTON_DPAD_LEFT";
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "SDL_GAMEPAD_BUTTON_DPAD_RIGHT";
    }
    return "";
}

uint32_t PadActionBit(const std::string& name) {
    static const std::map<std::string, uint32_t> bits = {
        {"cross", BTN_CROSS}, {"circle", BTN_CIRCLE}, {"square", BTN_SQUARE}, {"triangle", BTN_TRIANGLE},
        {"l1", BTN_L1}, {"r1", BTN_R1}, {"l2", BTN_L2}, {"r2", BTN_R2}, {"l3", BTN_L3}, {"r3", BTN_R3},
        {"options", BTN_OPTIONS}, {"touchpad", BTN_TOUCHPAD}, {"up", BTN_UP}, {"down", BTN_DOWN}, {"left", BTN_LEFT},
        {"right", BTN_RIGHT}};
    const auto it = bits.find(name);
    return it == bits.end() ? 0u : it->second;
}

void TestPadBindingTable() {
    // The launcher's table is the runtime's own: the CFB_PAD_MAP names and the built-in layout of src/runtime_pad.c.
    const std::string runtime = ReadSource("src/runtime_pad.c");
    for (const CfbPadInfo& action : cfb_pad_actions) {
        std::string bit = action.name;
        for (char& c : bit) c = char(std::toupper(static_cast<unsigned char>(c)));
        CHECK(Contains(runtime, std::string("{\"") + action.name + "\",BTN_" + bit + "}"));
        if (action.default_source == CFB_PAD_SOURCE_LEFT_TRIGGER || action.default_source == CFB_PAD_SOURCE_RIGHT_TRIGGER) {
            CHECK(Contains(runtime, std::string("if (d->") + (action.default_source == CFB_PAD_SOURCE_LEFT_TRIGGER ? "l2" : "r2") +
                                        ">CFB_TRIGGER_PRESS) d->buttons|=BTN_" + bit + ";"));
        } else {
            CHECK(Contains(runtime, std::string("{") + ButtonEnumName(action.default_source) + ",BTN_" + bit + ",0}"));
        }
        const uint32_t ps = PadActionBit(action.name);
        const bool face = ps == BTN_CROSS || ps == BTN_CIRCLE || ps == BTN_SQUARE || ps == BTN_TRIANGLE;
        CHECK(ps != 0 && cfb_pad_face_button(0, ps) == ps);
        CHECK(face ? cfb_pad_face_button(1, ps) != ps && cfb_pad_face_button(1, cfb_pad_face_button(1, ps)) == ps
                   : cfb_pad_face_button(1, ps) == ps);
    }
    CHECK(cfb_pad_face_button(1, BTN_CROSS) == BTN_CIRCLE && cfb_pad_face_button(1, BTN_SQUARE) == BTN_TRIANGLE);
    CHECK(Contains(runtime, "e->custom") && Contains(runtime, "(ButtonSource){source,ps,1}"));
    // Saved bindings reach the runtime as CFB_PAD_MAP entries before the environment's own, which keeps priority.
    CHECK(InOrder(Between(runtime, "static void load_button_maps(void) {", "static void key_axis("),
                  {"cfb_pad_bindings_load(keys_file,&saved);", "cfb_pad_bindings_spec(&saved,spec,sizeof(spec));",
                   "apply_button_map(&pad_map,spec,false);", "apply_button_map(&pad_map,getenv(\"CFB_PAD_MAP\"),false);"}));

    // The default layout table follows the same defaults, with the D-pad and sticks grouped.
    const std::vector<PadLayoutRow> layout = DefaultPadLayout();
    CHECK(layout.size() == CFB_PAD_COUNT - 3 + 2);
    const auto has = [&](const char* controller, const char* ps4) {
        return std::any_of(layout.begin(), layout.end(), [&](const PadLayoutRow& row) {
            return row.controller == controller && row.ps4.rfind(ps4, 0) == 0;
        });
    };
    CHECK(has("A", "Cross") && has("B", "Circle") && has("X", "Square") && has("Y", "Triangle") && has("LB", "L1") &&
          has("RB", "R1") && has("LT", "L2") && has("RT", "R2") && has("LS (press)", "L3") && has("RS (press)", "R3") &&
          has("Menu", "Options") && has("View", "Touchpad") && has("D-pad", "D-pad") && has("Left stick", "Left stick") &&
          has("Right stick", "Right stick"));

    // Settings: defaults, valid and invalid lines, the trigger only where it belongs, Reset, conflicts.
    MemorySettings settings;
    CfbPadBindings bindings = SavedPadBindings(settings);
    char spec[256];
    CHECK(cfb_pad_bindings_spec(&bindings, spec, sizeof(spec)) == 0 && spec[0] == 0);
    CHECK(PadBindingLabel(bindings, CFB_PAD_CROSS) == "A" && PadBindingLabel(bindings, CFB_PAD_L2) == "LT");
    CHECK(SetPadSource(settings, CFB_PAD_CROSS, SDL_GAMEPAD_BUTTON_EAST));
    CHECK(!SetPadSource(settings, CFB_PAD_CIRCLE, SDL_GAMEPAD_BUTTON_GUIDE));
    CHECK(!SetPadSource(settings, CFB_PAD_SQUARE, CFB_PAD_SOURCE_LEFT_TRIGGER));
    CHECK(!SetPadSource(settings, CFB_PAD_L2, CFB_PAD_SOURCE_RIGHT_TRIGGER));
    CHECK(SetPadSource(settings, CFB_PAD_L2, SDL_GAMEPAD_BUTTON_WEST));
    bindings = SavedPadBindings(settings);
    CHECK(cfb_pad_bindings_spec(&bindings, spec, sizeof(spec)) == 2 && std::string(spec) == "cross=b,l2=x");
    CHECK(cfb_pad_source_users(&bindings, SDL_GAMEPAD_BUTTON_EAST) == 2 && cfb_pad_source_users(&bindings, SDL_GAMEPAD_BUTTON_SOUTH) == 0);
    CHECK(PadBindingLabel(bindings, CFB_PAD_CROSS) == "B   (also Circle)");
    CHECK(PadBindingLabel(bindings, CFB_PAD_L2) == "X (and LT)   (also Square)");
    CHECK(SetPadSource(settings, CFB_PAD_L2, CFB_PAD_SOURCE_LEFT_TRIGGER));
    settings.Set("pad_circle", "guide");
    settings.Set("pad_square", "lefttrigger");
    settings.Set("pad_triangle", "not a button");
    bindings = SavedPadBindings(settings);
    CHECK(bindings.source[CFB_PAD_CIRCLE] == SDL_GAMEPAD_BUTTON_EAST && bindings.source[CFB_PAD_SQUARE] == SDL_GAMEPAD_BUTTON_WEST &&
          bindings.source[CFB_PAD_TRIANGLE] == SDL_GAMEPAD_BUTTON_NORTH && bindings.source[CFB_PAD_L2] == CFB_PAD_SOURCE_LEFT_TRIGGER);
    ResetPads(settings);
    bindings = SavedPadBindings(settings);
    CHECK(cfb_pad_bindings_spec(&bindings, spec, sizeof(spec)) == 0);
    CHECK(settings.Get("pad_cross", "") == "a" && settings.Get("pad_l2", "") == "lefttrigger");
    // Keyboard bindings are their own lines and stay as they are.
    settings.Set(cfb_key_actions[CFB_KEY_CROSS].ini_key, "q");
    ResetPads(settings);
    CHECK(settings.Get(cfb_key_actions[CFB_KEY_CROSS].ini_key, "") == "q");

    for (const CfbPadInfo& action : cfb_pad_actions) {
        CHECK(IsValidSetting(action.ini_key, cfb_pad_source_name(action.default_source)));
        CHECK(IsValidSetting(action.ini_key, "dpdown") && !IsValidSetting(action.ini_key, "guide") &&
              !IsValidSetting(action.ini_key, "") && !IsValidSetting(action.ini_key, "x y"));
        const auto& all = ManagedSettings();
        CHECK(std::any_of(all.begin(), all.end(), [&](const ManagedSetting& setting) {
            return setting.key == action.ini_key && setting.default_value == cfb_pad_source_name(action.default_source);
        }));
    }
    CHECK(IsValidSetting("pad_l2", "lefttrigger") && !IsValidSetting("pad_l2", "righttrigger") &&
          !IsValidSetting("pad_cross", "lefttrigger"));

    // Saved by the launcher, read by the runtime's loader.
    TempDir temp;
    CHECK(!temp.path.empty());
    if (!temp.path.empty()) {
        const std::filesystem::path file = temp.path / "cfb.ini";
        {
            LauncherSettings saved(file);
            CHECK(SetPadSource(saved, CFB_PAD_OPTIONS, SDL_GAMEPAD_BUTTON_MISC1) && saved.Save());
        }
        CfbPadBindings loaded;
        cfb_pad_bindings_load(Utf8(file).c_str(), &loaded);
        CHECK(loaded.source[CFB_PAD_OPTIONS] == SDL_GAMEPAD_BUTTON_MISC1);
        CHECK(cfb_pad_bindings_spec(&loaded, spec, sizeof(spec)) == 1 && std::string(spec) == "options=misc1");
    }
}

PadSample Held(int button) {
    PadSample sample;
    sample.buttons = 1u << button;
    return sample;
}

void TestPadCapture() {
    using Kind = PadCaptureResult::Kind;
    PadCapture capture;
    CHECK(!capture.Begin(CFB_PAD_CROSS, 0) && !capture.active());
    CHECK(capture.Begin(CFB_PAD_CROSS, 2) && capture.active() && capture.action() == CFB_PAD_CROSS);
    const std::vector<PadSample> none(2), a = {Held(SDL_GAMEPAD_BUTTON_SOUTH), PadSample{}},
                                 b = {PadSample{}, Held(SDL_GAMEPAD_BUTTON_EAST)};
    // The button that opened the row (A on a controller) is ignored until everything is released.
    for (int i = 0; i < 5; ++i) CHECK(capture.Update(a, false).kind == Kind::kWaiting);
    CHECK(capture.Update(none, false).kind == Kind::kWaiting);
    // One frame of a glitch assigns nothing; held for two updates, it does, on any connected controller.
    CHECK(capture.Update(a, false).kind == Kind::kWaiting);
    CHECK(capture.Update(b, false).kind == Kind::kWaiting);
    const PadCaptureResult assigned = capture.Update(b, false);
    CHECK(assigned.kind == Kind::kAssigned && assigned.source == SDL_GAMEPAD_BUTTON_EAST && !capture.active());
    // Escape cancels; losing every controller ends the wait; the Guide button is never taken.
    CHECK(capture.Begin(CFB_PAD_CIRCLE, 1) && capture.Update(none, true).kind == Kind::kCancelled && !capture.active());
    CHECK(capture.Begin(CFB_PAD_CIRCLE, 1) && capture.Update({}, false).kind == Kind::kNoController && !capture.active());
    CHECK(capture.Begin(CFB_PAD_CIRCLE, 1));
    capture.Update(none, false);
    const std::vector<PadSample> guide = {Held(SDL_GAMEPAD_BUTTON_GUIDE)};
    for (int i = 0; i < 4; ++i) CHECK(capture.Update(guide, false).kind == Kind::kWaiting);
    // A trigger pulled halfway is a source; the launcher keeps it only for its own L2 or R2.
    PadSample trigger;
    trigger.right_trigger = 200;
    const std::vector<PadSample> pulling = {trigger};
    capture.Update(pulling, false);
    const PadCaptureResult pulled = capture.Update(pulling, false);
    CHECK(pulled.kind == Kind::kAssigned && pulled.source == CFB_PAD_SOURCE_RIGHT_TRIGGER);
    trigger.right_trigger = 100;
    CHECK(FirstPressedSource(trigger) == CFB_PAD_SOURCE_NONE);
    capture.Cancel();
    CHECK(!capture.active());

    // The launcher: the controller cannot drive the launcher while a binding waits, Escape cancels it, a capture is
    // dropped when its row is not drawn, and gamepads are closed before SDL.
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(Between(app, "    Outcome Frame() {", "const trg::Result result = launcher_->Frame();"),
                  {"PollPadCapture();"}));
    CHECK(InOrder(Between(app, "void PollPadCapture() {", "void TrackPlacement() {"),
                  {"if (pad_capture_.active() && !pad_capture_drawn_) {", "pad_capture_.Cancel();",
                   "controllers_.Read();", "pad_capture_.Update(pads, ImGui::IsKeyPressed(ImGuiKey_Escape, false));",
                   "SetPadSource(settings_, action, result.source)", "ImGui::GetIO().ClearInputKeys();"}));
    CHECK(InOrder(app, {"~LauncherApp() {", "controllers_.Close();", "host_.Close();"}));
    CHECK(InOrder(Between(app, "bool Run(Outcome& outcome) {", "private:"), {"controllers_.Close();", "host_.Close();"}));
    CHECK(Contains(app, "pad_capture_.Begin(static_cast<CfbPadAction>(request.begin), ControllerReader::Connected())"));
}

// ---- Bindings, Play and About on real Dear ImGui and TRG at 100, 150 and 225 percent ----

void TestBindingPlayAboutPages() {
    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) {
        return;
    }
    for (const float scale : {1.0f, 1.25f, 1.5f, 2.25f}) {
        HeadlessPages ui(scale, temp.path / ("pages-" + std::to_string(int(scale * 100)) + ".ini"));
        ui.Frames(3);

        // Every binding row reachable inside the page and opening its capture; the waiting row cancels.
        ui.GoTo(4);
        Walk walk = WalkPage(ui);
        CheckLayout(ui, walk, "Bindings");
        CHECK(ui.begins.size() == CFB_PAD_COUNT);
        ui.capturing = CFB_PAD_SQUARE;
        ui.Frames(2);
        walk = WalkPage(ui);
        CheckLayout(ui, walk, "Bindings (waiting)");
        CHECK(ui.cancels >= 1);
        ui.capturing = -1;

        // Play, not installed, after a failed install with diagnostics and a crashed session: every action reachable.
        ui.play = {};
        ui.play.title = "Game files needed";
        ui.play.detail = "Install the game from your own .pkg file.";
        ui.play.failure_title = "Unsupported build";
        ui.play.failure_text = "A long explanation of why this package cannot be installed, wrapping over several lines "
                               "of the page at every display scale without reaching under the scrollbar.";
        ui.play.failure_logged = true;
        ui.play.crash_lines = {"The previous session crashed", "Native exception in the game", "A minidump was written"};
        ui.play.files_help = "Select your own legally obtained package (.pkg).";
        ui.GoTo(5);
        walk = WalkPage(ui);
        CheckLayout(ui, walk, "Play");
        CHECK(ui.calls["install"] >= 1 && ui.calls["logs"] >= 2 && ui.calls["report_build"] >= 1 &&
              ui.calls["report_crash"] >= 1);
        CHECK(walk.changed == std::set<std::string>{kShowLauncherKey});
        // Ready with an update note: Reinstall and Show this launcher only.
        ui.play = {};
        ui.play.ready = true;
        ui.play.title = "Ready to play";
        ui.play.update_note = "Install the update package to play it.";
        ui.calls.clear();
        ui.Frames(2);
        walk = WalkPage(ui);
        CheckLayout(ui, walk, "Play (ready)");
        CHECK(ui.calls["install"] >= 1 && ui.calls["report_build"] == 0 && ui.calls["report_crash"] == 0);

        // About: the production rows with every folder; reached by the keyboard, never pressed (its links open a browser).
        ui.about.description = "Catherine: Full Body for PlayStation 4, running natively on this PC.";
        ui.about.game_folder = temp.path / "game";
        ui.about.user_folder = temp.path / "user";
        ui.about.saves_folder = temp.path / "user" / "savedata";
        ui.about.facts = {{"Port version", "0.1.0"}, {"Game", "Catherine: Full Body"}, {"Renderer", "Vulkan"}, {"Platform", "Windows x64"}};
        ui.about.libraries = "SDL 3  \xC2\xB7  Dear ImGui  \xC2\xB7  TRG Launcher 1.1.0";
        ui.about.repository = "github.com/saulob/catherine-full-body-pc";
        ui.about.repository_url = "https://github.com/saulob/catherine-full-body-pc";
        ui.calls.clear();
        ui.GoTo(6);
        walk = WalkPage(ui, false);
        CheckLayout(ui, walk, "About");
        CHECK(walk.rects.size() >= 8 && ui.calls.empty());
    }
}

// Install and Reinstall offer the two sources; each opens its own chooser.
void TestInstallSource() {
    std::string title, patterns;
    SourceChoosers choosers;
    choosers.file = [&](const std::string& shown, const std::vector<trg::FileFilter>& filters) {
        title = shown;
        patterns = filters.empty() ? std::string() : filters.front().patterns;
        return std::string("C:/games/cfb.pkg");
    };
    choosers.folder = [&](const std::string& shown) {
        title = shown;
        return std::string("E:/CFB extracted");
    };
    localization::SetActiveLanguage("english");
    CHECK(ChooseInstallSource(InstallSource::kPackage, choosers) == "C:/games/cfb.pkg");
    CHECK(title == "Select your Catherine: Full Body package" && patterns == "*.pkg");
    CHECK(ChooseInstallSource(InstallSource::kFolder, choosers) == "E:/CFB extracted");
    CHECK(title == "Select your Catherine: Full Body extracted game folder");
    CHECK(ChooseInstallSource(InstallSource::kPackage, {}).empty() && ChooseInstallSource(InstallSource::kFolder, {}).empty());
    localization::SetActiveLanguage("pt-BR");
    for (const char* text : {"From PKG file...", "From extracted folder...", "Select this folder",
                             "Select your Catherine: Full Body extracted game folder", "Choose another source",
                             kInstallStartLabel}) {
        CHECK(std::string(Tr(text)) != text);
    }
    localization::SetActiveLanguage("english");

    TempDir temp;
    CHECK(!temp.path.empty());
    if (temp.path.empty()) {
        return;
    }
    HeadlessPages ui(1.0f, temp.path / "install.ini");
    ui.Frames(3);
    ui.play.title = "Game files needed";
    ui.GoTo(5);
    ImGuiWindow* body = ui.body();
    CHECK(body != nullptr);
    if (!body) {
        return;
    }
    ui.Click(ImVec2(body->Pos.x + 4.0f, body->Pos.y + body->Size.y - 4.0f));
    ui.Key(ImGuiKey_Tab);
    const auto menu_open = [] { return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId); };
    ui.Key(ImGuiKey_Space);
    CHECK(menu_open() && ui.calls["install"] == 0);
    ui.Key(ImGuiKey_Space);
    CHECK(!menu_open() && ui.calls["install_package"] == 1 && ui.calls["install_folder"] == 0);
    ui.Key(ImGuiKey_Space);
    ui.Key(ImGuiKey_DownArrow);
    ui.Key(ImGuiKey_Space);
    CHECK(ui.calls["install_folder"] == 1);
    ui.Key(ImGuiKey_Space);
    ui.Key(ImGuiKey_Escape);
    CHECK(!menu_open() && ui.calls["install"] == 2);
}

int main() {
    TestOpenPlacement();
    TestWindowPlan();
    TestMinimumOnDisplayChange();
    TestPlacementLines();
    TestHostPlacementWiring();
    TestStartupOrder();
    TestStartupFailures();
    TestHangNotes();
    TestFirstFrameBeforeShow();
    TestHiddenGateInteraction();
    TestPermanentPresentFailureCleanup();
    TestHiddenIdle();
    TestUnreachableTitleBar();
    TestEscapeOnMainPage();
    TestEscapeCancelsRebinding();
    TestEscapeClosesPopupsOnly();
    TestEscapeKeepsInstallation();
    TestVulkanProbeSteps();
    TestProbeAnswerFormat();
    TestProbeProcessBounds();
    TestProbeWaitsForFirstFrames();
    TestProbeResultsAndCache();
    TestStaleProbeResults();
    TestPlayValidatesVulkan();
    TestProbeTaskThreads();
    TestProbeMarker();
    TestStartupProbeWiring();
    TestSidebarScrollRange();
    TestSidebarFrames();
    TestPageIcons();
    TestGradientHeader();
    TestUtf8Text();
    TestApplicationIcon();
    TestSettingsPages();
    TestFrameRateReadByVideoCore();
    TestSettingsFiles();
    TestPaletteContrast();
    TestPageOrder();
    TestGameProcess();
    TestTextLanguage();
    TestControllerOptions();
    TestPadBindingTable();
    TestPadCapture();
    TestBindingPlayAboutPages();
    TestInstallSource();
    std::printf("launcher ui tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
