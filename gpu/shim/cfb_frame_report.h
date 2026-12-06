// SPDX-License-Identifier: GPL-2.0-or-later
// The frame rate as the game makes it (guest flips) and as the window shows it (presents), for the frame counter, the
// window title and the periodic log line.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#include "cfbgpu.h"

namespace CfbFrameReport {

struct Counters {
    std::uint64_t guest_flips = 0; ///< flips the game submitted and the vblank thread completed
    std::uint64_t presents = 0;    ///< every present to the swapchain, repeats included
    std::uint64_t repeats = 0;     ///< presents of a frame already shown
    std::uint64_t simulation_ticks = 0; ///< the engine's own frame count; 0 without the engine probe
};

struct Rates {
    double game_fps = 0.0;
    double presented_fps = 0.0;
    double new_fps = 0.0;
    double repeat_fps = 0.0;
    double simulation_fps = -1.0; ///< the engine's frames a second; negative without the engine probe
};

inline Rates RatesBetween(const Counters& from, const Counters& to, double seconds) {
    if (seconds <= 0.0) {
        return {};
    }
    const auto rate = [seconds](std::uint64_t a, std::uint64_t b) { return b > a ? double(b - a) / seconds : 0.0; };
    Rates r;
    r.game_fps = rate(from.guest_flips, to.guest_flips);
    r.presented_fps = rate(from.presents, to.presents);
    r.repeat_fps = std::min(rate(from.repeats, to.repeats), r.presented_fps);
    r.new_fps = r.presented_fps - r.repeat_fps;
    if (to.simulation_ticks) {
        r.simulation_fps = rate(from.simulation_ticks, to.simulation_ticks);
    }
    return r;
}

// Repeats add presents: only then is the presentation rate worth naming.
inline bool PresentationDiffers(const Rates& r) {
    return std::abs(r.presented_fps - r.game_fps) >= 1.0;
}

inline bool SimulationDiffers(const Rates& r) {
    return r.simulation_fps >= 0.0 && std::abs(r.simulation_fps - r.game_fps) >= 1.0;
}

// The frame counter: "30 FPS  33.3 ms", then the engine's own frame rate when its flips fall behind it and the
// presents when repeats add to them: "30 FPS  33.3 ms  (simulation 60, 144 presented)".
inline std::string CounterText(const Rates& r) {
    char text[128];
    const double ms = r.game_fps > 0.0 ? 1000.0 / r.game_fps : 0.0;
    int at = std::snprintf(text, sizeof(text), "%.0f FPS  %.1f ms", r.game_fps, ms);
    const bool simulation = SimulationDiffers(r), presented = PresentationDiffers(r);
    if (simulation && presented) {
        std::snprintf(text + at, sizeof(text) - at, "  (simulation %.0f, %.0f presented)", r.simulation_fps,
                      r.presented_fps);
    } else if (simulation) {
        std::snprintf(text + at, sizeof(text) - at, "  (simulation %.0f)", r.simulation_fps);
    } else if (presented) {
        std::snprintf(text + at, sizeof(text) - at, "  (%.0f presented)", r.presented_fps);
    }
    return text;
}

// Vblank ticks that started late enough to be seen: more than three periods after the previous one.
class StallMonitor {
public:
    using Clock = std::chrono::steady_clock;

    // True for the first stall since the last Take().
    bool Tick(Clock::time_point start, Clock::duration period) {
        bool first = false;
        if (started_ && start - last_ > 3 * period) {
            const double ms = std::chrono::duration<double, std::milli>(start - last_).count();
            first = count_ == 0;
            ++count_;
            longest_ms_ = std::max(longest_ms_, ms);
        }
        started_ = true;
        last_ = start;
        return first;
    }

    unsigned Count() const { return count_; }
    double LongestMs() const { return longest_ms_; }

    void Take() {
        count_ = 0;
        longest_ms_ = 0.0;
    }

private:
    bool started_ = false;
    Clock::time_point last_{};
    unsigned count_ = 0;
    double longest_ms_ = 0.0;
};

inline std::string SummaryLine(const Rates& r, unsigned stalls, double longest_stall_ms) {
    char text[224];
    std::snprintf(text, sizeof(text),
                  "Frame rate: game %.1f FPS; presented %.1f a second (%.1f new, %.1f repeats); vblank stalls %u "
                  "(longest %.0f ms)",
                  r.game_fps, r.presented_fps, r.new_fps, r.repeat_fps, stalls, longest_stall_ms);
    return text;
}

// One summary a minute.
class SummaryClock {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kInterval{60};

    explicit SummaryClock(Clock::time_point start) : window_start_(start) {}

    bool Due(Clock::time_point now) const { return now - window_start_ >= kInterval; }
    double Seconds(Clock::time_point now) const { return std::chrono::duration<double>(now - window_start_).count(); }
    void Restart(Clock::time_point now) { window_start_ = now; }

private:
    Clock::time_point window_start_;
};

// Closing the window asks the present thread for the minute in progress, so a run shorter than a minute still logs its
// rates. The wait is bounded: a present thread that is stuck or gone never holds up the exit.
class FinalSummary {
public:
    static constexpr std::chrono::seconds kMinimum{10};

    // Present thread, polled every vblank.
    bool Pending() const {
        return requested_.load(std::memory_order_acquire) && !closed_.load(std::memory_order_acquire);
    }

    // Present thread, after writing the lines or deciding there are none.
    void Done() {
        {
            std::scoped_lock lock{mutex_};
            if (!requested_.load(std::memory_order_relaxed) || closed_.load(std::memory_order_relaxed)) {
                return;
            }
            answered_ = true;
            closed_.store(true, std::memory_order_release);
        }
        done_cv_.notify_all();
    }

    // Window thread. True when the present thread answered in time; after a timeout no answer is asked for any more.
    bool RequestAndWait(std::chrono::milliseconds timeout) {
        std::unique_lock lock{mutex_};
        if (!closed_.load(std::memory_order_relaxed)) {
            requested_.store(true, std::memory_order_release);
            done_cv_.wait_for(lock, timeout, [this] { return answered_; });
            closed_.store(true, std::memory_order_release);
        }
        return answered_;
    }

private:
    std::mutex mutex_;
    std::condition_variable done_cv_;
    std::atomic<bool> requested_{false};
    std::atomic<bool> closed_{false};
    bool answered_ = false;
};

enum class Report { None, Minute, Final, FinalTooShort };

inline Report ReportDue(const SummaryClock& clock, SummaryClock::Clock::time_point now, bool final_pending) {
    if (final_pending) {
        return clock.Seconds(now) >= std::chrono::duration<double>(FinalSummary::kMinimum).count()
                   ? Report::Final
                   : Report::FinalTooShort;
    }
    return clock.Due(now) ? Report::Minute : Report::None;
}

inline std::string FinalHeader(double seconds) {
    char text[96];
    std::snprintf(text, sizeof(text), "Frame rate: window closed, the last %.1f s:", seconds);
    return text;
}

// Set by the loader once the engine probe is verified (src/engine_probe.h); null otherwise.
struct EngineProbe {
    std::atomic<int (*)(CfbGpuEngineSample*)> sample{nullptr};
    std::atomic<int (*)(double, char*, std::size_t)> timing_report{nullptr};

    bool Sample(CfbGpuEngineSample& out) const {
        const auto read = sample.load(std::memory_order_acquire);
        return read && read(&out);
    }
};

inline EngineProbe& Engine() {
    static EngineProbe probe;
    return probe;
}

inline FinalSummary& WindowCloseSummary() {
    static FinalSummary summary;
    return summary;
}

struct FrameIntervals {
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t kCapacity = 4096;
    std::array<float, kCapacity> intervals{};
    std::size_t count = 0, next = 0;
    Clock::time_point first{}, previous{};

    void Note(Clock::time_point now) {
        if (previous != Clock::time_point{} && now > previous) {
            intervals[next] = std::chrono::duration<float, std::milli>(now - previous).count();
            next = (next + 1) % kCapacity;
            count = std::min(count + 1, kCapacity);
        }
        if (previous == Clock::time_point{}) first = now;
        previous = now;
    }

    double Seconds() const { return std::chrono::duration<double>(previous - first).count(); }

    std::array<float, 3> Percentiles() const {
        if (!count) return {};
        auto sorted = intervals;
        std::sort(sorted.begin(), sorted.begin() + count);
        return {0.5f * (sorted[(count - 1) / 2] + sorted[count / 2]),
                sorted[(count * 95 + 99) / 100 - 1], sorted[(count * 99 + 99) / 100 - 1]};
    }
};

class SessionTelemetry {
public:
    using Clock = FrameIntervals::Clock;

    // requested: the saved Frame rate (0 Unlimited); engine_hz: the rate the game runs at.
    void Configure(int requested, int engine_hz, double display, bool requested_vsync) {
        const std::scoped_lock lock(mutex_);
        requested_ = requested;
        engine_hz_ = engine_hz;
        display_ = display;
        requested_vsync_ = requested_vsync;
    }

    void Flip(Clock::time_point now) {
        const std::scoped_lock lock(mutex_);
        // A frame later than one and a half engine periods missed its slot.
        if (native_intervals_.previous != Clock::time_point{} && engine_hz_ > 0 &&
            now - native_intervals_.previous > std::chrono::nanoseconds(1'500'000'000LL / engine_hz_)) {
            ++late_frames_;
        }
        native_intervals_.Note(now);
        native_.fetch_add(1, std::memory_order_relaxed);
    }

    void SkipPresent(bool suspended) {
        const std::scoped_lock lock(mutex_);
        if (suspended) ++suspended_presents_;
        else ++skipped_presents_;
    }

    // A frame a newer one replaced while both waited for the swapchain (CfbFramePacing::CoalescePresents).
    void DropPresent() {
        const std::scoped_lock lock(mutex_);
        ++dropped_presents_;
    }

    void EngineFrame(Clock::time_point now, std::uint32_t frame) {
        const std::scoped_lock lock(mutex_);
        if (engine_start_ == Clock::time_point{}) {
            engine_start_ = now;
            engine_first_ = frame;
        }
        engine_last_time_ = now;
        engine_last_ = frame;
    }

    void Present(Clock::time_point now, bool repeat, bool usable, bool fifo) {
        const std::scoped_lock lock(mutex_);
        fifo_ = fifo;
        present_mode_known_ = true;
        if (!usable) {
            ++failed_presents_;
        } else if (native_.load(std::memory_order_relaxed)) {
            ++presents_;
            repeats_ += repeat;
            present_intervals_.Note(now);
        }
    }

    void Vblank(Clock::time_point now, Clock::duration period) {
        const std::scoped_lock lock(mutex_);
        stalls_.Tick(now, period);
    }

    std::uint64_t Rendered() const { return native_.load(std::memory_order_relaxed); }

    std::string Report(int engine_target, std::uint64_t processed, std::uint64_t tracked, std::uint64_t retired) const {
        const std::scoped_lock lock(mutex_);
        const auto native = Rendered();
        const double seconds = native_intervals_.Seconds(), present_seconds = present_intervals_.Seconds();
        const double engine_seconds = std::chrono::duration<double>(engine_last_time_ - engine_start_).count();
        const auto rate = [](std::uint64_t count, double span) { return span > 0 ? count / span : 0; };
        const auto n = native_intervals_.Percentiles(), p = present_intervals_.Percentiles();
        const bool display_limited =
            present_mode_known_ && fifo_ && display_ > 0 && static_cast<int>(display_ + 0.5) < engine_target;
        const bool performance_limited = native_intervals_.count >= 30 && engine_target > 0 &&
                                         n[0] > 1000.0 / engine_target + 1.0;
        const char* class_name = !native ? "UNVERIFIED" : repeats_ ? "NATIVE RENDERING WITH REPEATED PRESENTS"
                                                                   : "NATIVE RENDERING";
        const auto requested = requested_ ? std::to_string(requested_) : std::string{"Unlimited"};
        const auto display = display_ > 0 ? std::to_string(display_) : std::string{"unknown"};
        char engine[32] = "unavailable";
        if (engine_seconds > 0) std::snprintf(engine, sizeof(engine), "%.2f", rate(engine_last_ - engine_first_, engine_seconds));
        char fallback[160] = "";
        if (requested_ == 0) {
            std::snprintf(fallback, sizeof(fallback), "Unlimited unavailable, the original 30 FPS ran; ");
        } else if (requested_ != engine_target) {
            std::snprintf(fallback, sizeof(fallback), "%d FPS timing unavailable, the original 30 FPS ran; ",
                          requested_);
        }
        char limited[224] = "";
        if (performance_limited) {
            std::snprintf(limited, sizeof(limited),
                          "the host sustains about %.0f of %d FPS: frame-counted gameplay runs at about %.0f%% of its "
                          "original speed; ",
                          1000.0 / n[0], engine_target, std::min(100.0, 100000.0 / n[0] / engine_target));
        }
        char buffer[1792];
        std::snprintf(buffer, sizeof(buffer),
                      "Requested FPS: %s | Engine target: %d FPS | Display refresh: %s | Effective VSync: %s\n"
                      "Rendered (unique) FPS: %.2f | Interpolated FPS: 0.00 | Presented FPS: %.2f | Repeated FPS: "
                      "%.2f (%llu) | Engine FPS: %s | Sample span: %.1f s\n"
                      "Frame time median/p95/p99: rendered %.2f/%.2f/%.2f ms (n=%zu), presented %.2f/%.2f/%.2f ms "
                      "(n=%zu) | Late frames: %llu\n"
                      "Pacing: %s%s%s | VBlank stalls: %u (longest %.1f ms) | Frames replaced before display: %llu\n"
                      "GPU submissions processed: %llu | GPU source-copy completions: %llu/%llu | Rejected presents: %llu "
                      "| Suspended/skipped: %llu/%llu\nPacing fallbacks: %s%s%s%s%s%s%s",
                      requested.c_str(), engine_target, display.c_str(),
                      !present_mode_known_ ? "unknown" : fifo_ ? "on (FIFO)" : "off",
                      rate(native ? native - 1 : 0, seconds), rate(presents_ ? presents_ - 1 : 0, present_seconds),
                      rate(repeats_, present_seconds), static_cast<unsigned long long>(repeats_), engine, seconds,
                      n[0], n[1], n[2], native_intervals_.count, p[0], p[1], p[2], present_intervals_.count,
                      static_cast<unsigned long long>(late_frames_),
                      class_name, display_limited ? ", DISPLAY LIMITED" : "",
                      performance_limited ? ", PERFORMANCE LIMITED" : "", stalls_.Count(), stalls_.LongestMs(),
                      static_cast<unsigned long long>(dropped_presents_),
                      static_cast<unsigned long long>(processed), static_cast<unsigned long long>(retired),
                      static_cast<unsigned long long>(tracked), static_cast<unsigned long long>(failed_presents_),
                      static_cast<unsigned long long>(suspended_presents_), static_cast<unsigned long long>(skipped_presents_),
                      fallback, limited,
                      display_limited ? "the display refresh limits the presented frames, the game keeps its rate; " : "",
                      display_ == 0 ? "display refresh unavailable; " : "",
                      present_mode_known_ && fifo_ && !requested_vsync_ ? "swapchain fell back to FIFO; " : "",
                      suspended_presents_ || skipped_presents_ ? "surface suspended or acquisition skipped; " : "",
                      failed_presents_ ? "swapchain rejected presentations" : "see measured cadence and stalls");
        return buffer;
    }

private:
    mutable std::mutex mutex_;
    FrameIntervals native_intervals_, present_intervals_;
    StallMonitor stalls_;
    Clock::time_point engine_start_{}, engine_last_time_{};
    std::uint32_t engine_first_ = 0, engine_last_ = 0;
    std::atomic<std::uint64_t> native_{0};
    std::uint64_t presents_ = 0, repeats_ = 0, failed_presents_ = 0, dropped_presents_ = 0, late_frames_ = 0;
    std::uint64_t suspended_presents_ = 0, skipped_presents_ = 0;
    int requested_ = 30, engine_hz_ = 30;
    double display_ = 0;
    bool fifo_ = false, present_mode_known_ = false, requested_vsync_ = false;
};

inline SessionTelemetry& Session() {
    // Guest exit can report while the detached presentation threads are still running.
    static auto* telemetry = new SessionTelemetry;
    return *telemetry;
}

} // namespace CfbFrameReport
