// The launcher window's startup steps, logged once each when they end, and those of one renderer attempt.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "frame_pacer.h"
#include "launcher_renderer.h"

namespace cfb {

enum class LauncherStage {
    kVideo,
    kDisplays,
    kWindow,
    kRenderer,
    kImGui,
    kVsync,
    kFonts,
    kTextures,
    kPages,
    kFirstFrame,
    kFirstPresent,
    kShown,
};
inline constexpr int kLauncherStageCount = 12;

inline const char* LauncherStageName(LauncherStage stage) {
    switch (stage) {
    case LauncherStage::kVideo: return "sdl_video";
    case LauncherStage::kDisplays: return "displays";
    case LauncherStage::kWindow: return "window";
    case LauncherStage::kRenderer: return "renderer";
    case LauncherStage::kImGui: return "imgui";
    case LauncherStage::kVsync: return "vsync";
    case LauncherStage::kFonts: return "fonts";
    case LauncherStage::kTextures: return "textures";
    case LauncherStage::kPages: return "pages";
    case LauncherStage::kFirstFrame: return "first_frame";
    case LauncherStage::kFirstPresent: return "first_present";
    case LauncherStage::kShown: return "shown";
    }
    return "unknown";
}

inline constexpr std::string_view kLauncherStartupPrefix = "Launcher startup: ";
// A step that took this long is reported as slow; it still completed.
inline constexpr int64_t kSlowLauncherStageNs = 2 * kNsPerSecond;

// Stages are logged after they end, so a log that stops after one names the step that never finished. They may be
// skipped but never repeat or go back, so each line is written at most once.
class LauncherStartup {
public:
    explicit LauncherStartup(int64_t start_ns = 0) : start_ns_(start_ns), step_ns_(start_ns) {}

    std::optional<std::string> Reached(LauncherStage stage, int64_t now_ns, std::string_view detail = {}) {
        return Record(stage, now_ns, false, detail);
    }
    std::optional<std::string> Failed(LauncherStage stage, int64_t now_ns, std::string_view detail = {}) {
        return Record(stage, now_ns, true, detail);
    }

    std::optional<LauncherStage> last() const { return last_; }
    bool failed() const { return failed_; }

private:
    std::optional<std::string> Record(LauncherStage stage, int64_t now_ns, bool failed, std::string_view detail) {
        const int index = static_cast<int>(stage);
        if (index < next_ || index >= kLauncherStageCount) {
            return std::nullopt;
        }
        next_ = index + 1;
        last_ = stage;
        failed_ = failed_ || failed;
        const int64_t step = std::max<int64_t>(0, now_ns - step_ns_);
        const int64_t total = std::max<int64_t>(0, now_ns - start_ns_);
        step_ns_ = now_ns;
        std::string line = std::string(kLauncherStartupPrefix) + "stage=" + LauncherStageName(stage) +
                           " status=" + (failed ? "failed" : "ok") + " step_ms=" + std::to_string(step / kNsPerMs) +
                           " total_ms=" + std::to_string(total / kNsPerMs);
        if (step >= kSlowLauncherStageNs) {
            line += " slow=1";
        }
        if (!detail.empty()) {
            line += " ";
            line += detail;
        }
        return line;
    }

    int64_t start_ns_;
    int64_t step_ns_;
    int next_ = 0;
    std::optional<LauncherStage> last_;
    bool failed_ = false;
};

// The launcher's startup stages, with those of a renderer attempt held back until it is accepted: a failed attempt
// leaves no success marker behind, and the next attempt logs the same stages again.
class StartupRecorder {
public:
    explicit StartupRecorder(int64_t start_ns = 0) : committed_(start_ns) {}

    // The line to write now; none while an attempt runs.
    std::optional<std::string> Reached(LauncherStage stage, int64_t now_ns, std::string_view detail = {}) {
        return Hold(Current().Reached(stage, now_ns, detail));
    }
    std::optional<std::string> Failed(LauncherStage stage, int64_t now_ns, std::string_view detail = {}) {
        return Hold(Current().Failed(stage, now_ns, detail));
    }

    void BeginAttempt() {
        attempt_.emplace(committed_);
        held_.clear();
    }

    // An accepted attempt's stages, ending with its first frame and present, to write now; nothing for a rejected one.
    std::vector<std::string> EndAttempt(bool accepted, int presents, int64_t now_ns) {
        std::vector<std::string> lines;
        if (attempt_ && accepted) {
            Keep(attempt_->Reached(LauncherStage::kFirstFrame, now_ns));
            Keep(attempt_->Reached(LauncherStage::kFirstPresent, now_ns, "attempts=" + std::to_string(presents)));
            committed_ = *attempt_;
            lines = std::move(held_);
        }
        attempt_.reset();
        held_.clear();
        return lines;
    }

    bool in_attempt() const { return attempt_.has_value(); }
    LauncherStartup& committed() { return committed_; }

private:
    LauncherStartup& Current() { return attempt_ ? *attempt_ : committed_; }
    void Keep(const std::optional<std::string>& line) {
        if (line) {
            held_.push_back(*line);
        }
    }
    std::optional<std::string> Hold(const std::optional<std::string>& line) {
        if (!attempt_) {
            return line;
        }
        Keep(line);
        return std::nullopt;
    }

    LauncherStartup committed_;
    std::optional<LauncherStartup> attempt_;
    std::vector<std::string> held_;
};

// When no attempt presented the launcher's first frame: the renderer stage failed at the last attempt's step.
inline std::optional<std::string> RendererStartupFailure(LauncherStartup& startup, const GraphicsOpen& opened,
                                                         int64_t now_ns) {
    if (opened.ok()) {
        return std::nullopt;
    }
    return startup.Failed(LauncherStage::kRenderer, now_ns,
                          "attempts=" + std::to_string(opened.failed.size()) + " step=" + GraphicsStageName(*opened.failure));
}

} // namespace cfb
