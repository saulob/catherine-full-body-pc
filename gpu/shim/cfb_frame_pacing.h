// SPDX-License-Identifier: GPL-2.0-or-later
// The Frame rate as guest vblank timing. The whole engine runs at the engine rate the loader activated (src/cfbgpu.h,
// cfbgpu_set_engine_rate) and every present is a frame the game rendered: no frame is shown twice to raise the rate.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>

namespace CfbFramePacing {

// The original game: a 60 Hz vblank, with a flip every second vblank (guest flip rate 1).
inline constexpr int kOriginalVblankHz = 60;
inline constexpr int kMaxVblankHz = 240;

// The engine rate the game runs at: 30 until the loader activates a higher one.
inline std::atomic<int>& EngineRate() {
    static std::atomic<int> engine_hz{30};
    return engine_hz;
}

// The guest vblank for an engine rate: 60 Hz for the original game, the engine rate above it (the game then flips every
// vblank).
constexpr unsigned VblankHz(int engine_hz) {
    return engine_hz > kOriginalVblankHz ? static_cast<unsigned>(std::min(engine_hz, kMaxVblankHz))
                                         : static_cast<unsigned>(kOriginalVblankHz);
}

// The display's refresh rounded to the rate its modes are named by (59.94 -> 60, 143.856 -> 144).
constexpr int NominalHz(double hz) {
    return static_cast<int>(hz + 0.5);
}

// The guest's flip rate as shadPS4 implements it: a flip completes only on a vblank that is a multiple of
// flip_rate + 1. The game starts its next frame when its flip completes, so this is guest timing and stays as it is.
constexpr bool GuestFlipDue(int flip_rate, std::uint64_t vblank) {
    return vblank % (static_cast<std::uint64_t>(std::max(flip_rate, 0)) + 1) == 0;
}

// Above 60 Hz a new frame that finds an older one still waiting for the swapchain takes its place, so a display slower
// than the engine shows fewer frames instead of holding the game's frames back. 30 and 60 FPS present every frame.
constexpr bool CoalescePresents(unsigned vblank_hz) {
    return vblank_hz > static_cast<unsigned>(kOriginalVblankHz);
}

// VSync bounds the presented rate below the engine's: a known refresh under it with a FIFO swapchain.
constexpr bool DisplayLimited(int engine_hz, double display_hz, bool fifo) {
    return fifo && display_hz > 0.0 && NominalHz(display_hz) < engine_hz;
}

inline std::string ModeName(int setting) {
    return setting == 0 ? "Unlimited" : std::to_string(setting) + " FPS";
}

} // namespace CfbFramePacing
