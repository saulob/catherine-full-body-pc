// Launcher window tests: placement and size per display and scale, startup stages and hang notes, the hidden first frame
// and Escape precedence. Dear ImGui and TRG's launcher run without a window or renderer; no SDL call is made.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <imgui.h>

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
                         "SDL_PROP_WINDOW_CREATE_X_NUMBER, plan.rect.left", "SDL_CreateWindowWithProperties(props)",
                         "SDL_SetWindowMinimumSize(window_, plan.min_width, plan.min_height)",
                         "WindowMetricsLine(\"created\", Metrics())"}));
    CHECK(!Contains(host, "SDL_GetDisplayForPoint"));
    // A display or scale change updates the minimum once per wait and tells the launcher to list the displays again.
    const std::string pump = Between(host, "bool LauncherHost::PumpEvents() {", "bool LauncherHost::Idle()");
    CHECK(InOrder(pump, {"case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:", "display_event_ = true;",
                         "SDL_EVENT_DISPLAY_FIRST", "display_event_ = true;"}));
    CHECK(InOrder(Between(host, "void LauncherHost::NoteDisplayChange() {", "class LauncherHost::FirstFrame"),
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

class FakeGraphics final : public LauncherGraphicsOps {
public:
    explicit FakeGraphics(int fail_at) : fail_at_(fail_at) {}
    bool CreateRenderer(std::string_view) override { return fail_at_ != 0; }
    bool CreateImGuiContext() override { return fail_at_ != 1; }
    bool InitImGuiPlatform() override { return fail_at_ != 2; }
    bool InitImGuiRenderer() override { return fail_at_ != 3; }
    void DestroyTextures() override {}
    void ShutdownImGuiRenderer() override {}
    void ShutdownImGuiPlatform() override {}
    void DestroyImGuiContext() override {}
    void DestroyRenderer() override {}
    void DestroyWindow() override {}
    void QuitSdl() override {}
    std::string LastError() override { return "fake"; }

private:
    int fail_at_;
};

void TestStartupFailures() {
    // The window steps the host takes itself: one failed line, and the host returns after it.
    for (const LauncherStage stage : {LauncherStage::kVideo, LauncherStage::kDisplays, LauncherStage::kWindow}) {
        LauncherStartup startup(0);
        const std::optional<std::string> line = startup.Failed(stage, 3 * kMs);
        CHECK(line && Contains(*line, std::string("stage=") + LauncherStageName(stage) + " status=failed") && startup.failed());
    }
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(InOrder(host, {"startup_.Failed(LauncherStage::kVideo", "return false;", "startup_.Failed(LauncherStage::kDisplays",
                         "Close();", "return false;", "startup_.Failed(LauncherStage::kWindow", "Close();", "return false;"}));
    CHECK(InOrder(host, {"GraphicsStartupLines(startup_, opened, MonotonicNs())", "if (!opened.ok()) {", "Close();",
                         "return false;", "startup_.Reached(LauncherStage::kVsync"}));

    // The renderer and each part of Dear ImGui, through the real open sequence: the failed stage and nothing after it.
    const std::vector<std::string_view> order = LauncherRendererOrder(true);
    struct Case {
        int fail_at;
        std::vector<std::string> expect;
    };
    for (const Case& c : {Case{0, {"stage=renderer status=failed step_ms=0 total_ms=0 attempts=1"}},
                          Case{1, {"stage=renderer status=ok step_ms=0 total_ms=0 renderer=software",
                                   "stage=imgui status=failed step_ms=0 total_ms=0 part=imgui_context"}},
                          Case{2, {"stage=renderer status=ok step_ms=0 total_ms=0 renderer=software",
                                   "stage=imgui status=failed step_ms=0 total_ms=0 part=imgui_platform"}},
                          Case{3, {"stage=renderer status=ok step_ms=0 total_ms=0 renderer=software",
                                   "stage=imgui status=failed step_ms=0 total_ms=0 part=imgui_renderer"}},
                          Case{-1, {"stage=renderer status=ok step_ms=0 total_ms=0 renderer=software",
                                    "stage=imgui status=ok step_ms=0 total_ms=0"}}}) {
        LauncherGraphics open;
        open.sdl = open.window = true;
        FakeGraphics ops(c.fail_at);
        const GraphicsOpen opened = OpenLauncherGraphics(open, ops, order);
        LauncherStartup startup(0);
        CHECK(startup.Reached(LauncherStage::kWindow, 0));
        const std::vector<std::string> lines = GraphicsStartupLines(startup, opened, 0);
        CHECK(lines.size() == c.expect.size());
        for (size_t i = 0; i < lines.size() && i < c.expect.size(); ++i) {
            CHECK(lines[i] == "Launcher startup: " + c.expect[i]);
        }
        CHECK(startup.failed() == (c.fail_at >= 0));
        // No later success after a failure: the vsync stage is never reached when the host returns.
        CHECK(opened.ok() == (c.fail_at < 0));
    }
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

class FakeFirstFrame final : public FirstFrameOps {
public:
    std::vector<std::string> events;
    std::vector<std::string> lines;
    std::vector<bool> presents;  // results in order; true when exhausted
    bool visible = false;
    bool hidden_at_present = true;
    int64_t now = 0;
    int64_t build_ns = kMs;
    bool errors = true;

    void Build() override {
        events.push_back("build");
        now += build_ns;
    }
    bool Present() override {
        events.push_back("present");
        hidden_at_present = hidden_at_present && !visible;
        const size_t index = Count("present") - 1;
        return index < presents.size() ? presents[index] : true;
    }
    std::string PresentError() override {
        return errors ? "present failed " + std::to_string(Count("present")) : std::string();
    }
    void Show() override {
        events.push_back("show");
        visible = true;
    }
    int64_t NowNs() override { return now; }
    void Log(const std::string& line) override { lines.push_back(line); }

    size_t Count(const std::string& event) const {
        size_t count = 0;
        for (const std::string& e : events) {
            count += e == event ? 1 : 0;
        }
        return count;
    }
    bool Logged(const std::string& part) const {
        for (const std::string& line : lines) {
            if (Contains(line, part)) {
                return true;
            }
        }
        return false;
    }
};

LauncherStartup AfterPages() {
    LauncherStartup startup(0);
    for (int i = 0; i <= static_cast<int>(LauncherStage::kPages); ++i) {
        startup.Reached(static_cast<LauncherStage>(i), 0);
    }
    return startup;
}

void TestFirstFrameBeforeShow() {
    LauncherStartup startup = AfterPages();
    FakeFirstFrame ops;
    CHECK(RevealAfterFirstFrame(startup, ops, true));
    CHECK((ops.events == std::vector<std::string>{"build", "present", "show"}));
    CHECK(ops.hidden_at_present && ops.visible && ops.Count("show") == 1);
    CHECK(ops.lines.size() == 3);
    CHECK(ops.Logged("stage=first_frame status=ok") && ops.Logged("stage=first_present status=ok") &&
          ops.Logged("attempts=1") && ops.Logged("stage=shown status=ok"));

    // A present that fails once is drawn again hidden; the window appears after the one that worked.
    LauncherStartup retry_startup = AfterPages();
    FakeFirstFrame retry;
    retry.presents = {false, true};
    CHECK(RevealAfterFirstFrame(retry_startup, retry, true));
    CHECK((retry.events == std::vector<std::string>{"build", "present", "build", "present", "show"}));
    CHECK(retry.hidden_at_present && retry.Count("show") == 1 && retry.Logged("attempts=2"));
    CHECK(retry.lines.size() == 3);

    // Recovered on the last attempt: still shown, once.
    LauncherStartup last_startup = AfterPages();
    FakeFirstFrame last;
    last.presents = {false, false, true};
    CHECK(RevealAfterFirstFrame(last_startup, last, true));
    CHECK(last.Count("present") == size_t(kFirstFrameAttempts) && last.Count("show") == 1 && last.hidden_at_present);
    CHECK(last.Logged("stage=first_present status=ok") && last.Logged("attempts=3") && !last_startup.failed());

    // Never presented: never shown, the renderer's error logged, the stage failed and nothing claimed after it.
    LauncherStartup failing_startup = AfterPages();
    FakeFirstFrame failing;
    failing.presents = {false, false, false, true};
    CHECK(!RevealAfterFirstFrame(failing_startup, failing, true));
    CHECK(failing.Count("build") == size_t(kFirstFrameAttempts) && failing.Count("present") == size_t(kFirstFrameAttempts));
    CHECK(failing.Count("show") == 0 && !failing.visible);
    CHECK(failing.Logged("Launcher: cannot present the first frame (present failed 3)"));
    CHECK(failing.Logged("stage=first_present status=failed") && !failing.Logged("stage=first_present status=ok"));
    CHECK(failing.Logged("attempts=3") && !failing.Logged("stage=shown") && failing_startup.failed());
    CHECK(failing_startup.last() == LauncherStage::kFirstPresent);
    FakeFirstFrame silent;
    silent.presents = {false, false, false};
    silent.errors = false;
    LauncherStartup silent_startup = AfterPages();
    CHECK(!RevealAfterFirstFrame(silent_startup, silent, false));
    CHECK(silent.Logged("cannot present the first frame (unknown error)"));

    // Page screenshots: drawn, never shown.
    LauncherStartup hidden_startup = AfterPages();
    FakeFirstFrame hidden;
    CHECK(RevealAfterFirstFrame(hidden_startup, hidden, false));
    CHECK(hidden.Count("show") == 0 && !hidden.visible && !hidden.Logged("stage=shown"));

    // A slow first frame is reported as slow, not failed.
    LauncherStartup slow_startup = AfterPages();
    FakeFirstFrame slow;
    slow.build_ns = 3 * kNsPerSecond;
    CHECK(RevealAfterFirstFrame(slow_startup, slow, true));
    CHECK(slow.Logged("stage=first_frame status=ok step_ms=3000") && slow.Logged("slow=1") && !slow_startup.failed());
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
    CHECK(Contains(host, "RevealAfterFirstFrame(startup_, ops, !hidden_);"));
    const std::string first = Between(host, "class LauncherHost::FirstFrame final", "bool LauncherHost::RevealFirstFrame(");
    CHECK(InOrder(first, {"host_.BeginFrame();", "draw_();", "host_.SubmitFrame(clear_, nullptr);",
                          "return host_.PresentFrame();", "host_.Show();"}));
    CHECK(!Contains(first, "WaitForFrame") && !Contains(first, "Minimized"));
    CHECK(Contains(Between(host, "bool LauncherHost::PresentFrame() {", "bool LauncherHost::Fullscreen()"),
                   "const bool ok = SDL_RenderPresent(renderer_);"));
    CHECK(!Contains(app, ".Show()") && Count(app, "RevealFirstFrame(") == 2);
    const std::string run = Between(app, "bool Run(Outcome& outcome) {", "Outcome Frame() {");
    CHECK(InOrder(run, {"if (!host_.Open(options)) {", "LoadSystemFonts(", "StartupReached(LauncherStage::kFonts",
                        "LoadHeaderArt(host_)", "StartupReached(LauncherStage::kTextures",
                        "std::make_unique<trg::Launcher>(MakeConfig())", "StartupReached(LauncherStage::kPages",
                        "host_.RevealFirstFrame(", "while (outcome == Outcome::kRunning) {", "host_.WaitForFrame()",
                        "host_.Close();"}));
    const std::string explain = Between(app, "CfbLauncherResult PlayOrExplain(", "std::optional<PreviousSession> NotePreviousSession(");
    CHECK(InOrder(explain, {"if (!host.Open(options)) {", "host.RevealFirstFrame(", "while (dialog.open() && host.WaitForFrame())"}));
    // Software only on Windows, released in order: Lote 6 is unchanged.
    CHECK(Contains(host, "LauncherRendererOrder(kWindows)") && Contains(host, "ReleaseLauncherGraphics(graphics_, ops)"));
    CHECK((LauncherRendererOrder(true) == std::vector<std::string_view>{kSoftwareRenderer}));
}

// A window whose first frame never presents is released like any failed start: everything opened, once, never shown.
class FailingWindow final : public LauncherGraphicsOps, public FirstFrameOps {
public:
    std::map<std::string, int> live{{"sdl", 1}, {"window", 1}};
    std::map<std::string, int> released;
    std::vector<std::string> lines;
    bool visible = false;
    int presents = 0;

    bool CreateRenderer(std::string_view) override { return Open("renderer"); }
    bool CreateImGuiContext() override { return Open("imgui"); }
    bool InitImGuiPlatform() override { return Open("imgui_platform"); }
    bool InitImGuiRenderer() override { return Open("imgui_renderer"); }
    void DestroyTextures() override { ++released["textures"]; }
    void ShutdownImGuiRenderer() override { Release("imgui_renderer"); }
    void ShutdownImGuiPlatform() override { Release("imgui_platform"); }
    void DestroyImGuiContext() override { Release("imgui"); }
    void DestroyRenderer() override { Release("renderer"); }
    void DestroyWindow() override { Release("window"); }
    void QuitSdl() override { Release("sdl"); }
    std::string LastError() override { return "fake"; }

    void Build() override {}
    bool Present() override {
        ++presents;
        return false;
    }
    std::string PresentError() override { return "Window surface is invalid"; }
    void Show() override { visible = true; }
    int64_t NowNs() override { return 0; }
    void Log(const std::string& line) override { lines.push_back(line); }

private:
    bool Open(const std::string& name) {
        ++live[name];
        return true;
    }
    void Release(const std::string& name) {
        --live[name];
        ++released[name];
    }
};

void TestPermanentPresentFailureCleanup() {
    FailingWindow window;
    LauncherGraphics open;
    open.sdl = open.window = true;
    CHECK(OpenLauncherGraphics(open, window, LauncherRendererOrder(true)).ok());
    LauncherStartup startup = AfterPages();
    CHECK(!RevealAfterFirstFrame(startup, window, true));
    ReleaseLauncherGraphics(open, window);
    ReleaseLauncherGraphics(open, window);
    CHECK(!window.visible && window.presents == kFirstFrameAttempts);
    for (const auto& [name, count] : window.live) {
        CHECK(count == 0);
    }
    for (const char* name : {"imgui_renderer", "imgui_platform", "imgui", "renderer", "window", "sdl", "textures"}) {
        CHECK(window.released[name] == 1);
    }
    bool error_logged = false;
    for (const std::string& line : window.lines) {
        error_logged = error_logged || line == "Launcher: cannot present the first frame (Window surface is invalid)";
    }
    CHECK(error_logged);

    // The launcher releases its pages and the host, then takes the existing window failure path; so does the
    // explanation window. Nothing stays hidden and running.
    const std::string app = ReadSource("launcher/launcher.cpp");
    CHECK(InOrder(Between(app, "bool Run(Outcome& outcome) {", "Outcome Frame() {"),
                  {"if (!host_.RevealFirstFrame(", "launcher_.reset();", "host_.Close();", "return false;",
                   "while (outcome == Outcome::kRunning) {"}));
    CHECK(InOrder(app, {"if (!app.Run(outcome)) {", "could not open its window",
                        "return ready ? PlayOrExplain(*config) : CFB_LAUNCHER_QUIT;"}));
    CHECK(InOrder(Between(app, "CfbLauncherResult PlayOrExplain(", "std::optional<PreviousSession> NotePreviousSession("),
                  {"if (!host.RevealFirstFrame(", "host.Close();", "return CFB_LAUNCHER_BLOCKED;"}));
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(InOrder(Between(host, "bool LauncherHost::PresentFrame() {", "bool LauncherHost::Fullscreen()"),
                  {"SDL_ClearError();", "SDL_RenderPresent(renderer_);", "if (!ok) {", "present_error_ ="}));
    CHECK(Contains(host, "return RevealAfterFirstFrame(startup_, ops, !hidden_);"));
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
    std::printf("launcher ui tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
