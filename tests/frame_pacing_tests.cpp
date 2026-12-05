// Focused tests of the Frame rate: the choices (src/cfb_frame_rate.h), the presentation pacing (cfb_frame_pacing.h),
// the frame report (cfb_frame_report.h) and the vblank clock (common/thread.h) on simulated clocks, and their wiring in
// the VideoOut driver, the presenter, the window and the settings reader. No device, no window, no game.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

// The present thread's period: 1 s / 60 in whole nanoseconds, as driver.cpp computes it.
constexpr nanoseconds kVblank{1'000'000'000 / Pacing::kVblankHz};
constexpr double kDisplays[] = {0.0, 59.94, 60.0, 75.0, 90.0, 119.98, 120.0, 143.856, 144.0, 165.0, 240.0, 360.0};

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

// ---- The choices ----

void TestChoices() {
    const char* ids[] = {"30", "60", "90", "120", "144", "165", "240", "0"};
    const char* labels[] = {"30 FPS (Original, Recommended)",      "60 FPS (Experimental)",
                            "90 FPS (30 FPS gameplay + repeats)",
                            "120 FPS (30 FPS gameplay + repeats)", "144 FPS (30 FPS gameplay + repeats)",
                            "165 FPS (30 FPS gameplay + repeats)", "240 FPS (30 FPS gameplay + repeats)",
                            "Unlimited (30 FPS gameplay + repeats)"};
    CHECK(std::size(Choice::kChoices) == std::size(ids));
    for (std::size_t i = 0; i < std::size(ids) && i < std::size(Choice::kChoices); ++i) {
        const Choice::Choice& choice = Choice::kChoices[i];
        CHECK(std::string(choice.id) == ids[i] && std::string(choice.label) == labels[i]);
        // The engine test runs the whole game every vblank; every other choice keeps its 30 FPS gameplay.
        CHECK(choice.gameplay == (choice.engine_60 ? 60 : Choice::kGameplayFps) &&
              choice.presented == std::stoi(choice.id));
        CHECK(Choice::Find(choice.id) == &choice && &Choice::Parse(choice.id) == &choice);
        // Repeats are never described as frames the game makes or as interpolation.
        const std::string label = choice.label;
        CHECK(label.find("60 FPS gameplay") == std::string::npos && label.find("nterpol") == std::string::npos);
        // Only the experimental choice changes the game's flip rate; the repeat choices leave it alone.
        CHECK(choice.engine_60 == (std::string(choice.id) == "60"));
    }
    CHECK(Choice::kGameplayFps == 30 && &Choice::kDefault == &Choice::kChoices[0] && !Choice::kDefault.engine_60);
    CHECK(Pacing::RepeatCadenceHz(Choice::Parse("60").presented, 144.0) == 0);
    for (const char* other : {"", "59", "15", "45", "30 ", "Unlimited", "-1", "1000"}) {
        CHECK(Choice::Find(other) == nullptr && &Choice::Parse(other) == &Choice::kDefault);
    }
    const std::string help = Choice::kHelp;
    CHECK(help.find("30 FPS is the original game speed and is recommended") == 0);
    // The experimental choice names what is converted and that it is not validated; the repeat choices keep 30 FPS
    // gameplay and are never called new frames.
    CHECK(help.find("nterpol") == std::string::npos && help.find("60 FPS gameplay") == std::string::npos);
    CHECK(help.find("time step, game clock, scripts and timed waits are converted") != std::string::npos &&
          help.find("not validated yet") != std::string::npos &&
          help.find("Higher choices keep 30 FPS gameplay") != std::string::npos);
    CHECK(help.find("Applies at the next game start.") != std::string::npos);
}

// ---- Repeat cadence and plan ----

void TestRepeatCadence() {
    for (const double display : kDisplays) {
        CHECK(Pacing::RepeatCadenceHz(30, display) == 0); // Original: the game's own flips only
    }
    struct Case {
        int setting;
        double display;
        unsigned cadence;
    };
    const Case cases[] = {
        {90, 0.0, 90},       {90, 60.0, 0},      {90, 59.94, 0},     {90, 90.0, 90},    {90, 144.0, 90},
        {120, 75.0, 75},     {144, 119.98, 120}, {144, 143.856, 144}, {165, 144.0, 144}, {240, 240.0, 240},
        {240, 165.0, 165},   {0, 0.0, 480},      {0, 60.0, 0},        {0, 144.0, 144},   {0, 360.0, 360},
        {0, 1000.0, 480},
    };
    for (const Case& c : cases) {
        const unsigned cadence = Pacing::RepeatCadenceHz(c.setting, c.display);
        CHECK(cadence == c.cadence);
        if (cadence != c.cadence) {
            std::printf("  setting %d on %.2f Hz: %u, expected %u\n", c.setting, c.display, cadence, c.cadence);
        }
    }
    CHECK(Pacing::ModeName(0) == "Unlimited" && Pacing::ModeName(144) == "144 FPS" && Pacing::ModeName(30) == "30 FPS");
    CHECK(Pacing::NominalHz(59.94) == 60 && Pacing::NominalHz(143.856) == 144 && Pacing::NominalHz(119.98) == 120);
}

// The presents of one vblank interval: the new frame at its start, then the repeats as the present thread runs them.
std::vector<Clock::time_point> RunInterval(Pacing::RepeatPlan& plan, Clock::time_point start, bool new_frame) {
    std::vector<Clock::time_point> presents;
    if (new_frame) {
        presents.push_back(start);
    }
    plan.BeginInterval(start, kVblank, new_frame);
    while (const auto slot = plan.NextRepeat()) {
        presents.push_back(*slot);
        plan.Repeated(*slot);
    }
    return presents;
}

void TestRepeatPlan() {
    const auto start = At(1.0);
    Pacing::RepeatPlan off;
    CHECK(!off.Enabled());
    off.BeginInterval(start, kVblank, true);
    CHECK(!off.NextRepeat() && off.Presents() == 0);
    CHECK(!Pacing::RepeatPlan(60, 60).Enabled() && !Pacing::RepeatPlan(90, 0).Enabled());

    Pacing::RepeatPlan plan{120, 60};
    plan.BeginInterval(start, kVblank, true);
    CHECK(plan.Presents() == 2 && plan.NextRepeat() == start + kVblank / 2);
    plan.Repeated(start + kVblank / 2 + std::chrono::microseconds(50));
    CHECK(!plan.NextRepeat());

    Pacing::RepeatPlan ninety{90, 60};
    std::vector<unsigned> counts;
    for (int k = 0; k < 6; ++k) {
        RunInterval(ninety, start + k * kVblank, k % 2 == 0);
        counts.push_back(ninety.Presents());
    }
    CHECK((counts == std::vector<unsigned>{1, 2, 1, 2, 1, 2}));

    // The second vblank of a 30 FPS frame has no new frame: its repeats start with the interval.
    Pacing::RepeatPlan idle{240, 60};
    idle.BeginInterval(start, kVblank, false);
    CHECK(idle.Presents() == 4 && idle.NextRepeat() == start);

    // A late wake shows one repeat and drops the slots it missed: no burst.
    Pacing::RepeatPlan late{240, 60};
    late.BeginInterval(start, kVblank, true);
    CHECK(late.NextRepeat() == start + kVblank / 4);
    late.Repeated(start + kVblank * 3 / 4 + std::chrono::microseconds(10));
    CHECK(!late.NextRepeat());
    late.BeginInterval(start + kVblank, kVblank, true);
    late.Repeated(start + kVblank + kVblank / 2);
    CHECK(late.NextRepeat() == start + kVblank + kVblank * 3 / 4);
}

struct PlanRun {
    long long presents = 0;
    unsigned min_per_interval = ~0u, max_per_interval = 0;
    nanoseconds min_gap = nanoseconds::max(), max_gap{};
    bool inside_interval = true;
};

// Vblanks of a game flipping every second vblank, as the original 30 FPS does.
PlanRun RunPlan(unsigned cadence, long long vblanks, const std::function<bool(long long)>& new_frame) {
    Pacing::RepeatPlan plan{cadence, Pacing::kVblankHz};
    PlanRun run;
    bool any = false;
    Clock::time_point last{};
    for (long long k = 0; k < vblanks; ++k) {
        const auto start = At(0.0) + k * kVblank;
        const auto presents = RunInterval(plan, start, new_frame(k));
        run.presents += static_cast<long long>(presents.size());
        run.min_per_interval = std::min(run.min_per_interval, unsigned(presents.size()));
        run.max_per_interval = std::max(run.max_per_interval, unsigned(presents.size()));
        for (const auto at : presents) {
            run.inside_interval = run.inside_interval && at >= start && at < start + kVblank;
            if (any) {
                run.min_gap = std::min(run.min_gap, at - last);
                run.max_gap = std::max(run.max_gap, at - last);
            }
            last = at;
            any = true;
        }
    }
    return run;
}

bool EverySecondVblank(long long k) {
    return k % 2 == 0;
}

// Every choice on every display with the original 30 FPS game: an exact whole number of presents a second (the
// cadence, or the game's 30 when there are no repeats), never past the next vblank, gaps as even as the ratio allows.
void TestCadenceAtEveryChoiceAndDisplay() {
    for (const Choice::Choice& choice : Choice::kChoices) {
        for (const double display : kDisplays) {
            const unsigned cadence = Pacing::RepeatCadenceHz(choice.presented, display);
            const PlanRun run = RunPlan(cadence, Pacing::kVblankHz, EverySecondVblank);
            CHECK(run.presents == (cadence ? cadence : Choice::kGameplayFps));
            CHECK(display == 0.0 || cadence <= unsigned(Pacing::NominalHz(display)));
            CHECK(run.inside_interval);
            if (cadence) {
                const unsigned low = cadence / Pacing::kVblankHz;
                const unsigned high = low + (cadence % Pacing::kVblankHz ? 1 : 0);
                CHECK(run.min_per_interval == low && run.max_per_interval == high);
                CHECK(run.min_gap >= kVblank / high - nanoseconds(1) && run.max_gap <= kVblank / low + nanoseconds(1));
            } else {
                CHECK(run.max_gap == 2 * kVblank && run.min_gap == 2 * kVblank);
            }
        }
    }
}

// An hour of vblanks: exactly the cadence times 3600 presents (integer credit, no drift, no growing state).
void TestNoDriftOverAnHour() {
    for (const unsigned cadence : {75u, 90u, 120u, 144u, 165u, 240u, 360u, 480u}) {
        CHECK(RunPlan(cadence, 3600LL * Pacing::kVblankHz, EverySecondVblank).presents == cadence * 3600LL);
    }
    CHECK(RunPlan(0, 3600LL * Pacing::kVblankHz, EverySecondVblank).presents == 30LL * 3600);
}

// A present thread that missed vblanks resumes with an ordinary interval: no repeats are made up.
void TestPlanAfterStall() {
    Pacing::RepeatPlan plan{165, Pacing::kVblankHz};
    for (int k = 0; k < 10; ++k) {
        RunInterval(plan, At(0.0) + k * kVblank, k % 2 == 0);
    }
    const auto resumed = At(0.0) + 40 * kVblank;
    CHECK(RunInterval(plan, resumed, true).size() <= 3);
    plan.BeginInterval(resumed + kVblank, kVblank, false);
    const unsigned planned = plan.Presents();
    plan.Repeated(resumed + kVblank + kVblank * 9 / 10);
    CHECK(!plan.NextRepeat() && planned <= 3);
}

// ---- The guest flip rate ----

void TestGuestFlipRate() {
    for (std::uint64_t k = 0; k < 12; ++k) {
        CHECK(Pacing::GuestFlipDue(1, k) == (k % 2 == 0));
        CHECK(Pacing::GuestFlipDue(2, k) == (k % 3 == 0));
        CHECK(Pacing::GuestFlipDue(0, k) && Pacing::GuestFlipDue(-3, k));
    }
}

// ---- The present loop with the game behind it ----

// The original game (docs/GAME_PATCHES.md, Frame rate): each frame is one fixed step of 1/30 s, whatever time passed;
// the frame after a flip starts at the vblank that takes it, and the game asks for flip rate 1.
struct Scenario {
    int setting = 30;
    double display_hz = 0.0;
    double seconds = 10.0;
    int flip_rate = 1;
    std::function<double(long long frame)> work = [](long long) { return 0.020; }; // frame start to flip submit
};

struct Outcome {
    long long vblanks = 0, flips = 0, repeats = 0, max_presents_per_vblank = 0;
    double game_time = 0.0;
    long long min_flip_gap = LLONG_MAX; ///< in vblanks
    std::vector<long long> flip_vblanks;

    double Seconds() const { return double(vblanks) / Pacing::kVblankHz; }

    Report::Counters Counters() const {
        return {.guest_flips = std::uint64_t(flips), .presents = std::uint64_t(flips + repeats),
                .repeats = std::uint64_t(repeats)};
    }
};

Outcome Simulate(const Scenario& s) {
    Outcome out;
    const double period = 1.0 / Pacing::kVblankHz;
    Pacing::RepeatPlan plan{Pacing::RepeatCadenceHz(s.setting, s.display_hz), Pacing::kVblankHz};
    long long frame = 0, last_flip = -1;
    double submit = s.work(frame);
    for (long long k = 1;; ++k) {
        const double vblank = k * period;
        if (vblank >= s.seconds) {
            break;
        }
        bool new_frame = false;
        if (submit <= vblank && Pacing::GuestFlipDue(s.flip_rate, std::uint64_t(k))) {
            ++out.flips;
            out.game_time += 1.0 / Choice::kGameplayFps;
            out.flip_vblanks.push_back(k);
            if (last_flip >= 0) {
                out.min_flip_gap = std::min(out.min_flip_gap, k - last_flip);
            }
            last_flip = k;
            new_frame = true;
            submit = vblank + s.work(++frame);
        }
        ++out.vblanks;
        long long presents = new_frame ? 1 : 0;
        plan.BeginInterval(At(vblank), nanoseconds(std::llround(period * 1e9)), new_frame);
        while (const auto slot = plan.NextRepeat()) {
            plan.Repeated(*slot);
            ++out.repeats;
            ++presents;
        }
        out.max_presents_per_vblank = std::max(out.max_presents_per_vblank, presents);
    }
    return out;
}

// Original: 30 FPS gameplay at the game's own speed, every flip shown once, nothing repeated, never faster than 30.
void TestOriginalThirty() {
    for (const double work : {0.002, 0.010, 0.020, 0.030, 0.033}) {
        const Outcome o = Simulate({.work = [work](long long) { return work; }});
        CHECK(o.flips >= 299 && o.flips <= 300 && o.repeats == 0 && o.min_flip_gap == 2);
        CHECK(std::abs(o.game_time - 10.0) < 0.05);
        CHECK(o.vblanks == 599);
    }
}

// A slow host keeps the guest's own pacing: a flip completes only on a vblank that is a multiple of two, so frames
// slightly over 33 ms complete every fourth vblank, as in shadPS4 and Alienation. The presentation shows every one of
// them; nothing in the host halves them again.
void TestSlowHostKeepsGuestTiming() {
    for (const double work : {0.0336, 0.034, 0.040, 0.049}) {
        const Outcome o = Simulate({.work = [work](long long) { return work; }});
        CHECK(std::abs(o.flips / o.Seconds() - 15.0) < 0.1 && o.repeats == 0 && o.min_flip_gap == 4);
        CHECK(Report::RatesBetween({}, o.Counters(), o.Seconds()).presented_fps ==
              Report::RatesBetween({}, o.Counters(), o.Seconds()).game_fps);
    }
    const auto uneven = [](long long frame) { return frame % 2 ? 0.031 : 0.036; };
    CHECK(std::abs(Simulate({.work = uneven}).flips / Simulate({.work = uneven}).Seconds() - 20.0) < 0.2);
    // Flip rate 0 completes a flip every vblank (not used by this game, which always asks for 30).
    CHECK(Simulate({.flip_rate = 0, .work = [](long long) { return 0.005; }}).flips >= 598);
}

// Repeats only add presents: at every choice and display, slow or fast host, the vblanks, the flips, when they happen
// and the game time are those of the original 30 FPS; repeats fill the cadence and never pass the display's refresh.
void TestRepeatsLeaveTheGameAlone() {
    for (const double work : {0.008, 0.020, 0.034, 0.052}) {
        const auto fixed = [work](long long) { return work; };
        for (const double display : kDisplays) {
            const Outcome base = Simulate({.display_hz = display, .work = fixed});
            CHECK(base.repeats == 0);
            for (const Choice::Choice& choice : Choice::kChoices) {
                const Outcome o = Simulate({.setting = choice.presented, .display_hz = display, .work = fixed});
                CHECK(o.vblanks == base.vblanks && o.flips == base.flips && o.flip_vblanks == base.flip_vblanks &&
                      o.game_time == base.game_time);
                const unsigned cadence = Pacing::RepeatCadenceHz(choice.presented, display);
                const double presented = (o.flips + o.repeats) / o.Seconds();
                CHECK(cadence ? std::abs(presented - cadence) <= 1.0 : o.repeats == 0);
                CHECK(display == 0.0 || presented <= Pacing::NominalHz(display) + 0.1 || cadence == 0);
                const long long per_vblank = cadence ? (cadence + Pacing::kVblankHz - 1) / Pacing::kVblankHz : 1;
                CHECK(o.max_presents_per_vblank <= per_vblank);
            }
        }
    }
}

// The game's frames and the presents are counted apart: the counter and the title show the game's rate, then the
// presented rate when repeats add to it; a repeat is never counted as a game frame.
void TestReadouts() {
    // The engine's own frame count (src/engine_probe.h) is named only when the guest's flips fall behind it.
    const Report::Rates behind = Report::RatesBetween({}, {300, 300, 0, 600}, 10.0);
    CHECK(behind.game_fps == 30.0 && behind.simulation_fps == 60.0 && Report::SimulationDiffers(behind));
    CHECK(Report::CounterText(behind) == "30 FPS  33.3 ms  (simulation 60)");
    CHECK(Report::CounterText(Report::RatesBetween({}, {300, 1440, 1140, 600}, 10.0)) ==
          "30 FPS  33.3 ms  (simulation 60, 144 presented)");
    // A flip a frame, at 30 or at 60, names nothing; without the engine probe there is no count at all.
    CHECK(!Report::SimulationDiffers(Report::RatesBetween({}, {300, 300, 0, 300}, 10.0)));
    CHECK(!Report::SimulationDiffers(Report::RatesBetween({}, {600, 600, 0, 600}, 10.0)));
    const Report::Rates native = Report::RatesBetween({}, {300, 300, 0, 0}, 10.0);
    CHECK(native.simulation_fps < 0.0 && !Report::SimulationDiffers(native));

    const Outcome original = Simulate({.display_hz = 144.0});
    const Report::Rates o = Report::RatesBetween({}, original.Counters(), original.Seconds());
    CHECK(std::abs(o.game_fps - 30.0) < 0.2 && o.repeat_fps == 0.0 && !Report::PresentationDiffers(o));
    CHECK(Report::CounterText(Report::RatesBetween({}, {300, 300, 0}, 10.0)) == "30 FPS  33.3 ms");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_fps = true, .fps = o.game_fps,
                             .presented_fps = o.presented_fps})
              .find(" (presented") == std::string::npos);

    const Outcome unlimited = Simulate({.setting = 0, .display_hz = 144.0});
    const Report::Rates u = Report::RatesBetween({}, unlimited.Counters(), unlimited.Seconds());
    CHECK(std::abs(u.game_fps - 30.0) < 0.2 && std::abs(u.presented_fps - 144.0) <= 0.2);
    CHECK(std::abs(u.new_fps - u.game_fps) < 0.01 && std::abs(u.repeat_fps - (144.0 - 30.0)) < 0.3);
    CHECK(Report::CounterText(Report::RatesBetween({}, {300, 1440, 1140}, 10.0)) == "30 FPS  33.3 ms  (144 presented)");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_fps = true, .fps = 30.0, .presented_fps = 144.0}) ==
          "Catherine: Full Body | FPS: 30.00 (presented 144.00)");
    // A slow host at 120 on a 120 Hz display: the guest's own 15, repeats keep 120 presented.
    const Outcome slow = Simulate({.setting = 120, .display_hz = 120.0, .work = [](long long) { return 0.034; }});
    const Report::Rates r = Report::RatesBetween({}, slow.Counters(), slow.Seconds());
    CHECK(std::abs(r.game_fps - 15.0) < 0.2 && std::abs(r.presented_fps - 120.0) <= 0.2);
    CHECK(Report::CounterText(Report::RatesBetween({}, {200, 1200, 1000}, 10.0)) == "20 FPS  50.0 ms  (120 presented)");

    CHECK(Report::RatesBetween({}, {10, 10, 0}, 0.0).game_fps == 0.0);
    const Report::Rates back = Report::RatesBetween({100, 100, 50}, {90, 90, 40}, 1.0); // counters never run back
    CHECK(back.game_fps == 0.0 && back.presented_fps == 0.0 && back.repeat_fps == 0.0);
    CHECK(Report::RatesBetween({}, {0, 10, 20}, 1.0).repeat_fps == 10.0); // repeats never above the presents
    const Report::Rates line{.game_fps = 30.0, .presented_fps = 144.0, .new_fps = 30.0, .repeat_fps = 114.0};
    CHECK(Report::SummaryLine(line, 2, 120.4) ==
          "Frame rate: game 30.0 FPS; presented 144.0 a second (30.0 new, 114.0 repeats); vblank stalls 2 (longest "
          "120 ms)");
}

// ---- The vblank clock with repeats ----

// The present thread on a simulated clock: the production TickSchedule (60 Hz, at most two periods of lateness),
// the repeat plan inside each tick, presents taking `present_ns` each.
struct PresentLoop {
    Common::TickSchedule schedule{Pacing::kVblankHz, 2};
    Pacing::RepeatPlan plan;
    long long now = 0, present_ns = 300'000;
    std::vector<long long> starts;
    std::vector<unsigned> presents_per_tick;
    long long repeats = 0;

    explicit PresentLoop(unsigned cadence) : plan(cadence, Pacing::kVblankHz) {}

    void Tick(bool new_frame, long long stall_ns = 0, long long oversleep_ns = 0) {
        const long long begin = now;
        if (const nanoseconds owed = schedule.SleepBeforeTick(); owed.count() > 0) {
            now += owed.count() + oversleep_ns;
        }
        schedule.TickStarted(nanoseconds(now - begin));
        const long long start = now;
        starts.push_back(start);
        now += stall_ns;
        unsigned presents = 0;
        if (new_frame) {
            now += present_ns;
            ++presents;
        }
        plan.BeginInterval(Clock::time_point{} + nanoseconds(start), kVblank, new_frame);
        while (const auto slot = plan.NextRepeat()) {
            now = std::max(now, slot->time_since_epoch().count() + 0LL);
            now += present_ns;
            ++presents;
            ++repeats;
            plan.Repeated(Clock::time_point{} + nanoseconds(now));
        }
        presents_per_tick.push_back(presents);
        schedule.TickEnded(nanoseconds(now - start));
    }

    int BackToBack(std::size_t from) const {
        int count = 0;
        for (std::size_t i = std::max<std::size_t>(from, 1); i < starts.size(); ++i) {
            count += starts[i] - starts[i - 1] < kVblank.count() / 2;
        }
        return count;
    }
};

void TestVblankClockWithRepeats() {
    // An hour at every cadence: the vblank stays at 60.00, with the repeats inside each tick.
    for (const unsigned cadence : {0u, 90u, 144u, 240u, 480u}) {
        PresentLoop loop{cadence};
        const long long ticks = 3600LL * Pacing::kVblankHz;
        for (long long k = 0; k < ticks; ++k) {
            loop.Tick(k % 2 == 0, 0, 200'000);
        }
        const double seconds = (loop.starts.back() - loop.starts.front()) / 1e9;
        CHECK(std::abs((loop.starts.size() - 1) / seconds - 60.0) < 0.001);
        CHECK(std::abs(loop.repeats + ticks / 2 - double(cadence ? cadence : 30) * 3600.0) <= cadence + 1.0);
    }
    // A 500 ms stall and an hour away: at most two vblanks back to back, and no tick shows more than it planned.
    for (const long long stall : {500'000'000LL, 3'600'000'000'000LL}) {
        PresentLoop loop{144};
        for (int k = 0; k < 600; ++k) {
            loop.Tick(k % 2 == 0, k == 300 ? stall : 0);
        }
        CHECK(loop.BackToBack(300) <= 2);
        CHECK(*std::max_element(loop.presents_per_tick.begin(), loop.presents_per_tick.end()) <= 3);
    }
    // Presents slower than the cadence (a slow GPU or a blocking VSync present): missed slots are dropped, the vblank
    // keeps its rate and no tick grows a backlog.
    PresentLoop slow{240};
    slow.present_ns = 6'000'000;
    for (int k = 0; k < 600; ++k) {
        slow.Tick(k % 2 == 0);
    }
    const double seconds = (slow.starts.back() - slow.starts.front()) / 1e9;
    CHECK(std::abs((slow.starts.size() - 1) / seconds - 60.0) < 0.5);
    CHECK(*std::max_element(slow.presents_per_tick.begin(), slow.presents_per_tick.end()) <= 4);
}

// The swap thread as RunPresenter feeds it: a new frame always queues, a repeat only when the thread is idle. With
// presents slower than the cadence, every new frame is shown, none waits behind more than one present, no backlog.
void TestRepeatsNeverDelayNewFrames() {
    for (const long long present_ns : {300'000LL, 6'000'000LL, 15'000'000LL, 20'000'000LL}) {
        long long busy_until = 0, queued_frames = 0, shown = 0, flips = 0, repeats = 0, longest_wait = 0;
        Pacing::RepeatPlan plan{240, Pacing::kVblankHz};
        std::vector<long long> queue; // times the queued presents were requested
        const auto drain = [&](long long now) {
            while (!queue.empty() && busy_until <= now) {
                const long long start = std::max(busy_until, queue.front());
                longest_wait = std::max(longest_wait, start - queue.front());
                busy_until = start + present_ns;
                queue.erase(queue.begin());
                ++shown;
            }
        };
        for (long long k = 0; k < 600; ++k) {
            const long long vblank = k * kVblank.count();
            drain(vblank);
            const bool new_frame = k % 2 == 0;
            if (new_frame) {
                ++flips;
                queue.push_back(vblank);
                ++queued_frames;
            }
            plan.BeginInterval(Clock::time_point{} + nanoseconds(vblank), kVblank, new_frame);
            while (const auto slot = plan.NextRepeat()) {
                const long long at = slot->time_since_epoch().count();
                drain(at);
                if (busy_until <= at && queue.empty()) { // if_idle
                    queue.push_back(at);
                    ++repeats;
                    drain(at);
                }
                plan.Repeated(*slot);
            }
            CHECK(queue.size() <= 2);
        }
        drain(LLONG_MAX / 2);
        CHECK(shown == queued_frames + repeats && queued_frames == flips);
        CHECK(longest_wait <= present_ns + kVblank.count());
    }
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, {"void VideoOutDriver::RunPresenter(std::function<void()> work, bool if_idle) {",
                           "if (if_idle && (swap_busy || !swap_queue.empty())) {", "return;"}));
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
    // The guest's flips keep shadPS4's flip rate rule; the repeats never decide when a flip completes.
    CHECK(Contains(thread, "if (CfbFramePacing::GuestFlipDue(flip_rate, vblank_status.count)) {"));
    CHECK(!Contains(driver, "flip_gate"));
    CHECK(InOrder(thread, {"new_frame = true;", "Flip(request);"}));
    // The vblank and its events first, then the repeats of that interval, inside the same bounded tick.
    CHECK(InOrder(thread, {"timer.Start();", "const auto tick_start = std::chrono::steady_clock::now();",
                           "Flip(request);", "vblank_status.count++;", "main_port.vblank_cv.notify_all();",
                           "summary.Tick(tick_start, vblank_period, flip_rate);",
                           "repeats.BeginInterval(tick_start, vblank_period, new_frame);", "WaitUntilSlot(*slot);",
                           "RepeatLastFrame();", "repeats.Repeated(std::chrono::steady_clock::now());", "timer.End();"}));
    CHECK(Contains(thread, "Common::AccurateTimer timer{vblank_hz, 2};"));
    // One limiter: the vblank clock and the repeat slots; nothing else sleeps on the present thread, and the slot wait
    // only sleeps (no spin or yield loop).
    CHECK(!Contains(thread, "sleep_for") && !Contains(thread, "SDL_Delay") && !Contains(thread, "Sleep("));
    const std::string slot_wait = FunctionText(driver, "void WaitUntilSlot(std::chrono::steady_clock::time_point slot) {");
    CHECK(!slot_wait.empty() && !Contains(slot_wait, "yield") && !Contains(slot_wait, "while") &&
          Contains(slot_wait, "CREATE_WAITABLE_TIMER_HIGH_RESOLUTION") && Contains(slot_wait, "WaitForSingleObject"));
    CHECK(Contains(thread, "CfbFramePacing::RepeatCadenceHz(frame_rate, display_hz)") &&
          Contains(thread, "CfbFramePacing::RepeatPlan{cadence, vblank_hz}"));
    // A repeat is the last finished frame through the idle-only path: no flip status, no vblank, no flip event.
    const std::string repeat = FunctionText(driver, "void VideoOutDriver::RepeatLastFrame() {");
    CHECK(repeat == "void VideoOutDriver::RepeatLastFrame() {\n    DrawLastFrame();\n}\n");
    CHECK(InOrder(driver, {"void VideoOutDriver::DrawLastFrame() {", "presenter->PrepareLastFrame();",
                           "presenter->Present(frame, true);", "}, true);"}));
    const std::string flip = FunctionText(driver, "void VideoOutDriver::Flip(const Request& req) {");
    CHECK(InOrder(flip, {"CfbOverlay::LogGuestFlip();", "presenter->Present(frame);", "flip_status.count++;"}));
    // Diagnostics: the pacing once and on changes, the guest's flip rate on changes, a summary each minute.
    CHECK(Contains(thread, "VideoOut: vblank %u Hz, frame rate %s (game %d FPS), repeat cadence %s, VSync %s"));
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
    CHECK(InOrder(settings, {"key == \"frame_rate\"", "v.frame_rate = cfb::frame_rate::Parse(value).presented;"}));
    // The launcher, the separate game process and a direct start all give the video core the same file.
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, {"snprintf(settings_file,sizeof(settings_file),\"%s/cfb.ini\",user_dir);",
                           "CfbGpuConfig gpu={title,serial,user_dir,settings_file,"}));
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestChoices();
    TestRepeatCadence();
    TestRepeatPlan();
    TestCadenceAtEveryChoiceAndDisplay();
    TestNoDriftOverAnHour();
    TestPlanAfterStall();
    TestGuestFlipRate();
    TestOriginalThirty();
    TestSlowHostKeepsGuestTiming();
    TestRepeatsLeaveTheGameAlone();
    TestReadouts();
    TestVblankClockWithRepeats();
    TestRepeatsNeverDelayNewFrames();
    TestStallMonitor();
    TestSummaryTiming();
    {
        using namespace std::chrono_literals;
        CfbFrameReport::SessionTelemetry report;
        const auto start = CfbFrameReport::SessionTelemetry::Clock::time_point{} + 1s;
        report.Configure(144, 120.0, 120, false);
        for (int i = 0; i < 40; ++i) {
            const auto now = start + i * 33ms;
            report.Flip(now);
            report.EngineFrame(now, i);
            report.Present(now, false, true, true);
            report.Present(now + 8ms, true, true, true);
            report.Present(now + 16ms, true, false, true);
            report.Vblank(now, 16ms);
            report.Vblank(now + 16ms, 16ms);
        }
        report.SkipPresent(true);
        const auto text = report.Report(30, 101, 40, 39);
        CHECK(report.Rendered() == 40);
        CHECK(Contains(text, "MIXED (NATIVE RENDERING + REPEATED PRESENTATION), DISPLAY LIMITED"));
        CHECK(Contains(text, "native 33.00/33.00/33.00 ms (n=39)"));
        CHECK(Contains(text, "Effective VSync: on (FIFO)") && Contains(text, "Rejected presents: 40"));
        CHECK(Contains(text, "GPU source-copy completions: 39/40"));
        CHECK(Contains(text, "Engine FPS: 30.30") && Contains(text, "swapchain fell back to FIFO") &&
              Contains(text, "Suspended/skipped: 1/0"));
    }
    TestNativeContextRetirement();
    TestDriverWiring();
    TestPresenterAndWindowWiring();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
