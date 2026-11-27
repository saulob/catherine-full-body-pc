// The Graphics card row's list and the Play check's view of Vulkan. Vulkan is asked by a headless child process that a
// worker thread waits for in short slices, so the launcher never needs Vulkan to open, never waits for a driver while
// drawing, and can always close: a probe that hangs or crashes takes only its own process with it.
#pragma once

#include <atomic>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "cfb_vulkan_probe.h"

namespace cfb {

inline constexpr char kGpuProbeMarker[] = "gpu_probe.pending";
inline constexpr int kProbeAfterFrames = 3;
inline constexpr double kProbeAfterSeconds = 0.5;
inline constexpr double kProbePlaceholderSeconds = 0.75;
inline constexpr int kLoggedProbeRuns = 8;
inline constexpr int64_t kProbeTimeoutNs = 15'000'000'000;
inline constexpr int64_t kProbePollNs = 50'000'000;
inline constexpr int64_t kProbeKillWaitNs = 1'000'000'000;

// The probe waits until the launcher has drawn a few complete frames: loading a driver competes with the first ones.
inline bool GraphicsProbeDue(int frames_shown, double seconds_shown) {
    return frames_shown >= kProbeAfterFrames && seconds_shown >= kProbeAfterSeconds;
}

enum class ProbeEnd { kAnswered, kCancelled, kTimedOut, kCrashed, kNotStarted };

inline const char* ProbeEndName(ProbeEnd end) {
    switch (end) {
    case ProbeEnd::kAnswered: return "answered";
    case ProbeEnd::kCancelled: return "cancelled";
    case ProbeEnd::kTimedOut: return "timed_out";
    case ProbeEnd::kCrashed: return "crashed";
    case ProbeEnd::kNotStarted: return "not_started";
    }
    return "unknown";
}

struct GpuProbeOutcome {
    ProbeEnd end = ProbeEnd::kAnswered;
    CfbVulkanProbe::Status status = CfbVulkanProbe::Status::LoaderMissing;
    std::vector<std::string> names;  // usable cards, best first
    std::string cause;               // why the game cannot run; empty when it can
    std::string advice;

    bool answered() const { return end == ProbeEnd::kAnswered; }
    bool available() const { return answered() && status == CfbVulkanProbe::Status::Available; }
};

// A probe without an answer is never a usable system: Play explains it like a missing Vulkan.
inline GpuProbeOutcome Unanswered(ProbeEnd end) {
    GpuProbeOutcome outcome;
    outcome.end = end;
    switch (end) {
    case ProbeEnd::kTimedOut: outcome.cause = "The graphics driver did not finish the compatibility check in time."; break;
    case ProbeEnd::kCrashed: outcome.cause = "The graphics driver stopped during the compatibility check."; break;
    case ProbeEnd::kNotStarted: outcome.cause = "The graphics compatibility check could not be started."; break;
    default: outcome.cause = "The graphics compatibility check did not finish."; break;
    }
    outcome.advice = "Update your graphics driver and try again.";
    return outcome;
}

inline GpuProbeOutcome Answered(const CfbVulkanProbe::Answer& answer) {
    GpuProbeOutcome outcome;
    outcome.status = answer.status;
    outcome.names = answer.names;
    outcome.cause = answer.cause;
    outcome.advice = answer.advice;
    return outcome;
}

// The marker says how the last probe ended when it did not answer. "started" is left by a run that stopped while a probe
// was going (the system or the launcher went down with it); "crashed" and "timed_out" by a probe process that did. Any
// of them keeps the next starts from probing on their own until a probe answers again; anything else is stale.
enum class ProbeMarker { kNone, kStarted, kCrashed, kTimedOut, kStale };

inline ProbeMarker ReadProbeMarker(const std::filesystem::path& marker) {
    std::error_code ec;
    if (marker.empty() || !std::filesystem::exists(marker, ec)) {
        return ProbeMarker::kNone;
    }
    std::ifstream in(marker, std::ios::binary);
    std::string text;
    std::getline(in, text);
    if (!text.empty() && text.back() == '\r') {
        text.pop_back();
    }
    if (text == "state=started" || text == "graphics card detection started") {
        return ProbeMarker::kStarted;
    }
    if (text == "state=crashed") {
        return ProbeMarker::kCrashed;
    }
    if (text == "state=timed_out") {
        return ProbeMarker::kTimedOut;
    }
    return ProbeMarker::kStale;
}

inline bool ProbeInterrupted(ProbeMarker marker) {
    return marker == ProbeMarker::kStarted || marker == ProbeMarker::kCrashed || marker == ProbeMarker::kTimedOut;
}

inline void WriteProbeMarker(const std::filesystem::path& marker, const char* state) {
    std::ofstream out(marker, std::ios::binary | std::ios::trunc);
    out << "state=" << state << "\n";
}

inline void RemoveProbeMarker(const std::filesystem::path& marker) {
    std::error_code ec;
    std::filesystem::remove(marker, ec);
}

using CancelFlag = std::atomic<bool>;

// Cancelling or answering clears the marker; only a probe that crashed or hung leaves one behind.
inline GpuProbeOutcome ProbeWithMarker(const std::filesystem::path& marker, const CancelFlag& cancel,
                                       const std::function<GpuProbeOutcome(const CancelFlag&)>& probe) {
    WriteProbeMarker(marker, "started");
    GpuProbeOutcome outcome = probe(cancel);
    switch (outcome.end) {
    case ProbeEnd::kCrashed: WriteProbeMarker(marker, "crashed"); break;
    case ProbeEnd::kTimedOut: WriteProbeMarker(marker, "timed_out"); break;
    default: RemoveProbeMarker(marker); break;
    }
    return outcome;
}

// The headless probe process; the launcher starts one per probe, the tests script it on a simulated clock.
class ProbeProcess {
public:
    virtual ~ProbeProcess() = default;
    virtual bool Start() = 0;
    virtual std::optional<int> WaitExit(int64_t ns) = 0;  // its exit code once it ended, waiting at most `ns`
    virtual void Kill() = 0;
    virtual std::optional<CfbVulkanProbe::Answer> Result() = 0;
    virtual int64_t NowNs() = 0;
};

// Never waits longer than one poll after a cancel or the timeout, plus the kill wait: the only thread that waits for the
// process is the caller's, and it is never left behind.
inline GpuProbeOutcome RunProbeProcess(ProbeProcess& process, const CancelFlag& cancel,
                                       int64_t timeout_ns = kProbeTimeoutNs) {
    if (cancel) {
        return Unanswered(ProbeEnd::kCancelled);
    }
    if (!process.Start()) {
        return Unanswered(ProbeEnd::kNotStarted);
    }
    const int64_t started = process.NowNs();
    for (;;) {
        if (const std::optional<int> code = process.WaitExit(kProbePollNs)) {
            if (*code == 0) {
                if (const std::optional<CfbVulkanProbe::Answer> answer = process.Result()) {
                    return Answered(*answer);
                }
            }
            return Unanswered(ProbeEnd::kCrashed);
        }
        const bool cancelled = cancel;
        if (cancelled || process.NowNs() - started >= timeout_ns) {
            process.Kill();
            process.WaitExit(kProbeKillWaitNs);
            return Unanswered(cancelled ? ProbeEnd::kCancelled : ProbeEnd::kTimedOut);
        }
    }
}

// One probe at a time on a thread of its own. The UI thread starts it and collects the result; the probe touches no SDL
// or Dear ImGui state. Shutdown cancels it and waits for it: probes stop within RunProbeProcess's bound, and a result
// that arrives after the cancel is dropped.
class GpuProbeTask {
public:
    using Probe = std::function<GpuProbeOutcome(const CancelFlag&)>;
    struct Finished {
        uint64_t generation = 0;
        GpuProbeOutcome outcome;
    };

    GpuProbeTask() = default;
    ~GpuProbeTask() { Shutdown(); }
    GpuProbeTask(const GpuProbeTask&) = delete;
    GpuProbeTask& operator=(const GpuProbeTask&) = delete;

    // False while a probe runs or a result waits to be taken, and after Shutdown.
    bool Start(uint64_t generation, Probe probe) {
        std::lock_guard guard(lock_);
        if (running_ || finished_ || stopped_) {
            return false;
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        running_ = true;
        thread_ = std::thread([this, generation, probe = std::move(probe)] {
            Finished done{generation, {}};
            try {
                done.outcome = probe(cancel_);
            } catch (const std::exception&) {
                done.outcome = Unanswered(ProbeEnd::kCrashed);
            }
            std::lock_guard guard(lock_);
            if (!stopped_) {
                finished_ = std::move(done);
            }
            running_ = false;
        });
        return true;
    }

    std::optional<Finished> Take() {
        std::lock_guard guard(lock_);
        if (stopped_ || !finished_) {
            return std::nullopt;
        }
        return std::exchange(finished_, std::nullopt);
    }

    bool running() const {
        std::lock_guard guard(lock_);
        return running_;
    }

    // True when a probe was running and was cancelled.
    bool Shutdown() {
        bool cancelled = false;
        {
            std::lock_guard guard(lock_);
            stopped_ = true;
            cancelled = running_;
            cancel_ = true;
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        std::lock_guard guard(lock_);
        finished_.reset();
        return cancelled;
    }

private:
    mutable std::mutex lock_;
    std::thread thread_;
    CancelFlag cancel_{false};
    bool running_ = false;
    bool stopped_ = false;
    std::optional<Finished> finished_;
};

// What the launcher knows about the cards, on the UI thread. Until a probe answers, the saved card is shown as it is; a
// failed probe never replaces it or a list an earlier probe found. Play is ready only after a probe found Vulkan usable.
class GraphicsCards {
public:
    enum class State { kCached, kPending, kAvailable, kUnavailable };
    enum class AutoProbe { kOn, kRecovery, kInterrupted };
    enum class Play { kReady, kWait, kRefuse };

    GraphicsCards() = default;
    explicit GraphicsCards(std::string saved) : saved_(std::move(saved)) {}

    // Recovery mode or an interrupted earlier probe: nothing is asked on its own; Play still asks.
    void DisableAutoProbe(AutoProbe why) { auto_ = why; }

    void Want() {
        if (state_ != State::kPending) {
            wanted_ = true;
        }
    }

    // After each frame shown: the startup probe is wanted once the first complete frames are on screen.
    void FrameShown(int frames_shown, double seconds_shown) {
        if (auto_ == AutoProbe::kOn && state_ == State::kCached && !wanted_ &&
            GraphicsProbeDue(frames_shown, seconds_shown)) {
            wanted_ = true;
        }
    }

    // The generation to run now, once per Want.
    std::optional<uint64_t> Begin(double now) {
        if (!wanted_ || state_ == State::kPending) {
            return std::nullopt;
        }
        wanted_ = false;
        settled_ = state_;
        state_ = State::kPending;
        pending_since_ = now;
        return ++generation_;
    }

    // False, and nothing changes, unless it answers the probe last begun.
    bool Accept(uint64_t generation, const GpuProbeOutcome& outcome) {
        if (state_ != State::kPending || generation != generation_) {
            return false;
        }
        last_ = outcome;
        if (outcome.available()) {
            state_ = State::kAvailable;
            names_ = outcome.names;
        } else {
            state_ = State::kUnavailable;
        }
        ++answers_;
        return true;
    }

    // A probe that never started gives the state back as it was.
    void Abandon(uint64_t generation) {
        if (state_ == State::kPending && generation == generation_) {
            state_ = settled_;
        }
    }

    // Ready only after a probe found Vulkan usable; anything else asks again, and Play waits for that answer.
    Play CheckForPlay() {
        if (state_ == State::kAvailable) {
            return Play::kReady;
        }
        if (state_ != State::kPending) {
            wanted_ = true;
        }
        play_waiting_ = true;
        return Play::kWait;
    }

    // Once, after the probe a Play was waiting for ended.
    std::optional<Play> TakePlayAnswer() {
        if (!play_waiting_ || wanted_ || state_ == State::kPending) {
            return std::nullopt;
        }
        play_waiting_ = false;
        return state_ == State::kAvailable ? Play::kReady : Play::kRefuse;
    }

    // A loading note only for a probe still pending after a short wait, so a quick one never flickers.
    bool PlaceholderDue(double now) const {
        return state_ == State::kPending && now - pending_since_ >= kProbePlaceholderSeconds;
    }

    State state() const { return state_; }
    AutoProbe auto_probe() const { return auto_; }
    bool wanted() const { return wanted_; }
    bool play_waiting() const { return play_waiting_; }
    uint64_t generation() const { return generation_; }
    int answers() const { return answers_; }
    const std::string& saved() const { return saved_; }
    const std::vector<std::string>& names() const { return names_; }
    const GpuProbeOutcome& last() const { return last_; }

private:
    std::string saved_;
    State state_ = State::kCached;
    State settled_ = State::kCached;
    AutoProbe auto_ = AutoProbe::kOn;
    bool wanted_ = false;
    bool play_waiting_ = false;
    uint64_t generation_ = 0;
    int answers_ = 0;
    double pending_since_ = 0.0;
    std::vector<std::string> names_;
    GpuProbeOutcome last_;
};

inline const char* GraphicsCardsProblem(const GraphicsCards& cards) {
    using State = GraphicsCards::State;
    using Status = CfbVulkanProbe::Status;
    if (cards.state() == State::kCached) {
        switch (cards.auto_probe()) {
        case GraphicsCards::AutoProbe::kRecovery:
            return "Graphics card detection is off in software recovery mode. Play checks compatibility first.";
        case GraphicsCards::AutoProbe::kInterrupted:
            return "Graphics card detection did not finish last time, so it waits for Play to check compatibility.";
        case GraphicsCards::AutoProbe::kOn: return "";
        }
    }
    if (cards.state() != State::kUnavailable) {
        return "";
    }
    if (!cards.last().answered()) {
        return "Graphics card detection did not finish.";
    }
    switch (cards.last().status) {
    case Status::ApiTooOld: return "This system does not support the Vulkan version the game needs.";
    case Status::NoUsableDevice: return "No graphics card here can run the game.";
    default: return "Vulkan is not available on this system.";
    }
}

struct GraphicsCardRow {
    std::string preview;
    bool enabled = false;
    std::string note;
};

// `current` is the card the settings hold now.
inline GraphicsCardRow DescribeGraphicsCardRow(const GraphicsCards& cards, const std::string& current, double now) {
    GraphicsCardRow row;
    row.enabled = !cards.names().empty();
    row.note = GraphicsCardsProblem(cards);
    if (row.enabled || !current.empty()) {
        row.preview = current;
    } else if (cards.PlaceholderDue(now)) {
        row.preview = "Detecting graphics cards...";
    } else if (cards.state() == GraphicsCards::State::kUnavailable) {
        row.preview = "None found";
    }
    return row;
}

inline const char* GraphicsCardsStateName(GraphicsCards::State state) {
    switch (state) {
    case GraphicsCards::State::kCached: return "cached";
    case GraphicsCards::State::kPending: return "pending";
    case GraphicsCards::State::kAvailable: return "available";
    case GraphicsCards::State::kUnavailable: return "unavailable";
    }
    return "unknown";
}

inline std::string ProbeStartedLine(uint64_t run, int frames_shown, double seconds_shown) {
    return "Launcher startup: probe=graphics_cards status=started run=" + std::to_string(run) +
           " after_frames=" + std::to_string(frames_shown) + " after_ms=" + std::to_string(int64_t(seconds_shown * 1000.0));
}

inline std::string ProbeFinishedLine(uint64_t run, const GpuProbeOutcome& outcome, double seconds) {
    const char* status = outcome.available() ? "ok" : outcome.answered() ? "failed" : ProbeEndName(outcome.end);
    return std::string("Launcher startup: probe=graphics_cards status=") + status + " run=" + std::to_string(run) +
           " vulkan=" + (outcome.answered() ? CfbVulkanProbe::StatusName(outcome.status) : "unknown") +
           " cards=" + std::to_string(outcome.names.size()) + " step_ms=" + std::to_string(int64_t(seconds * 1000.0));
}

inline std::string ProbeCancelledLine(uint64_t run) {
    return "Launcher startup: probe=graphics_cards status=cancelled run=" + std::to_string(run) + " reason=launcher_closed";
}

inline std::string ProbeSkippedLine(GraphicsCards::AutoProbe why, ProbeMarker marker) {
    if (why == GraphicsCards::AutoProbe::kRecovery) {
        return "Launcher startup: probe=graphics_cards status=skipped reason=software_recovery";
    }
    const char* last = marker == ProbeMarker::kCrashed    ? "crashed"
                       : marker == ProbeMarker::kTimedOut ? "timed_out"
                                                          : "stopped";
    return std::string("Launcher startup: probe=graphics_cards status=skipped reason=interrupted_last_time last=") + last;
}

} // namespace cfb
