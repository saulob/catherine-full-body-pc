// Focused tests of the swapchain policy (cfb_present.h) and the vblank clock (common/thread.h) on scripted Vulkan
// results and a simulated monotonic clock: no device, no window.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#include "cfb_online_prompt_layout.h"
#include "cfb_present.h"
#include "common/thread.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                  \
    do {                                                             \
        ++g_checks;                                                  \
        if (!(cond)) {                                               \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);      \
            ++g_failures;                                            \
        }                                                            \
    } while (0)

using namespace CfbPresent;
using std::chrono::nanoseconds;

// A swapchain with the production health and extent rules and scripted driver results, in the shape StartFrame drives.
struct ScriptedChain {
    SwapchainHealth health;
    std::deque<int> acquire_script, present_script;
    int acquire_default = kVkSuccess, present_default = kVkSuccess;
    Extent surface{1280, 720}, surface_min{1, 1}, surface_max{16384, 16384};
    bool vsync_setting = true, vsync = true;
    std::uint32_t width = 0, height = 0;
    Extent extent{};
    int recreations = 0, acquires = 0, presents = 0, images_held = 0;

    bool Create(std::uint32_t w, std::uint32_t h) {
        const Extent next = SwapchainExtent(surface, surface_min, surface_max, {w, h});
        if (!next.HasArea()) {
            health.RequestRecreation();
            return false;
        }
        CHECK(images_held == 0); // an acquired image is always presented before its swapchain goes
        width = w;
        height = h;
        extent = next;
        health.Recreated();
        ++recreations;
        return true;
    }
    bool Recreate(std::uint32_t w, std::uint32_t h) {
        return Create(w, h);
    }
    void UpdateVsync() {
        if (vsync_setting != vsync) {
            vsync = vsync_setting;
            health.RequestRecreation();
        }
    }
    std::uint32_t GetWidth() const {
        return width;
    }
    std::uint32_t GetHeight() const {
        return height;
    }
    bool NeedsRecreation() const {
        return health.NeedsRecreation();
    }
    static int Next(std::deque<int>& script, int fallback) {
        if (script.empty()) {
            return fallback;
        }
        const int result = script.front();
        script.pop_front();
        return result;
    }
    bool AcquireNextImage() {
        ++acquires;
        const SwapResult kind = ClassifyAcquire(Next(acquire_script, acquire_default));
        CHECK(kind != SwapResult::Failure); // production stops there: device lost owner or assertion
        const SwapStep step = health.Acquire(kind);
        images_held += step.usable;
        return step.usable;
    }
    bool Present() {
        ++presents;
        --images_held;
        const SwapResult kind = ClassifyPresent(Next(present_script, present_default));
        CHECK(kind != SwapResult::Failure);
        health.Present(kind);
        return !health.NeedsRecreation();
    }
};

// The swap thread as Presenter::Present runs it: StartFrame, then draw and present an acquired image.
struct SwapThread {
    PresentGate gate;
    ScriptedChain chain;
    WindowVisibility visibility;
    int window_width = 1280, window_height = 720;
    int acquired = 0, suspended = 0, skipped = 0;

    SwapThread() {
        CHECK(chain.Create(1280, 720));
        chain.recreations = 0;
    }
    FrameStart Frame() {
        const FrameStart start = StartFrame(gate, chain, visibility, window_width, window_height);
        switch (start) {
        case FrameStart::Acquired:
            ++acquired;
            chain.Present();
            break;
        case FrameStart::Suspended:
            ++suspended;
            break;
        case FrameStart::Skipped:
            ++skipped;
            break;
        }
        return start;
    }
    void Frames(int count) {
        for (int i = 0; i < count; ++i) {
            Frame();
        }
    }
};

void TestClassification() {
    CHECK(ClassifyAcquire(kVkSuccess) == SwapResult::Success);
    CHECK(ClassifyAcquire(kVkSuboptimal) == SwapResult::Suboptimal);
    CHECK(ClassifyAcquire(kVkErrorOutOfDate) == SwapResult::OutOfDate);
    CHECK(ClassifyAcquire(kVkErrorSurfaceLost) == SwapResult::OutOfDate);
    CHECK(ClassifyAcquire(kVkErrorUnknown) == SwapResult::OutOfDate);
    CHECK(ClassifyAcquire(kVkErrorDeviceLost) == SwapResult::Failure);
    CHECK(ClassifyPresent(kVkSuccess) == SwapResult::Success);
    CHECK(ClassifyPresent(kVkSuboptimal) == SwapResult::Suboptimal);
    CHECK(ClassifyPresent(kVkErrorOutOfDate) == SwapResult::OutOfDate);
    CHECK(ClassifyPresent(kVkErrorDeviceLost) == SwapResult::Failure);
    CHECK(ClassifyPresent(kVkErrorSurfaceLost) == SwapResult::Failure);

    SwapchainHealth health;
    CHECK(health.Acquire(SwapResult::Suboptimal).usable);
    CHECK(!health.Acquire(SwapResult::OutOfDate).usable);
    SwapchainHealth lost;
    const SwapStep failure = lost.Acquire(SwapResult::Failure);
    CHECK(!failure.usable && !failure.recreate && !lost.NeedsRecreation());
    CHECK(!lost.Present(SwapResult::Failure).recreate);
}

void TestPersistentSuboptimal() {
    SwapThread thread;
    thread.chain.acquire_default = kVkSuboptimal;
    thread.chain.present_default = kVkSuboptimal;
    thread.Frames(120);
    std::printf("  120 persistently suboptimal frames: %d recreation, %d presented, %d skipped\n",
                thread.chain.recreations, thread.chain.presents, thread.skipped);
    CHECK(thread.chain.recreations == 1);
    CHECK(thread.acquired == 120 && thread.chain.presents == 120 && thread.skipped == 0);
    CHECK(thread.chain.acquires == 120);
    thread.Frames(10'000);
    CHECK(thread.chain.recreations == 1 && thread.skipped == 0 && thread.chain.images_held == 0);

    // A clean frame ends the suppression; a later suboptimal surface asks once more after the spacing.
    thread.chain.acquire_default = kVkSuccess;
    thread.chain.present_default = kVkSuccess;
    thread.Frames(SwapchainHealth::kOptionalSpacing);
    thread.chain.acquire_default = kVkSuboptimal;
    thread.Frames(500);
    CHECK(thread.chain.recreations == 2 && thread.skipped == 0);
}

void TestSuboptimalImageIsPresented() {
    SwapThread thread;
    thread.chain.acquire_script = {kVkSuboptimal};
    CHECK(thread.Frame() == FrameStart::Acquired);
    CHECK(thread.chain.presents == 1 && thread.chain.images_held == 0 && thread.chain.recreations == 0);
    CHECK(thread.chain.NeedsRecreation());
    CHECK(thread.Frame() == FrameStart::Acquired);
    CHECK(thread.chain.recreations == 1 && thread.chain.presents == 2);
}

void TestAlternatingSuboptimal() {
    SwapThread thread;
    const int frames = 4800;
    for (int i = 0; i < frames; ++i) {
        thread.chain.acquire_script = {i % 2 ? kVkSuboptimal : kVkSuccess};
        thread.Frame();
    }
    std::printf("  %d frames alternating clean and suboptimal: %d recreations\n", frames, thread.chain.recreations);
    CHECK(thread.chain.recreations <= frames / int(SwapchainHealth::kOptionalSpacing) + 1);
    CHECK(thread.skipped == 0 && thread.acquired == frames);
}

void TestOutOfDate() {
    SwapThread thread;
    thread.chain.acquire_script = {kVkErrorOutOfDate};
    CHECK(thread.Frame() == FrameStart::Acquired);
    CHECK(thread.chain.recreations == 1 && thread.chain.acquires == 2 && thread.chain.presents == 1);

    thread.chain.present_script = {kVkErrorOutOfDate};
    thread.Frame();
    CHECK(thread.chain.NeedsRecreation());
    CHECK(thread.Frame() == FrameStart::Acquired);
    CHECK(thread.chain.recreations == 2);

    // Out of date again right after the recreation: the frame is skipped, two acquires, no loop.
    const int acquires = thread.chain.acquires;
    thread.chain.acquire_script = {kVkErrorOutOfDate, kVkErrorOutOfDate};
    CHECK(thread.Frame() == FrameStart::Skipped);
    CHECK(thread.chain.acquires == acquires + 2 && thread.chain.images_held == 0);
    CHECK(thread.Frame() == FrameStart::Acquired);

    // A required recreation is never held back by the suboptimal suppression.
    SwapThread kept;
    kept.chain.acquire_default = kVkSuboptimal;
    kept.Frames(5);
    CHECK(kept.chain.recreations == 1);
    kept.chain.acquire_script = {kVkErrorOutOfDate};
    kept.Frame();
    CHECK(kept.chain.recreations == 2 && kept.skipped == 0);
}

void TestResize() {
    SwapThread thread;
    for (int i = 0; i < 10; ++i) {
        thread.window_width = 1280 + 16 * i;
        thread.Frame();
        thread.Frame();
    }
    CHECK(thread.chain.recreations == 9 && thread.skipped == 0);
    CHECK(thread.chain.width == 1280 + 16 * 9);
    thread.Frames(100);
    CHECK(thread.chain.recreations == 9);
}

void TestZeroSizedSurface() {
    SwapThread thread;
    thread.window_width = 0;
    thread.Frames(10);
    CHECK(thread.suspended == 10 && thread.chain.acquires == 0 && thread.chain.recreations == 0);
    thread.window_width = 1280;
    thread.Frame();
    CHECK(thread.chain.recreations == 1 && thread.acquired == 1);

    // Windows: the surface is 0x0 while SDL still reports the old window size.
    thread.chain.surface = {0, 0};
    thread.chain.acquire_script = {kVkErrorOutOfDate};
    const int acquires = thread.chain.acquires;
    CHECK(thread.Frame() == FrameStart::Skipped);
    CHECK(thread.chain.width == 1280 && thread.chain.NeedsRecreation());
    thread.Frames(10);
    CHECK(thread.suspended == 10 + 10 && thread.chain.acquires == acquires + 1);
    thread.chain.surface = {1280, 720};
    CHECK(thread.Frame() == FrameStart::Acquired);
    CHECK(thread.chain.recreations == 2 && !thread.chain.NeedsRecreation());

    // A surface sized by the swapchain (Wayland) takes the window size within its limits.
    CHECK(SwapchainExtent({UINT32_MAX, UINT32_MAX}, {1, 1}, {4096, 4096}, {1920, 1080}).width == 1920);
    CHECK(SwapchainExtent({UINT32_MAX, UINT32_MAX}, {1, 1}, {1024, 1024}, {1920, 1080}).width == 1024);
    CHECK(SwapchainExtent({UINT32_MAX, UINT32_MAX}, {64, 64}, {4096, 4096}, {0, 0}).height == 64);
    CHECK(!SwapchainExtent({UINT32_MAX, UINT32_MAX}, {0, 0}, {0, 0}, {1920, 1080}).HasArea());
    CHECK(!SwapchainExtent({0, 0}, {0, 0}, {0, 0}, {1920, 1080}).HasArea());
}

void TestMinimizeRestore() {
    for (const bool hide : {false, true}) {
        SwapThread thread;
        thread.Frames(3);
        (hide ? thread.visibility.hidden : thread.visibility.minimized) = true;
        thread.Frames(50);
        CHECK(thread.suspended == 50 && thread.chain.acquires == 3 && thread.chain.recreations == 0);
        thread.visibility = {};
        thread.Frames(50);
        CHECK(thread.chain.recreations == 1 && thread.acquired == 53 && thread.skipped == 0);
    }
    CHECK(WindowVisibility::Unpack(WindowVisibility{true, false}.Pack()).minimized);
    CHECK(WindowVisibility::Unpack(WindowVisibility{false, true}.Pack()).hidden);
    CHECK(!WindowVisibility::Unpack(WindowVisibility{}.Pack()).minimized);
}

void TestModeTransitions() {
    SwapThread thread;
    // Borderless (F11): a new size, then the display reports the old swapchain suboptimal and out of date.
    thread.window_width = 1920;
    thread.window_height = 1080;
    thread.chain.surface = {1920, 1080};
    thread.chain.acquire_script = {kVkSuccess, kVkSuboptimal, kVkErrorOutOfDate};
    thread.Frames(4);
    CHECK(thread.chain.recreations == 3 && thread.skipped == 0 && thread.chain.extent.width == 1920);

    // VSync: one recreation, deferred while minimized.
    thread.chain.vsync_setting = false;
    thread.Frame();
    CHECK(thread.chain.recreations == 4);
    thread.Frames(10);
    CHECK(thread.chain.recreations == 4);
    thread.visibility.minimized = true;
    thread.chain.vsync_setting = true;
    thread.Frames(5);
    CHECK(thread.chain.recreations == 4 && thread.chain.NeedsRecreation());
    thread.visibility = {};
    thread.Frames(5);
    CHECK(thread.chain.recreations == 5 && thread.chain.vsync && !thread.chain.NeedsRecreation());
}

// The vblank thread's loop as Common::AccurateTimer runs it, on a simulated monotonic clock.
struct VblankClock {
    Common::TickSchedule schedule;
    long long now = 0;
    std::vector<long long> starts;
    std::function<long long(long long)> sleep = [](long long ns) { return ns; };

    VblankClock(std::uint32_t hz, std::uint32_t max_lag_ticks) : schedule{hz, max_lag_ticks} {}

    void Tick(long long work_ns) {
        const nanoseconds owed = schedule.SleepBeforeTick();
        const long long slept = owed.count() > 0 ? sleep(owed.count()) : 0;
        now += slept;
        schedule.TickStarted(nanoseconds{slept});
        starts.push_back(now);
        now += work_ns;
        schedule.TickEnded(nanoseconds{work_ns});
    }

    int BackToBack(std::size_t from, long long period) const {
        int count = 0;
        for (std::size_t i = std::max<std::size_t>(from, 1); i < starts.size(); ++i) {
            count += starts[i] - starts[i - 1] < period / 2;
        }
        return count;
    }
};

void TestCadence() {
    for (const std::uint32_t hz : {30u, 60u, 90u, 120u, 144u, 7u}) {
        VblankClock clock{hz, 2};
        const long long ticks = 3600LL * hz;
        const long long period = 1'000'000'000LL / hz;
        bool even = true;
        for (long long k = 0; k <= ticks; ++k) {
            clock.Tick(1'000'000);
            if (k > 0) {
                const long long gap = clock.starts[k] - clock.starts[k - 1];
                even &= gap == period || gap == period + 1;
            }
        }
        const long long expected = ticks * 1'000'000'000LL / hz;
        std::printf("  %u Hz for an hour: %lld ns from the exact grid (an integer period drifts %lld ns)\n", hz,
                    clock.starts[ticks] - expected, expected - ticks * period);
        CHECK(clock.starts[ticks] == expected);
        CHECK(even);
        for (long long k = 0; k <= ticks; k += hz) {
            CHECK(clock.starts[k] == k * 1'000'000'000LL / hz);
        }
    }
    // 90 Hz: 11.111... ms, two thirds of a nanosecond carried each tick.
    VblankClock ninety{90, 2};
    for (int k = 0; k < 10; ++k) {
        ninety.Tick(0);
    }
    CHECK(ninety.starts[9] - ninety.starts[0] == 100'000'000 && ninety.starts[1] - ninety.starts[0] == 11'111'111);
}

void TestStalls() {
    constexpr long long kVblank = 16'666'666;
    const auto run = [](std::uint32_t max_lag, long long stall_ns) {
        VblankClock clock{60, max_lag};
        for (int k = 0; k < 600; ++k) {
            clock.Tick(k == 300 ? stall_ns : 200'000);
        }
        return clock;
    };
    const VblankClock bounded = run(2, 500'000'000), unbounded = run(UINT32_MAX, 500'000'000);
    std::printf("  vblanks back to back after a 500 ms stall: %d bounded, %d unbounded\n",
                bounded.BackToBack(300, kVblank), unbounded.BackToBack(300, kVblank));
    CHECK(bounded.BackToBack(300, kVblank) <= 2 && unbounded.BackToBack(300, kVblank) >= 25);
    // A swapchain recreation, a minimize and an hour in a debugger: two at most each.
    for (const long long stall : {250'000'000LL, 3'000'000'000LL, 3'600'000'000'000LL}) {
        CHECK(run(2, stall).BackToBack(300, kVblank) <= 2);
    }
    // After the stall the cadence is one period again.
    const VblankClock after = run(2, 3'600'000'000'000LL);
    for (std::size_t i = 310; i < after.starts.size(); ++i) {
        const long long gap = after.starts[i] - after.starts[i - 1];
        CHECK(gap == kVblank || gap == kVblank + 1);
    }

    // A short stall (within two periods) is repaid in full: the grid is kept.
    const VblankClock short_stall = run(2, 20'000'000);
    CHECK(short_stall.BackToBack(300, kVblank) == 0);
    CHECK(short_stall.starts[599] == 599LL * 1'000'000'000 / 60);

    // Missed deadlines: ticks slower than the period run one after another, never in bursts after recovery.
    VblankClock slow{60, 2};
    for (int k = 0; k < 120; ++k) {
        slow.Tick(k < 60 ? 25'000'000 : 200'000);
    }
    CHECK(slow.BackToBack(1, kVblank) <= 2);
    CHECK(slow.schedule.Owed() >= -nanoseconds{2 * kVblank});

    // A 15.625 ms system timer oversleeps but is repaid: 60.00 vblanks a second on average.
    VblankClock coarse{60, 2};
    coarse.sleep = [](long long ns) {
        constexpr long long tick = 15'625'000;
        return (ns + tick - 1) / tick * tick;
    };
    for (int k = 0; k <= 6000; ++k) {
        coarse.Tick(200'000);
    }
    const double rate = 6000.0 / ((coarse.starts[6000] - coarse.starts[0]) / 1e9);
    std::printf("  60 Hz on a 15.625 ms timer: %.3f vblanks a second\n", rate);
    CHECK(rate > 59.99 && rate <= 60.0);
}

std::string ReadSource(const std::string& relative) {
    std::ifstream file(std::filesystem::path{CFB_SOURCE_DIR} / relative, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::string FunctionBody(const std::string& text, const std::string& signature) {
    const std::size_t begin = text.find(signature);
    if (begin == std::string::npos) {
        return {};
    }
    const std::size_t end = text.find("\n}\n", begin);
    return text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
}

bool InOrder(const std::string& text, const std::string& first, const std::string& second) {
    const std::size_t a = text.find(first);
    return a != std::string::npos && text.find(second, a) != std::string::npos;
}

int Count(const std::string& text, const std::string& what) {
    int count = 0;
    for (std::size_t pos = text.find(what); pos != std::string::npos; pos = text.find(what, pos + 1)) {
        ++count;
    }
    return count;
}

void TestProductionWiring() {
    const std::string root = "gpu/shadps4/";
    const std::string swapchain = ReadSource(root + "video_core/renderer_vulkan/vk_swapchain.cpp");
    const std::string presenter = ReadSource(root + "video_core/renderer_vulkan/vk_presenter.cpp");
    const std::string driver = ReadSource(root + "core/libraries/videoout/driver.cpp");
    const std::string thread = ReadSource(root + "common/thread.cpp");
    CHECK(!swapchain.empty() && !presenter.empty() && !driver.empty() && !thread.empty());

    const std::string create = FunctionBody(swapchain, "bool Swapchain::Create(");
    CHECK(InOrder(create, "CfbPresent::SwapchainExtent(", "if (!new_extent.HasArea())"));
    CHECK(InOrder(create, "health.RequestRecreation();\n        return false;", "Destroy();"));
    CHECK(InOrder(create, "health.Recreated();", "Destroy();"));
    CHECK(InOrder(create, "RefreshSemaphores();", "frame_index = 0;"));
    const std::string acquire = FunctionBody(swapchain, "bool Swapchain::AcquireNextImage(");
    CHECK(InOrder(acquire, "CfbPresent::ClassifyAcquire(", "health.Acquire(kind)"));
    CHECK(acquire.find("return step.usable;") != std::string::npos);
    const std::string present = FunctionBody(swapchain, "bool Swapchain::Present(");
    CHECK(InOrder(present, "CfbPresent::ClassifyPresent(", "health.Present(kind)"));
    CHECK(present.find("return !health.NeedsRecreation();") != std::string::npos);
    // A lost device never reaches the recreation policy: these calls stop at the device-lost owner first.
    CHECK(InOrder(create, "CallWhileHealthy(", ".createSwapchainKHR("));
    CHECK(InOrder(acquire, "CallWhileHealthy(", ".acquireNextImageKHR("));
    CHECK(InOrder(acquire, "kind == CfbPresent::SwapResult::Failure", "UNREACHABLE();"));
    CHECK(InOrder(present, "CallWhileHealthy(", ".presentKHR("));
    CHECK(InOrder(present, "ASSERT_MSG(kind != CfbPresent::SwapResult::Failure", "health.Present(kind)"));
    const std::string vsync = FunctionBody(swapchain, "void Swapchain::UpdateVsync(");
    CHECK(vsync.find("health.RequestRecreation();") != std::string::npos);
    CHECK(vsync.find("WaitDeviceIdle") == std::string::npos && vsync.find("Recreate(") == std::string::npos);

    CHECK(Count(presenter, "CfbPresent::StartFrame(present_gate, swapchain,") == 1);
    CHECK(Count(presenter, "StartFrame() != CfbPresent::FrameStart::Acquired") == 1);
    CHECK(presenter.find("StartFrame(); start != CfbPresent::FrameStart::Acquired") != std::string::npos);
    CHECK(presenter.find("swapchain.Recreate(") == std::string::npos);
    CHECK(presenter.find("swapchain.AcquireNextImage(") == std::string::npos);

    const std::string overlay = ReadSource("gpu/shim/cfb_overlay.cpp");
    const std::string visible = FunctionBody(overlay, "bool Visible()");
    CHECK(InOrder(visible, "runtime_online_menu_view(&online_view)", "return online_shown ||"));
    CHECK(InOrder(FunctionBody(presenter, "void Presenter::Present("), "CfbOverlay::Visible()", "if (ui) {"));
    CHECK(InOrder(FunctionBody(presenter, "void Presenter::PresentLoadingFrame()"), "CfbOverlay::Visible()",
                  "CfbOverlay::Render("));

    // One timer, re-armed on the present thread only when the loader activates another engine rate.
    const std::string present_thread = FunctionBody(driver, "void VideoOutDriver::PresentThread(");
    CHECK(InOrder(present_thread, "u32 vblank_hz = EmulatorSettings.GetVblankFrequency();",
                  "Common::AccurateTimer timer{vblank_hz, 2};"));
    const std::size_t rearm = present_thread.find("active != engine_hz) {");
    CHECK(rearm != std::string::npos &&
          InOrder(present_thread.substr(rearm), "vblank_hz = EmulatorSettings.GetVblankFrequency();",
                  "timer = Common::AccurateTimer{vblank_hz, 2};") &&
          InOrder(present_thread.substr(rearm), "timer = Common::AccurateTimer{vblank_hz, 2};", "timer.Start();"));
    CHECK(Count(driver, "AccurateTimer") == 2);
    CHECK(InOrder(driver, "void VideoOutDriver::Flip(", "RunPresenter("));
    const std::string timer = thread.substr(thread.find("AccurateTimer::AccurateTimer("));
    CHECK(timer.find("high_resolution_clock") == std::string::npos);
    CHECK(Count(timer, "std::chrono::steady_clock::now()") == 3);
    static_assert(std::chrono::steady_clock::is_steady);
}

void TestOnlinePromptPlacement() {
    for (const float scale : {1.0f, 1.5f, 2.25f}) {
        const auto button = CfbOverlay::PlaceOnlinePrompt(100, 80, 1920 * scale, 1080 * scale, true);
        const auto status = CfbOverlay::PlaceOnlinePrompt(100, 80, 1920 * scale, 1080 * scale, false);
        CHECK(std::abs(status.right - (100 + 1334.4f * scale)) < 0.01f);
        CHECK(std::abs(status.baseline - (80 + 1009.8f * scale)) < 0.01f);
        CHECK(std::abs(button.right - status.right - 122.88f * scale) < 0.01f);
        CHECK(std::abs(button.baseline - status.baseline - 14.04f * scale) < 0.01f);
        CHECK(CfbOverlay::OnlinePromptItalicOffset(button.baseline, button.baseline) == 0.0f);
        CHECK(std::abs(CfbOverlay::OnlinePromptItalicOffset(button.baseline, button.baseline - 20.0f * scale) -
                       2.4f * scale) < 0.01f);
        CHECK(CfbOverlay::OnlinePromptItalicOffset(button.baseline, button.baseline + 3.0f * scale) < 0.0f);
    }
}

} // namespace

int main() {
    TestClassification();
    TestPersistentSuboptimal();
    TestSuboptimalImageIsPresented();
    TestAlternatingSuboptimal();
    TestOutOfDate();
    TestResize();
    TestZeroSizedSurface();
    TestMinimizeRestore();
    TestModeTransitions();
    TestCadence();
    TestStalls();
    TestProductionWiring();
    TestOnlinePromptPlacement();
    std::printf("present tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
