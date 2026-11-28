// SPDX-License-Identifier: GPL-2.0-or-later
// The Frame rate setting as presentation timing. The guest vblank stays at 60 Hz and every flip completes when the
// game's flip rate allows, so the game keeps its timing: the setting only adds presents of the last finished frame.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace CfbFramePacing {

inline constexpr int kVblankHz = 60;
// The ceiling of the repeat cadence when the setting is Unlimited and the display's refresh is unknown.
inline constexpr int kUnlimitedCadenceHz = 480;

constexpr bool IsUnlimited(int setting) {
    return setting == 0;
}

// The display's refresh rounded to the rate its modes are named by (59.94 -> 60, 143.856 -> 144).
constexpr int NominalHz(double hz) {
    return static_cast<int>(hz + 0.5);
}

// Presents a second the host schedules, new frames and repeats together; 0 is only the game's own flips. A repeat is
// the same image again, so no more than one a refresh can be seen: a known refresh is the ceiling.
constexpr unsigned RepeatCadenceHz(int setting, double display_hz = 0.0) {
    if (!IsUnlimited(setting) && setting <= kVblankHz) {
        return 0u;
    }
    int hz = IsUnlimited(setting) ? kUnlimitedCadenceHz : std::min(setting, kUnlimitedCadenceHz);
    if (display_hz > 0.0) {
        hz = std::min(hz, NominalHz(display_hz));
    }
    return hz > kVblankHz ? static_cast<unsigned>(hz) : 0u;
}

// The guest's flip rate as shadPS4 implements it: a flip completes only on a vblank that is a multiple of
// flip_rate + 1. The game starts its next frame when its flip completes, so this is guest timing and stays as it is.
constexpr bool GuestFlipDue(int flip_rate, std::uint64_t vblank) {
    return vblank % (static_cast<std::uint64_t>(std::max(flip_rate, 0)) + 1) == 0;
}

// The presents of each vblank interval, the new frame included: a whole number from the exact cadence to vblank ratio
// (90 on 60 alternates 1 and 2), spread evenly over the interval. The average never drifts, and repeats missed by a
// late wake are dropped, never shown in a burst.
class RepeatPlan {
public:
    using Clock = std::chrono::steady_clock;

    RepeatPlan() = default;
    RepeatPlan(unsigned cadence_hz, unsigned vblank_hz) : cadence_(cadence_hz), vblank_hz_(vblank_hz) {}

    bool Enabled() const { return vblank_hz_ != 0 && cadence_ > vblank_hz_; }

    // At each vblank, after its flip; `new_frame` is a flip presented at `start`.
    void BeginInterval(Clock::time_point start, Clock::duration period, bool new_frame) {
        start_ = start;
        period_ = period;
        presents_ = 0;
        next_ = 0;
        if (!Enabled()) {
            return;
        }
        credit_ += cadence_;
        presents_ = credit_ / vblank_hz_;
        credit_ %= vblank_hz_;
        next_ = new_frame ? 1 : 0;
    }

    unsigned Presents() const { return presents_; }

    std::optional<Clock::time_point> NextRepeat() const {
        if (next_ >= presents_) {
            return std::nullopt;
        }
        return Slot(next_);
    }

    void Repeated(Clock::time_point now) {
        ++next_;
        while (next_ < presents_ && Slot(next_) <= now) {
            ++next_;
        }
    }

private:
    Clock::time_point Slot(unsigned index) const { return start_ + period_ * index / presents_; }

    unsigned cadence_ = 0;
    unsigned vblank_hz_ = 0;
    unsigned credit_ = 0;
    unsigned presents_ = 0;
    unsigned next_ = 0;
    Clock::time_point start_{};
    Clock::duration period_{};
};

inline std::string ModeName(int setting) {
    return IsUnlimited(setting) ? "Unlimited" : std::to_string(setting) + " FPS";
}

} // namespace CfbFramePacing
