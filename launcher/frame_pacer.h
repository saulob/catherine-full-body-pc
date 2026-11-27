// The launcher window's frame cap, minimized behavior and loop telemetry; no SDL, so the tests drive it on a fake clock.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace cfb {

constexpr int kLauncherTargetHz = 60;
constexpr int64_t kNsPerSecond = 1'000'000'000;
constexpr int64_t kNsPerMs = 1'000'000;
constexpr int64_t kLauncherFrameNs = kNsPerSecond / kLauncherTargetHz;
constexpr int64_t kMinimizedSleepNs = 30 * kNsPerMs;

struct FrameWait {
    bool draw = false;
    int64_t wait_ns = 0;
};

// Deadline-based frame cap on a monotonic clock. Lateness under one interval is made up on the next frame; a longer
// stall starts a new schedule instead of a burst. An interval of 0 never waits.
class FramePacer {
public:
    explicit FramePacer(int64_t interval_ns = kLauncherFrameNs) : interval_(interval_ns) {}

    FrameWait Next(int64_t now_ns) {
        if (interval_ <= 0) {
            return {true, 0};
        }
        if (!scheduled_) {
            scheduled_ = true;
            deadline_ = now_ns + interval_;
            return {true, 0};
        }
        if (deadline_ - now_ns > interval_) {
            deadline_ = now_ns + interval_;
        }
        if (now_ns < deadline_) {
            return {false, deadline_ - now_ns};
        }
        deadline_ += interval_;
        if (deadline_ <= now_ns) {
            deadline_ = now_ns + interval_;
        }
        return {true, 0};
    }

    void Reset() { scheduled_ = false; }
    int64_t interval_ns() const { return interval_; }

private:
    int64_t interval_;
    int64_t deadline_ = 0;
    bool scheduled_ = false;
};

struct VsyncState {
    bool requested = false;
    bool effective = false;
    bool turn_off = false;
};

// SDL only simulates the software renderer's VSync on a window surface without it, by sleeping in present; that
// would be a second frame limiter, so it is turned off and the frame cap alone paces the loop.
inline VsyncState DecideVsync(bool set, int value, bool software, bool surface_vsync) {
    VsyncState state;
    state.requested = true;
    state.effective = set && value == 1 && (!software || surface_vsync);
    state.turn_off = set && !state.effective;
    return state;
}

// Wall-clock time of one launcher frame: building the UI, recording draw commands, and presenting, which also executes
// the recorded commands and may wait for VSync.
struct FrameTimes {
    int64_t build_ns = 0;
    int64_t submit_ns = 0;
    int64_t present_ns = 0;
};

struct LoopSample {
    int64_t frames = 0;
    int64_t elapsed_ns = 0;
    double hz = 0.0;
    FrameTimes total;
    int64_t wait_ns = 0;
    int64_t max_present_ns = 0;
    int64_t slow_presents = 0;
    int cpu_pct = -1;  // the UI thread's own CPU time, -1 when unavailable
    bool first = false;
    bool excessive_rate = false;
    bool present_stall = false;
};

// Aggregates drawn frames into wall-clock samples once the launcher has been visible long enough to be stable.
class LoopMonitor {
public:
    static constexpr int64_t kWarmupNs = 5 * kNsPerSecond;
    static constexpr int64_t kWindowNs = 5 * kNsPerSecond;
    static constexpr double kExcessiveHz = kLauncherTargetHz * 1.5;
    static constexpr int64_t kSlowPresentNs = 50 * kNsPerMs;
    static constexpr int64_t kStallMinFrames = 3;

    void Waited(int64_t ns) {
        if (windowed_) {
            wait_ += ns;
        }
    }

    // `thread_cpu_ns` is asked only when a sample window starts or ends, never once per frame.
    template <typename ThreadCpu>
    std::optional<LoopSample> FrameDrawn(int64_t now_ns, const FrameTimes& times, ThreadCpu&& thread_cpu_ns) {
        if (!visible_) {
            visible_ = true;
            visible_since_ = now_ns;
        }
        if (!windowed_) {
            if (now_ns - visible_since_ >= kWarmupNs) {
                StartWindow(now_ns, thread_cpu_ns());
            }
            return std::nullopt;
        }
        ++frames_;
        total_.build_ns += times.build_ns;
        total_.submit_ns += times.submit_ns;
        total_.present_ns += times.present_ns;
        max_present_ = std::max(max_present_, times.present_ns);
        slow_presents_ += times.present_ns > kSlowPresentNs ? 1 : 0;
        const int64_t elapsed = now_ns - window_start_;
        if (elapsed < kWindowNs) {
            return std::nullopt;
        }
        const int64_t cpu_ns = thread_cpu_ns();
        LoopSample sample;
        sample.frames = frames_;
        sample.elapsed_ns = elapsed;
        sample.hz = double(frames_) * double(kNsPerSecond) / double(elapsed);
        sample.total = total_;
        sample.wait_ns = wait_;
        sample.max_present_ns = max_present_;
        sample.slow_presents = slow_presents_;
        if (cpu_ns >= 0 && window_cpu_ >= 0) {
            sample.cpu_pct = int(std::clamp<int64_t>((cpu_ns - window_cpu_) * 100 / elapsed, 0, 100));
        }
        sample.first = !sampled_;
        sample.excessive_rate = sample.hz > kExcessiveHz && !rate_reported_;
        sample.present_stall = frames_ >= kStallMinFrames && slow_presents_ * 2 >= frames_ && !stall_reported_;
        sampled_ = true;
        rate_reported_ = rate_reported_ || sample.excessive_rate;
        stall_reported_ = stall_reported_ || sample.present_stall;
        StartWindow(now_ns, cpu_ns);
        return sample;
    }

    void Reset() {
        visible_ = false;
        windowed_ = false;
    }

private:
    void StartWindow(int64_t now_ns, int64_t thread_cpu_ns) {
        windowed_ = true;
        window_start_ = now_ns;
        window_cpu_ = thread_cpu_ns;
        frames_ = 0;
        total_ = {};
        wait_ = 0;
        max_present_ = 0;
        slow_presents_ = 0;
    }

    bool visible_ = false;
    bool windowed_ = false;
    bool sampled_ = false;
    bool rate_reported_ = false;
    bool stall_reported_ = false;
    int64_t visible_since_ = 0;
    int64_t window_start_ = 0;
    int64_t window_cpu_ = -1;
    int64_t frames_ = 0;
    FrameTimes total_;
    int64_t wait_ = 0;
    int64_t max_present_ = 0;
    int64_t slow_presents_ = 0;
};

inline std::string RendererLabel(std::string_view name) {
    std::string label;
    for (const char c : name) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        label += plain ? c : (c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : '_');
    }
    return label.empty() ? "unknown" : label;
}

inline std::string PacingModeLine(std::string_view renderer, const VsyncState& vsync) {
    char line[192];
    std::snprintf(line, sizeof(line),
                  "Launcher telemetry: frame_pacing renderer=%s requested_vsync=%d effective_vsync=%d pacing=%s target_hz=%d",
                  RendererLabel(renderer).c_str(), vsync.requested ? 1 : 0, vsync.effective ? 1 : 0,
                  vsync.effective ? "vsync" : "frame_cap", kLauncherTargetHz);
    return line;
}

namespace loop_detail {
inline double AverageMs(int64_t total_ns, int64_t frames) {
    return frames > 0 ? double(total_ns) / double(frames) / double(kNsPerMs) : 0.0;
}
inline int Percent(int64_t part_ns, int64_t whole_ns) {
    return whole_ns > 0 ? int(std::clamp<int64_t>(part_ns * 100 / whole_ns, 0, 100)) : 0;
}
inline std::string Body(std::string_view renderer, const LoopSample& s) {
    char body[320];
    std::snprintf(body, sizeof(body),
                  "renderer=%s frames=%lld elapsed_ms=%lld effective_hz=%.1f avg_build_ms=%.1f avg_submit_ms=%.1f "
                  "avg_present_ms=%.1f avg_wait_ms=%.1f present_pct=%d wait_pct=%d",
                  RendererLabel(renderer).c_str(), static_cast<long long>(s.frames),
                  static_cast<long long>(s.elapsed_ns / kNsPerMs), s.hz, AverageMs(s.total.build_ns, s.frames),
                  AverageMs(s.total.submit_ns, s.frames), AverageMs(s.total.present_ns, s.frames),
                  AverageMs(s.wait_ns, s.frames), Percent(s.total.present_ns, s.elapsed_ns), Percent(s.wait_ns, s.elapsed_ns));
    std::string text = body;
    text += s.cpu_pct >= 0 ? " ui_thread_cpu_pct=" + std::to_string(s.cpu_pct) : std::string(" ui_thread_cpu_pct=unavailable");
    return text;
}
} // namespace loop_detail

inline std::string LoopSampleLine(std::string_view renderer, const LoopSample& sample) {
    return "Launcher telemetry: loop_sample " + loop_detail::Body(renderer, sample);
}

inline std::string ExcessiveRateLine(std::string_view renderer, const LoopSample& sample) {
    return "Launcher telemetry: event=launcher_frame_pacing_excessive target_hz=" + std::to_string(kLauncherTargetHz) + " " +
           loop_detail::Body(renderer, sample);
}

inline std::string PresentStallLine(std::string_view renderer, const LoopSample& sample) {
    char extra[96];
    std::snprintf(extra, sizeof(extra), " max_present_ms=%.1f slow_presents=%lld threshold_ms=%lld",
                  double(sample.max_present_ns) / double(kNsPerMs), static_cast<long long>(sample.slow_presents),
                  static_cast<long long>(LoopMonitor::kSlowPresentNs / kNsPerMs));
    return "Launcher telemetry: event=launcher_present_stall " + loop_detail::Body(renderer, sample) + extra;
}

// Minimize and restore transitions; only the first few are logged.
class VisibilityLog {
public:
    static constexpr int64_t kLoggedTransitions = 16;

    std::optional<std::string> Update(bool minimized, int64_t now_ns) {
        if (!started_) {
            started_ = true;
            since_ = now_ns;
        }
        if (minimized == minimized_) {
            return std::nullopt;
        }
        const int64_t lasted_ms = (now_ns - since_) / kNsPerMs;
        minimized_ = minimized;
        since_ = now_ns;
        if (++transitions_ > kLoggedTransitions) {
            return std::nullopt;
        }
        std::string line = std::string("Launcher telemetry: ") + (minimized ? "window_minimized" : "window_restored") +
                           " transition=" + std::to_string(transitions_) + (minimized ? " visible_ms=" : " minimized_ms=") +
                           std::to_string(lasted_ms);
        if (transitions_ == kLoggedTransitions) {
            line += " further_transitions=not_logged";
        }
        return line;
    }

    bool minimized() const { return minimized_; }
    int64_t transitions() const { return transitions_; }

private:
    bool started_ = false;
    bool minimized_ = false;
    int64_t since_ = 0;
    int64_t transitions_ = 0;
};

// Frames stop while the window is minimized or hidden, except for page screenshots, which draw into a hidden window.
inline bool LauncherIdle(bool minimized, bool hidden, bool screenshots) {
    return minimized || (hidden && !screenshots);
}

// What the loop needs from the window system; SDL in the host, a simulated clock in the tests.
class LoopPlatform {
public:
    virtual ~LoopPlatform() = default;
    virtual bool PumpEvents() = 0;  // false once the window was closed
    virtual bool Minimized() = 0;
    virtual int64_t NowNs() = 0;    // monotonic
    virtual void SleepNs(int64_t ns) = 0;
    virtual int64_t ThreadCpuNs() = 0;  // -1 when unavailable
    virtual void Log(const std::string& line) = 0;
};

// Events are handled before every frame; frames are capped at kLauncherTargetHz and stop while minimized.
class LauncherLoop {
public:
    explicit LauncherLoop(int64_t interval_ns = kLauncherFrameNs) : pacer_(interval_ns) {}

    void SetRenderer(std::string_view renderer) { renderer_ = RendererLabel(renderer); }

    // Returns once the next frame is due; false once the window was closed.
    bool WaitForFrame(LoopPlatform& platform) {
        for (;;) {
            if (!platform.PumpEvents()) {
                return false;
            }
            const int64_t polled = platform.NowNs();
            const bool minimized = platform.Minimized();
            if (const std::optional<std::string> line = visibility_.Update(minimized, polled)) {
                platform.Log(*line);
            }
            if (minimized) {
                pacer_.Reset();
                monitor_.Reset();
                platform.SleepNs(kMinimizedSleepNs);
                continue;
            }
            const FrameWait next = pacer_.Next(polled);
            if (next.draw) {
                return true;
            }
            platform.SleepNs(next.wait_ns);
            monitor_.Waited(platform.NowNs() - polled);
        }
    }

    void FrameDrawn(LoopPlatform& platform, int64_t now_ns, const FrameTimes& times) {
        if (pacer_.interval_ns() <= 0) {
            return;
        }
        const std::optional<LoopSample> sample = monitor_.FrameDrawn(now_ns, times, [&] { return platform.ThreadCpuNs(); });
        if (!sample) {
            return;
        }
        if (sample->first) {
            platform.Log(LoopSampleLine(renderer_, *sample));
        }
        if (sample->excessive_rate) {
            platform.Log(ExcessiveRateLine(renderer_, *sample));
        }
        if (sample->present_stall) {
            platform.Log(PresentStallLine(renderer_, *sample));
        }
    }

private:
    FramePacer pacer_;
    LoopMonitor monitor_;
    VisibilityLog visibility_;
    std::string renderer_ = "unknown";
};

} // namespace cfb
