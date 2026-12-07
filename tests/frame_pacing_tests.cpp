// Focused tests of the Frame rate: the choices (src/cfb_frame_rate.h), the guest vblank and present coalescing
// (cfb_frame_pacing.h), the frame report (cfb_frame_report.h) and the vblank clock (common/thread.h) on simulated
// clocks, and their wiring in the VideoOut driver, the presenter, the window and the settings reader. No device, no
// window, no game.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "cfb_frame_pacing.h"
#include "cfb_frame_rate.h"
#include "cfb_frame_report.h"
#include "cfb_native_context.h"
#include "cfb_title.h"
#include "common/thread.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

namespace Pacing = CfbFramePacing;
namespace Report = CfbFrameReport;
namespace Choice = cfb::frame_rate;
using Clock = std::chrono::steady_clock;
using std::chrono::nanoseconds;

// The original present thread's period: 1 s / 60 in whole nanoseconds, as driver.cpp computes it.
constexpr nanoseconds kVblank{1'000'000'000 / Pacing::kOriginalVblankHz};
constexpr int kEngineRates[] = {30, 60, 90, 120, 144, 165, 240};
constexpr double kDisplays[] = {59.94, 60.0, 75.0, 90.0, 119.98, 120.0, 143.856, 144.0, 165.0, 240.0, 360.0};

// One cell of the timing matrix that tools\test.ps1 collects: PASS only when no check failed since `before`.
void Cell(int fps, const char* category, const char* kind, const char* detail, int before) {
    std::printf("MATRIX %d %s %s %s %s\n", fps, category, g_failures == before ? "PASS" : "FAIL", kind, detail);
}

Clock::time_point At(double seconds) {
    return Clock::time_point{} + std::chrono::hours(1) + nanoseconds(std::llround(seconds * 1e9));
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::filesystem::path(CFB_SOURCE_DIR) / relative, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool Contains(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    std::size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) {
            return false;
        }
        at += std::strlen(part);
    }
    return true;
}

// The text of a function from its signature to the first line that closes it at column 0.
std::string FunctionText(const std::string& source, const char* signature) {
    const std::size_t start = source.find(signature);
    if (start == std::string::npos) {
        return {};
    }
    const std::size_t end = source.find("\n}\n", start);
    return source.substr(start, end == std::string::npos ? std::string::npos : end - start + 3);
}

bool NamesNoOldMode(const std::string& text) {
    return text.find("Experimental") == std::string::npos && text.find("Recommended") == std::string::npos &&
           text.find("repeats") == std::string::npos && text.find("nterpolation") == std::string::npos;
}

// ---- The choices ----

void TestChoices() {
    const char* ids[] = {"30", "60", "90", "120", "144", "165", "240", "0"};
    const char* labels[] = {"30 FPS (Original)", "60 FPS",  "90 FPS",  "120 FPS",
                            "144 FPS",           "165 FPS", "240 FPS", "Unlimited"};
    const int fps[] = {30, 60, 90, 120, 144, 165, 240, 0};
    CHECK(std::size(Choice::kChoices) == std::size(ids));
    for (std::size_t i = 0; i < std::size(ids) && i < std::size(Choice::kChoices); ++i) {
        const Choice::Choice& choice = Choice::kChoices[i];
        CHECK(std::string(choice.id) == ids[i] && std::string(choice.label) == labels[i] && choice.fps == fps[i]);
        CHECK(Choice::Find(choice.id) == &choice && &Choice::Parse(choice.id) == &choice);
        CHECK(NamesNoOldMode(choice.label));
        // Every fixed rate starts the game at that engine rate; Unlimited is kept only to read older settings.
        CHECK(choice.available == (choice.fps != 0) && Choice::EngineHz(choice) == choice.fps);
    }
    CHECK(Choice::kGameplayFps == 30 && Choice::kPlayCounterHz == 60 && &Choice::kDefault == &Choice::kChoices[0] &&
          Choice::EngineHz(Choice::kDefault) == 30);
    for (const char* other : {"", "59", "15", "45", "30 ", "Unlimited", "-1", "1000"}) {
        CHECK(Choice::Find(other) == nullptr && &Choice::Parse(other) == &Choice::kDefault);
    }
    const std::string help = Choice::kHelp;
    CHECK(help.find("Select the rendering frame rate. Gameplay retains its original speed.") == 0);
    CHECK(NamesNoOldMode(help) && help.find("Unlimited") == std::string::npos &&
          help.find("Applies at the next game start.") != std::string::npos);
    const std::string unavailable = Choice::kUnlimitedUnavailable;
    CHECK(unavailable.find("Unlimited is not available yet") == 0 && NamesNoOldMode(unavailable));
}

// ---- The guest vblank ----

void TestVblankRates() {
    CHECK(Pacing::VblankHz(30) == 60 && Pacing::VblankHz(0) == 60 && Pacing::VblankHz(60) == 60);
    for (const int hz : {90, 120, 144, 165, 240}) {
        CHECK(Pacing::VblankHz(hz) == unsigned(hz));
    }
    CHECK(Pacing::VblankHz(300) == 240);
    // 30 and 60 FPS present every frame as before; above 60 a waiting frame gives way to a newer one.
    CHECK(!Pacing::CoalescePresents(Pacing::VblankHz(30)) && !Pacing::CoalescePresents(Pacing::VblankHz(60)));
    for (const int hz : {90, 120, 144, 165, 240}) {
        CHECK(Pacing::CoalescePresents(Pacing::VblankHz(hz)));
    }
    CHECK(Pacing::DisplayLimited(120, 60.0, true) && !Pacing::DisplayLimited(120, 60.0, false) &&
          !Pacing::DisplayLimited(144, 143.856, true) && Pacing::DisplayLimited(165, 143.856, true) &&
          !Pacing::DisplayLimited(240, 0.0, true));
    CHECK(Pacing::ModeName(0) == "Unlimited" && Pacing::ModeName(144) == "144 FPS" && Pacing::ModeName(30) == "30 FPS");
    CHECK(Pacing::NominalHz(59.94) == 60 && Pacing::NominalHz(143.856) == 144 && Pacing::NominalHz(119.98) == 120);
    CHECK(Pacing::EngineRate().load() == 30);
}

void TestGuestFlipRate() {
    for (std::uint64_t k = 0; k < 12; ++k) {
        CHECK(Pacing::GuestFlipDue(1, k) == (k % 2 == 0));
        CHECK(Pacing::GuestFlipDue(2, k) == (k % 3 == 0));
        CHECK(Pacing::GuestFlipDue(0, k) && Pacing::GuestFlipDue(-3, k));
    }
}

// The present thread's schedule at every engine rate: an hour of ticks with no time spent in them ends exactly on the
// hour (the remainder of 1 s / rate is carried), every period is the exact one or a nanosecond longer, and a frame lasts
// the target interval: 33.333 ms at 30 FPS (two 60 Hz vblanks) down to 4.167 ms at 240.
void TestVblankClockAtEveryRate() {
    const double targets[] = {33.333, 16.667, 11.111, 8.333, 6.944, 6.061, 4.167};
    for (std::size_t r = 0; r < std::size(kEngineRates); ++r) {
        const int engine = kEngineRates[r];
        const unsigned hz = Pacing::VblankHz(engine);
        const long long base = 1'000'000'000LL / hz;
        const int vblanks_a_frame = engine > 30 ? 1 : 2;
        CHECK(std::abs(std::round(base * vblanks_a_frame / 1e3) / 1e3 - targets[r]) < 0.0011);
        Common::TickSchedule schedule{hz, 2};
        long long now = 0, previous = 0, shortest = LLONG_MAX, longest = 0;
        const long long ticks = 3600LL * hz;
        for (long long k = 0; k < ticks; ++k) {
            const long long slept = std::max<long long>(schedule.SleepBeforeTick().count(), 0);
            now += slept;
            schedule.TickStarted(nanoseconds(slept));
            if (k) {
                shortest = std::min(shortest, now - previous);
                longest = std::max(longest, now - previous);
            }
            previous = now;
            schedule.TickEnded(nanoseconds(0));
        }
        now += std::max<long long>(schedule.SleepBeforeTick().count(), 0);
        CHECK(now == 3600LL * 1'000'000'000LL);
        CHECK(shortest >= base && longest <= base + 1);
    }
}

// A stall is not repaid with vblanks back to back at any rate: at most two ticks follow it early, then the period.
void TestVblankClockAfterStall() {
    for (const int engine : kEngineRates) {
        const unsigned hz = Pacing::VblankHz(engine);
        const long long period = 1'000'000'000LL / hz;
        for (const long long stall : {500'000'000LL, 3'600'000'000'000LL}) {
            Common::TickSchedule schedule{hz, 2};
            long long now = 0;
            std::vector<long long> starts;
            for (int k = 0; k < 600; ++k) {
                const long long begin = now;
                now += std::max<long long>(schedule.SleepBeforeTick().count(), 0);
                schedule.TickStarted(nanoseconds(now - begin));
                starts.push_back(now);
                const long long work = 200'000 + (k == 300 ? stall : 0);
                now += work;
                schedule.TickEnded(nanoseconds(work));
            }
            int back_to_back = 0;
            for (std::size_t i = 302; i < starts.size(); ++i) {
                back_to_back += starts[i] - starts[i - 1] < period / 2;
            }
            CHECK(back_to_back <= 2);
        }
    }
}

// ---- The game behind the present thread ----

// Each guest frame advances the game by one engine period of authored time (the timing corrections convert the 30 Hz
// steps); the frame after a flip starts at the vblank that takes it. 30 FPS asks for flip rate 1, the others for 0.
struct Scenario {
    int engine_hz = 30;
    double seconds = 10.0;
    std::function<double(long long frame)> work = [](long long) { return 0.002; }; // frame start to flip submit
};

struct Outcome {
    long long vblanks = 0, flips = 0;
    double game_time = 0.0, seconds = 0.0;
    long long min_flip_gap = LLONG_MAX, max_flip_gap = 0; ///< in vblanks
};

Outcome Simulate(const Scenario& s) {
    Outcome out;
    const unsigned hz = Pacing::VblankHz(s.engine_hz);
    const int flip_rate = s.engine_hz > 30 ? 0 : 1;
    const double period = 1.0 / hz;
    long long frame = 0, last_flip = -1;
    double submit = s.work(frame);
    for (long long k = 1;; ++k) {
        const double vblank = k * period;
        if (vblank >= s.seconds) {
            break;
        }
        if (submit <= vblank && Pacing::GuestFlipDue(flip_rate, std::uint64_t(k))) {
            ++out.flips;
            out.game_time += 1.0 / s.engine_hz;
            if (last_flip >= 0) {
                out.min_flip_gap = std::min(out.min_flip_gap, k - last_flip);
                out.max_flip_gap = std::max(out.max_flip_gap, k - last_flip);
            }
            last_flip = k;
            submit = vblank + s.work(++frame);
        }
        ++out.vblanks;
    }
    out.seconds = double(out.vblanks) / hz;
    return out;
}

// Every rate on a fast host: a frame every vblank (every second one at 30), the engine at the rate it was asked for and
// the game's time equal to the time that passed, so gameplay keeps its original speed at every choice.
void TestGameplaySpeedAtEveryRate() {
    for (const int engine : kEngineRates) {
        const Outcome o = Simulate({.engine_hz = engine, .work = [](long long) { return 0.001; }});
        const long long gap = engine > 30 ? 1 : 2;
        CHECK(o.min_flip_gap == gap && o.max_flip_gap == gap);
        CHECK(std::abs(o.flips / o.seconds - engine) < engine * 0.002);
        CHECK(std::abs(o.game_time - o.seconds) < 2.0 / engine);
    }
}

// A slow host keeps the guest's own pacing, as the PS4 does: a frame that misses its vblank completes on the next one
// its flip rate allows, and nothing in the host doubles it up later.
void TestSlowHostKeepsGuestTiming() {
    for (const double work : {0.0336, 0.034, 0.040, 0.049}) {
        const Outcome o = Simulate({.work = [work](long long) { return work; }});
        CHECK(std::abs(o.flips / o.seconds - 15.0) < 0.1 && o.min_flip_gap == 4);
    }
    const Outcome slow = Simulate({.engine_hz = 120, .work = [](long long) { return 0.010; }});
    CHECK(slow.min_flip_gap == 2 && std::abs(slow.flips / slow.seconds - 60.0) < 0.2);
}

// ---- Presents on a display slower or faster than the engine ----

// The swap thread as RunPresenter feeds it: a FIFO present returns at the display's next refresh. Above 60 Hz a new
// frame replaces one that still waits; the vblank thread never waits for the swap thread.
struct SwapRun {
    long long flips = 0, presented = 0, replaced = 0;
    std::size_t max_waiting = 0;
    long long max_wait_ns = 0;
    double seconds = 0.0;
};

SwapRun SimulateSwap(int engine, double display_hz, bool coalesce, double seconds = 10.0) {
    SwapRun run;
    const unsigned hz = Pacing::VblankHz(engine);
    const long long period = 1'000'000'000LL / hz, refresh = std::llround(1e9 / display_hz);
    const long long end = std::llround(seconds * 1e9);
    const int every = engine > 30 ? 1 : 2;
    std::deque<long long> waiting;
    long long busy_until = 0;
    const auto drain = [&](long long now) {
        while (!waiting.empty() && busy_until <= now) {
            const long long start = std::max(busy_until, waiting.front());
            run.max_wait_ns = std::max(run.max_wait_ns, start - waiting.front());
            busy_until = (start / refresh + 1) * refresh;
            waiting.pop_front();
            ++run.presented;
        }
    };
    for (long long k = 0; k * period < end; ++k) {
        const long long t = k * period;
        drain(t);
        if (k % every) {
            continue;
        }
        ++run.flips;
        if (coalesce && !waiting.empty()) {
            waiting.back() = t;
            ++run.replaced;
        } else {
            waiting.push_back(t);
        }
        run.max_waiting = std::max(run.max_waiting, waiting.size());
    }
    drain(end + 1'000'000'000LL);
    run.seconds = double(end) / 1e9;
    return run;
}

void TestPresentsOnEveryDisplay() {
    for (const int engine : kEngineRates) {
        const bool coalesce = Pacing::CoalescePresents(Pacing::VblankHz(engine));
        for (const double display : kDisplays) {
            const SwapRun run = SimulateSwap(engine, display, coalesce);
            // The game makes its frames at the engine rate whatever the display does.
            CHECK(std::abs(run.flips / run.seconds - engine) < 0.2);
            if (display >= engine) {
                // A display at least as fast shows every frame, none replaced, none waiting behind another.
                CHECK(run.replaced == 0 && run.presented == run.flips && run.max_waiting <= 1);
            } else if (coalesce) {
                // A slower one shows the newest frame at its refresh: no queue, no burst, nothing older than a refresh.
                CHECK(run.max_waiting <= 1 && run.presented + run.replaced == run.flips);
                CHECK(run.presented / run.seconds <= display + 0.5 && run.max_wait_ns <= std::llround(1e9 / display));
            }
        }
    }
    // Without the newest-frame rule, 120 FPS on a 60 Hz display would queue a frame a vblank and hold the game back.
    CHECK(SimulateSwap(120, 60.0, false).max_waiting > 100);
    // 30 and 60 FPS keep presenting every frame: on a 59.94 Hz display 60 FPS still queues, as it always did.
    CHECK(!Pacing::CoalescePresents(Pacing::VblankHz(60)) && SimulateSwap(60, 59.94, false, 1.0).replaced == 0);
}

// The game's frames and the presents are counted apart: the counter and the title show the game's rate, then the
// presented rate when the display shows a different number of frames.
void TestReadouts() {
    // The engine's own frame count (src/engine_probe.h) is named only when the guest's flips fall behind it.
    const Report::Rates behind = Report::RatesBetween({}, {300, 300, 0, 600}, 10.0);
    CHECK(behind.game_fps == 30.0 && behind.simulation_fps == 60.0 && Report::SimulationDiffers(behind));
    CHECK(Report::CounterText(behind) == "30 FPS  33.3 ms  (simulation 60)");
    CHECK(!Report::SimulationDiffers(Report::RatesBetween({}, {300, 300, 0, 300}, 10.0)));
    CHECK(!Report::SimulationDiffers(Report::RatesBetween({}, {1200, 1200, 0, 1200}, 10.0)));
    const Report::Rates native = Report::RatesBetween({}, {300, 300, 0, 0}, 10.0);
    CHECK(native.simulation_fps < 0.0 && !Report::SimulationDiffers(native));
    CHECK(Report::CounterText(Report::RatesBetween({}, {300, 300, 0}, 10.0)) == "30 FPS  33.3 ms");

    // 120 FPS on a 60 Hz display: the game's 120, the 60 the display took.
    const Report::Rates limited = Report::RatesBetween({}, {1200, 600, 0}, 10.0);
    CHECK(limited.game_fps == 120.0 && limited.presented_fps == 60.0 && limited.repeat_fps == 0.0 &&
          Report::PresentationDiffers(limited));
    CHECK(Report::CounterText(limited) == "120 FPS  8.3 ms  (60 presented)");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_fps = true, .fps = 120.0, .presented_fps = 60.0}) ==
          "Catherine: Full Body | FPS: 120.00 (presented 60.00)");
    const Report::Rates every = Report::RatesBetween({}, {1440, 1440, 0}, 10.0);
    CHECK(!Report::PresentationDiffers(every) && Report::CounterText(every) == "144 FPS  6.9 ms");

    CHECK(Report::RatesBetween({}, {10, 10, 0}, 0.0).game_fps == 0.0);
    const Report::Rates back = Report::RatesBetween({100, 100, 50}, {90, 90, 40}, 1.0); // counters never run back
    CHECK(back.game_fps == 0.0 && back.presented_fps == 0.0 && back.repeat_fps == 0.0);
    CHECK(Report::RatesBetween({}, {0, 10, 20}, 1.0).repeat_fps == 10.0); // repeats never above the presents
    const Report::Rates line{.game_fps = 120.0, .presented_fps = 60.0, .new_fps = 60.0, .repeat_fps = 0.0};
    CHECK(Report::SummaryLine(line, 2, 120.4) ==
          "Frame rate: game 120.0 FPS; presented 60.0 a second (60.0 new, 0.0 repeats); vblank stalls 2 (longest "
          "120 ms)");
}

void TestSessionReport() {
    using namespace std::chrono_literals;
    {
        // 120 FPS on a 60 Hz FIFO display: every second frame replaced before display, none repeated.
        Report::SessionTelemetry report;
        const auto start = Report::SessionTelemetry::Clock::time_point{} + 1s;
        report.Configure(120, 120, 60.0, false);
        for (int i = 0; i < 40; ++i) {
            const auto now = start + i * 8ms;
            report.Flip(now);
            report.EngineFrame(now, i);
            if (i % 2) report.DropPresent();
            else report.Present(now + 1ms, false, true, true);
            report.Vblank(now, 8ms);
        }
        report.SkipPresent(true);
        const auto text = report.Report(120, 101, 40, 39);
        CHECK(report.Rendered() == 40);
        CHECK(Contains(text, "Requested FPS: 120 | Engine target: 120 FPS | Display refresh: 60.000000"));
        CHECK(Contains(text, "Pacing: NATIVE RENDERING, DISPLAY LIMITED | VBlank stalls: 0"));
        CHECK(Contains(text, "Frames replaced before display: 20") && Contains(text, "Repeated FPS: 0.00 (0)") &&
              Contains(text, "Interpolated FPS: 0.00") && Contains(text, "Late frames: 0"));
        CHECK(Contains(text, "rendered 8.00/8.00/8.00 ms (n=39)") && Contains(text, "Rendered (unique) FPS: 125.00"));
        CHECK(Contains(text, "Effective VSync: on (FIFO)") && Contains(text, "swapchain fell back to FIFO") &&
              Contains(text, "the display refresh limits the presented frames, the game keeps its rate"));
        CHECK(Contains(text, "GPU source-copy completions: 39/40") && Contains(text, "Engine FPS: 125.00") &&
              Contains(text, "Suspended/skipped: 1/0") && NamesNoOldMode(text));
    }
    {
        // A frame later than one and a half periods is late; a repeated present is named.
        Report::SessionTelemetry report;
        const auto start = Report::SessionTelemetry::Clock::time_point{} + 1s;
        report.Configure(60, 60, 144.0, true);
        report.Flip(start);
        report.Flip(start + 16ms);
        report.Flip(start + 56ms);
        report.Present(start, false, true, false);
        report.Present(start + 16ms, true, true, false);
        const auto text = report.Report(60, 0, 0, 0);
        CHECK(Contains(text, "Late frames: 1") && Contains(text, "NATIVE RENDERING WITH REPEATED PRESENTS") &&
              !Contains(text, "DISPLAY LIMITED") && Contains(text, "Effective VSync: off"));
    }
    {
        Report::SessionTelemetry fallback;
        fallback.Configure(144, 30, 144.0, true);
        CHECK(Contains(fallback.Report(30, 0, 0, 0), "144 FPS timing unavailable, the original 30 FPS ran"));
        Report::SessionTelemetry unlimited;
        unlimited.Configure(0, 30, 144.0, true);
        const auto text = unlimited.Report(30, 0, 0, 0);
        CHECK(Contains(text, "Requested FPS: Unlimited") && Contains(text, "Unlimited unavailable, the original 30 FPS ran"));
    }
}


// ---- Pacing at every rate: accounting, display and VSync, late frames, a host under the rate ----

std::string Fixed(double value, const char* format = "%.2f") {
    char text[48];
    std::snprintf(text, sizeof(text), format, value);
    return text;
}

// A session fed one flip and present per interval: the engine's frames as the report counts them.
std::string RunSession(int requested, int engine, double display, bool vsync, bool fifo, int frames,
                       const std::function<double(int)>& interval_ms, std::uint64_t retired = ~0ULL) {
    Report::SessionTelemetry report;
    report.Configure(requested, engine, display, vsync);
    const auto period = std::chrono::duration_cast<nanoseconds>(std::chrono::duration<double, std::milli>(1000.0 / engine));
    double elapsed_ms = 0.0;
    for (int i = 0; i < frames; ++i) {
        elapsed_ms += interval_ms(i);
        const auto now = At(1.0) + std::chrono::duration_cast<nanoseconds>(std::chrono::duration<double, std::milli>(elapsed_ms));
        report.Flip(now);
        report.EngineFrame(now, std::uint32_t(i));
        report.Present(now + std::chrono::milliseconds(1), false, true, fifo);
        report.Vblank(now, period);
    }
    return report.Report(engine, std::uint64_t(frames), std::uint64_t(frames), retired == ~0ULL ? std::uint64_t(frames) : retired);
}

void TestPacingEveryRate() {
    for (const int engine : kEngineRates) {
        const int before = g_failures;
        const double period_ms = 1000.0 / engine;
        const auto steady = [period_ms](int) { return period_ms; };
        const std::string label = std::to_string(engine);
        // Requested against effective, native frames only, no repeated present, every GPU source copy retired.
        const std::string text = RunSession(engine, engine, 240.0, true, false, 120, steady);
        CHECK(Contains(text, ("Requested FPS: " + label + " | Engine target: " + label + " FPS").c_str()));
        CHECK(Contains(text, ("Rendered (unique) FPS: " + Fixed(engine)).c_str()) &&
              Contains(text, ("Engine FPS: " + Fixed(engine)).c_str()));
        CHECK(Contains(text, "Repeated FPS: 0.00 (0)") && Contains(text, "Interpolated FPS: 0.00") &&
              Contains(text, "Pacing: NATIVE RENDERING |") && !Contains(text, "REPEATED") &&
              !Contains(text, "PERFORMANCE LIMITED") && Contains(text, "Late frames: 0") &&
              Contains(text, "VBlank stalls: 0") && Contains(text, "GPU source-copy completions: 120/120") &&
              Contains(text, "Rejected presents: 0") && NamesNoOldMode(text));
        // A GPU copy that has not retired is shown as it is.
        CHECK(Contains(RunSession(engine, engine, 240.0, true, false, 120, steady, 100).c_str(),
                       "GPU source-copy completions: 100/120"));
        // VSync requested or not, FIFO or mailbox granted: the effective mode and any fallback are named.
        for (const bool vsync : {true, false}) {
            for (const bool fifo : {true, false}) {
                const std::string mode = RunSession(engine, engine, 240.0, vsync, fifo, 60, steady);
                CHECK(Contains(mode, fifo ? "Effective VSync: on (FIFO)" : "Effective VSync: off"));
                CHECK(Contains(mode, "swapchain fell back to FIFO") == (fifo && !vsync));
            }
        }
        // A display below the engine rate limits the presented frames only, and only when VSync holds it there.
        for (const double display : kDisplays) {
            const std::string shown = RunSession(engine, engine, display, true, true, 60, steady);
            CHECK(Contains(shown, "DISPLAY LIMITED") == (static_cast<int>(display + 0.5) < engine));
            CHECK(!Contains(shown, "PERFORMANCE LIMITED"));
            CHECK(!Contains(RunSession(engine, engine, display, false, false, 60, steady), "DISPLAY LIMITED"));
        }
        // Late frames and missed deadlines are counted one by one; a frame within one and a half periods is on time.
        CHECK(Contains(RunSession(engine, engine, 240.0, true, false, 120,
                                  [&](int i) { return i == 60 ? period_ms * 1.6 : period_ms; }),
                       "Late frames: 1"));
        CHECK(Contains(RunSession(engine, engine, 240.0, true, false, 120,
                                  [&](int i) { return i == 40 || i == 80 ? period_ms * 2.0 : period_ms; }),
                       "Late frames: 2"));
        CHECK(Contains(RunSession(engine, engine, 240.0, true, false, 120,
                                  [&](int i) { return i == 60 ? period_ms * 1.4 : period_ms; }),
                       "Late frames: 0"));
        // A host under the rate: named as limited with the speed the game then runs at, never silent.
        const std::string slow = RunSession(engine, engine, 240.0, true, false, 90, [&](int) { return period_ms * 1.5; });
        CHECK(Contains(slow, "PERFORMANCE LIMITED"));
        CHECK(Contains(slow, ("the host sustains about " + Fixed(engine / 1.5, "%.0f") + " of " + label +
                              " FPS: frame-counted gameplay runs at about 67% of its original speed")
                                 .c_str()));
        CHECK(!Contains(RunSession(engine, engine, 240.0, true, false, 90, [&](int) { return period_ms + 0.5; }),
                        "PERFORMANCE LIMITED"));
        CHECK(Contains(RunSession(engine, engine, 240.0, true, false, 90, [&](int) { return period_ms + 1.5; }),
                       "PERFORMANCE LIMITED"));
        // Presents on every display: frames the display cannot show are replaced and counted, never repeated, and a
        // display at least as fast shows every frame.
        const bool coalesce = Pacing::CoalescePresents(Pacing::VblankHz(engine));
        for (const double display : kDisplays) {
            const SwapRun run = SimulateSwap(engine, display, coalesce);
            CHECK(run.presented <= run.flips);
            CHECK(coalesce ? run.presented + run.replaced == run.flips : run.replaced == 0 && run.presented == run.flips);
            CHECK(display < engine || run.replaced == 0);
        }
        Cell(engine, "pacing", "synthetic",
             "requested and effective rate, native frames, no repeats, VSync and display, late frames, replacement, host under rate",
             before);
    }
}

// The guest flips on a vblank only: a frame that misses its vblank waits for the next one, so a host just under the
// rate runs the game at half of it, and any host under it slows the frame-counted timing in proportion. The report
// states the speed the game ran at; a host on the rate runs at the original speed.
void TestHostUnderRateSlowsGameplay() {
    for (const int engine : kEngineRates) {
        const int before = g_failures;
        const double period = 1.0 / Pacing::VblankHz(engine);
        const double flip_period = engine > 30 ? period : 2 * period;
        const Outcome fits = Simulate({.engine_hz = engine, .work = [&](long long) { return flip_period * 0.8; }});
        CHECK(std::abs(fits.game_time - fits.seconds) < 2.0 / engine);
        if (engine > 30) {
            const Outcome misses = Simulate({.engine_hz = engine, .work = [&](long long) { return period * 1.05; }});
            CHECK(misses.min_flip_gap == 2 && std::abs(misses.game_time / misses.seconds - 0.5) < 0.02);
            const Outcome third = Simulate({.engine_hz = engine, .work = [&](long long) { return period * 2.05; }});
            CHECK(third.min_flip_gap == 3 && std::abs(third.game_time / third.seconds - 1.0 / 3.0) < 0.02);
            const std::string text = RunSession(engine, engine, 240.0, true, false, 90,
                                                [&](int) { return 2000.0 / engine; });
            CHECK(Contains(text, "PERFORMANCE LIMITED") && Contains(text, "runs at about 50% of its original speed"));
        }
        // A known limitation, not a timing pass: the checks only prove the report states the reduced speed.
        std::printf("LIMIT %d FPS: a host under the rate slows the game (half the rate just under it); reported %s\n",
                    engine, g_failures == before ? "correctly" : "WRONGLY");
    }
}

// Unlimited cannot start the game: no timing profile exists for it and nothing presents repeated frames in its place.
void TestUnlimitedRefused() {
    const int before = g_failures;
    const Choice::Choice& unlimited = *Choice::Find("0");
    CHECK(!unlimited.available && Choice::EngineHz(unlimited) == 0 && unlimited.fps == 0);
    for (const Choice::Choice& choice : Choice::kChoices) CHECK(choice.available == (choice.fps != 0));
    CHECK(Pacing::VblankHz(0) == 60 && !Pacing::CoalescePresents(Pacing::VblankHz(0)));
    const std::string launcher = ReadSource("launcher/launcher.cpp"), loader = ReadSource("src/loader.c");
    // The Frame rate row offers fixed rates only; an older Unlimited setting is shown by name until changed.
    CHECK(InOrder(ReadSource("launcher/launcher_pages.cpp"),
                  {"void GameplayRows(", "for (const frame_rate::Choice& choice : frame_rate::kChoices) {",
                   "if (choice.available || current_rate == choice.id) frame_rates.push_back(",
                   "ui.Combo(\"Frame rate\""}));
    CHECK(InOrder(launcher, {"frame_rate::EngineHz(frame_rate::Parse(settings_.Get(kFrameRateKey,", ") == 0)",
                             "return trg::PlayCheck{false, frame_rate::kUnlimitedUnavailable,"}));
    CHECK(InOrder(loader, {"if (!requested) {", "Frame rate: Unlimited is not available", "at the original 30 FPS",
                           "} else if (requested!=30) {"}));
    Report::SessionTelemetry report;
    report.Configure(0, 30, 144.0, true);
    CHECK(Contains(report.Report(30, 0, 0, 0), "Unlimited unavailable, the original 30 FPS ran"));
    std::printf("MATRIX 0 refused %s synthetic Unlimited not offered, an older setting blocks Play, the loader runs 30 FPS and says so\n",
                g_failures == before ? "PASS" : "FAIL");
}

// ---- The frame report ----

void TestStallMonitor() {
    Report::StallMonitor stalls;
    const auto start = At(5.0);
    CHECK(!stalls.Tick(start, kVblank) && !stalls.Tick(start + kVblank, kVblank));
    CHECK(!stalls.Tick(start + 4 * kVblank, kVblank) && stalls.Count() == 0); // three periods: not yet a stall
    CHECK(stalls.Tick(start + 4 * kVblank + std::chrono::milliseconds(120), kVblank) && stalls.Count() == 1);
    CHECK(!stalls.Tick(start + 4 * kVblank + std::chrono::milliseconds(400), kVblank) && stalls.Count() == 2);
    CHECK(std::abs(stalls.LongestMs() - 280.0) < 0.01);
    stalls.Take();
    CHECK(stalls.Count() == 0 && stalls.LongestMs() == 0.0);
    CHECK(stalls.Tick(start + 4 * kVblank + std::chrono::milliseconds(800), kVblank));
}

void TestSummaryTiming() {
    const Report::SummaryClock clock{At(0.0)};
    CHECK(Report::ReportDue(clock, At(59.9), false) == Report::Report::None);
    CHECK(Report::ReportDue(clock, At(60.0), false) == Report::Report::Minute);
    CHECK(Report::ReportDue(clock, At(9.9), true) == Report::Report::FinalTooShort);
    CHECK(Report::ReportDue(clock, At(10.0), true) == Report::Report::Final);
    CHECK(Report::FinalHeader(42.04) == "Frame rate: window closed, the last 42.0 s:");

    // Answered by the present thread.
    {
        Report::FinalSummary summary;
        CHECK(!summary.Pending());
        std::atomic<bool> stop{false};
        std::thread present([&] {
            while (!stop) {
                if (summary.Pending()) {
                    summary.Done();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        const auto begin = Clock::now();
        CHECK(summary.RequestAndWait(std::chrono::seconds(5)));
        CHECK(Clock::now() - begin < std::chrono::seconds(2) && !summary.Pending());
        stop = true;
        present.join();
        summary.Done(); // a late answer changes nothing
        CHECK(summary.RequestAndWait(std::chrono::milliseconds(1)) && !summary.Pending());
    }
    // No present thread: the wait is bounded and no answer is asked for afterwards.
    {
        Report::FinalSummary summary;
        const auto begin = Clock::now();
        CHECK(!summary.RequestAndWait(std::chrono::milliseconds(30)));
        CHECK(Clock::now() - begin < std::chrono::seconds(2) && !summary.Pending());
        summary.Done();
        CHECK(!summary.RequestAndWait(std::chrono::milliseconds(1)));
    }
}

// ---- Wiring ----

void TestNativeContextRetirement() {
    using namespace CfbNativeContext;
    struct FakeScheduler {
        uint64_t next{41}, submitted{}, completed{};
        std::vector<std::pair<uint64_t, std::function<void()>>> pending;

        uint64_t CurrentTick() const { return next; }
        void DeferOperation(std::function<void()> operation) { pending.emplace_back(next, std::move(operation)); }
        void Flush() { submitted = next++; }
        void Complete(uint64_t tick) {
            completed = std::min(tick, submitted);
            std::erase_if(pending, [this](auto& op) {
                if (op.first > completed) return false;
                op.second();
                return true;
            });
        }
    } scheduler;
    MorphSamples samples;
    Probe probe;
    CfbGpuEngineSample engine{};
    engine.labels_valid = 1;
    engine.label_addresses[0] = 0x1000;
    engine.label_addresses[1] = 0x1010;
    engine.frame_count = 14;
    CHECK(samples.Note({0x5000, 0x2000, 48, 0x6000}));
    CHECK(samples.Note({0x5010, 0x3000, 48, 0x6010}));
    CHECK(samples.Find({0x2030, 16}).descriptor == 0);
    CHECK(samples.Find({0x302f, 1}).descriptor == 0x5010);

    std::vector<std::pair<Observation, uint64_t>> retired;
    const auto complete = [&](const Observation& observed, uint64_t tick) { retired.emplace_back(observed, tick); };
    probe.BeginDraw();
    probe.BindVertex({0x3000, 16}, samples);
    probe.BindIndex({0x7000, 12});
    probe.Label(0x1010, engine, samples);
    probe.RetireOnFlush(scheduler, complete);
    CHECK(scheduler.pending.empty());

    probe.BeginDraw();
    probe.BindVertex({0x2000, 48}, samples);
    probe.BindIndex({0x8000, 24});
    probe.DrawRecorded();
    probe.Label(0x1014, engine, samples);
    probe.RetireOnFlush(scheduler, complete);
    CHECK(scheduler.pending.empty());
    engine.labels_valid = 0;
    probe.Label(0x1010, engine, samples);
    probe.RetireOnFlush(scheduler, complete);
    CHECK(scheduler.pending.empty());
    engine.labels_valid = 1;

    probe.Label(0x1010, engine, samples);
    CHECK(retired.empty());
    probe.RetireOnFlush(scheduler, complete);
    probe.RetireOnFlush(scheduler, complete);
    CHECK(scheduler.pending.size() == 1);
    scheduler.Complete(41);
    CHECK(retired.empty());
    scheduler.Flush();
    scheduler.Complete(40);
    CHECK(retired.empty());

    for (int frame = 0; frame < 89; ++frame) probe.Label(0x1000, engine, samples);
    probe.BeginDraw();
    probe.BindVertex({0x3000, 48, true}, samples, true);
    probe.BindIndex({0x9000, 12});
    probe.DrawRecorded();
    engine.frame_count = 104;
    probe.Label(0x1000, engine, samples);
    probe.RetireOnFlush(scheduler, complete);
    CHECK(scheduler.pending.size() == 2);
    scheduler.Flush();
    scheduler.Complete(41);
    CHECK(retired.size() == 1 && scheduler.pending.size() == 1);
    scheduler.Complete(42);
    CHECK(retired.size() == 2 && scheduler.pending.empty());
    if (retired.size() != 2) return;
    const auto& [first, first_tick] = retired[0];
    const auto& [second, second_tick] = retired[1];
    CHECK(first.context == 1 && first.engine_frame == 14 && first_tick == 41 && first.label == 0x1010);
    CHECK(first.morph.descriptor == 0x5000 && first.vertex.address == 0x2000 && first.index.address == 0x8000);
    CHECK(second.context == 0 && second.engine_frame == 104 && second_tick == 42 && second.label == 0x1000);
    CHECK(second.morph.descriptor == 0x5010 && second.vertex.address == 0x3000 && second.index.address == 0x9000 &&
          second.vertex.streamed && second.shader_binding);
    samples.Stop();
    CHECK(!samples.Available() && !samples.Note({0x5000, 0x2000, 48, 0x6000}));

    TargetRetirement targets;
    targets.Note(scheduler, engine, 2, 0x1000, 0x20000);
    targets.Note(scheduler, engine, 1, 0x1000, 0x20000);
    targets.Note(scheduler, engine, 0, 0x1000, 0);
    auto duplicated = engine;
    duplicated.label_addresses[1] = duplicated.label_addresses[0];
    targets.Note(scheduler, duplicated, 0, 0x1000, 0x20000);
    CHECK(targets.Snapshot().rejected == 4 && scheduler.pending.empty());

    targets.Note(scheduler, engine, 0, 0x1000, 0x20000);
    const auto first_copy = targets.Snapshot();
    CHECK(first_copy.submitted == 1 && first_copy.retired == 0 && !first_copy.latest[0].retired);
    CHECK(first_copy.latest[0].address == 0x20000 && first_copy.latest[0].label == 0x1000 &&
          first_copy.latest[0].tick == 43);
    scheduler.Complete(43);
    CHECK(targets.Snapshot().retired == 0);
    scheduler.Flush();

    targets.Note(scheduler, engine, 0, 0x1000, 0x30000);
    targets.Note(scheduler, engine, 1, 0x1010, 0x40000);
    scheduler.Flush();
    scheduler.Complete(43);
    const auto between = targets.Snapshot();
    CHECK(between.submitted == 3 && between.retired == 1 && !between.latest[0].retired &&
          !between.latest[1].retired);
    CHECK(between.latest[0].tick == 44 && between.latest[0].serial != first_copy.latest[0].serial);
    scheduler.Complete(44);
    const auto complete_copies = targets.Snapshot();
    CHECK(complete_copies.retired == 3 && complete_copies.latest[0].retired && complete_copies.latest[1].retired);
}

void TestDriverWiring() {
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    const std::string thread = FunctionText(driver, "void VideoOutDriver::PresentThread(std::stop_token token) {");
    CHECK(!thread.empty());
    // The guest's flips keep shadPS4's flip rate rule.
    CHECK(Contains(thread, "if (CfbFramePacing::GuestFlipDue(flip_rate, vblank_status.count)) {"));
    CHECK(!Contains(driver, "flip_gate"));
    // The vblank and its events inside one bounded tick; nothing presents a finished frame again to raise the rate.
    CHECK(InOrder(thread, {"timer.Start();", "const auto tick_start = std::chrono::steady_clock::now();",
                           "Flip(request);", "vblank_status.count++;", "main_port.vblank_cv.notify_all();",
                           "summary.Tick(tick_start, vblank_period, flip_rate);", "timer.End();"}));
    CHECK(!Contains(driver, "RepeatLastFrame") && !Contains(driver, "RepeatPlan") && !Contains(driver, "WaitUntilSlot"));
    // The engine rate the loader activates becomes the vblank before the next tick, with a schedule of its own.
    CHECK(Contains(thread, "Common::AccurateTimer timer{vblank_hz, 2};"));
    CHECK(InOrder(thread, {"while (!token.stop_requested()) {",
                           "CfbFramePacing::EngineRate().load(std::memory_order_relaxed); active != engine_hz) {",
                           "vblank_hz = EmulatorSettings.GetVblankFrequency();",
                           "vblank_period = std::chrono::nanoseconds(1000000000 / vblank_hz);",
                           "timer = Common::AccurateTimer{vblank_hz, 2};", "start_pacing();", "timer.Start();"}));
    CHECK(InOrder(driver, {"extern \"C\" void cfbgpu_set_engine_rate(int engine_hz) {",
                           "CfbFramePacing::EngineRate().store(engine_hz, std::memory_order_relaxed);"}));
    const std::string settings = ReadSource("gpu/shim/core/emulator_settings.h");
    CHECK(Contains(settings,
                   "u32 GetVblankFrequency() { return CfbFramePacing::VblankHz(CfbFramePacing::EngineRate().load()); }"));
    // The game is told the display's refresh it always saw: no 119.88 Hz report at high rates.
    CHECK(!Contains(driver, "SCE_VIDEO_OUT_REFRESH_RATE_119_88HZ"));
    // One limiter: the vblank clock; nothing else sleeps on the present thread.
    CHECK(!Contains(thread, "sleep_for") && !Contains(thread, "SDL_Delay") && !Contains(thread, "Sleep("));
    CHECK(InOrder(thread, {"coalesce_presents.store(CfbFramePacing::CoalescePresents(vblank_hz)",
                           "CfbFrameReport::Session().Configure(frame_rate, engine_hz, display_hz, vsync);"}));
    // Above 60 Hz a new game frame replaces one still queued, which is freed unpresented; other work only queues.
    CHECK(InOrder(driver, {"void VideoOutDriver::RunPresenter(std::function<void()> work, bool if_idle, Vulkan::Frame* game_frame) {",
                           "if (if_idle && (swap_busy || !swap_queue.empty())) {", "return;",
                           "if (game_frame && coalesce_presents.load(std::memory_order_relaxed)) {",
                           "replaced = queued->game_frame;", "*queued = SwapWork{std::move(work), game_frame};",
                           "swap_queue.push_back(SwapWork{std::move(work), game_frame});",
                           "presenter->DropFrame(replaced);", "return;", "swap_cv.notify_one();"}));
    CHECK(InOrder(driver, {"void VideoOutDriver::DrawLastFrame() {", "presenter->PrepareLastFrame();",
                           "presenter->Present(frame, true);", "}, true);"}));
    const std::string flip = FunctionText(driver, "void VideoOutDriver::Flip(const Request& req) {");
    CHECK(InOrder(flip, {"CfbOverlay::LogGuestFlip();", "presenter->Present(frame);", "}, false, req.frame);",
                         "flip_status.count++;"}));
    // Diagnostics: the pacing once and on changes, the guest's flip rate on changes, a summary each minute.
    CHECK(Contains(thread, "VideoOut: vblank %u Hz, frame rate %s, engine %d FPS, VSync %s, display %.2f Hz, %s"));
    CHECK(InOrder(thread, {"if (flip_rate != logged_flip_rate) {", "logged_flip_rate = flip_rate;",
                           "VideoOut: guest flip rate %d"}));
    const std::string debug = FunctionText(driver, "void DebugSimulation(");
    CHECK(InOrder(debug, {"const u64 submissions = CfbStats::submissions.load(",
                          "guest graphics submissions processed %llu", "submissions - debug_submissions_",
                          "debug_submissions_ = submissions;"}));
    const std::string liverpool = ReadSource("gpu/shadps4/video_core/amdgpu/liverpool.cpp");
    CHECK(InOrder(liverpool, {"draw_prep->EndSubmission();", "if (seq != NoSeq) {",
                              "CfbStats::submissions.fetch_add(1", "#ifndef _WIN32",
                              "if (seq != NoSeq && CfbStats::enabled) {"}));
    const std::string write_data = FunctionText(liverpool, "void RunWriteData(");
    CHECK(InOrder(write_data, {"WaitHostCopies();", "WaitDeferredSignals();", "0xdeadbeefu",
                               "std::memcpy", "NoteNativeContextLabel(target);"}));
    const std::string rasterizer = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp");
    const std::string flush = FunctionText(rasterizer, "u64 Rasterizer::Flush()");
    CHECK(InOrder(flush, {"DrainDrawPipe();", "RetireOnFlush(scheduler", "scheduler.Flush(info);"}));
    const std::string gnm = ReadSource("gpu/shadps4/core/libraries/gnmdriver/gnmdriver.cpp");
    const std::string patch_flip = FunctionText(gnm, "static inline s32 PatchFlipRequest(");
    CHECK(InOrder(patch_flip, {"backup[1] == PM4CmdNop::PayloadType::PrepareFlipLabel", "backup[4] == 0xdeadbeefu",
                              "sceVideoOutSubmitEopFlip", "flip_arg, completion_label", "write_label->data[0]"}));
    const std::string video_out = ReadSource("gpu/shadps4/core/libraries/videoout/video_out.cpp");
    CHECK(InOrder(FunctionText(video_out, "s32 sceVideoOutSubmitEopFlip("),
                  {"RegisterOnce(", "SubmitFlip(port, buf_id, flip_arg, true, completion_label)"}));
    CHECK(Contains(driver, "PrepareFrame(group, buffer.address_left, flip_arg, completion_label)"));
}

void TestPresenterAndWindowWiring() {
    const std::string presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    const std::string prepare = FunctionText(presenter, "Frame* Presenter::PrepareFrame(");
    CHECK(InOrder(prepare, {"pp_pass.Render(", "frame->ready_tick = draw_scheduler.CurrentTick();",
                            "Targets().Note(draw_scheduler", "draw_scheduler.Flush(info);"}));
    const std::string present = FunctionText(presenter, "void Presenter::Present(Frame* frame, bool is_reusing_frame,");
    // A present skipped while minimized, hidden or recreating is not counted; a repeat is counted as one.
    CHECK(InOrder(present, {"start != CfbPresent::FrameStart::Acquired) {", "free_frame();", "return;",
                            "CfbOverlay::LogPresent(is_reusing_frame);", "swapchain.Present(&usable);",
                            "CfbFrameReport::Session().Present"}));
    CHECK(InOrder(present, {"if (!is_reusing_frame) {", "last_submit_frame = frame;"}));
    CHECK(InOrder(present, {"if (!is_reusing_frame && is_game_frame) {", "DebugState.IncFlipFrameNum();"}));
    // The repeated frame is taken out of the free queue while shown: the GPU thread can neither draw into it nor
    // recreate it, and a new frame on its way is never redrawn.
    // A replaced frame is freed like a skipped present and counted apart.
    CHECK(InOrder(presenter, {"void Presenter::DropFrame(Frame* frame) {", "CfbFrameReport::Session().DropPresent();",
                              "free_queue.push_back(frame);", "free_cv.notify_one();"}));
    CHECK(InOrder(presenter, {"Frame* Presenter::PrepareLastFrame() {", "free_queue.erase(it);",
                              "WaitFrameFence(frame, \"frmfence\");"}));

    const std::string overlay = ReadSource("gpu/shim/cfb_overlay.cpp");
    CHECK(InOrder(overlay, {"void LogPresent(bool repeat) {", "repeated_frames.fetch_add(1", "presented_frames.fetch_add(1"}));
    CHECK(InOrder(overlay, {"void UpdateCounterText(", "if (seconds < 0.5) {",
                            "counter_text = CfbFrameReport::CounterText(CfbFrameReport::RatesBetween(from, to, seconds));"}));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    for (const char* event : {"case SDL_EVENT_WINDOW_DISPLAY_CHANGED:", "case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:",
                              "case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:"}) {
        CHECK(InOrder(window, {event, "UpdateDisplayRefresh();"}));
    }
    CHECK(InOrder(window, {"SDL_ShowWindow(window);", "UpdateDisplayRefresh();"}));
    CHECK(InOrder(window, {"void WindowSDL::UpdateFpsTitle() {", "if (elapsed < 1.0) {",
                           "CfbFrameReport::RatesBetween(fps_counters, counters, elapsed);", "fps = rates.game_fps;",
                           "presented_fps = rates.presented_fps;"}));

    const std::string gpu = ReadSource("gpu/shim/cfbgpu.cpp");
    CHECK(InOrder(gpu, {"if (Common::DeviceLost::IsLost()) {", "Observe(\"closing the window\");", "} else {",
                        "CfbFrameReport::WindowCloseSummary().RequestAndWait(std::chrono::milliseconds(250));",
                        "runtime_log_finalize();"}));
    CHECK(Contains(gpu, "CfbSettings::Load(config->settings_file);"));

    const std::string settings = ReadSource("gpu/shim/cfb_settings.cpp");
    CHECK(InOrder(settings, {"key == \"frame_rate\"", "v.frame_rate = cfb::frame_rate::Parse(value).fps;"}));
    // The launcher, the separate game process and a direct start all give the video core the same file.
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, {"snprintf(settings_file,sizeof(settings_file),\"%s/cfb.ini\",user_dir);",
                           "CfbGpuConfig gpu={title,serial,user_dir,settings_file,"}));
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestChoices();
    TestVblankRates();
    TestGuestFlipRate();
    TestVblankClockAtEveryRate();
    TestVblankClockAfterStall();
    TestGameplaySpeedAtEveryRate();
    TestSlowHostKeepsGuestTiming();
    TestPresentsOnEveryDisplay();
    TestPacingEveryRate();
    TestHostUnderRateSlowsGameplay();
    TestUnlimitedRefused();
    TestReadouts();
    TestSessionReport();
    TestStallMonitor();
    TestSummaryTiming();
    TestNativeContextRetirement();
    TestDriverWiring();
    TestPresenterAndWindowWiring();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
