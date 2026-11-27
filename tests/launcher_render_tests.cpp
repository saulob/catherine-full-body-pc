// Launcher renderer and loop tests: renderer order, open and release order with fake SDL calls, the 60 Hz frame cap,
// minimized behavior and loop telemetry on a simulated clock. No window, no SDL, no renderer.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "frame_pacer.h"
#include "launcher_renderer.h"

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

constexpr int64_t kT = kLauncherFrameNs;
constexpr int64_t kMs = kNsPerMs;
constexpr int64_t kSecond = kNsPerSecond;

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

// ---- Renderer selection and lifetime ----

class FakeGraphics final : public LauncherGraphicsOps {
public:
    std::vector<std::string> calls;
    std::set<std::string> failing;
    std::map<std::string, int> live;
    int misuse = 0;

    // What the host opens before the renderer.
    void OpenWindow(LauncherGraphics& open) {
        Acquire("sdl");
        Acquire("window");
        open.sdl = open.window = true;
    }

    bool CreateRenderer(std::string_view name) override {
        const std::string call = "create:" + RendererAttemptLabel(name);
        calls.push_back(call);
        Require("window");
        if (live["renderer"] != 0) {
            ++misuse;
        }
        return Step(call, "renderer");
    }
    bool CreateImGuiContext() override { return Step("imgui_context", "imgui", "renderer"); }
    bool InitImGuiPlatform() override { return Step("imgui_platform", "imgui_platform", "imgui"); }
    bool InitImGuiRenderer() override { return Step("imgui_renderer", "imgui_renderer", "imgui"); }

    void DestroyTextures() override {
        calls.push_back("destroy_textures");
        Require("renderer");
    }
    void ShutdownImGuiRenderer() override { Release("shutdown_imgui_renderer", "imgui_renderer", {"imgui", "renderer"}); }
    void ShutdownImGuiPlatform() override { Release("shutdown_imgui_platform", "imgui_platform", {"imgui"}); }
    void DestroyImGuiContext() override {
        Forbid({"imgui_platform", "imgui_renderer"});
        Release("destroy_imgui_context", "imgui", {});
    }
    void DestroyRenderer() override {
        Forbid({"imgui", "imgui_platform", "imgui_renderer"});
        Release("destroy_renderer", "renderer", {"window"});
    }
    void DestroyWindow() override {
        Forbid({"renderer"});
        Release("destroy_window", "window", {"sdl"});
    }
    void QuitSdl() override {
        Forbid({"window", "renderer", "imgui"});
        Release("quit_sdl", "sdl", {});
    }
    std::string LastError() override { return "fake failure"; }

    bool AllReleased() const {
        for (const auto& [name, count] : live) {
            if (count != 0) {
                return false;
            }
        }
        return true;
    }

private:
    bool Step(const std::string& call, const std::string& resource, const std::string& needs = "") {
        if (call.rfind("create:", 0) != 0) {
            calls.push_back(call);
        }
        if (!needs.empty()) {
            Require(needs);
        }
        if (failing.count(call)) {
            return false;
        }
        Acquire(resource);
        return true;
    }
    void Acquire(const std::string& resource) {
        if (live[resource]++ != 0) {
            ++misuse;
        }
    }
    void Require(const std::string& resource) {
        if (live[resource] != 1) {
            ++misuse;
        }
    }
    void Forbid(const std::vector<std::string>& resources) {
        for (const std::string& resource : resources) {
            if (live[resource] != 0) {
                ++misuse;
            }
        }
    }
    void Release(const std::string& call, const std::string& resource, const std::vector<std::string>& needs) {
        calls.push_back(call);
        for (const std::string& need : needs) {
            Require(need);
        }
        if (live[resource]-- != 1) {
            ++misuse;
        }
    }
};

const std::vector<std::string> kFullRelease = {"destroy_textures",      "shutdown_imgui_renderer", "shutdown_imgui_platform",
                                               "destroy_imgui_context", "destroy_renderer",        "destroy_window",
                                               "quit_sdl"};

std::vector<std::string> CallsFrom(const FakeGraphics& fake, size_t first) {
    return {fake.calls.begin() + static_cast<long>(first), fake.calls.end()};
}

void TestRendererOrder() {
    const std::vector<std::string_view> windows = LauncherRendererOrder(true);
    CHECK(windows.size() == 1);
    CHECK(windows.front() == "software");
    for (const std::string_view name : windows) {
        CHECK(name.find("direct3d") == std::string_view::npos);
        CHECK(!name.empty());
    }
    const std::vector<std::string_view> elsewhere = LauncherRendererOrder(false);
    CHECK(elsewhere.size() == 2);
    CHECK(elsewhere.front().empty());
    CHECK(elsewhere.back() == "software");
    CHECK(RendererAttemptLabel("") == "accelerated");
    CHECK(RendererAttemptLabel("software") == "software");
}

void TestWindowsDefaultOpensSoftwareOnly() {
    FakeGraphics fake;
    LauncherGraphics open;
    fake.OpenWindow(open);
    const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(true));
    CHECK(opened.ok());
    CHECK(opened.renderer == "software");
    CHECK(!opened.fallback);
    CHECK(opened.failed.empty());
    CHECK((fake.calls == std::vector<std::string>{"create:software", "imgui_context", "imgui_platform", "imgui_renderer"}));
    for (const std::string& call : fake.calls) {
        CHECK(call.find("direct3d") == std::string::npos);
        CHECK(call != "create:accelerated");
    }
    CHECK(open.renderer && open.imgui && open.imgui_platform && open.imgui_renderer);

    const size_t before = fake.calls.size();
    ReleaseLauncherGraphics(open, fake);
    CHECK(CallsFrom(fake, before) == kFullRelease);
    CHECK(fake.AllReleased());
    CHECK(fake.misuse == 0);
    CHECK(!open.sdl && !open.window && !open.renderer && !open.imgui && !open.imgui_platform && !open.imgui_renderer);
}

void TestAcceleratedFailureFallsBackToSoftware() {
    FakeGraphics fake;
    fake.failing.insert("create:accelerated");
    LauncherGraphics open;
    fake.OpenWindow(open);
    const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(false));
    CHECK(opened.ok());
    CHECK(opened.renderer == "software");
    CHECK(opened.fallback);
    CHECK(opened.failed.size() == 1);
    CHECK(opened.failed.size() == 1 && opened.failed[0].name == "accelerated" && opened.failed[0].error == "fake failure");
    CHECK((fake.calls == std::vector<std::string>{"create:accelerated", "create:software", "imgui_context", "imgui_platform",
                                                   "imgui_renderer"}));
    const std::string line = RendererSelectedLine("software", LauncherRendererOrder(false), opened);
    CHECK(line == "Launcher telemetry: renderer_selected renderer=software order=accelerated,software fallback=1 "
                  "fallback_from=accelerated");
    ReleaseLauncherGraphics(open, fake);
    CHECK(fake.AllReleased());
    CHECK(fake.misuse == 0);
}

void TestAcceleratedSuccessHasNoFallback() {
    FakeGraphics fake;
    LauncherGraphics open;
    fake.OpenWindow(open);
    const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(false));
    CHECK(opened.ok() && !opened.fallback && opened.renderer == "accelerated");
    CHECK(Count([&] {
              std::string all;
              for (const std::string& call : fake.calls) {
                  all += call + ";";
              }
              return all;
          }(),
              "create:") == 1);
    ReleaseLauncherGraphics(open, fake);
    CHECK(fake.AllReleased() && fake.misuse == 0);
}

void TestNoRendererReleasesWindowAndSdlOnly() {
    for (const bool windows : {true, false}) {
        FakeGraphics fake;
        fake.failing = {"create:accelerated", "create:software"};
        LauncherGraphics open;
        fake.OpenWindow(open);
        const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(windows));
        CHECK(!opened.ok());
        CHECK(opened.failure == GraphicsStage::kRenderer);
        CHECK(opened.failed.size() == LauncherRendererOrder(windows).size());
        CHECK(!open.renderer && !open.imgui);
        const size_t before = fake.calls.size();
        ReleaseLauncherGraphics(open, fake);
        CHECK((CallsFrom(fake, before) == std::vector<std::string>{"destroy_window", "quit_sdl"}));
        CHECK(fake.AllReleased());
        CHECK(fake.misuse == 0);
    }
}

void TestPartialInitFailureReleasesOnlyWhatOpened() {
    struct Case {
        std::string failing;
        GraphicsStage stage;
        std::vector<std::string> release;
    };
    const std::vector<Case> cases = {
        {"imgui_context", GraphicsStage::kImGuiContext, {"destroy_textures", "destroy_renderer", "destroy_window", "quit_sdl"}},
        {"imgui_platform",
         GraphicsStage::kImGuiPlatform,
         {"destroy_textures", "destroy_imgui_context", "destroy_renderer", "destroy_window", "quit_sdl"}},
        {"imgui_renderer",
         GraphicsStage::kImGuiRenderer,
         {"destroy_textures", "shutdown_imgui_platform", "destroy_imgui_context", "destroy_renderer", "destroy_window",
          "quit_sdl"}},
    };
    for (const Case& c : cases) {
        FakeGraphics fake;
        fake.failing.insert(c.failing);
        LauncherGraphics open;
        fake.OpenWindow(open);
        const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(true));
        CHECK(!opened.ok());
        CHECK(opened.failure == c.stage);
        CHECK(std::string(GraphicsStageName(c.stage)) == c.failing);
        CHECK(fake.calls.back() == c.failing);
        const size_t before = fake.calls.size();
        ReleaseLauncherGraphics(open, fake);
        CHECK(CallsFrom(fake, before) == c.release);
        CHECK(fake.AllReleased());
        CHECK(fake.misuse == 0);
    }
}

void TestReleaseIsNotRepeated() {
    FakeGraphics fake;
    LauncherGraphics open;
    fake.OpenWindow(open);
    CHECK(OpenLauncherGraphics(open, fake, LauncherRendererOrder(true)).ok());
    ReleaseLauncherGraphics(open, fake);
    const size_t after_first = fake.calls.size();
    ReleaseLauncherGraphics(open, fake);
    ReleaseLauncherGraphics(open, fake);
    CHECK(fake.calls.size() == after_first);
    CHECK(fake.misuse == 0);

    // Nothing opened (SDL video failed): nothing released.
    FakeGraphics none;
    LauncherGraphics closed;
    ReleaseLauncherGraphics(closed, none);
    CHECK(none.calls.empty());

    // SDL without a window (no display found): only SDL.
    FakeGraphics sdl_only;
    LauncherGraphics sdl;
    sdl.sdl = true;
    sdl_only.live["sdl"] = 1;
    ReleaseLauncherGraphics(sdl, sdl_only);
    CHECK((sdl_only.calls == std::vector<std::string>{"quit_sdl"}));
    CHECK(sdl_only.AllReleased() && sdl_only.misuse == 0);
}

void TestHostWiring() {
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(!host.empty());
    CHECK(Contains(host, "LauncherRendererOrder(kWindows)"));
    CHECK(Contains(host, "OpenLauncherGraphics(graphics_, ops, order)"));
    CHECK(Contains(host, "ReleaseLauncherGraphics(graphics_, ops)"));
    CHECK(Count(host, "SDL_CreateRenderer(") == 1);
    CHECK(Count(host, "SDL_DestroyRenderer(") == 1);
    CHECK(Count(host, "SDL_DestroyWindow(") == 1);
    CHECK(Count(host, "SDL_Quit()") == 1);
    CHECK(Count(host, "ImGui_ImplSDLRenderer3_Shutdown()") == 1);
    CHECK(!Contains(host, "direct3d"));
    CHECK(!Contains(host, "SDL_HINT_RENDER_DRIVER"));
    CHECK(!Contains(host, "LoadLibrary"));
    CHECK(!Contains(host, "getenv"));
    CHECK(Contains(host, "SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, \"0\", SDL_HINT_OVERRIDE)"));
    CHECK(Contains(host, "kWindows && name == kSoftwareRenderer"));

    // One limiter: the loop's sleep. Simulated VSync is turned off by DecideVsync.
    CHECK(Count(host, "SDL_Delay") == 1);
    CHECK(Contains(host, "SDL_DelayNS(static_cast<Uint64>(ns))"));
    CHECK(Contains(host, "DecideVsync(set, value, software, surface_vsync)"));
    CHECK(Contains(host, "if (state.turn_off) {\n        SDL_SetRenderVSync(renderer_, 0);"));
    CHECK(Contains(host, "loop_.WaitForFrame(ops)"));
    CHECK(Contains(host, "loop_.FrameDrawn(ops, presented,"));
    CHECK(Contains(host, "GetThreadTimes(GetCurrentThread()"));
    CHECK(!Contains(host, "GetProcessTimes"));

    const std::string launcher = ReadSource("launcher/launcher.cpp");
    CHECK(Contains(launcher, "if (!host_.WaitForFrame()) {"));
    CHECK(Contains(launcher, "while (dialog.open() && host.WaitForFrame()) {"));
    CHECK(!Contains(launcher, "PumpEvents"));
    CHECK(!Contains(launcher, "Minimized()"));
    CHECK(!Contains(launcher, "SDL_Delay"));

    // The game's window and Vulkan presenter are not paced by the launcher.
    for (const char* path : {"gpu/shim/window.cpp", "gpu/shim/cfbgpu.cpp"}) {
        const std::string game = ReadSource(path);
        CHECK(!game.empty());
        CHECK(!Contains(game, "frame_pacer.h"));
        CHECK(!Contains(game, "LauncherLoop"));
        CHECK(!Contains(game, "SDL_CreateRenderer"));
    }
}

void TestVsyncDecision() {
    // Windows GDI software renderer: SDL would only simulate VSync, so it is turned off.
    VsyncState gdi = DecideVsync(true, 1, true, false);
    CHECK(gdi.requested && !gdi.effective && gdi.turn_off);
    CHECK(PacingModeLine("software", gdi) == "Launcher telemetry: frame_pacing renderer=software requested_vsync=1 "
                                             "effective_vsync=0 pacing=frame_cap target_hz=60");
    VsyncState surface = DecideVsync(true, 1, true, true);
    CHECK(surface.effective && !surface.turn_off);
    VsyncState accelerated = DecideVsync(true, 1, false, false);
    CHECK(accelerated.effective && !accelerated.turn_off);
    VsyncState refused = DecideVsync(false, 0, false, false);
    CHECK(!refused.effective && !refused.turn_off);
    VsyncState adaptive = DecideVsync(true, -1, false, false);
    CHECK(!adaptive.effective && adaptive.turn_off);
}

// ---- Loop on a simulated clock ----

struct Interval {
    int64_t begin = 0;
    int64_t end = 0;
};

class SimPlatform final : public LoopPlatform {
public:
    int64_t now = 7 * kSecond + 123'457;  // not on any frame grid
    int64_t cpu = 0;
    bool cpu_available = true;
    int64_t close_at = std::numeric_limits<int64_t>::max();
    int64_t oversleep_ns = 0;
    std::vector<Interval> minimized;
    int64_t pumps = 0;
    int64_t sleeps = 0;
    int64_t slept_ns = 0;
    int64_t cpu_queries = 0;
    int64_t bad_sleeps = 0;
    std::vector<int64_t> pump_times;
    std::vector<std::string> logs;

    bool PumpEvents() override {
        ++pumps;
        pump_times.push_back(now);
        return now < close_at;
    }
    bool Minimized() override {
        for (const Interval& interval : minimized) {
            if (now >= interval.begin && now < interval.end) {
                return true;
            }
        }
        return false;
    }
    int64_t NowNs() override { return now; }
    void SleepNs(int64_t ns) override {
        ++sleeps;
        bad_sleeps += ns <= 0 || ns > kMinimizedSleepNs ? 1 : 0;
        slept_ns += ns;
        now += ns + oversleep_ns;
        cpu += 2'000;  // waking costs a little CPU
    }
    int64_t ThreadCpuNs() override {
        ++cpu_queries;
        return cpu_available ? cpu : -1;
    }
    void Log(const std::string& line) override { logs.push_back(line); }

    bool MinimizedAt(int64_t t) const {
        for (const Interval& interval : minimized) {
            if (t >= interval.begin && t < interval.end) {
                return true;
            }
        }
        return false;
    }
    size_t LogsWith(const std::string& token) const {
        size_t count = 0;
        for (const std::string& line : logs) {
            count += Contains(line, token) ? 1 : 0;
        }
        return count;
    }
    std::string FirstLogWith(const std::string& token) const {
        for (const std::string& line : logs) {
            if (Contains(line, token)) {
                return line;
            }
        }
        return {};
    }
};

// What one frame costs. `present` gets the time present starts and returns how long it takes (blocking or not).
struct FrameCost {
    int64_t build_ns = 1 * kMs;
    int64_t submit_ns = 500'000;
    std::function<int64_t(int64_t frame, int64_t start)> present = [](int64_t, int64_t) { return 500'000; };
    std::function<int64_t(int64_t frame)> stall = [](int64_t) { return 0; };  // extra build time
};

struct RunResult {
    std::vector<int64_t> starts;
    bool closed = false;
};

// Drives the loop like LauncherHost: wait, build, submit, present, report.
RunResult Run(LauncherLoop& loop, SimPlatform& platform, int64_t duration, const FrameCost& cost = {}) {
    RunResult result;
    const int64_t end = platform.now + duration;
    while (platform.now < end) {
        if (!loop.WaitForFrame(platform)) {
            result.closed = true;
            break;
        }
        const int64_t frame = static_cast<int64_t>(result.starts.size());
        result.starts.push_back(platform.now);
        const int64_t build = cost.build_ns + cost.stall(frame);
        platform.now += build + cost.submit_ns;
        platform.cpu += build + cost.submit_ns;
        const int64_t present = cost.present(frame, platform.now);
        platform.now += present;
        loop.FrameDrawn(platform, platform.now, {build, cost.submit_ns, present});
    }
    return result;
}

int64_t MinGap(const std::vector<int64_t>& starts, size_t from = 1) {
    int64_t gap = std::numeric_limits<int64_t>::max();
    for (size_t i = std::max<size_t>(from, 1); i < starts.size(); ++i) {
        gap = std::min(gap, starts[i] - starts[i - 1]);
    }
    return gap;
}

// No three frames ever start within one frame interval: no catch-up burst.
bool NoBurst(const std::vector<int64_t>& starts) {
    for (size_t i = 2; i < starts.size(); ++i) {
        if (starts[i] - starts[i - 2] < kT) {
            return false;
        }
    }
    return true;
}

size_t FramesBetween(const std::vector<int64_t>& starts, int64_t begin, int64_t end) {
    size_t count = 0;
    for (const int64_t start : starts) {
        count += start >= begin && start < end ? 1 : 0;
    }
    return count;
}

void TestPacerDeadlines() {
    CHECK(kLauncherTargetHz == 60);
    CHECK(kT == 16'666'666);

    FramePacer pacer;
    CHECK(pacer.Next(1000).draw);
    FrameWait wait = pacer.Next(1000 + 5 * kMs);
    CHECK(!wait.draw && wait.wait_ns == kT - 5 * kMs);
    CHECK(pacer.Next(1000 + kT).draw);
    wait = pacer.Next(1000 + kT + 1);
    CHECK(!wait.draw && wait.wait_ns == kT - 1);

    // A deadline more than one interval ahead (the clock went back) starts over instead of waiting long.
    FramePacer back;
    back.Next(10 * kSecond);
    wait = back.Next(9 * kSecond);
    CHECK(!wait.draw && wait.wait_ns == kT);

    // Interval 0 (hidden screenshots) never waits.
    FramePacer free(0);
    for (int i = 0; i < 100; ++i) {
        CHECK(free.Next(i).draw);
    }
}

void TestFractionalIntervalsKeepLongTermRate() {
    for (const int64_t interval : {kT, kNsPerSecond / 144, kNsPerSecond / 7, int64_t(16'683'333)}) {
        FramePacer pacer(interval);
        int64_t now = 3 * kSecond + 777;
        const int64_t end = now + 3600 * kSecond;
        int64_t frames = 0;
        while (now < end) {
            const FrameWait next = pacer.Next(now);
            if (next.draw) {
                ++frames;
                now += 1 * kMs < interval ? 1 * kMs : interval / 2;
            } else {
                now += next.wait_ns;
            }
        }
        const int64_t expected = 3600 * kSecond / interval;
        CHECK(frames >= expected - 1 && frames <= expected + 1);
    }
}

void TestFastRendererCappedAt60() {
    SimPlatform platform;
    LauncherLoop loop;
    loop.SetRenderer("software");
    const RunResult run = Run(loop, platform, 60 * kSecond);
    CHECK(run.starts.size() >= 3599 && run.starts.size() <= 3601);
    CHECK(MinGap(run.starts) >= kT - 1);
    int64_t max_gap = 0;
    for (size_t i = 1; i < run.starts.size(); ++i) {
        max_gap = std::max(max_gap, run.starts[i] - run.starts[i - 1]);
    }
    CHECK(max_gap <= kT + 1);
    CHECK(platform.bad_sleeps == 0);
    // At most one pump without a sleep before each frame: no busy wait.
    CHECK(platform.pumps <= 2 * static_cast<int64_t>(run.starts.size()) + 1);
    CHECK(platform.sleeps <= static_cast<int64_t>(run.starts.size()));
}

void TestLongTermDriftWithTimerOvershoot() {
    for (const int64_t overshoot : {int64_t(0), int64_t(500'000), int64_t(1'900'000)}) {
        SimPlatform platform;
        platform.oversleep_ns = overshoot;
        LauncherLoop loop;
        const RunResult run = Run(loop, platform, 3600 * kSecond);
        CHECK(run.starts.size() >= 215999 && run.starts.size() <= 216001);
        CHECK(NoBurst(run.starts));
        CHECK(platform.bad_sleeps == 0);
    }
}

void TestSlowRendererNeverSleeps() {
    SimPlatform platform;
    LauncherLoop loop;
    FrameCost cost;
    cost.build_ns = 20 * kMs;
    cost.submit_ns = 3 * kMs;
    cost.present = [](int64_t, int64_t) { return 2 * kMs; };
    const RunResult run = Run(loop, platform, 10 * kSecond, cost);
    CHECK(run.starts.size() >= 399 && run.starts.size() <= 401);
    CHECK(MinGap(run.starts) == 25 * kMs);
    CHECK(platform.sleeps == 0);
    CHECK(platform.pumps == static_cast<int64_t>(run.starts.size()));
}

int64_t BlockUntilVsync(int64_t start, int64_t period, int64_t phase) {
    const int64_t next = ((start - phase) / period + 1) * period + phase;
    return next - start;
}

void TestBlockingPresentation() {
    // A 60 Hz display that blocks in present: the cap adds no extra frame of delay and never halves the rate.
    for (const int64_t period : {int64_t(16'666'667), int64_t(16'683'350)}) {
        SimPlatform platform;
        LauncherLoop loop;
        FrameCost cost;
        cost.present = [period](int64_t, int64_t start) { return BlockUntilVsync(start, period, 3 * kMs); };
        const RunResult run = Run(loop, platform, 60 * kSecond, cost);
        const double hz = double(run.starts.size()) * double(kSecond) / double(60 * kSecond);
        CHECK(hz >= double(kSecond) / double(period) - 0.1);
        CHECK(hz <= 60.05);
        // The cap's sleep only replaces time present would have blocked: it never costs a display refresh.
        int64_t max_gap = 0;
        for (size_t i = 2; i < run.starts.size(); ++i) {
            max_gap = std::max(max_gap, run.starts[i] - run.starts[i - 1]);
        }
        CHECK(max_gap <= period + 1);
        CHECK(NoBurst(run.starts));
    }
    // A 144 Hz display that blocks: still capped at 60.
    SimPlatform platform;
    LauncherLoop loop;
    FrameCost cost;
    cost.present = [](int64_t, int64_t start) { return BlockUntilVsync(start, kNsPerSecond / 144, 1 * kMs); };
    const RunResult run = Run(loop, platform, 60 * kSecond, cost);
    CHECK(run.starts.size() >= 3595 && run.starts.size() <= 3601);
    CHECK(MinGap(run.starts) >= kT - kNsPerSecond / 144);
    CHECK(NoBurst(run.starts));
}

void TestShortAndLongStalls() {
    for (const int64_t stall : {int64_t(5 * kMs), int64_t(30 * kMs), int64_t(500 * kMs), int64_t(3 * kSecond)}) {
        SimPlatform platform;
        LauncherLoop loop;
        FrameCost cost;
        constexpr int64_t stalled_frame = 120;
        cost.stall = [stall](int64_t frame) { return frame == stalled_frame ? stall : 0; };
        const RunResult run = Run(loop, platform, 20 * kSecond, cost);
        CHECK(NoBurst(run.starts));
        CHECK(platform.bad_sleeps == 0);
        // Right after the stall: one late frame, then the cap again; a short stall's debt is not repaid twice.
        const int64_t after = run.starts[stalled_frame + 1];
        CHECK(FramesBetween(run.starts, after, after + kT) <= 2);
        CHECK(FramesBetween(run.starts, after, after + kSecond) <= 61);
        // A frame a whole interval late or more starts a new schedule instead of repaying it.
        if (stall + cost.build_ns + cost.submit_ns >= 2 * kT) {
            CHECK(run.starts[stalled_frame + 2] - run.starts[stalled_frame + 1] == kT);
        }
    }
    // Irregular stalls of every size never produce a burst or drift above 60 Hz.
    SimPlatform platform;
    LauncherLoop loop;
    FrameCost cost;
    cost.stall = [](int64_t frame) { return ((frame * 7919) % 97) * kMs / 3; };
    const RunResult run = Run(loop, platform, 120 * kSecond, cost);
    CHECK(NoBurst(run.starts));
    CHECK(run.starts.size() <= 120 * 60 + 1);
}

void TestMinimizedStopsRenderingAndKeepsEvents() {
    SimPlatform platform;
    const int64_t begin = platform.now + 2 * kSecond;
    const int64_t end = begin + 3 * kSecond;
    platform.minimized.push_back({begin, end});
    LauncherLoop loop;
    const RunResult run = Run(loop, platform, 6 * kSecond);
    CHECK(FramesBetween(run.starts, begin, end) == 0);
    for (const int64_t start : run.starts) {
        CHECK(!platform.MinimizedAt(start));
    }
    // Events keep being handled every 30 ms, and no more often.
    int64_t pumps = 0;
    int64_t previous = 0;
    int64_t max_pump_gap = 0;
    for (const int64_t at : platform.pump_times) {
        if (at >= begin && at < end) {
            ++pumps;
            if (previous) {
                max_pump_gap = std::max(max_pump_gap, at - previous);
            }
            previous = at;
        }
    }
    CHECK(pumps >= 3 * kSecond / kMinimizedSleepNs - 1 && pumps <= 3 * kSecond / kMinimizedSleepNs + 2);
    CHECK(max_pump_gap <= kMinimizedSleepNs);
    CHECK(platform.bad_sleeps == 0);
    // CPU and wakeups while minimized: one sleep per 30 ms instead of one frame per 16.7 ms.
    CHECK(FramesBetween(platform.pump_times, begin, end) < FramesBetween(run.starts, platform.now - kSecond, platform.now) * 3);
}

void TestRestoreResumesAtOnceWithoutCatchUp() {
    SimPlatform platform;
    const int64_t begin = platform.now + 1 * kSecond + 3 * kMs;
    const int64_t end = begin + 2 * kSecond + 7 * kMs;
    platform.minimized.push_back({begin, end});
    LauncherLoop loop;
    const RunResult run = Run(loop, platform, 5 * kSecond);
    size_t first_after = 0;
    while (first_after < run.starts.size() && run.starts[first_after] < end) {
        ++first_after;
    }
    CHECK(first_after < run.starts.size());
    // Drawn at the first poll after restore, at most one minimized sleep after it.
    CHECK(run.starts[first_after] - end < kMinimizedSleepNs);
    // The schedule starts over: the next frame is one interval later, not a burst of missed frames.
    CHECK(run.starts[first_after + 1] - run.starts[first_after] == kT);
    CHECK(FramesBetween(run.starts, end, end + kSecond) <= 61);
    CHECK(NoBurst(run.starts));
    CHECK(platform.LogsWith("window_minimized transition=1 visible_ms=") == 1);
    CHECK(platform.LogsWith("window_restored transition=2 minimized_ms=20") == 1);
}

void TestCloseStaysResponsive() {
    // While visible: the close is seen at the next poll, within one frame interval.
    SimPlatform visible;
    visible.close_at = visible.now + kSecond + 4 * kMs;
    LauncherLoop loop;
    RunResult run = Run(loop, visible, 10 * kSecond);
    CHECK(run.closed);
    CHECK(visible.now - visible.close_at <= kT);

    // While minimized: within one minimized sleep.
    SimPlatform minimized;
    minimized.minimized.push_back({minimized.now + kSecond, minimized.now + 100 * kSecond});
    minimized.close_at = minimized.now + 5 * kSecond + 11 * kMs;
    LauncherLoop minimized_loop;
    run = Run(minimized_loop, minimized, 60 * kSecond);
    CHECK(run.closed);
    CHECK(minimized.now - minimized.close_at <= kMinimizedSleepNs);
}

void TestRepeatedMinimizeRestore() {
    SimPlatform platform;
    int64_t at = platform.now + 500 * kMs;
    for (int i = 0; i < 50; ++i) {
        platform.minimized.push_back({at, at + 300 * kMs + i * kMs});
        at += 700 * kMs + i * kMs;
    }
    LauncherLoop loop;
    const RunResult run = Run(loop, platform, at - platform.now + kSecond);
    for (const int64_t start : run.starts) {
        CHECK(!platform.MinimizedAt(start));
    }
    CHECK(NoBurst(run.starts));
    CHECK(platform.bad_sleeps == 0);
    for (const Interval& interval : platform.minimized) {
        size_t first = 0;
        while (first < run.starts.size() && run.starts[first] < interval.end) {
            ++first;
        }
        CHECK(first + 1 < run.starts.size());
        if (first + 1 < run.starts.size()) {
            CHECK(run.starts[first] - interval.end < kMinimizedSleepNs);
            CHECK(run.starts[first + 1] - run.starts[first] == kT);
        }
    }
    // Bounded log: 16 transitions, the last says the rest are not logged.
    CHECK(platform.LogsWith("Launcher telemetry: window_") == static_cast<size_t>(VisibilityLog::kLoggedTransitions));
    CHECK(platform.LogsWith("further_transitions=not_logged") == 1);
    CHECK(platform.LogsWith("transition=17") == 0);
    // Minimized intervals are never sampled: the frame cap is never reported as exceeded.
    CHECK(platform.LogsWith("launcher_frame_pacing_excessive") == 0);
    CHECK(platform.LogsWith("launcher_present_stall") == 0);
}

// ---- Telemetry ----

void TestSampleFrequencyAndTimes() {
    SimPlatform platform;
    LauncherLoop loop;
    loop.SetRenderer("software");
    FrameCost cost;
    cost.build_ns = 2 * kMs;
    cost.submit_ns = 1 * kMs;
    cost.present = [](int64_t, int64_t) { return 3 * kMs; };
    Run(loop, platform, 60 * kSecond, cost);
    CHECK(platform.LogsWith("loop_sample") == 1);
    const std::string line = platform.FirstLogWith("loop_sample");
    CHECK(Contains(line, "Launcher telemetry: loop_sample renderer=software frames="));
    CHECK(Contains(line, "effective_hz=60.0"));
    CHECK(Contains(line, "avg_build_ms=2.0 avg_submit_ms=1.0 avg_present_ms=3.0"));
    // 6 ms of each 16.7 ms frame is spent drawing; the rest is the cap's wait.
    CHECK(Contains(line, "avg_wait_ms=10.7"));
    CHECK(Contains(line, "present_pct=18 wait_pct=63"));
    // UI thread CPU: building and submitting (3 ms per frame) plus wakeups, not the wall-clock present time.
    CHECK(Contains(line, "ui_thread_cpu_pct=18"));
    // The CPU time is read when a 5 s window starts or ends, never per frame.
    CHECK(platform.cpu_queries >= 10 && platform.cpu_queries <= 12);
    CHECK(platform.logs.size() == 1);
}

void TestMonitorDirectly() {
    LoopMonitor monitor;
    int64_t cpu_calls = 0;
    int64_t cpu = 0;
    const auto cpu_ns = [&] {
        ++cpu_calls;
        return cpu;
    };
    int64_t now = 0;
    std::vector<LoopSample> samples;
    // 200 Hz frames with 1 ms build, 1 ms submit, 1 ms present: above the cap.
    for (int i = 0; i < 200 * 30; ++i) {
        now += 5 * kMs;
        cpu += 2 * kMs;
        if (const auto sample = monitor.FrameDrawn(now, {1 * kMs, 1 * kMs, 1 * kMs}, cpu_ns)) {
            samples.push_back(*sample);
        }
    }
    // 30 s: 5 s of warmup, then four whole 5 s windows.
    CHECK(samples.size() == 4);
    CHECK(samples[0].first && !samples[1].first);
    CHECK(samples[0].frames == 1000);
    CHECK(samples[1].frames == 1000);  // windows are counted separately
    CHECK(samples[0].hz > 199.0 && samples[0].hz < 201.0);
    CHECK(samples[0].cpu_pct == 40);
    CHECK(samples[0].total.build_ns == 1000 * kMs);
    CHECK(samples[0].excessive_rate);
    for (size_t i = 1; i < samples.size(); ++i) {
        CHECK(!samples[i].excessive_rate);  // reported once
    }
    CHECK(cpu_calls == 5);  // the first window's start, then one per sample: not 6000 per-frame reads
    CHECK(Contains(ExcessiveRateLine("Direct3D 11", samples[0]),
                   "event=launcher_frame_pacing_excessive target_hz=60 renderer=direct3d_11 frames=1000"));

    // Reset (minimized) starts a new warmup; the minimized time is not in the next sample.
    monitor.Reset();
    now += 100 * kSecond;
    int64_t warm = 0;
    std::optional<LoopSample> next;
    while (!next) {
        now += kT;
        ++warm;
        next = monitor.FrameDrawn(now, {1 * kMs, 1 * kMs, 1 * kMs}, cpu_ns);
    }
    CHECK(next->elapsed_ns < LoopMonitor::kWindowNs + kT);
    CHECK(warm * kT >= LoopMonitor::kWarmupNs + LoopMonitor::kWindowNs);
    CHECK(next->hz > 59.0 && next->hz < 61.0);
    CHECK(!next->excessive_rate && !next->present_stall && !next->first);
}

void TestPresentStallReportedOnce() {
    SimPlatform platform;
    LauncherLoop loop;
    loop.SetRenderer("software");
    FrameCost cost;
    cost.present = [](int64_t, int64_t) { return 80 * kMs; };
    Run(loop, platform, 120 * kSecond, cost);
    CHECK(platform.LogsWith("event=launcher_present_stall") == 1);
    const std::string line = platform.FirstLogWith("event=launcher_present_stall");
    CHECK(Contains(line, "max_present_ms=80.0"));
    CHECK(Contains(line, "threshold_ms=50"));
    CHECK(platform.LogsWith("launcher_frame_pacing_excessive") == 0);
    CHECK(platform.logs.size() == 2);  // the first sample and the stall
}

void TestIntentionalIdleIsNotAStall() {
    SimPlatform platform;
    LauncherLoop loop;
    Run(loop, platform, 60 * kSecond);
    const std::string line = platform.FirstLogWith("loop_sample");
    CHECK(Contains(line, "present_pct=3 "));
    CHECK(Contains(line, "wait_pct=8"));
    CHECK(platform.LogsWith("launcher_present_stall") == 0);
    CHECK(platform.LogsWith("launcher_frame_pacing_excessive") == 0);
}

void TestUnavailableCpuTime() {
    SimPlatform platform;
    platform.cpu_available = false;
    LauncherLoop loop;
    Run(loop, platform, 20 * kSecond);
    const std::string line = platform.FirstLogWith("loop_sample");
    CHECK(Contains(line, "ui_thread_cpu_pct=unavailable"));
    CHECK(!Contains(line, "ui_thread_cpu_pct=-1"));

    LoopSample sample;
    CHECK(Contains(LoopSampleLine("software", sample), "frames=0 elapsed_ms=0 effective_hz=0.0 avg_build_ms=0.0"));
}

void TestHiddenScreenshotsAreNotSampled() {
    SimPlatform platform;
    LauncherLoop loop(0);
    const RunResult run = Run(loop, platform, 2 * kSecond);
    CHECK(run.starts.size() > 900);  // only the 2 ms frame cost limits it
    CHECK(platform.sleeps == 0);
    CHECK(platform.logs.empty());
    CHECK(platform.cpu_queries == 0);
}

void TestLoggingIsBoundedOverAnHour() {
    SimPlatform platform;
    int64_t at = platform.now + 30 * kSecond;
    for (int i = 0; i < 40; ++i) {
        platform.minimized.push_back({at, at + 20 * kSecond});
        at += 80 * kSecond;
    }
    LauncherLoop loop;
    FrameCost cost;
    cost.present = [](int64_t frame, int64_t) { return frame % 1000 < 10 ? 120 * kMs : kMs; };
    Run(loop, platform, 3600 * kSecond, cost);
    CHECK(platform.logs.size() <= 1 + 1 + 1 + static_cast<size_t>(VisibilityLog::kLoggedTransitions));
    CHECK(platform.LogsWith("loop_sample") == 1);
    CHECK(platform.cpu_queries < 3600 / 5 + 50);
}

void TestRendererLabels() {
    CHECK(RendererLabel("software") == "software");
    CHECK(RendererLabel("Direct3D 11") == "direct3d_11");
    CHECK(RendererLabel("") == "unknown");
    CHECK(RendererLabel("a/b\\c\"d") == "a_b_c_d");
    GraphicsOpen opened;
    opened.renderer = "software";
    CHECK(RendererSelectedLine("software", LauncherRendererOrder(true), opened) ==
          "Launcher telemetry: renderer_selected renderer=software order=software fallback=0");
}

} // namespace

int main() {
    TestRendererOrder();
    TestWindowsDefaultOpensSoftwareOnly();
    TestAcceleratedFailureFallsBackToSoftware();
    TestAcceleratedSuccessHasNoFallback();
    TestNoRendererReleasesWindowAndSdlOnly();
    TestPartialInitFailureReleasesOnlyWhatOpened();
    TestReleaseIsNotRepeated();
    TestHostWiring();
    TestVsyncDecision();
    TestPacerDeadlines();
    TestFractionalIntervalsKeepLongTermRate();
    TestFastRendererCappedAt60();
    TestLongTermDriftWithTimerOvershoot();
    TestSlowRendererNeverSleeps();
    TestBlockingPresentation();
    TestShortAndLongStalls();
    TestMinimizedStopsRenderingAndKeepsEvents();
    TestRestoreResumesAtOnceWithoutCatchUp();
    TestCloseStaysResponsive();
    TestRepeatedMinimizeRestore();
    TestSampleFrequencyAndTimes();
    TestMonitorDirectly();
    TestPresentStallReportedOnce();
    TestIntentionalIdleIsNotAStall();
    TestUnavailableCpuTime();
    TestHiddenScreenshotsAreNotSampled();
    TestLoggingIsBoundedOverAnHour();
    TestRendererLabels();
    std::printf("launcher render tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
