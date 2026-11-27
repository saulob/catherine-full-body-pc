// The launcher window's startup steps, logged once each when they end, and the hidden first frame before it is shown.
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

// The renderer and Dear ImGui stages of one OpenLauncherGraphics result: the one that failed and none after it.
inline std::vector<std::string> GraphicsStartupLines(LauncherStartup& startup, const GraphicsOpen& opened, int64_t now_ns) {
    std::vector<std::string> lines;
    const auto add = [&](const std::optional<std::string>& line) {
        if (line) {
            lines.push_back(*line);
        }
    };
    if (opened.failure == GraphicsStage::kRenderer) {
        add(startup.Failed(LauncherStage::kRenderer, now_ns, "attempts=" + std::to_string(opened.failed.size())));
        return lines;
    }
    add(startup.Reached(LauncherStage::kRenderer, now_ns, "renderer=" + RendererLabel(opened.renderer)));
    if (opened.failure) {
        add(startup.Failed(LauncherStage::kImGui, now_ns, std::string("part=") + GraphicsStageName(*opened.failure)));
    } else {
        add(startup.Reached(LauncherStage::kImGui, now_ns));
    }
    return lines;
}

inline constexpr int kFirstFrameAttempts = 3;

// The host's side of the first frame; the tests fake it.
class FirstFrameOps {
public:
    virtual ~FirstFrameOps() = default;
    virtual void Build() = 0;    // the caller's frame, drawn and submitted to the renderer
    virtual bool Present() = 0;  // false when it could not be presented
    virtual std::string PresentError() = 0;
    virtual void Show() = 0;
    virtual int64_t NowNs() = 0;
    virtual void Log(const std::string& line) = 0;
};

// Drawn while the window is hidden, outside the frame loop and its idle gate, and shown once only after a frame was
// presented, so no unpainted window ever appears. False when every attempt failed: the window stays hidden and the
// caller releases it.
inline bool RevealAfterFirstFrame(LauncherStartup& startup, FirstFrameOps& ops, bool show) {
    const auto log = [&](const std::optional<std::string>& line) {
        if (line) {
            ops.Log(*line);
        }
    };
    bool presented = false;
    int attempts = 0;
    std::string error;
    while (!presented && attempts < kFirstFrameAttempts) {
        ops.Build();
        if (attempts++ == 0) {
            log(startup.Reached(LauncherStage::kFirstFrame, ops.NowNs()));
        }
        presented = ops.Present();
        if (!presented) {
            error = ops.PresentError();
        }
    }
    const std::string detail = "attempts=" + std::to_string(attempts);
    if (!presented) {
        ops.Log("Launcher: cannot present the first frame (" + (error.empty() ? std::string("unknown error") : error) + ")");
        log(startup.Failed(LauncherStage::kFirstPresent, ops.NowNs(), detail));
        return false;
    }
    log(startup.Reached(LauncherStage::kFirstPresent, ops.NowNs(), detail));
    if (show) {
        ops.Show();
        log(startup.Reached(LauncherStage::kShown, ops.NowNs()));
    }
    return true;
}

} // namespace cfb
