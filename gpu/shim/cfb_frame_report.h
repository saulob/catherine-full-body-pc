// SPDX-License-Identifier: GPL-2.0-or-later
// The frame rate as the game makes it (guest flips) and as the window shows it (presents, repeats included), for the
// frame counter, the window title and the periodic log line.
#pragma once

#include <algorithm>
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

} // namespace CfbFrameReport
