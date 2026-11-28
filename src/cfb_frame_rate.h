// The one Frame rate the player picks: cfb.ini frame_rate, for the launcher, the video core and the game start.
#pragma once

#include <string_view>

namespace cfb::frame_rate {

// The game's logic advances one fixed step a frame, without elapsed time (docs/GAME_PATCHES.md, Frame rate): 30 in
// every choice but the 60 FPS engine test.
inline constexpr int kGameplayFps = 30;

struct Choice {
    const char* id;  ///< the stored value, which is also `presented`
    int gameplay;    ///< simulation steps a second
    int presented;   ///< presents a second the window aims for, repeats included; 0 is Unlimited
    const char* label;
    bool engine_60 = false; ///< the whole original engine frame runs every vblank (src/frame_timing.h)
};

inline constexpr Choice kChoices[] = {
    {"30", kGameplayFps, 30, "30 FPS (Original, Recommended)"},
    {"60", 60, 60, "60 FPS (Experimental)", true},
    {"90", kGameplayFps, 90, "90 FPS (30 FPS gameplay + repeats)"},
    {"120", kGameplayFps, 120, "120 FPS (30 FPS gameplay + repeats)"},
    {"144", kGameplayFps, 144, "144 FPS (30 FPS gameplay + repeats)"},
    {"165", kGameplayFps, 165, "165 FPS (30 FPS gameplay + repeats)"},
    {"240", kGameplayFps, 240, "240 FPS (30 FPS gameplay + repeats)"},
    {"0", kGameplayFps, 0, "Unlimited (30 FPS gameplay + repeats)"},
};

inline constexpr const Choice& kDefault = kChoices[0];

inline constexpr char kHelp[] =
    "30 FPS is the original game speed and is recommended. 60 FPS (Experimental) runs the whole game 60 times a "
    "second: its time step, game clock, scripts and timed waits are converted to keep the original speed, but some "
    "gameplay may still run faster and it is not validated yet. Higher choices keep 30 FPS gameplay and show the last "
    "frame again up to the display's refresh. Applies at the next game start.";

constexpr const Choice* Find(std::string_view id) {
    for (const Choice& choice : kChoices) {
        if (id == choice.id) {
            return &choice;
        }
    }
    return nullptr;
}

// A missing or unknown value is the original game.
constexpr const Choice& Parse(std::string_view id) {
    const Choice* choice = Find(id);
    return choice ? *choice : kDefault;
}

} // namespace cfb::frame_rate
