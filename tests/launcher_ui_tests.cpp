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
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "cfb_vulkan_probe.h"
#include "graphics_cards.h"

#include "launcher_quit.h"
#include "launcher_startup.h"
#include "launcher_window.h"
#include "placement.h"
#include "problem_dialog.h"
#include "runtime_log.h"
#include "session_diagnostics.h"
#include "startup_stage.h"
#include "trg/launcher.h"
#include "trg/platform.h"
#include "trg/sidebar.h"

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
                  {"LoadSystemFonts(", "StartupReached(LauncherStage::kFonts", "LoadHeaderArt(host)",
                   "StartupReached(LauncherStage::kTextures", "std::make_unique<trg::Launcher>(MakeConfig())",
                   "launcher_->GoToPage(page_);", "StartupReached(LauncherStage::kPages", "return true;"}));
    CHECK(InOrder(Between(app, "void UnloadContent() {", "Outcome Frame() {"),
                  {"page_ = launcher_->page();", "launcher_.reset();", "header_art_ = {};", "fonts_ = {};"}));
    const std::string explain = Between(app, "CfbLauncherResult PlayOrExplain(", "std::optional<PreviousSession> NotePreviousSession(");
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
                        "return ready ? PlayOrExplain(*config) : CFB_LAUNCHER_QUIT;"}));
    CHECK(InOrder(Between(app, "CfbLauncherResult PlayOrExplain(", "std::optional<PreviousSession> NotePreviousSession("),
                  {"if (!host.Open(options, content)) {", "return CFB_LAUNCHER_BLOCKED;"}));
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
        config.pages.push_back({"Controls", "", [this](trg::Ui& ui) { Page(ui); }, nullptr});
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
    CHECK(InOrder(app, {"if (!app.Run(outcome)) {", "return ready ? PlayOrExplain(*config) : CFB_LAUNCHER_QUIT;"}));
    CHECK(Contains(app, "extern \"C\" int cfb_launcher_renderer_known(const char* value) {"));
}

// ---- Sidebar scrolling, on real Dear ImGui and TRG's launcher ----

void TestSidebarScrollRange() {
    using namespace trg::sidebar;
    CHECK(RowTop(0) == kPadding && RowTop(3) == kPadding + 3 * kStep);
    CHECK(ContentHeight(4) == kPadding + 3 * kStep + kRow + kPadding && ContentHeight(0) == 0.0f);
    CHECK(ScrollMax(4, 1000.0f) == 0.0f && ScrollMax(4, 200.0f) == ContentHeight(4) - 200.0f);
    CHECK(RowWidth(200.0f, 0.0f) == 180.0f && RowWidth(200.0f, 10.0f) == 180.0f && RowWidth(200.0f, 22.5f) == 167.5f);
    const float view = 150.0f;
    for (int page = 0; page < 4; ++page) {
        for (const float from : {0.0f, 40.0f, ScrollMax(4, view)}) {
            const float scroll = ScrollToShow(page, 4, view, from);
            CHECK(scroll >= 0.0f && scroll <= ScrollMax(4, view));
            CHECK(RowTop(page) - kPadding >= scroll - 0.01f && RowTop(page) + kRow + kPadding <= scroll + view + 0.01f);
        }
    }
    // A row already in view keeps the scroll as it is.
    CHECK(ScrollToShow(1, 4, view, 50.0f) == 50.0f);
    // Fits: never scrolled.
    CHECK(ScrollToShow(3, 4, 1000.0f, 30.0f) == 0.0f);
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
        for (const char* name : {"Play", "Display", "Controls", "About"}) {
            const std::string page = name;
            config.pages.push_back({page, "", [this, page](trg::Ui& ui) { Page(ui, page); },
                                    page == "Play" ? std::function<bool()>([] { return true; }) : nullptr});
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

    // Screen rectangle of a row as the layout places it, at the current scroll.
    ImRect Row(int index) const {
        const ImGuiWindow* w = sidebar();
        const float top = w->Pos.y + trg::sidebar::RowTop(index) * s_ - w->Scroll.y;
        const float scrollbar = w->ScrollMax.y > 0.0f ? 10.0f * s_ : 0.0f;
        const float width = trg::sidebar::RowWidth(w->Size.x / s_, scrollbar / s_) * s_;
        const float left = w->Pos.x + trg::sidebar::kPadding * s_;
        return ImRect(left, top, left + width, top + trg::sidebar::kRow * s_);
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
};

void TestSidebarFrames() {
    for (const float scale : {1.0f, 1.5f, 2.25f}) {
        // Every page fits: no scrollbar, never scrolled.
        {
            HeadlessSidebar tall(scale, 1280.0f, 720.0f);
            tall.Frames(3);
            CHECK(tall.sidebar() && tall.sidebar()->ScrollMax.y == 0.0f && !tall.sidebar()->ScrollbarY);
            tall.GoTo(3);
            tall.Frames(3);
            CHECK(tall.sidebar()->Scroll.y == 0.0f && tall.RowVisible(3));
        }

        // A short window (a restricted work area at this scale): only the page list scrolls.
        HeadlessSidebar ui(scale, 900.0f, 400.0f);
        ui.Frames(3);
        ImGuiWindow* sidebar = ui.sidebar();
        CHECK(sidebar && ui.body());
        if (!sidebar || !ui.body()) {
            continue;
        }
        const float s = ui.s();
        CHECK(s >= scale * 0.95f && s <= scale * 1.05f);
        const float view = sidebar->InnerRect.GetHeight() / s;
        CHECK(sidebar->ScrollMax.y > 0.0f && sidebar->ScrollbarY);
        CHECK(std::fabs(sidebar->ScrollMax.y - trg::sidebar::ScrollMax(4, view) * s) <= 1.0f);
        CHECK(sidebar->Scroll.y == 0.0f && ui.RowVisible(0));

        // Clipping and spacing: rows end before the scrollbar, the badge sits inside its row after the label, and
        // nothing is drawn outside the sidebar.
        const trg::Theme theme = trg::Theme::Midnight();
        ui.GoTo(1);
        ui.Frames(3);
        const ImRect scrollbar = ImGui::GetWindowScrollbarRect(sidebar, ImGuiAxis_Y);
        for (int row = 0; row < 4; ++row) {
            CHECK(ui.Row(row).Max.x <= scrollbar.Min.x + 0.5f);
            CHECK(ui.Row(row).Min.x >= sidebar->Pos.x);
        }
        const ImRect play = ui.Row(0);
        const Box badge = ColorBox(sidebar->DrawList, ImGui::ColorConvertFloat4ToU32(theme.warn_dot), play.Min.y, play.Max.y);
        const Box label = ColorBox(sidebar->DrawList, ImGui::ColorConvertFloat4ToU32(theme.text), play.Min.y, play.Max.y);
        const Box selected = ColorBox(sidebar->DrawList, ImGui::ColorConvertFloat4ToU32(theme.accent), ui.Row(1).Min.y - 1.0f,
                                      ui.Row(1).Max.y + 1.0f);
        CHECK(!badge.empty() && !label.empty() && !selected.empty());
        CHECK(badge.x0 >= play.Min.x && badge.x1 <= play.Max.x && badge.y0 >= play.Min.y && badge.y1 <= play.Max.y);
        CHECK(label.x1 < badge.x0 && label.x0 >= play.Min.x);
        CHECK(selected.x1 <= scrollbar.Min.x + 0.5f && selected.x0 >= ui.Row(1).Min.x - 0.5f);
        for (const ImDrawCmd& cmd : sidebar->DrawList->CmdBuffer) {
            CHECK(cmd.ClipRect.x >= sidebar->Pos.x - 0.5f && cmd.ClipRect.y >= sidebar->Pos.y - 0.5f &&
                  cmd.ClipRect.z <= sidebar->Pos.x + sidebar->Size.x + 0.5f &&
                  cmd.ClipRect.w <= sidebar->Pos.y + sidebar->Size.y + 0.5f);
        }

        // The current page is brought into view when it changes.
        ui.GoTo(3);
        ui.Frames(3);
        CHECK(ui.page() == 3 && ui.RowVisible(3) && sidebar->Scroll.y > 0.0f);

        // The wheel over the sidebar scrolls only the sidebar; the scroll then stays where it was left.
        const float body_scroll = ui.body()->Scroll.y;
        ui.Wheel(ImVec2(sidebar->Pos.x + sidebar->Size.x * 0.5f, sidebar->Pos.y + sidebar->Size.y * 0.5f), 5.0f);
        CHECK(sidebar->Scroll.y == 0.0f && ui.body()->Scroll.y == body_scroll);
        ui.Frames(10);
        CHECK(sidebar->Scroll.y == 0.0f && !ui.RowVisible(3) && ui.page() == 3);
        // The wheel over the page scrolls only the page.
        ImGuiWindow* body = ui.body();
        ui.Wheel(ImVec2(body->Pos.x + body->Size.x * 0.5f, body->Pos.y + body->Size.y * 0.5f), -3.0f);
        CHECK(body->Scroll.y > body_scroll && sidebar->Scroll.y == 0.0f);

        // A resize brings the current page back into view.
        ui.Resize(900.0f, 390.0f);
        ui.Frames(3);
        CHECK(ui.RowVisible(3));
        ui.Resize(900.0f, 400.0f);
        ui.Frames(3);

        // A click on a scrolled row opens its page.
        ui.Wheel(ImVec2(sidebar->Pos.x + sidebar->Size.x * 0.5f, sidebar->Pos.y + sidebar->Size.y * 0.5f), -10.0f);
        CHECK(sidebar->Scroll.y == sidebar->ScrollMax.y);
        ui.Click(ui.Row(2).GetCenter());
        CHECK(ui.page() == 2);

        // Keyboard: from a clicked row the arrows walk the list, keeping the focused row in view; Space opens it.
        ui.Wheel(ImVec2(sidebar->Pos.x + 4.0f, sidebar->Pos.y + 4.0f), 10.0f);
        ui.Click(ui.Row(0).GetCenter());
        CHECK(ui.page() == 0 && sidebar->Scroll.y == 0.0f);
        for (int i = 0; i < 3; ++i) {
            ui.Key(ImGuiKey_DownArrow);
        }
        CHECK(ui.RowVisible(3) && ui.page() == 0);
        ui.Key(ImGuiKey_Space);
        CHECK(ui.page() == 3 && ui.RowVisible(3));
        ui.Key(ImGuiKey_UpArrow);
        ui.Key(ImGuiKey_Space);
        CHECK(ui.page() == 2 && ui.RowVisible(2));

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
        for (int i = 0; i < 3; ++i) {
            ui.Key(ImGuiKey_GamepadDpadDown);
        }
        ui.Key(ImGuiKey_GamepadFaceDown);
        CHECK(ui.page() == 3 && ui.RowVisible(3));
        ui.Key(ImGuiKey_GamepadDpadUp);
        ui.Key(ImGuiKey_GamepadFaceDown);
        CHECK(ui.page() == 2 && ui.RowVisible(2));

        // The smallest window the launcher allows keeps a usable list.
        ui.Resize(360.0f, 220.0f);
        ui.GoTo(3);
        ui.Frames(3);
        CHECK(ui.sidebar()->InnerRect.GetHeight() > 0.0f && ui.RowVisible(3));
    }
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
    std::printf("launcher ui tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
